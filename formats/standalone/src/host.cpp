#include <keel/formats/standalone/host.hpp>

#include <keel/audio/ops.hpp>
#include <keel/base/clock.hpp>
#include <keel/base/file.hpp>
#include <keel/processor/feeds.hpp>
#include <keel/state/json_codec.hpp>
#include <keel/state/tree.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace keel::formats::standalone {

namespace {

constexpr std::uint32_t kMaxChannels = 64;

/// The bus layout for a device channel count: a supported layout with exactly that many
/// channels, else the bus's default.
audio::ChannelLayout layoutFor(const processor::BusSpec& bus, std::uint32_t deviceChannels) noexcept {
    for (const audio::ChannelLayout& candidate : bus.supportedLayouts) {
        if (candidate.channelCount() == deviceChannels) {
            return candidate;
        }
    }
    const audio::ChannelLayout discrete = audio::ChannelLayout::discrete(deviceChannels);
    if (deviceChannels > 0 && bus.supports(discrete)) {
        return discrete;
    }
    return bus.defaultLayout();
}

} // namespace

Host::Host(const base::NonRealtime& nrt, const HostOptions& options, std::unique_ptr<devices::DeviceManager> manager)
    : nrt_(&nrt), options_(options), manager_(manager != nullptr ? std::move(manager) : devices::DeviceManager::create(nrt)),
      eventsIn_(nrt, options.eventCapacity), eventsOut_(nrt, options.eventCapacity), midiInQueue_(nrt, options.midiQueueCapacity),
      midiOutQueue_(nrt, options.midiQueueCapacity), tempo_(options.tempo), playing_(options.playing) {
    transport_.hasTempo = true;
    transport_.hasTimeSignature = true;
    transport_.hasPosition = true;
    // This host keeps a tempo and advances the quarter notes and the bar start itself, so both are
    // meaningful here, unlike a host that only has a seconds time line.
    transport_.hasMusicalPosition = true;
    transport_.hasBarPosition = true;
    transport_.bpm = options.tempo;
    transport_.playing = options.playing;
}

Host::~Host() {
    closeStream();
    closeMidi();
}

base::Status Host::createInstance(InstanceFactory factory) {
    if (instance_ != nullptr) {
        return base::baseError(base::BaseError::AlreadyExists, "the host already has an instance");
    }
    if (factory == nullptr) {
        return base::baseError(base::BaseError::InvalidArgument, "no instance factory");
    }
    instance_ = factory(*nrt_, *this);
    if (instance_ == nullptr) {
        return base::baseError(base::BaseError::Unknown, "the instance factory returned nothing");
    }
    const processor::Spec& spec = instance_->spec();
    for (const processor::NotePortSpec& port : spec.notePorts) {
        if (port.direction == processor::BusDirection::Input) {
            rawMidi_ = (port.dialects & processor::DialectMidi1) != 0;
            rawOnly_ = port.channelVoice == processor::ChannelVoice::RawOnly;
            decodeOptions_.bendRangeSemitones = port.bendRangeSemitones;
            break;
        }
    }
    return {};
}

bool Host::modelTakesAudioInput() const noexcept {
    if (instance_ == nullptr) {
        return false;
    }
    for (const processor::BusSpec& bus : instance_->spec().buses) {
        if (bus.direction == processor::BusDirection::Input) {
            return true;
        }
    }
    return false;
}

std::vector<Host::InputFeed> Host::inputFeeds() const {
    std::vector<InputFeed> feeds;
    if (instance_ == nullptr || !configured_) {
        return feeds;
    }
    const processor::Spec& spec = instance_->spec();
    for (const BusPlan& plan : plans_) {
        if (!plan.input) {
            continue;
        }
        InputFeed feed;
        feed.bus = spec.buses[plan.specIndex].name;
        feed.main = plan.main;
        feed.channels = plan.channels;
        feed.firstDeviceChannel = plan.deviceFirst;
        feed.deviceChannels = plan.deviceChannels;
        feeds.push_back(feed);
    }
    return feeds;
}

bool Host::setParameterText(std::string_view idText, const char* valueText) {
    if (instance_ == nullptr || valueText == nullptr) {
        return false;
    }
    const std::optional<std::uint32_t> index = instance_->parameters().indexOf(idText);
    if (!index.has_value()) {
        return false;
    }
    float plain = 0.0f;
    if (!instance_->bridge().parse(*index, valueText, plain)) {
        return false;
    }
    instance_->bridge().set(*index, plain);
    return true;
}

