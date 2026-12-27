<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# AWDL / AirDrop 可行性评估（WCN7850 `PianoWifi`）

> 评估基线：本仓库 [`drivers/soc/wifi/PianoWifi/`](../../drivers/soc/wifi/PianoWifi/) 与 [`drivers/soc/bluetooth/`](../../drivers/soc/bluetooth/)（`Sm8750Bluetooth`），对比参考上游：
> - `UniXNU/Ath12kWifi`（`aa9a1b02`：PR #18 `a42666a`、PR #23 `299e948`、PR #26 `40fce60`）
> - `UniXNU-sheng`（`b33607a`：`package/WifiAwdlCore.h`、`WifiAwdl.cpp`、`WifiAwdlIoucRing.h`）
> - `UniXNU/QcaBluetooth`（`2e10ce0c`：PR #7 `7489751` `feat/wifi-awdl-le-scan-coex`）

## 1. 结论先行（GO / NO-GO）

| 评估对象 | 结论 | 摘要 |
| --- | --- | --- |
| **直接移植 `Ath12kWifi` AWDL 硬件数据路径（`ath12k-awdl-hw-datapath.patch`）到 `PianoWifi`** | **NO-GO（当前阶段）** | `Ath12kWifi` 依赖 Linux `ath12k` / `mac80211` / `skb` 框架及已打通的多 VDEV、monitor ring、非阻塞 ROC 与 RAW TX；`PianoWifi` 为自研精简 WMI/HTT 状态机，当前缺少多项前置原语，直接硬移植风险极高且不可维护。 |
| **分阶段构建契约层 + IOUC 事件环 + BT LE 共存** | **GO（建议推进）** | 硬件芯片同为 WCN7850（`Ath12kWifi` PR #18/#23/#26 已证实芯片固件能力可行）。先复用 `BtCoex.h`（已完成宿主移植）与 `WifiAwdlIoucRing.h` 协议契约，待 STA 主链路稳定后再评估阶段性引入多 VDEV / ROC / RAW-TX。 |

## 2. 现有基座 vs 参考上游差距对照

