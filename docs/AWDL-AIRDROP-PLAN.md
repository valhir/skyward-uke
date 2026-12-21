<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# AWDL / AirDrop Bidirectional `awdl0` Bring-Up Plan

> Design comparison only (BSD-2-Clause-Patent mechanism; zero GPL code copied):
> - Reference: `erhai-full` `Sm8750AirLink` + `Sm8750Wifi/WifiAwdlFrame.h` + `Sm8750Wifi/WifiAwdlBridge.h`
> - Current tree: `drivers/soc/wifi/PianoWifi/AwdlContract.h` + `PianoWifi.cpp` (WCN7850 / kiwi, macOS 27.3 `26C62`)

## 1. Gap Matrix (`erhai-full` vs `PianoWifi`)

| Layer | `erhai-full` (`Sm8750AirLink` / WCN7860) | `PianoWifi` (`AwdlContract.h` / WCN7850) | Missing |
| --- | --- | --- | --- |
| **IOKit `awdl0` kext** | `Sm8750AirLinkController` (`IO80211Controller`) + `Sm8750AirLinkInterface` (`IO80211AWDLProtocol`, all 64 pure virtuals slots 521-584) + `Sm8750AirLinkInfra` shadow | None (`PianoWifiEthernet` provides `en0` only) | Standalone `PianoAirLink` kext + ABI-pinned 26C62 vtable slots |
| **Skywalk datapath** | `Sm8750SkywalkQueues` (4 queues / 2 pools, MTU 1500, 2048 B buffers, TX/RX completion callbacks) | `PianoWifiEthernet` mbuf path (`en0` only) | 4-queue/2-pool `IOSkywalkEthernetInterface` datapath |
| **AWDL frame codec** | `WifiAwdlFrame.h` (467 LoC): Apple-SNAP (`00:17:f2:08:00`), 24 B Native-WiFi Data header, Action PSF/MIF stamping, 16-slot peer table | `AwdlContract.h` (134 LoC): offline state machine only, no frame encode/decode | `WifiAwdlFrame.h` equivalent + host unit tests |
| **Multi-role radio bridge** | `WifiAwdlBridge.h` (1,590 LoC): disjoint `vdev_id=1`, TX desc_id `0x8001..0xbffe` (action) / `0xc001..0xfffe` (data), 8-slot WMI pool (2 action + 6 data), 4-slot REOQ pool, periodic PSF/MIF, RX filter mask | Single STA `vdev_id=0` (`PianoWifi.cpp`); `WifiBa.h` STA RX BA only | Disjoint `vdev_id=1` bridge, WMI Data/Action TX slots, RX demux |
| **State / IOCTL / events** | `Sm8750AirLinkState.h` (1,393 LoC): sync params, election metric/ID, 16-slot channel sequence (16 TU), peer cache, `AWDL_*` get/set | `PianoWifi80211.h` (selector 5 reports no IOUC event pipe) | AWDL state machine + `AWDL_*` IOCTLs + peer sync notifications |
| **BLE discovery coex** | Paired with BT LE scan/adv + 2.4 GHz coex | `drivers/soc/bluetooth/BtCoex.h` (tested, not yet wired live) | Wire `BtCoex.h` into BT HCI shim for ch 6 coexistence |

## 2. Minimal Ordered Sequence to Bidirectional `awdl0` AirDrop

1. **P0 — Prerequisite: stable coherent/event-driven STA radio**
   - Validate `piano-wifi-coherent=1` and `piano-wifi-park-event=1` A/B on hardware; confirm `en0` UP, zero firmware asserts, clean suspend/resume.
   - Wire `drivers/soc/bluetooth/BtCoex.h` into the live BT HCI shim so 2.4 GHz BLE discovery never starves Wi-Fi.
2. **P1 — Portable AWDL frame codec + unit tests (zero IOKit)**
   - Add `drivers/soc/wifi/PianoWifi/WifiAwdlFrame.h` (BSD-2): Native-WiFi Data (24 B + 8 B Apple SNAP + 8 B `awdl_data` + <=1500 B payload), Vendor Action PSF/MIF parser/stamper, `kAwdlDefaultBssid`, and 16-slot peer table.
   - Extend `tests/awdl_host.cpp` (ASan/UBSan) for round-trip encode/decode, truncation refusal, multicast/BSSID filtering, and peer aging.
3. **P2 — Disjoint `vdev_id=1` radio bridge (opt-in `piano-wifi-awdl=1`, default `0`)**
   - Add `WifiAwdlBridge.h` running strictly on `PianoWifi`'s ladder thread:
     - Disjoint `vdev_id=1` (WCN7850 `WMI_VDEV_TYPE_STA` single-peer AWDL or verified firmware subtype), keeping STA `vdev_id=0` untouched.
     - Disjoint 16-bit TX `desc_id` ranges (`0x8001..0xbffe` action, `0xc001..0xfffe` data) with 8-slot WMI DMA pool (2 action + 6 data, 2048 B each) to avoid starving STA 2-credit WMI HTC.
     - 4-slot rotating REOQ DMA pool (`640 B` per slot) so WCN7850 REO never reuses cached addresses across teardown/re-bringup.
     - Bounded retries: 3x unicast NO_ACK @ 35 ms spacing (105 ms > 6-slot 98.3 ms off-channel gap); deterministic teardown (`VDEV_DOWN -> VDEV_STOP -> PEER_FLUSH_TIDS -> PEER_DELETE -> VDEV_DELETE`).
   - Expose narrow `PianoWifiRadio` IPC interface (register client, set channel/template, queue action/data TX, deliver RX + TX completion).
4. **P3 — `PianoAirLink` kext (`awdl0`) pinned to macOS 27.3 (`26C62`)**
   - Verify 26C62 `IO80211AWDLProtocol` / `IO80211InfraProtocol` vtable slots against the target KC using a Python ABI check (like `awdl-abi.py`).
   - Implement `PianoAirLinkController`, `PianoAirLinkInfra` shadow (never claims `en0`), `PianoAirLinkInterface` (64 AWDL pure virtuals + `AWDL_*` state machine), and `PianoSkywalkQueues` (4 queues / 2 pools, MTU 1500).
   - Add `PianoAirLink` behind opt-in boot-arg (`piano-wifi-awdl=1`, default `0`) so default boots are unaffected.
5. **P4 — End-to-end bidirectional AirDrop verification**
   - Verify `ifconfig awdl0` UP with IPv6 `fe80::` link-local, periodic PSF/MIF TX/RX counters, and peer discovery via `mDNSResponder` / `sharingd`.
   - Test macOS/iOS AirDrop **send** and **receive** (small text, 10 MB+ file), verifying zero STA drop and clean `en0` throughput.
   - Verify teardown/re-enable cycle (`AirDrop Off -> On`) and s2idle sleep/wake recovery with `awdl0` active.

## 3. Key Risks / Hardware Checks Before Coding P2/P3

- Confirm WCN7850 (`kiwi` `amss20.bin`) accepts concurrent `vdev_id=1` + `WMI_MGMT_TX_SEND` data encapsulation alongside `vdev_id=0` STA (validate `desc_id` echo bits and credits).
- Verify whether SM8635 `26C62` KC exports the exact `IOSkywalk*` and `IO80211AWDLProtocol` symbols used by `Sm8750AirLink`.
- Keep all new paths behind `piano-wifi-awdl=1` (default `0`) and preserve `AwdlContract.h` offline checks in host tests.