// ---- Streams ------------------------------------------------------------------------------------

base::Status Host::openStream(const devices::StreamConfig& config) {
    if (instance_ == nullptr) {
        return base::baseError(base::BaseError::NotPrepared, "create the instance before opening a stream");
    }
    closeStream();
    auto opened = manager_->open(*nrt_, config, *this);
    if (!opened.ok()) {
        return opened.error();
    }
    stream_ = std::move(opened.value());
    config_ = config;
    const base::Status configured = configureFor(stream_->info());
    if (!configured.ok()) {
        stream_.reset();
        return configured;
    }
    if (options_.workers > 0) {
        // The pool lives with the stream; its readiness (realtime scheduling on every worker) is
        // checked per block, so a pool that could not be scheduled costs nothing but a message.
        pool_ = std::make_unique<rt::WorkerPool>(*nrt_);
        rt::WorkerPool::Config poolConfig;
        poolConfig.workers = options_.workers;
        const base::Status poolStarted = pool_->start(*nrt_, poolConfig);
        if (!poolStarted.ok()) {
            pool_.reset();
        }
    }
    const base::Status started = stream_->start(*nrt_);
    if (!started.ok()) {
        deactivate();
        stream_.reset();
        if (pool_ != nullptr) {
            pool_->stop(*nrt_);
            pool_.reset();
        }
        return started;
    }
    return {};
}

void Host::closeStream() {
    if (stream_ != nullptr) {
        stream_->stop(*nrt_);
        lastStreamStats_ = stream_->stats();
        stream_.reset();
    }
    if (pool_ != nullptr) { // after the stream: no callback runs any more
        pool_->stop(*nrt_);
        pool_.reset();
    }
    deactivate();
}

base::Status Host::configureFor(const devices::StreamInfo& info) {
    const processor::Spec& spec = instance_->spec();
    instance_->deactivate();
    busConfigs_.clear();
    plans_.clear();
    buffers_.clear();
    inputBuses_.clear();
    outputBuses_.clear();
    const base::Frames maxFrames = std::max<base::Frames>(info.bufferFrames, 1);
    // The device's input channels, dealt out before the plans (InputFeed): the main input bus from
    // the first channel, as many as its layout holds, then every other input bus in Spec order from
    // what is left, so a four-channel interface keys a stereo product's sidechain from channels 3-4.
    const std::size_t busCount = spec.buses.size();
    std::size_t mainInput = busCount;
    for (std::size_t i = 0; i < busCount; ++i) {
        if (spec.buses[i].direction == processor::BusDirection::Input && spec.buses[i].kind == processor::BusKind::Main) {
            mainInput = i;
            break;
        }
    }
    std::vector<audio::ChannelLayout> inputLayouts(busCount);
    std::vector<std::uint32_t> feedFirst(busCount, 0);
    std::vector<std::uint32_t> feedCount(busCount, 0);
    std::uint32_t nextChannel = 0;
    const auto deal = [&](std::size_t i) {
        const std::uint32_t left = info.inputChannels > nextChannel ? info.inputChannels - nextChannel : 0u;
        inputLayouts[i] = layoutFor(spec.buses[i], left); // the bus's default when nothing is left
        feedFirst[i] = nextChannel;
        feedCount[i] = std::min(left, inputLayouts[i].channelCount());
        nextChannel += feedCount[i];
    };
    if (mainInput < busCount) {
        deal(mainInput);
    }
    for (std::size_t i = 0; i < busCount; ++i) {
        if (i != mainInput && spec.buses[i].direction == processor::BusDirection::Input) {
            deal(i);
        }
    }
    bool haveMainOut = false;
    for (std::size_t i = 0; i < busCount; ++i) {
        const processor::BusSpec& bus = spec.buses[i];
        BusPlan plan;
        plan.specIndex = static_cast<std::uint32_t>(i);
        plan.input = bus.direction == processor::BusDirection::Input;
        audio::ChannelLayout layout = bus.defaultLayout();
        if (plan.input) {
            plan.main = i == mainInput;
            layout = inputLayouts[i];
            plan.deviceFirst = feedFirst[i];
            plan.deviceChannels = feedCount[i];
            plan.direct = plan.deviceChannels >= layout.channelCount() && layout.channelCount() > 0;
            // A bus the device feeds is active; one it cannot feed runs silent when it is required.
            plan.active = plan.deviceChannels > 0 || !bus.optional;
        } else if (bus.kind == processor::BusKind::Main && !haveMainOut) {
            plan.main = true;
            layout = layoutFor(bus, info.outputChannels);
            plan.direct = info.outputChannels >= layout.channelCount() && layout.channelCount() > 0;
            plan.active = true;
            haveMainOut = true;
        } else {
            plan.active = !bus.optional; // aux outputs have no device side and run silent when required
        }
        plan.channels = std::min(layout.channelCount(), kMaxChannels);
        busConfigs_.push_back(processor::BusConfig{layout, plan.active});
        buffers_.emplace_back(*nrt_, plan.channels, maxFrames);
        plans_.push_back(plan);
    }
    processor::Configure configure;
    configure.sampleRate = info.sampleRate;
    configure.minFrames = 1;
    configure.maxFrames = maxFrames;
    configure.buses = std::span<const processor::BusConfig>(busConfigs_.data(), busConfigs_.size());
    configure.mode = processor::RenderMode::Realtime;
    configure.nrt = nrt_;
    // A reopen after a device failure or a restart with nothing changed keeps what the model built.
    KEEL_TRY(instance_->configureIfChanged(configure));
    for (std::size_t i = 0; i < plans_.size(); ++i) {
        const BusPlan& plan = plans_[i];
        if (plan.input) {
            inputBuses_.push_back(processor::InputBus{buffers_[i].constView(), processor::allConstant(plan.channels), busConfigs_[i].layout, plan.active});
        } else {
            outputBuses_.push_back(processor::OutputBus{buffers_[i].view(), 0, busConfigs_[i].layout, plan.active});
        }
    }
    sampleRate_ = info.sampleRate;
    maxFrames_ = maxFrames;
    transport_.samplePosition = 0;
    transport_.ppqPosition = 0.0;
    transport_.barStartPpq = 0.0;
    transport_.secondsPosition = 0.0;
    parser_.reset();
    meanNanos_ = 0.0;
    worstNanos_ = 0;
    overruns_ = 0;
    KEEL_TRY(instance_->activate());
    configured_ = true;
    return {};
}

