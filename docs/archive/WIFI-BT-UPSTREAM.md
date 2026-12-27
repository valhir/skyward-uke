# Wi-Fi 与蓝牙上游对比（WCN7850）

本文针对同一颗无线芯片 **WCN7850**，逐模块对比本仓库基座实现与参考上游：
- Wi-Fi 基座：[`drivers/soc/wifi/PianoWifi/`](../../drivers/soc/wifi/PianoWifi/)（保持不变，不替换）
- BT 基座：[`drivers/soc/bluetooth/`](../../drivers/soc/bluetooth/)（`Sm8750Bluetooth`，保持不变，不替换）
- Wi-Fi 参考上游：`UniXNU/Ath12kWifi`（`aa9a1b02`）与 `UniXNU-sheng/package/Wifi*.{h,cpp}`
- BT 参考上游：`UniXNU/QcaBluetooth`（`2e10ce0c`）

相关参考登记在 [`layers.toml`](../../layers.toml) 的 `[references]` 段。

## 1. 逐模块对比表

| 模块 | 本仓库实现（`PianoWifi` / `Sm8750Bluetooth`） | 上游参考实现（`Ath12kWifi` / `QcaBluetooth` / `UniXNU-sheng`） | 建议 cherry-pick / 借鉴点 |
| --- | --- | --- | --- |
| **固件加载与 BDF** | `WifiFirmware.{c,h}`、`WifiWlfw.h`、`WifiPbl.h`、`WifiRddm.h`、`WifiSha256.h`、`BtFirmware.{c,h}`、`WifiProfileFile.c` | `Ath12kWifi/src/nw_wifi.c` + `nw_device.c`、`QcaBluetooth/src/qbt_core.c`、`UniXNU-sheng/package/WifiFirmware.{c,h}` | 保持本仓库实现；对照 `UniXNU-sheng/package/WifiFirmware.c` 校验 BDF 回退与版本校验逻辑 |
| **MHI 传输层** | `WifiMhi.h`、`WifiQrtr.{c,h}`、`WifiQmi.h`、`WifiCe.h`、`WifiSmmuWindow.h`、`SmmuStream.h` | `Ath12kWifi/src/nw_mhi.{c,h}`、`nw_qrtr.{c,h}`、`nw_qrtr_mhi.c`、`nw_pci.c` | 重点借鉴 `Ath12kWifi/tests/mhi_host_test.c` 的 simulated boot ROM 宿主测试框架，以及 PR #20 的 M3 状态机边界处理 |
| **WMI 初始化** | `WifiWmi.h`、`WifiHtc.h`、`WifiHtt.h`、`WifiBringup.h`、`WifiPhySeq.h` | `Ath12kWifi/src/nw_mainline.{c,h}`、`nw_mac80211.{c,h}`、`nw_board.h` | 核对信道监管域（regulatory domain）上报与 WMI 能力位协商差异 |
| **扫描（Scan）** | `WifiChannels.h`、`WifiSurvey.h`、`WifiSta.h` | `Ath12kWifi/src/nw_cfg80211_control.c`、`nw_cfg80211_encoding.c`、`UniXNU-sheng/package/WifiScan.h`、`WifiScanPolicy.h`、`WifiScanResult.h` | 借鉴 `Ath12kWifi` PR #9 的 wake scan 与 AP aging 策略，以及 `UniXNU-sheng/package/WifiScanPolicy.h` 的扫描节流策略 |
| **关联与 SAE** | `WifiAssoc.h`、`WifiAssocSnapshot.h`、`WifiDot11.h`、`WifiUserControl.h` | `Ath12kWifi/src/nw_crypto.c`、`nw_crypto_mac80211.c`、`nw_fils.c`、`nw_sta.{c,h}`、`tests/ec_sae_test.c`、`tests/supplicant_test.c` | 重点借鉴 PR #13（WPA1/TKIP/SAE）中的 SAE 状态机边界检查与 `ec_sae_test.c` 测试向量 |
| **数据路径（Data Path）** | `WifiDp.h`、`WifiBa.h`、`WifiHe.h`、`WifiHtVht.h`、`WifiNet.h`、`PianoWifiEthernet.cpp`、`WifiLink.h` | `Ath12kWifi/src/nw_net.c`、`nw_netdev.c`、`nw_drop_reasons.c`、`tests/rx_rate_test.c`、`tests/buffer_test.c` | 借鉴 `nw_drop_reasons.c` 的丢包统计口径和 `rx_rate_test.c` / `buffer_test.c` 的宿主回归测试；同时可参考 erhai `bf8b4fa0` 的队列 enable/disable 处理 |
| **AWDL / AirDrop 可行性** | `AwdlContract.h`、`WifiApple80211.h`、`PianoWifi80211{,Uc}.h`、`PianoWifiUcTransport.h` | `Ath12kWifi/src/nw_awdl_bridge.c`、`nw_awdl_proto.c`、`nw_p2p_awdl.c`、`tests/awdl_proto_test.c`、`tests/p2p_awdl_test.c`；`UniXNU-sheng/package/WifiAwdl{,.cpp,.h}`、`WifiAwdlCore.h`、`WifiAwdlIoucRing.h` | 可行性中高：PR #18/#23/#26 已在 WCN7850 上验证 AWDL/AirDrop 与 STA ROC 退避（throttling）。建议先复用 `WifiAwdlCore.h` / `awdl_proto_test.c` 补齐协议与 ROC 调度契约，再联动 BT LE scan 共存 |
| **睡眠 / 唤醒（Sleep/Wake）** | `WifiBringup.h`、`SpmiObserver.h`、`BtRpmh.h` | `Ath12kWifi` PR #20（`feat/mhi-m3-platform-sleep`）、`nw_rfkill.c` | 移植 MHI M3 enter/exit 超时兜底与唤醒后重扫序列，并补齐宿主状态机测试 |

