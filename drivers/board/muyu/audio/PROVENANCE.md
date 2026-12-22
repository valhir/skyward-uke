<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Provenance and Per-File License Boundaries (`MuyuAudio`)

Quad-speaker (`4x AW88261`) + dual-mic (`WCD9395` SoundWire TX) AudioReach + Core Audio stack for Xiaomi Pad 7 Pro (`muyu`, SM8635).

## 1. Newly Authored `muyu` Hardware, Mixing, Capture, Publication & Tooling
- **License**:
  - `BSD-2-Clause-Patent`:
    - `.clang-format`, `PROVENANCE.md`, `README.md`
    - `SpeakerMix.h`
    - `capture/board-header.py`, `capture/SoundWire.{h,cpp}`, `capture/Wcd9395.h`
    - `capture/CaptureHardware.{h,cpp}`, `capture/HardwareJobs.{h,cpp}`
    - `backend/MuyuCapture.inc`, `backend/MuyuAudioBackend.cpp` (extracted from local MuyuAdspGlink.cpp and PianoUsbHost.cpp), `backend/MuyuAudioBackend.json`, `tests/audio_binding.cpp`
    - `output/MuyuAudioOutput.cpp`, `output/MuyuAudioOutput.json`
    - `tests/run-host-tests.sh`, `tests/audio_host.cpp` (reuses `Soc`/`CHECK` test style from `UniXNU-piano`)
  - `BSD-3-Clause`:
    - `MuyuAudio.h`, `AmpBus.h`, `PlaybackAmps.h`, `AudioGpr.h`
    - `reach/MuyuReachBoard.h`
    - `backend/MuyuPlayback.inc`
    - `tools/muyu-audio-acf.py`
  - `GPL-2.0-only`:
    - `capture/Wcd9395.cpp` (register sequence and programming order derived from Linux WCD9395 / SoundWire codec driver)
  - `GPL-2.0-or-later`:
    - `output/AudioTap.h`, `output/PianoAudioTap.cpp` (read-only microphone tap ABI and IOService/IOUserClient adapted from `UniXNU-xiaomipad8pro` `package/PianoAudio/{AudioTap.h,PianoAudioTap.cpp}`, paired with `userland/audio-mic-ns/`)

## 2. Reused Upstream `UniXNU-piano` / `UniXNU-sheng` / `onepluspad-2pro-macos` Modules
- **License**: `BSD-2-Clause-Patent` (see `reach/UPSTREAM` and `reach/LICENSE` for exact commit/SHA-256 origins)
- **Paths**:
  - `BitI2c.h`: bit-banged TLMM I2C helper from `onepluspad-2pro-macos/drivers/soc/audio/PianoAudio/BitI2c.h` (namespace/include guard adapted).
  - `reach/AudioSequence.c`, `reach/AudioSequence.h`, `reach/PianoAudioReach.c`, `reach/PianoAudioReach.h`, `reach/PianoGpr.c`, `reach/PianoGpr.h`: AudioReach / GPR state machines and packet encoders from `UniXNU-sheng` / `UniXNU-piano` (adapted with `muyu` `LPAIF_VA` DAI parameters in `PianoAudioReach.c`).
  - `reach/Hardware.h`, `reach/StreamMap.h`, `reach/PcmDma.cpp`: Apps SMMU stage-1 PCM window helpers from `UniXNU-piano` / `PianoWifi`.
  - `output/AudioCapture.h`, `output/AudioControl.h`, `output/AudioControlNotification.h`, `output/AudioLevelDictionary.h`, `output/AudioPcm.h`, `output/AudioPower.h`, `output/AudioTiming.h`, `output/ErhaiAudioFrontend.h`, `output/OutputVolume.h`, `output/PianoAudioDevice.cpp`: `IOAudio2Device` frontend from `onepluspad-2pro-macos` (`PianoAudioDevice.cpp` extended with `element 1/2` balance controls and mid-stream reanchor; `OutputVolume.h` calibrated to `-42..0 dB`).

## 3. Private Data Exclusion
- Proprietary Xiaomi firmware (`aw882xx_acf.bin`) and any generated `MuyuAudioBank.h` header, as well as proprietary Apple system binaries/frameworks, are **never** stored in or distributed by this repository. `tools/build-support/drivers.py` generates `MuyuAudioBank.h` solely inside the private build output directory (`$OUTPUT/audio-include/MuyuAudioBank.h`).
