<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# `userland/airplay-config`

Deadlock-free 9-key system preference recipe for AirPlay mirroring sender & receiver on Xiaomi Pad 7 Pro (`muyu` / SM8635) running macOS 27 without Apple AVE hardware or 4:4:4 HEVC hardware decode.

## Upstream Attribution & License

- Source: `UniXNU/scripts/build-boot-runtime.py:355-391` (`airplay_sw_encoder_prefs()`)
- Commit: `484b8a6c688ff05271750ee98a81ebfb4a422453`
- License: `BSD-2-Clause-Patent`

## Why These 9 Keys

### `com.apple.airplay.plist` (3 keys)
| Key | Value | Effect |
| --- | --- | --- |
| `AVConfBasedMirroringSenderAllowAllDevices` | `false` | Forces `APSHasUDPMirroringSenderSupport()` to return `false` so `AirPlayXPCHelper` takes classic TCP `APEndpointStreamScreen` (`FigVirtualDisplayProcessor`) instead of AVConference UDP (`VCPRealtimeEncoder`, which hardcodes Apple AVE hardware). |
| `AVConfBasedMirroringReceiverAllowAllDevices` | `false` | Disables AVConference UDP on the receiver (where `VCHardwareSettingsMac` unconditionally advertises 4:4:4 HEVC `'444f'`), falling back to classic TCP 4:2:0 decoded via VideoToolbox / Qualcomm Iris VPU. |
| `receiverSupports444` | `false` | Advertises 4:2:0 instead of 4:4:4 HEVC (`'444f'`), avoiding `kVTVideoDecoderUnsupportedDataFormatErr` (`-12910`). |

### `com.apple.coremedia.plist` (6 keys)
| Key | Value | Effect |
| --- | --- | --- |
| `wirelessdisplay_enable_hw_acc` | `false` | Passes `EnableHardwareAcceleratedVideoEncoder=false` to VideoToolbox. |
| `wirelessdisplay_encoder_codec_type` | `"avc1"` | Selects H.264 software encoder (`AppleH264SW`) instead of HEVC `'ftvh'`. |
| `wirelessdisplay_encoder_input_pixel_format` | `"420f"` | Uses 4:2:0 full-range input pixel format. |
| `wirelessdisplay_writeback_pixel_format` | `"420f"` | Uses 4:2:0 full-range writeback pixel format. |
| `wirelessdisplay_encoderusage` | `"facetime"` | Maps to `EncoderUsage=1` (zero-lookahead real-time mode). The default `'airplay'` (`20`) buffers 13 frames before emitting frame 0 and deadlocks against `fvdp`'s pending limit. |
| `wirelessdisplay_encodermaxframes` | `8` | Headroom over `fvdp`'s default 3-frame pending cap. |

## Usage

Validate and test offline:
```sh
python3 userland/airplay-config/test_airplay_config.py
```

Generate or stage into an offline image root:
```sh
python3 userland/airplay-config/generate.py --stage-root /path/to/macos-root
```

Install on a booted system (reboot required because `APSHasUDPMirroringSenderSupport()` caches its value via `dispatch_once` inside root `AirPlayXPCHelper`):
```sh
sudo userland/airplay-config/install.sh
```

Revert:
```sh
sudo rm -f /Library/Preferences/com.apple.airplay.plist /Library/Preferences/com.apple.coremedia.plist
```

## Coordinator Wiring Note

Stage `com.apple.airplay.plist` and `com.apple.coremedia.plist` into `/Library/Preferences/` before `launchd`/`cfprefsd` starts (for example via `image/seed_settings.py` or a board project overlay).