void Host::deactivate() {
    if (instance_ != nullptr && configured_) {
        instance_->deactivate();
    }
    configured_ = false;
}

void Host::streamStarted(const devices::StreamInfo&) {}
void Host::streamStopped() {}

// ---- MIDI ------------------------------------------------------------------------------------------

base::Status Host::openMidiInput(std::string_view id) {
    if (midiIn_ != nullptr) {
        midiIn_->stop(*nrt_);
        midiIn_.reset();
    }
    auto opened = manager_->openMidiInput(*nrt_, id, *this);
    if (!opened.ok()) {
        return opened.error();
    }
    midiIn_ = std::move(opened.value());
    midiInId_ = std::string(id);
    return midiIn_->start(*nrt_);
}

base::Status Host::openMidiOutput(std::string_view id) {
    midiOut_.reset();
    auto opened = manager_->openMidiOutput(*nrt_, id);
    if (!opened.ok()) {
        return opened.error();
    }
    midiOut_ = std::move(opened.value());
    midiOutId_ = std::string(id);
    return {};
}

void Host::closeMidi() {
    closeMidiInput();
    closeMidiOutput();
}

void Host::closeMidiInput() {
    if (midiIn_ != nullptr) {
        midiIn_->stop(*nrt_);
        midiIn_.reset();
    }
    midiInId_.clear();
}

void Host::closeMidiOutput() {
    midiOut_.reset();
    midiOutId_.clear();
}

void Host::midiReceived(const devices::MidiMessage& message) noexcept {
    midiIn_count_.fetch_add(1, std::memory_order_relaxed);
    if (!midiInQueue_.push(message)) {
        midiInDropped_.fetch_add(1, std::memory_order_relaxed);
    }
}

