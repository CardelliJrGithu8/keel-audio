#include <keel/processor/spec.hpp>

#include <keel/processor/host_link.hpp>

#include <array>
#include <limits>

namespace keel::processor {
namespace {

bool validPageLabel(const char* text, bool allowEmpty) noexcept {
    if (text == nullptr || (!allowEmpty && text[0] == '\0')) {
        return false;
    }
    for (std::size_t i = 0; i <= ControllerPage::kMaxLabelBytes; ++i) {
        if (text[i] == '\0') {
            return true;
        }
    }
    return false;
}

bool validControllerPages(const Spec& spec) noexcept {
    if (spec.controllerPages.size() > std::numeric_limits<std::uint32_t>::max()) {
        return false;
    }
    bool appendsBypass = true;
    for (const params::Spec& parameter : spec.parameters->descriptors()) {
        if (params::hasFlag(parameter, params::BypassParameter)) {
            appendsBypass = false;
        }
    }
    for (std::size_t i = 0; i < spec.controllerPages.size(); ++i) {
        const ControllerPage& page = spec.controllerPages[i];
        if (page.id == ControllerPage::kInvalidId || !validPageLabel(page.name, false) ||
            !validPageLabel(page.section, true)) {
            return false;
        }
        for (std::size_t previous = 0; previous < i; ++previous) {
            if (spec.controllerPages[previous].id == page.id) {
                return false;
            }
        }
        bool hasParameter = false;
        for (const params::Id id : page.parameters) {
            if (id.empty()) {
                continue;
            }
            if (id.hash == ControllerPage::kInvalidId ||
                (!spec.parameters->indexOf(id).has_value() && !(appendsBypass && id == params::kBypassId))) {
                return false;
            }
            hasParameter = true;
        }
        if (!hasParameter) {
            return false;
        }
    }
    return true;
}

} // namespace

bool isValid(const Spec& spec) noexcept {
    if (spec.id == nullptr || spec.id[0] == '\0' || spec.name == nullptr || spec.name[0] == '\0') {
        return false;
    }
    if (spec.parameters == nullptr || spec.stateSchema.moduleId == nullptr || spec.stateSchema.moduleId[0] == '\0') {
        return false;
    }
    if (spec.controlInterval < 1 || (spec.controlInterval & (spec.controlInterval - 1)) != 0) {
        return false;
    }
    // Version 0 is no version: a state that names none plays on 1 (ADR-0054).
    if (spec.engine.oldest < 1 || spec.engine.oldest > spec.engine.current) {
        return false;
    }
    // What the formats require of a bus list (ADR-0049 rule 4): one main bus per direction at most,
    // first in its direction, because CLAP's main-port flag and VST3's bus index 0 mean exactly that;
    // a sidechain is an input; and only a non-main bus may be deactivated.
    std::array<std::uint32_t, 2> seenInDirection{0u, 0u};
    for (std::size_t i = 0; i < spec.buses.size(); ++i) {
        const BusSpec& bus = spec.buses[i];
        if (bus.name == nullptr || bus.supportedLayouts.empty()) {
            return false;
        }
        const std::size_t direction = bus.direction == BusDirection::Input ? 0u : 1u;
        const std::uint32_t ordinal = seenInDirection[direction]++;
        if (bus.kind == BusKind::Main && ordinal != 0) {
            return false;
        }
        if (bus.kind == BusKind::Sidechain && bus.direction != BusDirection::Input) {
            return false;
        }
        if (bus.optional && bus.kind == BusKind::Main) {
            return false;
        }
        for (const audio::ChannelLayout& layout : bus.supportedLayouts) {
            if (layout.channelCount() == 0 || layout.channelCount() > 64) {
                return false;
            }
        }
        if (bus.pairedWith != BusSpec::kNoPair) {
            if (bus.pairedWith >= spec.buses.size() || bus.pairedWith == i) {
                return false;
            }
            if (spec.buses[bus.pairedWith].direction == bus.direction) {
                return false;
            }
        }
    }
    bool noteInput = false;
    for (const NotePortSpec& port : spec.notePorts) {
        if (port.name == nullptr || port.dialects == 0 || (port.dialects & port.preferredDialect) == 0) {
            return false;
        }
        // A port that takes a channel's bend and pressure raw has to speak the dialect they come in, or it
        // would hear no bend at all; and a tuning made from a bend needs a range it can be made with (ADR-0055).
        if (port.channelVoice == ChannelVoice::RawOnly && (port.dialects & DialectMidi1) == 0) {
            return false;
        }
        if (!(port.bendRangeSemitones > 0.0f) || !(port.bendRangeSemitones <= kMaxBendRangeSemitones)) {
            return false;
        }
        noteInput = noteInput || port.direction == BusDirection::Input;
    }
    // An instrument has to be able to receive notes. Ableton Live 12.4.5 will not create a plug-in
    // whose class carries the instrument category and has no event input bus - its log says
    // "plugin has instrument category, but no valid event input bus" (docs/hosts/README.md,
    // 2026-09-18) - and the VST3 SDK's validator passes such a plug-in, because it does not know what
    // a host makes of the category. The rule is a host's; this is where a product meets it.
    if ((spec.categories & CategoryInstrument) != 0u && !noteInput) {
        return false;
    }
    return validControllerPages(spec);
}

Negotiation negotiate(const Spec& spec, std::span<const audio::ChannelLayout> proposal,
                      std::span<audio::ChannelLayout> counter) noexcept {
    if (proposal.size() != spec.buses.size() || counter.size() < spec.buses.size()) {
        return Negotiation::Rejected;
    }
    bool changed = false;
    // Unpaired buses first, so that paired buses can follow their partner's result.
    for (std::size_t i = 0; i < spec.buses.size(); ++i) {
        const BusSpec& bus = spec.buses[i];
        if (bus.pairedWith != BusSpec::kNoPair) {
            continue;
        }
        if (bus.supports(proposal[i])) {
            counter[i] = proposal[i];
            continue;
        }
        changed = true;
        counter[i] = bus.defaultLayout();
        for (const audio::ChannelLayout& candidate : bus.supportedLayouts) {
            if (candidate.channelCount() == proposal[i].channelCount()) {
                counter[i] = candidate;
                break;
            }
        }
    }
    for (std::size_t i = 0; i < spec.buses.size(); ++i) {
        const BusSpec& bus = spec.buses[i];
        if (bus.pairedWith == BusSpec::kNoPair) {
            continue;
        }
        const audio::ChannelLayout& partner = counter[bus.pairedWith];
        const audio::ChannelLayout wanted = bus.supports(partner) ? partner : bus.defaultLayout();
        if (!(wanted == proposal[i])) {
            changed = true;
        }
        counter[i] = wanted;
    }
    return changed ? Negotiation::Countered : Negotiation::Accepted;
}

std::vector<BusConfig> defaultBusConfigs(const Spec& spec) {
    std::vector<BusConfig> buses;
    buses.reserve(spec.buses.size());
    for (const BusSpec& bus : spec.buses) {
        buses.push_back(BusConfig{bus.defaultLayout(), true});
    }
    return buses;
}

HostLink& nullHostLink() noexcept {
    static HostLink link;
    return link;
}

} // namespace keel::processor
