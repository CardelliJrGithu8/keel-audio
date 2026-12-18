#include <keel/graph/plan.hpp>

#include <keel/audio/ops.hpp>
#include <keel/base/assert.hpp>

#include <algorithm>
#include <sstream>

namespace keel::graph {

Node* Plan::findNode(NodeIdentity identity) noexcept {
    const std::uint32_t index = indexOf(identity);
    return index == kNone ? nullptr : nodes_[index].get();
}

const Node* Plan::findNode(NodeIdentity identity) const noexcept {
    const std::uint32_t index = indexOf(identity);
    return index == kNone ? nullptr : nodes_[index].get();
}

std::uint32_t Plan::indexOf(NodeIdentity identity) const noexcept KEEL_RT {
    if (identity == 0) {
        return kNone;
    }
    // identityOrder_ holds node indices sorted by identity.
    std::size_t low = 0;
    std::size_t high = identityOrder_.size();
    while (low < high) {
        const std::size_t mid = (low + high) / 2;
        const NodeIdentity candidate = identities_[identityOrder_[mid]];
        if (candidate < identity) {
            low = mid + 1;
        } else if (candidate > identity) {
            high = mid;
        } else {
            return identityOrder_[mid];
        }
    }
    return kNone;
}

std::string Plan::describe() const {
    std::ostringstream s;
    s << "plan: " << nodes_.size() << " nodes, " << steps_.size() << " steps, " << buffers_.size() << " buffers, "
      << slotBuffer_.size() << " slots, " << rings_.size() << " feedback rings, " << lines_.size()
      << " compensation lines, latency " << latency_ << " frames, max " << maxFrames_ << " frames; " << taskCount_
      << " tasks in " << tasks_.levelCount() << " levels" << (parallelisable_ ? " (parallelisable)" : "") << "\n";
    const auto slotName = [&](std::uint32_t slot) {
        std::ostringstream t;
        const std::uint32_t buffer = slotBuffer_[slot];
        if ((buffer & kExternalFlag) != 0) {
            t << (slotIsOutput_[slot] ? "out" : "in") << (buffer & ~kExternalFlag);
        } else {
            t << "s" << slot << "(b" << buffer << ")";
        }
        return t.str();
    };
    for (std::size_t i = 0; i < steps_.size(); ++i) {
        const Step& step = steps_[i];
        s << "  " << i << ": ";
        switch (step.kind) {
        case StepKind::Clear: s << "clear " << slotName(step.dst); break;
        case StepKind::Copy: s << "copy " << slotName(step.src) << " -> " << slotName(step.dst); break;
        case StepKind::Add: s << "add " << slotName(step.src) << " -> " << slotName(step.dst); break;
        case StepKind::FeedbackRead: s << "feedback read ring" << step.line << " -> " << slotName(step.dst); break;
        case StepKind::FeedbackWrite: s << "feedback write " << slotName(step.src) << " -> ring" << step.line; break;
        case StepKind::Delay: s << "delay " << slotName(step.dst) << " by " << lines_[step.line].delay; break;
        case StepKind::Crossfade: s << "crossfade dry " << slotName(step.src) << " into wet " << slotName(step.dst) << " by param " << step.param; break;
        case StepKind::AdvanceRings: s << "advance " << rings_.size() << " feedback rings"; break;
        case StepKind::Process:
            s << "process '" << names_[step.node] << "' (" << nodes_[step.node]->info().kind << ") in [";
            for (std::uint32_t k = 0; k < step.inputs; ++k) {
                s << (k > 0 ? " " : "") << slotName(stepSlots_[step.slotsBegin + k]);
            }
            s << "] out [";
            for (std::uint32_t k = 0; k < step.outputs; ++k) {
                s << (k > 0 ? " " : "") << slotName(stepSlots_[step.slotsBegin + step.inputs + k]);
            }
            s << "]";
            break;
        }
        s << "\n";
        if (step.kind == StepKind::Process) {
            const std::string inner = nodes_[step.node]->describe();
            std::size_t start = 0;
            while (start < inner.size()) {
                std::size_t end = inner.find('\n', start);
                if (end == std::string::npos) {
                    end = inner.size();
                }
                s << "      " << inner.substr(start, end - start) << "\n";
                start = end + 1;
            }
        }
    }
    return s.str();
}

audio::View<const float> Plan::readView(std::uint32_t slot, const ExecContext& context) const noexcept {
    const std::uint32_t buffer = slotBuffer_[slot];
    if ((buffer & kExternalFlag) != 0) {
        const std::uint32_t port = buffer & ~kExternalFlag;
        if (slotIsOutput_[slot]) {
            return audio::View<const float>(context.outputs[port]).slice(0, context.frames);
        }
        return context.inputs[port].slice(0, context.frames);
    }
    return buffers_[buffer].view().slice(0, context.frames);
}

audio::View<float> Plan::writeView(std::uint32_t slot, const ExecContext& context) noexcept {
    const std::uint32_t buffer = slotBuffer_[slot];
    if ((buffer & kExternalFlag) != 0) {
        const std::uint32_t port = buffer & ~kExternalFlag;
        KEEL_ASSERT(slotIsOutput_[slot]);
        return context.outputs[port].slice(0, context.frames);
    }
    return buffers_[buffer].view().slice(0, context.frames);
}

void Plan::execute(ExecContext& context) noexcept {
    const Frames frames = context.frames;
    if (frames == 0) {
        return;
    }
    KEEL_ASSERT(frames <= maxFrames_);
    KEEL_ASSERT(context.inputs.size() >= inputChannels_.size() && context.outputs.size() >= outputChannels_.size());
    const PipelineLanes lanes(context.params);
    const LaneSource* laneSource = context.lanes != nullptr ? context.lanes : &lanes;
    for (std::uint32_t task = 0; task < taskCount_; ++task) {
        executeTask(task, context, *laneSource, context.rt);
    }
}

void Plan::executeTask(std::uint32_t task, ExecContext& context, const LaneSource& lanes, rt::Realtime* rt) noexcept {
    if (task >= taskCount_ || context.frames == 0) {
        return;
    }
    Scratch& scratch = scratch_[task];
    for (std::uint32_t i = taskBegin_[task]; i < taskBegin_[task + 1]; ++i) {
        if (tasks_.abandoned()) {
            return; // the block is over: nothing beyond this task's own memory may be touched
        }
        executeStep(steps_[taskSteps_[i]], context, lanes, scratch, rt);
    }
}

void Plan::beginJob(const ExecContext& context) noexcept {
    const Frames frames = context.frames;
    for (std::size_t i = 0; i < stagedInputs_.size() && i < context.inputs.size(); ++i) {
        audio::copy(stagedInputs_[i].view().slice(0, frames), context.inputs[i].slice(0, frames));
        stagedInputViews_[i] = stagedInputs_[i].constView().slice(0, frames);
    }
    for (std::size_t i = 0; i < stagedOutputs_.size(); ++i) {
        stagedOutputViews_[i] = stagedOutputs_[i].view().slice(0, frames);
        hostOutputViews_[i] = i < context.outputs.size() ? context.outputs[i].slice(0, frames) : audio::View<float>{};
    }
    jobContext_ = context;
    jobContext_.inputs = stagedInputViews_;
    jobContext_.outputs = stagedOutputViews_;
    jobLanes_ = PipelineLanes(context.params);
    jobContext_.lanes = context.lanes != nullptr ? context.lanes : &jobLanes_;
}

void Plan::executeJobTask(std::uint32_t task, rt::Realtime* rt) noexcept {
    executeTask(task, jobContext_, *jobContext_.lanes, rt);
}

void Plan::finishJob() noexcept {
    for (std::size_t i = 0; i < stagedOutputViews_.size(); ++i) {
        if (hostOutputViews_[i].numChannels() > 0) {
            audio::copy(hostOutputViews_[i], audio::View<const float>(stagedOutputViews_[i]));
        }
    }
}

void Plan::executeStep(const Step& step, ExecContext& context, const LaneSource& lanes, Scratch& scratch, rt::Realtime* rt) noexcept {
    const Frames frames = context.frames;
    switch (step.kind) {
    case StepKind::Clear:
        audio::clear(writeView(step.dst, context));
        break;
    case StepKind::Copy:
        audio::copy(writeView(step.dst, context), readView(step.src, context));
        break;
    case StepKind::Add:
        audio::add(writeView(step.dst, context), readView(step.src, context));
        break;
    case StepKind::Process: {
        for (std::uint32_t k = 0; k < step.inputs; ++k) {
            scratch.inputViews[k] = readView(stepSlots_[step.slotsBegin + k], context);
        }
        for (std::uint32_t k = 0; k < step.outputs; ++k) {
            scratch.outputViews[k] = writeView(stepSlots_[step.slotsBegin + step.inputs + k], context);
        }
        NodeContext nodeContext;
        nodeContext.inputs = std::span<const audio::View<const float>>(scratch.inputViews.data(), step.inputs);
        nodeContext.outputs = std::span<const audio::View<float>>(scratch.outputViews.data(), step.outputs);
        nodeContext.frames = frames;
        nodeContext.position = context.position;
        nodeContext.lanes = &lanes;
        nodeContext.rt = rt;
        nodes_[step.node]->process(nodeContext);
        break;
    }
    case StepKind::FeedbackRead: {
        Ring& ring = rings_[step.line];
        audio::View<float> dst = writeView(step.dst, context);
        const std::uint64_t mask = ring.capacity - 1;
        const std::uint64_t start = ring.head + ring.capacity - static_cast<std::uint64_t>(ring.delay);
        for (std::uint32_t c = 0; c < ring.channels; ++c) {
            const float* data = ring.data.data() + static_cast<std::size_t>(c) * ring.capacity;
            float* out = dst.data(c);
            for (Frames f = 0; f < frames; ++f) {
                out[f] = data[(start + f) & mask];
            }
        }
        break;
    }
    case StepKind::FeedbackWrite: {
        Ring& ring = rings_[step.line];
        const audio::View<const float> src = readView(step.src, context);
        const std::uint64_t mask = ring.capacity - 1;
        for (std::uint32_t c = 0; c < ring.channels; ++c) {
            float* data = ring.data.data() + static_cast<std::size_t>(c) * ring.capacity;
            const float* in = src.data(c);
            for (Frames f = 0; f < frames; ++f) {
                data[(ring.head + f) & mask] = in[f];
            }
        }
        break;
    }
    case StepKind::Crossfade: {
        lanes.lane(step.param, frames).render(std::span<float>(scratch.laneScratch.data(), frames));
        const audio::View<const float> dry = readView(step.src, context);
        audio::View<float> wet = writeView(step.dst, context);
        const std::uint32_t channels = wet.numChannels() < dry.numChannels() ? wet.numChannels() : dry.numChannels();
        for (std::uint32_t c = 0; c < channels; ++c) {
            const float* d = dry.data(c);
            float* w = wet.data(c);
            for (Frames f = 0; f < frames; ++f) {
                const float b = scratch.laneScratch[f] < 0.0f ? 0.0f : (scratch.laneScratch[f] > 1.0f ? 1.0f : scratch.laneScratch[f]);
                w[f] = d[f] * b + w[f] * (1.0f - b);
            }
        }
        break;
    }
    case StepKind::Delay: {
        Line& line = lines_[step.line];
        audio::View<float> view = writeView(step.dst, context);
        const std::uint64_t mask = line.capacity - 1;
        const std::uint64_t readStart = line.head + line.capacity - static_cast<std::uint64_t>(line.delay);
        for (std::uint32_t c = 0; c < line.channels; ++c) {
            float* data = line.data.data() + static_cast<std::size_t>(c) * line.capacity;
            float* samples = view.data(c);
            for (Frames f = 0; f < frames; ++f) {
                const float delayed = data[(readStart + f) & mask];
                data[(line.head + f) & mask] = samples[f];
                samples[f] = delayed;
            }
        }
        line.head += frames;
        break;
    }
    case StepKind::AdvanceRings:
        for (Ring& ring : rings_) {
            ring.head += frames;
        }
        break;
    }
}

void Plan::reset() noexcept {
    for (std::unique_ptr<Node>& node : nodes_) {
        node->reset();
    }
    for (Ring& ring : rings_) {
        std::fill(ring.data.begin(), ring.data.end(), 0.0f);
        ring.head = 0;
    }
    for (Line& line : lines_) {
        std::fill(line.data.begin(), line.data.end(), 0.0f);
        line.head = 0;
    }
}

std::uint32_t Plan::adoptStateFrom(Plan& previous) noexcept KEEL_RT {
    std::uint32_t adopted = 0;
    for (std::uint32_t index = 0; index < nodes_.size(); ++index) {
        const NodeIdentity identity = identities_[index];
        if (identity == 0) {
            continue;
        }
        const std::uint32_t other = previous.indexOf(identity);
        if (other != kNone && nodes_[index]->adoptState(*previous.nodes_[other])) {
            ++adopted;
        }
    }
    // Rings and lines: same key -> swap storage and head (both sides keep valid, equally sized
    // storage, so the retired plan stays executable until it is reclaimed).
    for (Ring& ring : rings_) {
        for (Ring& theirs : previous.rings_) {
            if (theirs.key == ring.key && theirs.capacity == ring.capacity) {
                ring.data.swap(theirs.data); // vector::swap exchanges pointers; no allocation
                const std::uint64_t head = ring.head;
                ring.head = theirs.head;
                theirs.head = head;
                break;
            }
        }
    }
    for (Line& line : lines_) {
        for (Line& theirs : previous.lines_) {
            if (theirs.key == line.key && theirs.capacity == line.capacity) {
                line.data.swap(theirs.data);
                const std::uint64_t head = line.head;
                line.head = theirs.head;
                theirs.head = head;
                break;
            }
        }
    }
    return adopted;
}

} // namespace keel::graph