void Host::drainMidiInto(const devices::StreamBlock& block) noexcept {
    // The block's first frame is estimated to play one period after the callback started, and the
    // messages queued now arrived during the previous period, so a message's offset is its age
    // measured from the start of that previous period.
    const std::uint64_t now = base::monotonicNanos();
    const std::uint64_t blockStart = now > block.budgetNanos ? now - block.budgetNanos : 0;
    devices::MidiMessage message;
    while (midiInQueue_.pop(message)) {
        base::Frames frame = 0;
        if (message.timestampNanos > blockStart && sampleRate_ > 0.0) {
            const double seconds = static_cast<double>(message.timestampNanos - blockStart) * 1.0e-9;
            frame = static_cast<base::Frames>(std::min<double>(seconds * sampleRate_, static_cast<double>(block.frames > 0 ? block.frames - 1 : 0)));
        }
        events::Midi1Message complete;
        bool completed = false;
        for (std::uint8_t i = 0; i < message.size; ++i) {
            completed = parser_.feed(message.bytes[i], complete);
        }
        if (!completed) {
            continue;
        }
        // A port that takes a channel's bend and pressure raw gets them as they came (ADR-0055); notes and
        // per-note pressure are still decoded.
        const std::uint8_t kind = complete.status();
        const bool keepRaw = rawOnly_ && (kind == events::midi1::kPitchBend || kind == events::midi1::kChannelPressure);
        events::Event event;
        if (!keepRaw && events::midi1::decode(complete, frame, decodeOptions_, event)) {
            static_cast<void>(eventsIn_.push(event));
        } else if (rawMidi_) {
            static_cast<void>(eventsIn_.push(events::Event::makeMidi1(frame, complete.bytes[0], complete.bytes[1], complete.bytes[2], complete.size, 0)));
        }
    }
}

void Host::advanceTransport(const devices::StreamBlock& block) noexcept {
    transport_.bpm = tempo_.load();
    transport_.playing = playing_.load();
    transport_.samplePosition = block.position;
    transport_.secondsPosition = sampleRate_ > 0.0 ? static_cast<double>(block.position) / sampleRate_ : 0.0;
    const double barLength = 4.0 * static_cast<double>(transport_.timeSignature.numerator) / static_cast<double>(transport_.timeSignature.denominator);
    transport_.barStartPpq = std::floor(transport_.ppqPosition / barLength) * barLength;
}

void Host::forwardEventsOut() noexcept {
    for (const events::Event& event : eventsOut_) {
        events::Midi1Message message;
        if (!events::midi1::encode(event, options_.bendRangeSemitones, message)) {
            continue;
        }
        devices::MidiMessage out;
        out.bytes[0] = message.bytes[0];
        out.bytes[1] = message.bytes[1];
        out.bytes[2] = message.bytes[2];
        out.size = message.size;
        out.timestampNanos = 0;
        if (!midiOutQueue_.push(out)) {
            midiOutDropped_.fetch_add(1, std::memory_order_relaxed);
        }
    }
}

// ---- The realtime callback ---------------------------------------------------------------------------

