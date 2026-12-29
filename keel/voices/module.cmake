# voices: the voice engine (Ring 3, docs/MODULATION.md §4). Depends on mod for the shared
# VoiceSlot and the runtime's note hooks.
keel_add_module(voices DEPENDS base rt events mod params)
