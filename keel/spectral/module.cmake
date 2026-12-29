# spectral: the frame-based spectral engine (Ring 3, docs/SPECTRAL.md): STFT streaming with a
# block-independent latency, the phase vocoder, spectral operators, sinusoidal resynthesis and the
# sampler voice's pitch shifter. `audio` (Ring 1) is for the shifter's source, an audio::View.
keel_add_module(spectral DEPENDS base rt dsp audio)
