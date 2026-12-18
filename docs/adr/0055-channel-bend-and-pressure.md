# ADR-0055 — A channel's bend and pressure: one form for a port that asks for it, and a declared bend range

Status: accepted (2026-10-05). Asked by Codex for Glass Armonica (`Audio Framework\CODEX HANDOFF.md`,
2026-10-03: "choose a documented single-representation controller policy for raw-MIDI products"). The design is
the framework's and changes nothing for a product that does not opt in.
Amends: ADR-0006 (the event model) and ADR-0010 (the format adapters) for MIDI 1.0 channel pitch bend and channel
pressure; `processor::NotePortSpec`.

## Context

- **One gesture, three forms.** A pitch-bend wheel moved over a note port that speaks `DialectMidi1` reaches a
  product as:
  - **CLAP:** the raw MIDI 1.0 message (`CLAP_EVENT_MIDI`), and nothing else;
  - **VST3:** the raw message, and a per-note `Tuning` expression on every note sounding on that channel, fixed at
    two semitones (`events::midi1::kDefaultBendRange`), sent again at the start of every note played under a held
    bend; channel pressure the same way, as `Pressure`;
  - **the standalone app:** a channel-wide `Tuning` expression at the app's range (`midi1::DecodeOptions`, two
    semitones), and no raw message.
- **What that does to products, by reading** (no render or host run has confirmed these):
  - EARTHQUAKE follows both: a voice's pitch is its note, plus its per-note tuning, plus the channel bend times its
    own Bend Range parameter (`VoiceEngine::pitch`). In VST3 a full bend moves it Bend Range plus two semitones;
    in CLAP, Bend Range; in the standalone app two semitones, and its modulation matrix's pitch-bend source hears
    nothing.
  - High Wired Nerves takes the raw message only, with its own range, so its pitch bend does nothing in the
    standalone app.
  - Virtual Theremin takes the raw message, or a channel-wide tuning, and ignores a per-note one, so that VST3's
    copy cannot bend it twice (its D-009).
  - Glass Armonica (Codex) found the synthesized ±2 tuning winning over its own configurable range.
- **Why "take one copy" was not enough.** `docs/PLUGIN_FORMATS.md` has said since 2026-09-27 that a product must
  take one copy and never both. A product that also wants genuine per-note tuning - VST3 note expression, CLAP
  note expression, MPE - cannot follow it: a tuning synthesized from a channel bend and a host's own per-note
  tuning are the same event, and nothing says which is which.

## Decision

- **`NotePortSpec::channelVoice`.** It says how a channel's pitch bend and channel pressure reach an input port.
  - `ChannelVoice::FormatDefault` is the default: each format delivers as it did before this ADR. Nothing changes
    for a product that does not set it.
  - With `ChannelVoice::RawOnly`, every format delivers them as raw MIDI 1.0 messages and only as those. VST3 stops
    synthesizing per-note tuning and pressure from them, at a change and at a note's start alike. The standalone
    app passes them raw instead of decoding them. CLAP already did.
    - Genuine per-note expression still arrives as expression in every format: VST3 note expression and poly
      pressure events, CLAP note expression, the MPE dialect.
    - Notes are still note events, and the other controllers are raw messages as before.
    - A port that sets it must speak `DialectMidi1`, or it would hear no bend at all; `processor::isValid` refuses
      such a spec.
- **`NotePortSpec::bendRangeSemitones`, two by default.** The range of a tuning made from a channel bend: VST3's
  synthesized per-note tuning and the standalone app's decoded tuning. A product that follows the tuning copy
  with another fixed range declares it here. A range a person sets while playing is the product's own; such a
  product takes the raw message (`RawOnly`). A range that is not finite and above zero is refused by `isValid`.
- **Which products should set it is theirs to decide.** By the reading above: EARTHQUAKE (it would bend by its own
  range in every format, and its modulation source would hear the standalone app's bend), High Wired Nerves (its
  bend would work in the standalone app) and Glass Armonica. Virtual Theremin's D-009 keeps working either way.
- **An origin field on `Event`** was considered and not taken. It would make every product filter by source,
  forever, to recover the one form it wanted; a port saying once which form it wants keeps the filtering in the
  adapters, where the formats' differences already live.

## Consequences

- Each format's adapter tests drive both settings: RawOnly gives a raw bend and pressure and no synthesized
  expression, a held bend reaches no note start, genuine note expression and poly pressure still arrive, and a
  declared range scales the synthesized tuning.
- `docs/PLUGIN_FORMATS.md` describes the three formats' delivery and the setting, replacing the advice to take
  one copy for a product that sets it.
- Nothing in `VST3 Plugins\Latest` changes until a product sets the field and is rebuilt.
