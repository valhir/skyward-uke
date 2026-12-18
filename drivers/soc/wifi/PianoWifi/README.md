# PianoWifi (`muyu` / WCN7850)

The Qualcomm WCN7850 (`kiwi_v2`, PCI `17cb:1107` on PCIe0, `pcie@1c00000`) Wi-Fi driver for native macOS 27.3 on Xiaomi Pad 7 Pro (`muyu`, SM8635 `cliffs`).
**Default-on (`piano-wifi=8`, `piano-wifi-en0=1`)**: levels 1 to 8 run by default (`piano-wifi=0` disables; `piano-wifi-en0=0` keeps `PianoNullEthernet` on `en0`).

- **Current verification status** (details in [`docs/wifi/README.md`](../../../../docs/wifi/README.md) & [`docs/wifi/WIFI-MUYU-FLOW.md`](../../../../docs/wifi/WIFI-MUYU-FLOW.md)):
  - **WPA2 daily path**: `device-verified` (Boot 86g: scan, association, WPA2 4-way handshake, DHCP/DNS, public internet, 2.4/5 GHz switching, HE 80 MHz 2×2 MIMO PHY 1201 Mbps).
  - **Boot 87 hardening & Boot 88 WPA3-SAE (Group 19 / PMF)**: `host-verified` (14 host test suites + supplicant self-tests pass; awaiting device verification).

## Bring-Up Levels (`piano-wifi=N`, default `8`)

Each level includes the ones below it, stopping the ladder where it fails (leaving `WLAN_EN` low and `PERST#` asserted); `piano-wifi=0` disables the driver.

- `piano-wifi=1`: GCC (PCIe0 and PHY power domains, resets, branch clocks and votes), TCSR, TLMM (`WLAN_EN` GPIO 35, `SW_CTRL` GPIO 80, `PERST#` GPIO 33, `CLKREQ#` GPIO 118, `WAKE#` GPIO 81), the controller (PARF, DBI, iATU) and PHY (PCS) only when powered and clocked, SMMU entries of streams `0x1400`/`0x1401`, and RPMh resources in AOP cmd-db. Every MMIO access is a load; `piano-wifi-spmi=1` adds read-only SPMI PMIC regulator and `BT_EN`/sleep-clock pin checks.
- `piano-wifi=2`: PMU rails via RPMh on apps DRV-2 (`PianoWcnRails.h`) + default PMK8550 GPIO 3 `func1` (`32.768 kHz` `alt_sleep_clk`, opt-out via `piano-wifi-pmk-sleep-clk=0`), `PERST#`/`CLKREQ#`/`WLAN_EN`, read-only check of the two PCIe PHY LDOs.
- `piano-wifi=3`: PCIe NoC BCM `SN4` (`piano-wifi-noc=0` skips), GDSCs/RCGs/branches, TCSR reference gate, PARF setup, QMP PHY sequence (`WifiPhySeq.h`), BDF-to-SID entry, `PERST#` release, link up (`17cb:1107`, Gen2 default via `piano-wifi-gen=2`), BAR0 sizing, and SMMU stream `0x1401`.
- `piano-wifi=4`: DMA window, BAR0 MHI block, `image/kiwi/amss20.bin` read at runtime from the tablet's own `modem_a` via `NativeUfs` (never bundled in this repo) and checked against pinned SHA-256 (`boards/muyu/board.toml`), chip-side power-on reset (`piano-wifi-socreset=0` skips), BHIe receive-vector clear, MSI (`piano-wifi-msi=0` skips), RDDM crash dump registration (`piano-wifi-rddm=0` skips), BHI/BHIe boot to mission mode, and RAS DES TLP counters (`piano-wifi-ras=0` skips).
- `piano-wifi=5`: IPC router channels (20 out, 21 in) over MHI, QRTR hello/services, and WLFW QMI (`bd_o81.elf`, `regdb_xiaomi.bin`, `phy_ucode20.elf`, `qdss_trace_config_v2.cfg` read at runtime from `modem_a`), with 32-bit SMMU IOVA window (`piano-wifi-iova=1` at level >= 5, `64..128 MiB` DMA window) and `piano-wifi-mode=1` / `piano-wifi-shadow=1`.
- `piano-wifi=6`: Copy Engine pipes, HTC handshake, WMI service-ready / init (with `piano-wifi-hwcc=1` default and SPT population), VDEV create, and passive scan (`piano-wifi-scan`, addresses masked unless `piano-wifi-bssid=1`).
- `piano-wifi=7`: keeps the VDEV after scan and runs association (`WifiSta.h`, `machdep.piano_wifi_join` / `piano-wifi-l7file=1`), peer map / 17 reorder queues, VDEV start, 802.11 auth/assoc, and 4-way handshake via userland `piano-wifi-supplicant` on `com.unixnu.driver.PianoWifi.8021x`.
- `piano-wifi=8` (**default**): full data path (`WifiDp.h`, `kL8Default`, `dp-full23=0` default) + `PianoWifiEthernet` (`en0` by default via `piano-wifi-en0=1`, taking over from `PianoNullEthernet`; `piano-wifi-txerr=1` default; `piano-wifi-sleepoff=2` default).

