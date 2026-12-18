# ADR-0006: Typed event model with MIDI 2.0 resolution and note identity

Status: Accepted (2026-09-03)

## Context

Products receive notes and expression from MIDI 1.0 devices, MIDI 2.0 (UMP) devices and hosts, MPE controllers, and format-native note events with per-note identity and expression (CLAP, VST3 note expression, AU MIDI event lists). Events must be timestamped to the sample, ordered, fixed-capacity and translatable losslessly between formats (R-EVT-01/02, W-18).

## Options

- **A. MIDI 1.0 bytes as the canonical event.** Simple; loses per-note identity, 16-bit resolution, note expression kinds and parameter events.
- **B. UMP (MIDI 2.0 packets) as the canonical event.** High resolution and per-note controllers; no native representation of host parameter automation or modulation, note identity beyond channel/key, or transport.
- **C. Keel-defined typed event with MIDI 2.0-grade resolution, explicit note identity (host id, key, channel, port with wildcard rules), note expression kinds, parameter value and modulation events, transport, plus raw MIDI 1.0 and UMP payloads for pass-through; codecs at the edges.**

## Decision

Option C. `events::Event` is a tagged union with a 32-bit frame offset and a kind: note on (with velocity, initial tuning in cents and optional length), note off/choke/end, note expression (volume, pan, tuning, vibrato, expression, brightness, pressure), parameter value, parameter modulation, MIDI 1.0 bytes, UMP words, sysex reference (payload in a side buffer), transport. Velocity, pressure and controller values are floats with at least 16-bit precision preserved. `events::Stream` is fixed-capacity, ordered by frame offset with stable insertion, and drops with a counter on overflow. Codecs: MIDI 1.0 ↔ Event, UMP ↔ Event, `MpeDecoder` (zone configuration, per-channel state to per-note expression). Note identity follows the union of format semantics: a host-assigned id when present, otherwise key/channel/port matching with wildcards; a reserved id range exists for plugin-generated notes. The event kinds and wildcard addressing deliberately follow the *semantics* of the CLAP specification (a public MIT ABI and the widest model); no CLAP helper code is used, and the representation is ours.

## Consequences

- Adapters do all translation; products see one event vocabulary.
- Formats that lack a concept are emulated in their adapters with conformance tests against the CLAP behaviour: VST3 delivers raw controllers and, in hosts without note-expression support, MPE as per-channel pitch-bend and aftertouch parameter changes through its MIDI-mapping interface, and its note-expression value ranges differ from CLAP's (converted by the codec); AU has no note identity, so per-note data is addressed by key and channel only.
- The union is larger than a MIDI message; streams are sized from declared maxima, and memory stays fixed.
- Amendment (2026-09-23): a full `events::Stream` still drops and counts one event per push past its capacity, but never a release while it holds anything else: a note off or choke, a raw MIDI note off, All Sound Off or All Notes Off displaces the newest non-release event, and that event is the counted drop (`stream.hpp`; RS-12b says what overflow still costs).
- Amendment (2026-09-23): events at one frame keep the order the host sent them in, which the stream's stable insertion preserves and `voices::Pool` honours when it lands one control tick's events, whatever their kinds (`pool.hpp`, docs/MODULATION.md §4). A note on and then its note off at one frame is a note of no length: started and released, not held. A note off and then a note on of the same note retriggers it, held. A rule by kind - every release before every start at one time - would hang the first case, so none is applied. The one pair the order cannot tell apart is a new note on followed by the old note's off for the same key without host ids: it lands as the note of no length, so the new note is cut rather than hung. A host note id, the identity this record gives every note that has one, keeps the two notes apart. `pool_lands_one_ticks_events_in_arrival_order_whatever_their_kinds` pins each case.

## Revisit when

MIDI 2.0 property exchange or profiles need first-class representation, or a host format introduces event kinds outside the union.