void Host::render(devices::StreamBlock& block) noexcept {
    if (!configured_ || block.frames == 0 || block.frames > maxFrames_) {
        return; // the output is already silent
    }
    const std::uint64_t start = base::monotonicNanos();
    eventsIn_.clear();
    eventsOut_.clear();
    drainMidiInto(block);
    advanceTransport(block);
    // Editor edits have already reached the value store; there is no host to report them to, so
    // what waits for one is taken and discarded (bounded by the table, params::ValueStore).
    static_cast<void>(instance_->bridge().drainEdits([](const params::EditEvent&) noexcept {}));

    const base::Frames frames = block.frames;
    // Switched off, the input is silence the host owns (setInputEnabled); the device keeps running.
    const bool feedInput = !block.input.empty() && inputEnabled_.load(std::memory_order_relaxed);
    std::size_t in = 0;
    std::size_t out = 0;
    for (std::size_t i = 0; i < plans_.size(); ++i) {
        const BusPlan& plan = plans_[i];
        if (plan.input) {
            processor::InputBus& bus = inputBuses_[in++];
            // The device channels this bus was dealt when the stream opened, as far as this block has them.
            const std::uint32_t delivered = block.input.numChannels() > plan.deviceFirst
                                                ? std::min(block.input.numChannels() - plan.deviceFirst, plan.deviceChannels)
                                                : 0u;
            if (plan.direct && feedInput && delivered >= plan.channels) {
                bus.audio = block.input.channels(plan.deviceFirst, plan.channels).slice(0, frames);
                bus.constantMask = 0;
            } else {
                audio::View<float> scratch = buffers_[i].view(frames);
                if (delivered > 0 && feedInput) {
                    const std::uint32_t available = std::min(delivered, plan.channels);
                    audio::copy(scratch.channels(0, available), block.input.channels(plan.deviceFirst, available).slice(0, frames));
                    for (std::uint32_t c = available; c < plan.channels; ++c) {
                        audio::clear(scratch.channels(c, 1));
                    }
                    bus.constantMask = 0;
                } else {
                    audio::clear(scratch);
                    bus.constantMask = processor::allConstant(plan.channels);
                }
                bus.audio = buffers_[i].constView().slice(0, frames);
            }
        } else {
            processor::OutputBus& bus = outputBuses_[out++];
            if (plan.main && plan.direct) {
                bus.audio = block.output.channels(0, plan.channels).slice(0, frames);
            } else {
                bus.audio = buffers_[i].view(frames);
            }
            bus.constantMask = 0;
        }
    }

    processor::Block pblock;
    pblock.inputs = std::span<const processor::InputBus>(inputBuses_.data(), inputBuses_.size());
    pblock.outputs = std::span<processor::OutputBus>(outputBuses_.data(), outputBuses_.size());
    pblock.eventsIn = &eventsIn_;
    pblock.eventsOut = &eventsOut_;
    pblock.feeds = &instance_->feeds();
    pblock.transport = &transport_;
    pblock.frames = frames;
    pblock.position = block.position;
    pblock.flags = processor::FlagSteadyTime;
    pblock.rt = block.rt;
    pblock.workers = pool_ != nullptr && pool_->realtimeReady() ? pool_.get() : nullptr;
    const processor::ProcessStatus status = instance_->process(pblock);
    if (status == processor::ProcessStatus::Error) {
        processErrors_.fetch_add(1, std::memory_order_relaxed);
    }

    // Main output rendered into scratch (the device has fewer channels than the layout): copy what fits.
    out = 0;
    for (std::size_t i = 0; i < plans_.size(); ++i) {
        const BusPlan& plan = plans_[i];
        if (plan.input) {
            continue;
        }
        if (plan.main && !plan.direct && block.output.numChannels() > 0) {
            const std::uint32_t copyChannels = std::min(block.output.numChannels(), plan.channels);
            audio::copy(block.output.channels(0, copyChannels).slice(0, frames), buffers_[i].constView().channels(0, copyChannels).slice(0, frames));
        }
        ++out;
    }

    if (transport_.playing) {
        transport_.ppqPosition += static_cast<double>(frames) * transport_.ppqPerFrame(sampleRate_);
    }
    forwardEventsOut();

    const std::uint64_t elapsed = base::monotonicNanos() - start;
    const std::uint64_t blocks = blocks_.fetch_add(1, std::memory_order_relaxed) + 1;
    meanNanos_ += (static_cast<double>(elapsed) - meanNanos_) / static_cast<double>(std::min<std::uint64_t>(blocks, 256));
    worstNanos_ = std::max(worstNanos_, elapsed);
    if (block.budgetNanos > 0 && elapsed > block.budgetNanos) {
        ++overruns_;
    }
    processor::DeadlineSample sample;
    sample.lastNs = static_cast<double>(elapsed);
    sample.meanNs = meanNanos_;
    sample.worstNs = static_cast<double>(worstNanos_);
    sample.budgetPercent = block.budgetNanos > 0 ? 100.0 * static_cast<double>(elapsed) / static_cast<double>(block.budgetNanos) : 0.0;
    sample.blocks = blocks;
    sample.overruns = overruns_;
    instance_->feeds().deadlines.publish(sample);
}

// ---- Housekeeping ------------------------------------------------------------------------------------

