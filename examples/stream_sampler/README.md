# External streaming-sampler example

This directory builds independently against an installed KEEL SDK. Copy it outside the checkout.
On Windows, use a Visual Studio x64 developer shell:

```powershell
cmake -S . -B build -G "Ninja Multi-Config" -DCMAKE_PREFIX_PATH="C:/path/to/Keel SDK"
cmake --build build --config Release
./build/Release/keel-stream-sampler.exe input.wav preview.wav
```

`preview.wav` must be a new path. The example accepts the strict RIFF/WAVE subset documented in
`docs/AUDIO_FILES.md`, mono/stereo, 8..192 kHz. It renders three seconds at the file's own rate:
key 60 plays the whole file from 0 s; key 61 loops up to a quarter-second from the file's midpoint
starting at 1 s; a wildcard note-off releases both at 2 s. The key chooses a region; it does not
change pitch. The final argument can select a block size from 1 to 512 for an identical replay.

The sample asset stays on disk behind two 1024-frame cache pages. The example separately holds its
three-second output in memory because it uses KEEL's existing offline WAVE writer. Rendering calls
`processOffline` with no live reader or worker running. It refuses missing samples and non-finite
output, and propagates file errors before writing the result.

For a live product, call `process` and `prefetch` on the audio owner and `service` on a separate,
serialised worker. Never call `processOffline` from a plug-in callback, including a host's offline
bounce callback: those callbacks remain under KEEL's realtime contract. A product must arrange
preloading outside the callback. Stop both users before replacing/destroying the player.

This is a command-line framework example. A DAW editor, asset persistence/relocation, live asset
retirement, chromatic playback and multi-thread voice readers are separate work.
