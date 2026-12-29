# External rate-conversion example

Copy this installed example outside the checkout. In a Windows x64 developer shell:

```powershell
cmake -S . -B build -G "Ninja Multi-Config" -DCMAKE_PREFIX_PATH="C:/path/to/Keel SDK"
cmake --build build --config Release
./build/Release/keel-rate-convert.exe input.wav converted.wav 44100
```

The output path must be new. Input is mono/stereo strict RIFF/WAVE (the `WaveReader` subset),
8..192 kHz; output is float32 WAVE at the specified rate within the same range. Output/input
must be within 1/8..8. An optional final argument selects 1..4096 output frames per call; using
31 instead of the default 512 produces the identical file. Duration is ceil(input frames *
output rate / input rate). Zero-padding supplies filter boundaries, with no extra trailing tail.

The converter supports a declared transition band: 90..100% of the lower Nyquist. It filters
even at equal rates and needs lookahead; it is not a bit-exact equal-rate bypass. See
`docs/RATE_CONVERSION.md` in the source repository for quality measurements and the live API.

One immutable plan is shared across independent channel converters. Each converter's history is
fixed, and input is read in 1024-frame chunks. This example separately buffers its entire output
for KEEL's existing WAVE writer, capped at 256 MiB of sample payload. Allocation overhead and
OS/CRT buffering are outside that payload budget. Non-finite samples and read errors are rejected.

All disk access here is offline. In a live product, only converter `process`, `flush`, `reset`
and observers belong in the audio callback; prepare the coefficient plan and bind converters
beforehand. Fixed-ratio conversion does not itself add chromatic or automated pitch to the sampler.