| 能力维度 | 本仓库现状（`PianoWifi` / `Sm8750Bluetooth`） | 上游参考实现（`Ath12kWifi` / `UniXNU-sheng` / `QcaBluetooth`） | 差距等级 |
| --- | --- | --- | --- |
| **AWDL 协议与状态机** | [`AwdlContract.h`](../../drivers/soc/wifi/PianoWifi/AwdlContract.h)（134 行离线状态机模型，无 OS 接口/帧编解码） | `Ath12kWifi/src/nw_awdl_proto.c`（1,916 行）+ `nw_p2p_awdl.c`（1,010 行）；`UniXNU-sheng/package/WifiAwdlCore.h`（2,210 行） | 高（缺少真实 TLV/Action 帧、election/PSF/sync 调度） |
| **AWDL 硬件数据路径桥接** | 无（仅单 STA `kWmiVdevTypeStation = 2`） | `Ath12kWifi/src/nw_awdl_bridge.c`（3,365 行）+ `tools/patches/ath12k-awdl-hw-datapath.patch`（1,098 行，含 `ATH12K_SKB_AWDL_DP/RAW`、`HAL_TX_ADDRX_EN`、`HAL_TCL_ENCAP_TYPE_RAW`、TX 完成回调） | 极高（架构完全不同） |
| **WMI / VDEV / ROC 原语** | [`WifiHw.h`](../../drivers/soc/wifi/PianoWifi/WifiHw.h) / [`WifiWmi.h`](../../drivers/soc/wifi/PianoWifi/WifiWmi.h) 仅有 `START_SCAN` / `STOP_SCAN` / `SCAN_CHAN_LIST` / `VDEV_CREATE(STA)` / `PEER_ASSOC` / `MGMT_TX_SEND` | 多 VDEV（`P2P_DEVICE` + `MONITOR`）、非阻塞 `ROC`（Remain-On-Channel）、`WMI_OFFCHAN_DATA_TX_SEND_CMDID`、STA ROC 退避节流（`40fce60`） | 极高（缺失全部离信道与 monitor 调度命令） |
| **RX Monitor Ring 与去重** | 仅有 `kHttRingRxdmaMonitorStatus` / `kHttRingTxMon*` 枚举常量，无 monitor 接收、重注入与去重逻辑 | `ath12k-awdl-monitor-vdev.patch`、`ath12k-awdl-mon-dot11-offset.patch`、`ath12k-awdl-reinject-dedup-and-mon-drain.patch` | 高 |
| **Block Ack (ADDBA/DELBA) 与数据面** | [`WifiBa.h`](../../drivers/soc/wifi/PianoWifi/WifiBa.h) 已有基础 STA RX BA 接受/拒绝框架 | AWDL peer 双向 ADDBA Request/Response 生成、状态机与社交信道（5745 MHz）握手保活（`nw_awdl_bridge.c:952,2355`） | 中高 |
| **IOUserClient 共享内存事件环（`awdl0`）** | [`PianoWifiUcTransport.h`](../../drivers/soc/wifi/PianoWifi/PianoWifiUcTransport.h) 支持 OOL 描述符，`PianoWifi80211.h` 注释明确 `selector 5 reports no IOUC event pipe` | `UniXNU-sheng/package/WifiAwdlIoucRing.h`（118 行，64 KiB 共享内存环，48 B `IOUCMETADATA` + `'W'`/`'P'` 标记） | 中（低风险，可独立移植单测） |
| **BT LE Scan 2.4 GHz 共存** | 已移植纯逻辑头 [`BtCoex.h`](../../drivers/soc/bluetooth/BtCoex.h) 与宿主测试 [`bt_coex_host.cpp`](../../drivers/soc/bluetooth/tests/bt_coex_host.cpp)（尚未接入 `Sm8750Bluetooth.cpp` / `ErhaiBtHciShim.h` 运行期） | `QcaBluetooth@7489751`（PR #7：legacy `0x200B` + ext `0x2041` 10 ms 窗口 / <=10% passive / <=20% active，缓存恢复 + 单 CC 吞吐） | 低（仅剩运行期接线与联调） |

## 3. 前置条件（未满足前不应启动 HW datapath 移植）

1. **STA 主链路与开机自动关联稳定**：在 12 GB `muyu` 上完成 `WifiRetryPolicy.h` 与扫描节流（`WifiScanPolicy.h`）的实机回归，确保无回归、无固件崩溃。
2. **IOUC Event Pipe 补齐**：在 `PianoWifi80211Uc` 中支持 selector 5 共享内存事件环（可复用 `WifiAwdlIoucRing.h` 格式，先于 `iouc_host.cpp` 补充单测），避免 `airportd` / AirDrop 依赖 socket fallback。
3. **BT/Wi-Fi 运行期共存接线**：将 [`BtCoex.h`](../../drivers/soc/bluetooth/BtCoex.h) 接入 `ErhaiBtHciShim.h` / `Sm8750Bluetooth.cpp`，并在 Wi-Fi 处于 2.4 GHz STA 或未来 AWDL ch 6 时通知切换。
4. **WCN7850 固件能力核对**：在现有 `amss20.bin` / `muyu` 固件上确认 `WMI_VDEV_TYPE_MONITOR`、`WMI_VDEV_SUBTYPE_P2P_DEVICE`、`WMI_OFFCHAN_DATA_TX_SEND_CMDID` 与 `HAL_TCL_ENCAP_TYPE_RAW` 是否均受支持（参考 `Ath12kWifi` 实测数据，但须按本机固件版本实证）。

## 4. 关键固件 / WMI / 数据面缺口清单

