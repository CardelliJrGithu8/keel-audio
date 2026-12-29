# External fixed-pitch sampler example

Copy this installed directory outside the checkout. In a Windows x64 developer shell:

```powershell
cmake -S . -B build -G "Ninja Multi-Config" -DCMAKE_PREFIX_PATH="C:/path/to/Keel SDK"
cmake --build build --config Release
./build/Release/keel-pitched-sampler.exe input.wav preview.wav
```

The output path must be new. Input is nonempty mono/stereo strict RIFF/WAVE at 8..192 kHz.
Combined source-rate/pitch ratios must fit the converter's 1/8..8 range; unsupported combinations
are rejected. The three-second output is float WAVE at 44.1 kHz. Keys C4/E4/G4 trigger at 0/1/2
seconds and release after 750 ms, with 44-frame attack and 441-frame release in output time.
Each key loops the whole source. Pitch is relative to the source's recorded pitch, which is not
detected. Equal-tempered multipliers are rounded to rational terms over 16384 on Control; stdout
prints the exact terms used. There is no pitch bend or automatic tuning-event handling.

The first optional argument selects 1..512 frames per call; 31 and 512 produce identical files.
The second selects a loop overlap in source frames, default zero. For example:

```powershell
./build/Release/keel-pitched-sampler.exe input.wav preview.wav 512 128
```

The overlap must be at most half the source length. It blends the tail with the head before
pitch conversion and resumes after the overlapped head. The repeating period becomes source
length minus overlap. The first pass still starts at frame zero. This changes loop timing and
timbre; choose an overlap appropriate to the sample. Stdout reports the selected length.
One shared cache supplies bounded source reads, with immutable plans shared across matching
ratios. Source samples ahead of playback supply filter lookahead. All I/O here is offline.
The example separately buffers its three-second output for the existing WAV writer; the source
asset is streamed. Existing native-rate sampler defaults and its example remain supported.

`sampler::StreamSampler` keeps its envelope and event clocks in output frames. Filter history
continues over loop wraps and restarts with zero left padding on note starts, retriggers and
seeks. Optional loop overlaps can reduce seam jumps; hard starts, seeks, retriggers and steals
remain abrupt, and arbitrary samples are not guaranteed click-free.
Read `docs/STREAM_SAMPLER.md` and ADR-0034/0035 in the source repository before using the live path.
This is an SDK renderer example, not a DAW instrument or an asset-retirement protocol.