| File | What |
|---|---|
| `PianoWifi.cpp` | the IOService on IOPlatformExpertDevice: the survey thread, the mapped windows, the logged writes, the RPMh transactions, the SPMI reads, the SMMU stream, the DMA window, BAR0, the levels' reports and the `piano-wifi-survey` / `piano-wifi-link` properties |
| `WifiSurvey.h` | portable: what level 1 reads and the gates that keep it off unpowered blocks (no store in the file), decoders, the SMMU scan, the cmd-db lookup, the PMIC survey |
| `WifiBringup.h` | portable: levels 2 and 3 — the writes, their order, read-backs, bounded polls, what each failure leaves behind |
| `WifiPhySeq.h` | the PHY sequence table and its provenance note (PaganiWifi, from the 13T's vendor device tree) |
| `WifiMhi.h` | portable: the firmware file's layout, the DMA arena, the BHIe vector table, the BHI/BHIe boot machine, the MHI contexts |
| `WifiPbl.h` | portable: level 4 before the doorbell — the chip's power-on reset, the endpoint's MSI into a sink, the RAS DES TLP counters, the image hashed as the chip reads it |
| `WifiSha256.h` | portable SHA-256 (FIPS 180-4) for that check, after PianoAudio's (`UPSTREAM`) |
| `WifiChannels.h` | portable: level 5's transport — the two IPC router channels' contexts and rings, their preparation and start commands, the receive buffers (only on a running channel 21), a send, the event walk (a completion names the ring element: per-element buffer records and the host's read pointer, §10.25), and the M0 answer |
| `WifiRddm.h` | portable: the firmware's crash dump (RDDM) over BHIe — the segments and vector table given before the boot, the receive status, and the bounded decode (the header's files, the failure reason, error-like strings only when there is no reason; the serial masked) |
| `WifiQmi.h` | portable: the QMI message writer and the typed readers over the copied codec's parse |
| `WifiWlfw.h` | portable: the WLAN firmware's message set and the step machine, the memory answer, the downloads, the copy-engine configuration and the shadow list, every answer and indication to the owner with its result and error codes, the board file for a board identifier |
| `WifiSmmuWindow.h` | portable: the 32-bit window for stream 0x1401 (a translating context bank and its two-page table), copies of PianoDpu's and PianoUsbHost's SMMU pieces (`UPSTREAM`) |
| `WifiQrtr.c/.h` | the IPC router and QMI codec, a copy of PianoPower's with its additions and one change, the flow-control answer naming our port (P21; `UPSTREAM`; PianoPower is not modified) |
| `WifiFirmware.c/.h` | the firmware ranges read in place from `modem_a` through NativeUfs (no file is held whole) |
| `WifiCe.h` | portable: level 6's copy engine — the three rings of a pipe, their registers, a send, the receive buffers, the event walk, the teardown |
| `WifiHtc.h` | portable: the host transport — the header, the ready message, a service connected, set-up complete, the credit records |
| `WifiWmi.h` | portable: the firmware's message interface — the codec, the initialisation, the capability and ready events, a virtual device, the scan, the management-frame parse and the scan list |
| `WifiLink.h` | portable: level 6's ladder over those three, as one step machine with a clock and one outstanding command; with level 7 it keeps the device after the scan and hands its transport over (an event hook, `linkSendWmi`) |
| `WifiSta.h` | portable: level 7, the join — the profile's network chosen from the scan list, the station's parameters, the peer and its HTT peer map, its default routing and 17 reorder queues, the start, Open System authentication, the association, the peer's association, the station up, the watch, the teardown |
| `WifiDp.h` | portable: level 8, the data path — the transmit, completion, reorder, exception, release and idle link rings the host programs itself, the reorder unit's set-up, the receive ring selection, the receive turn (frames out of their buffers, EAPOL told apart, every buffer posted again) and a frame sent |
| `WifiNet.h`, `PianoWifiNet.h` | the network boundary (docs §13.7): `PianoWifiNet.h` is the C contract en0 and user space include (the in-kernel frame interface, the 802.1X port's messages); `WifiNet.h` its portable side (the messages read and built, EAPOL frames wrapped, the handshake's messages named, the frame queue, the keys' order) |
| `WifiDot11.h` | portable: the 802.11 frames of the join (authentication, association request with the RSN element, the answers, deauthentication), from IEEE 802.11 |
| `WifiProfile.h` / `WifiProfileFile.c` | join profile structure and root-only profile file reader |
| `WifiUserControl.h` / `WifiAssocSnapshot.h` | user-space control plane and association state snapshot |
| `PianoWifiEthernet.cpp` | macOS `IOEthernetController` publishing `en0` (by default when `piano-wifi >= 8`) / `en1`, gated on `PianoWifiLink` |
| `PianoWifi80211.h` / `PianoWifi80211Uc.h` / `WifiApple80211.h` / `PianoWifiUcTransport.h` | optional `IO80211Controller` / user-client support (`piano-wifi-apple80211`) |
| `WifiHw.h` | SM8635 + WCN7850 (`kiwi_v2`) register and topology facts |
| `SpmiObserver.h`, `SmmuStream.h` | SPMI observer and SMMU stream helpers (`FatVolume.c/.h` is compiled from `drivers/soc/adsp/`) |
| `tests/*_host.cpp` (14 suites) | host tests covering bringup (`wifi_host`, `bringup_host`), QMI (`qmi_host`), WMI (`wmi_host`), STA/assoc/BA/HT-HE (`sta_host`, `assoc_host`, `ba_host`, `phy_host`), DP/net (`dp_host`, `net_host`), profile/control/IOUC/80211 (`profile_host`, `user_control_host`, `iouc_host`, `apple80211_host`) |

## Build & Host Tests

Both `PianoWifi` and `PianoWifiEthernet` are built via `tools/build` (`tools/build-support/drivers.py` + `tools/build-support/collection.py`) using `drivers/soc/wifi/PianoWifi.json` and `drivers/soc/wifi/PianoWifiEthernet.json` (plus `drivers/soc/wifi/board-header.py` generating `MuyuWifiBoard.h` from `boards/muyu/board.toml`). No firmware is embedded in the build.

Run all 14 Wi-Fi host tests:

```sh
bash tools/test-host.sh --run PianoWifi
```

Build the KernelCollection:

```sh
python3 tools/build collection --persistent-data --output ../muyu-build --inputs ../muyu-inputs
```

Sources and licences: `UPSTREAM`, `LICENSE` (BSD-2-Clause-Patent).
