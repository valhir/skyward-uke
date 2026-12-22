# PianoMicNS: "Mic (noise reduced)"

A Core Audio AudioServerPlugIn with one input device, **Mic (noise reduced)**, that runs RNNoise (`third_party/rnnoise`, BSD-3-Clause)
on the tablet's raw microphone — plus, with the mic-dual1 endfire pair in the tap (mic-array1's default: VA DEC0 <- DMIC0 +
DEC1 <- DMIC2 interleaved), a two-mic spatial stage: per 10 ms block the endfire alignment is found (the lag in +-32 frames
maximizing the channels' correlation) and the Wiener gain of the coherent hypothesis (aligned sum: speech) against the residual
one (aligned difference: diffuse noise) is applied to RNNoise's output of the stronger channel, so coherent speech passes at
~unity while diffuse noise takes up to 12 dB beyond RNNoise; a dead mic falls back to single-channel RNNoise on the live one.
The device stays 1-channel mono. Any recording app can choose it (QuickTime's microphone menu, Voice Memos and FaceTime-style apps
through the default input in Sound settings). PianoAudio's own **Mic** stays raw and stays the default.

- Frames: PianoAudio's microphone tap (`drivers/board/muyu/audio/output/AudioTap.h`, `drivers/board/muyu/audio/output/PianoAudioTap.cpp`,
  the service `piano-mic-tap`), opened at the device's first StartIO and closed at its last StopIO: the microphone runs only while
  someone records from the device. The tap is read-only and only the audio driver host (coreaudiod, its driver service) may open it;
  a recording app gets these frames through the HAL, which enforces its microphone grant.
- Processing: `MicNsCore.c`: the tap's frames (the mono mix, or the interleaved pair for the two-mic stage) in 10 ms blocks
  through RNNoise plus the spatial Wiener gain into a FIFO held at a fixed fill (about 50 ms plus the read) against the DSP's
  clock by single-frame slips; the Mic's own mute and level apply. No allocation, lock or system call on the IO path.
- Clock: the host clock at a nominal 48 kHz, as PianoAudio's Mic and Speaker.
- Log: `PianoMicNS: ...` (subsystem `com.unixnu.piano.micns`): load, tap open, the first frames, every 30 s, each stop (RNNoise's
  time per block and CPU share).

Build (`muyu` port): `userland/audio-mic-ns/build.sh` (runs ASan+UBSan `tap_host`, `micns_host`, and `plugin_io_host`, then builds
`out/piano-micns/PianoMicNS.driver`, thin `arm64e`, ad-hoc signed with `--pagesize 16384`; its CDHash and SHA-256 are recorded in
`out/piano-micns/build.json`). Override `PAGESIZE=4096` for 4K kernels or `TEST_ONLY=1` to run only host tests.
arm64e, not arm64: on the tablet the HAL's driver service runs with pointer authentication on and refuses an arm64 slice (`need 'arm64e'`),
so the build's plug-in host test runs as an arm64e process, loads the arm64e bundle and must refuse an arm64 control build of the same sources.
Install: `/Library/Audio/Plug-Ins/HAL/PianoMicNS.driver` with the userland layer, its CDHash in the trust cache.
Provenance and licenses: `ORIGIN.toml`, `UPSTREAM`, `NOTICE`, and `third_party/rnnoise/{COPYING,ORIGIN.toml,UPSTREAM}`.