IdleReport Host::idle() {
    IdleReport report;
    if (instance_ != nullptr) {
        {
            // The model's own Control work (Model::serviceControl), editor or none: its edits reach the
            // stream through the store, and flushIdle() below carries them while no stream runs.
            base::LockGuard lock(instance_->controlMutex());
            instance_->serviceControl();
        }
        instance_->service(); // a latency the model reported: latencyChanged() below asks for the reopen
    }
    report.devicesChanged = manager_->takeDevicesChanged();
    report.restartRequested = restartRequested_.exchange(false, std::memory_order_acq_rel);
    const bool failed = stream_ != nullptr && stream_->failed();
    report.streamFailed = failed;
    if ((failed || report.restartRequested) && stream_ != nullptr) {
        const devices::StreamConfig config = config_;
        closeStream();
        report.reopenStatus = openStream(config);
        report.streamReopened = report.reopenStatus.ok();
    }
    if (!streamRunning()) {
        flushIdle();
    }
    if (midiOut_ != nullptr) {
        devices::MidiMessage message;
        while (midiOutQueue_.pop(message)) {
            if (midiOut_->send(message).ok()) {
                midiOutCount_.fetch_add(1, std::memory_order_relaxed);
            } else {
                midiOutDropped_.fetch_add(1, std::memory_order_relaxed);
            }
        }
    } else {
        devices::MidiMessage message;
        while (midiOutQueue_.pop(message)) {
            midiOutDropped_.fetch_add(1, std::memory_order_relaxed);
        }
    }
    return report;
}

void Host::flushIdle() {
    if (instance_ == nullptr) {
        return;
    }
    // No stream: the Control thread takes the edits waiting for a host and runs the product's flush so
    // that parameter traffic and outgoing events keep moving (the CLAP rule for an idle plugin).
    const bool requested = flushRequested_.exchange(false, std::memory_order_acq_rel);
    const std::uint32_t drained = instance_->bridge().drainEdits([](const params::EditEvent&) noexcept {});
    if ((requested || drained > 0) && instance_->isConfigured()) {
        eventsIn_.clear();
        eventsOut_.clear();
        instance_->flush(eventsIn_, eventsOut_);
        forwardEventsOut();
    }
}

// ---- Session ------------------------------------------------------------------------------------------

base::Status Host::saveSession(const char* path) {
    if (instance_ == nullptr) {
        return base::baseError(base::BaseError::NotPrepared, "no instance");
    }
    state::Tree tree;
    instance_->save(tree, processor::StateContext::Project);
    const std::string text = state::json::encode(tree, true);
    if (text.empty()) {
        return base::baseError(base::BaseError::Unknown, "the session could not be encoded");
    }
    // Atomic: a disk that fills, or a process killed, during the write leaves the person's last session whole
    // (the review of 2026-11-12, host F2; presets and settings went this way on 2026-11-11).
    KEEL_TRY(base::writeFileAtomic(*nrt_, path, std::span<const std::byte>(reinterpret_cast<const std::byte*>(text.data()), text.size())));
    instance_->bridge().markClean();
    dirtyReported_.store(false, std::memory_order_release);
    return {};
}

base::Status Host::loadSession(const char* path) {
    if (instance_ == nullptr) {
        return base::baseError(base::BaseError::NotPrepared, "no instance");
    }
    auto bytes = base::readFile(*nrt_, path);
    if (!bytes.ok()) {
        return bytes.error();
    }
    KEEL_TRY(instance_->loadBytes(bytes.value(), processor::StateContext::Project));
    dirtyReported_.store(false, std::memory_order_release);
    return {};
}

bool Host::dirty() const noexcept {
    return dirtyReported_.load(std::memory_order_acquire) || (instance_ != nullptr && instance_->bridge().dirty());
}

bool Host::takeResizeRequest(std::uint32_t& width, std::uint32_t& height) noexcept {
    const std::uint64_t packed = resize_.exchange(0, std::memory_order_acq_rel);
    if (packed == 0) {
        return false;
    }
    width = static_cast<std::uint32_t>(packed >> 32);
    height = static_cast<std::uint32_t>(packed & 0xFFFFFFFFu);
    return true;
}

HostStats Host::stats() const noexcept {
    HostStats s;
    s.blocks = blocks_.load(std::memory_order_relaxed);
    s.processErrors = processErrors_.load(std::memory_order_relaxed);
    s.midiIn = midiIn_count_.load(std::memory_order_relaxed);
    s.midiInDropped = midiInDropped_.load(std::memory_order_relaxed);
    s.eventsDropped = eventsIn_.dropped();
    s.midiOut = midiOutCount_.load(std::memory_order_relaxed);
    s.midiOutDropped = midiOutDropped_.load(std::memory_order_relaxed);
    return s;
}

} // namespace keel::formats::standalone
