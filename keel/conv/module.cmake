# conv: zero-latency partitioned convolution (Ring 3, docs/CONVOLUTION.md): a direct head, then
# frequency-domain delay lines with partition sizes growing by four, each level a task of the
# M10 executor, impulse responses built off the audio thread and swapped per block.
keel_add_module(conv DEPENDS base rt dsp)