- **WMI**：缺少 `WMI_START_SCAN_CMDID` 以外的 `ROC`（`WMI_START_SCAN` 模拟或 `WMI_OFFCHAN_DATA_TX_SEND_CMDID`）、`WMI_VDEV_CREATE`（`MONITOR` / `P2P_DEVICE` 子类型）、`WMI_PDEV_SET_CHANNEL` 离信道协同与 `WMI_TX_SEND_PARAMS` 热调接口。
- **TX Datapath**：`PianoWifi` 当前为 802.3 / native Wi-Fi 封装路径，缺少 per-packet `RAW` 封装标记（`HAL_TCL_ENCAP_TYPE_RAW`）、`HAL_TX_ADDRX_EN` 地址查找模式切换与 TX completion 到 AWDL 引擎的回调（ACK/MCS/SGI）。
- **RX Datapath**：缺少 monitor status / dest ring 消费、802.11 偏移修正、REO 4-ring 在 ROC 切换间的恢复与重复 MPDU 去重。
- **Coex & Throttling**：缺少 `Ath12kWifi` `40fce60` 类似的 STA 业务活跃时的 ROC 退避保护（避免空闲 Action 帧抢占 STA 吞吐）与 3000 ms discovery boost 窗口调度。
- **AirDrop 完整闭环**：AirDrop 除 AWDL 802.11 数据路径外，还依赖 BLE 近场发现（依赖 `Sm8750Bluetooth` 稳定广播/扫描与 `BtCoex.h`）、`awdl0` IPv6 link-local 接口暴露、mDNS/Bonjour 与 `sharingd` / `rapportd` 握手验证。

## 5. 分阶段工作量估算与建议路线

| 阶段 | 目标与交付物 | 风险 | 预估工作量 |
| --- | --- | --- | --- |
| **P0（已完成/可立即做）** | 移植 [`BtCoex.h`](../../drivers/soc/bluetooth/BtCoex.h) 与宿主测试；本文档立项评估 | 低 | 已完成（~0.5 天） |
| **P1（协议与 IOUC 契约）** | 移植 `WifiAwdlIoucRing.h`（64 KiB 共享环）与 `nw_awdl_proto.c` 精简编解码单测；将 `BtCoex.h` 接入 `ErhaiBtHciShim.h` | 低–中 | 1–2 周（含宿主测试与编译验证） |
| **P2（WMI 离信道 / ROC 验证）** | 在 `PianoWifi` 新增只读/opt-in 门控的 `P2P_DEVICE` / `MONITOR` / `OFFCHAN_DATA_TX` 原语及宿主模拟测试，实机确认固件接受 | 中–高 | 3–5 周（需真机多轮调试） |
| **P3（AirDrop 端到端数据面）** | `awdl0` 虚拟接口注册、双向 ADDBA、RAW TX/RX 桥接、STA ROC 退避节流（`40fce60`）、与 `sharingd` / BLE 共存联合验收 | 高 | 4–8 周（或评估是否独立构建 opt-in `Ath12kWifi` kext 对比） |

## 6. 总结建议

- **当前决策**：**NO-GO 直接把 `Ath12kWifi` AWDL 硬件数据路径硬移植进 `PianoWifi`**；**GO 按 P0→P1 分步推进低风险前置（IOUC 事件环、`BtCoex` 接线、协议契约测试）**。
- 若后续优先级确实转为“最快跑通 AirDrop”，应对比两种方案的总成本：
  1. 在 `PianoWifi` 内自研补齐 P2+P3（~7–13 周，无 Linux shim 依赖但重造大量 `ath12k` 轮子）；
  2. 以 **opt-in 独立实验 kext** 方式评估 `Ath12kWifi`（需解决 XNU/16K/板级适配，但可直接复用已验证的 PR #18/#23/#26）。
  在 STA 自动关联与日常电源/休眠基线收口前，不建议切换或替换 `PianoWifi` 基座。