## 2. 蓝牙专项对比（`Sm8750Bluetooth` vs `QcaBluetooth`）

| 模块 | 本仓库（`drivers/soc/bluetooth/`） | 参考上游（`UniXNU/QcaBluetooth`） | 建议借鉴点 |
| --- | --- | --- | --- |
| **GENI UART / TTY** | `GeniUart.h`、`QbtTty.c`、`qbt_transport.h`、`Sm8750BtTtyState.h`、`ErhaiBtUartIrq.h` | `src/qbt_geni.c`、`qbt_geni_regs.h`、`qbt_tty.c`、`qbt_transport.c`、`tests/geni.c` | 对照提交 `986d631`（UART clock 停止时排队控制字节的发送恢复）与 `tests/geni.c` |
| **HCI / H4 / 协议编解码** | `HciH4.h`、`QcaCodec.h`、`ErhaiBtHciShim.h` | `src/qbt_core.c`、`tests/native_type0.c` | 对照 PR #4 / #6（macOS Type0 LE event mask 设置与追踪）、PR #2 / #3（extended discovery / classic inquiry） |
| **Wi-Fi / AWDL / LE 共存** | 暂无独立共存测试 | PR #7（`feat/wifi-awdl-le-scan-coex`）、`tests/coex_test.c` | 直接借鉴 LE scan 与 Wi-Fi AWDL 并存时的参数与 `coex_test.c` 宿主模型测试 |

## 3. 上游宿主测试参考清单

以下宿主测试在对齐行为与防回归时极具参考价值：
- `Ath12kWifi/tests/`：`mhi_host_test.c`、`ec_sae_test.c`、`awdl_proto_test.c`、`p2p_awdl_test.c`、`sta_sim.c`、`stack_sim.c`、`rx_rate_test.c`、`supplicant_test.c`、`eapol_tx_test.c`、`mac80211_crypto_test.c`
- `QcaBluetooth/tests/`：`coex_test.c`、`geni.c`、`native_type0.c`、`runtime.c`
- `UniXNU-sheng/package/Wifi*.{h,cpp}`：`WifiAwdlCore.h`、`WifiAwdlIoucRing.h`、`WifiScanPolicy.h`、`WifiScanResult.h`、`WifiLogExport.h`

## 4. 原则与边界

1. **不替换基座**：`PianoWifi` 与 `Sm8750Bluetooth` 已与本仓库 build/ADT/board 深度集成，上游仓库仅作逻辑核对与补丁来源。
2. **先测试后移植**：每项 cherry-pick 逻辑优先在本仓库 `drivers/soc/wifi/PianoWifi/tests/` 与 `drivers/soc/bluetooth/tests/` 落地宿主测试。
3. **无实机变更**：本文仅记录分析与移植建议，不改变任何内核/驱动行为。
