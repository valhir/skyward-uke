<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# SoC Wi-Fi 驱动

- [`PianoWifi/`](PianoWifi/README.md)：WCN7850（`kiwi_v2`, PCI `17cb:1107`）控制器、固件传输、QMI/WMI、关联和数据路径（`piano-wifi=8` / `piano-wifi-en0=1` 默认开启）。
- [`include/`](../../../../drivers/soc/wifi/include/)：Wi-Fi 驱动与其他 SoC 服务共享的 SPMI、WCN 电源轨等接口。
- `board-header.py`：从 `boards/muyu/board.toml` 生成板级 Wi-Fi 常量；生成文件写入构建临时目录。
- `PianoWifi.json` 与 `PianoWifiEthernet.json`：两个驱动描述。它们有意放在 `soc/wifi/` 包根目录，因为 `tools/build-support/drivers.py` 直接按这些路径加载；实现源码则位于 `PianoWifi/`。

Wi-Fi 主机测试源码位于 `PianoWifi/tests/`（22 项 `*_host.cpp` 测试），可由仓库统一测试入口 `tools/test-host.sh --all`（或 `tools/test-host.sh --run PianoWifi`）直接发现并编译执行。硬件 bring-up 状态和运行条件见组件 README 与 [Wi-Fi 操作与交接](../../../wifi/README.md)。

## `AwdlContract.h` 状态说明

`PianoWifi/AwdlContract.h` 目前为 **离线模型 / 未接入运行时**（`PianoWifi.cpp` 不包含或调用该头文件）。文件仅提供 AWDL 生命周期状态机、社交信道常量与 ROC 退避逻辑的干净室模型，供 `tests/awdl_host.cpp` 与 `tests/perf_aspm_host.cpp` 做主机单元测试；未注册任何 OS 网络接口，也不会下发固件命令。

## 社区审计结论（`u0er/WCN7860` / `Trogdor` / PCIe MRRS）

- **`u0er/WCN7860` `0450` 密钥安装 ACK 门控**：审计 `WifiSta.h:1718` 后确认受保护（RSN）网络不会从 `kStaVdevUp` 进入 `kStaAuthorize`（仅开放网络使用 `kStaAuthorize`）。针对 WPA2/WPA3 路径发现两处加固点并已修复：
  1. `WifiNet.h` 新增 `groupDone` 与 `pairwiseEpoch`/`groupEpoch`/`igtkEpoch` 计数，`netKeysCanAuthorize(k, rsn)` 在 RSN 网络下严格要求 **PTK 与 GTK 均已收到有效 `WMI_VDEV_INSTALL_KEY_COMPLETE` ACK** 且无在途/等待/被拒密钥；
  2. `level8Event()` 调用 `netKeysMatchesComplete()` 校验 `vdevId` 与密钥 `index`，防止过期或错配完成事件误确认当前密钥。
- **`Trogdor` `97cf27a` 事件 39（184 B LQM）**：`Trogdor` 发现 `IO80211.__dispatchlqmChangedEvent` 会丢弃短于 `0xb8`（184 B）的事件 39 载荷（加上 16 B 接口名共 200 B ≤ `kev_post_msg` `MLEN=224 B`）。当前 `PianoWifi80211.h` 尚未发送 BSD 事件 39（仅通过 `GET` 路径与 `assoc_snapshot` 提供 RSSI/LQM，且已接入 `BeaconSignal` 弱链刷新）；后续若在 macOS 27.3 实机上需要状态栏动态信号格刷新，应在确认 `airportd` 对 `0xb8` 字节记录偏移兼容后再按需开启。
- **PCIe MRRS 512 B（`Ath12kWifi` `a42666a`）**：`Ath12kWifi` 默认将 Endpoint Device Control `MRRS`（bits 14:12）设为 `512 B`（code `2`）。当前 `PianoWifi` 保留控制器/ABL 默认 `MRRS`（未主动改写 `DevCtl`），避免在未做 SM8635 PCIe0 稳定性压测前引入新的 DMA burst 变更；如需性能优化，建议先在 `machdep`/boot-arg 下做 `128 B` vs `512 B` A/B 实机对比测试。
- **多 SKU 固件摘要表（`erhai` `0abc919`）**：`board-header.py` 已支持生成 `MUYU_WIFI_IMAGES` 全量板级文件摘要表与可选的 `MUYU_WIFI_MODEL_IMAGES` 变体覆盖表（禁止替换 `amss20.bin` 且强制校验尺寸一致），保持当前单 SKU `boards/muyu/board.toml` 完全兼容。

## `UniXNU/Ath12kWifi` 迁移评估（1 页摘要）

### 1. 架构对比

| 维度 | `PianoWifi`（当前主线，原生 XNU C++） | `UniXNU/Ath12kWifi`（Linux `mac80211` + `ath12k` 垫片） |
|---|---|---|
| 代码来源与许可 | 仓库内干净室 C++（`BSD-2-Clause-Patent`），无 GPL 内核依赖 | 依赖外部 Linux `ath12k` / `mac80211` 补丁栈与 Linux KPI 垫片（混合 GPL/MIT） |
| 硬件验证状态 | **已在 `muyu` SM8635/WCN7850 实机通过每日路径**（Boot 86g：WPA2、HE 80 MHz 2×2 1201 Mbps、GICv3 MBI、ASPM、L2 休眠、coherent DMA） | 主要面向 SM8550/其他板卡；在 SM8635 需重新适配 PMU/SPMI/PCIe0/SMMU/GICv3 MBI/RDDM |
| 运行时体积与栈约束 | 单一轻量原生 kext，无额外 Linux workqueue/sk_buff/cfg80211 层；所有热路径适配 16 KiB 内核栈 | 引入 `sk_buff` 缓存、12 MiB O(1) DMA 池、多套 `workqueue` 与用户态 `supplicant` 桥接，RAM 与维护面更大 |
| 能力差异（当前缺口） | 暂无实机 AWDL/AirDrop；6 GHz/MLO/160 MHz 仍在渐进打磨 | 已具备较完整的软件 AWDL/P2P-ROC 桥接、4096-QAM MCS 12/13 钳位、被动 802.11d 等经验 |
| 缺陷修复成本 | 协议细节（HE/BA/11d/MCS/漫游）需逐项参考社区实测并移植 | 可直接跟随上游 Linux `ath12k` 驱动，但每次上游升级需重放 20+ 本地补丁 |

### 2. 收益与风险评估

- **直接全量迁移至 `Ath12kWifi` 的主要收益**：更快获得上游 `ath12k` 对 WCN7850/Wi-Fi 7（MLO/EHT/6 GHz）及 AWDL/AirDrop 多 VDEV/ROC 桥接的现成积累。
- **直接全量迁移的主要风险**：
  1. **稳定性回退**：放弃 `muyu` 已实机验证的电源轨、PMK8550 休眠时钟、GICv3 MBI、ordered L2 suspend 与 `PianoWifiEthernet`/`PianoWifi80211` 集成；
  2. **合规与维护风险**：`ath12k` + `mac80211` 引入 GPLv2 内核代码与大型 Linux 兼容垫片，与当前全原生 `BSD-2-Clause-Patent` kext 体系割裂；
  3. **调试与内存开销**：多一层 `nw_*`/`lx_*` 垫片及 12 MiB 静态 DMA 池会增加栈溢出与内存回归排查难度。

### 3. 建议路线（分阶段，不建议立即替换主线）

1. **短期（当前阶段，保留 `PianoWifi` 为默认主线）**：继续以**干净室移植**方式吸收 `erhai`、`lenzhang/xiaomipad8pro`、`UniXNU/Ath12kWifi` 的高价值小补丁（如本轮已合入的 5 GHz 选网/弱链刷新、HE 80 MHz 保留、4096-QAM MCS 钳位、禁用 11d offload + 被动国家码学习、PTK+GTK 密钥 ACK 门控）。
2. **中期（可选实验分支，不进默认 KC）**：若后续决定推进 **AWDL/AirDrop** 或 **Wi-Fi 7 MLO/6 GHz**，优先评估能否以独立实验 kext/隔离工作区验证 `Ath12kWifi` 的 ROC/多 VDEV 行为，或仅将其协议经验干净室回植到 `PianoWifi`（需以实机吞吐/休眠/回归矩阵为准入条件）。
3. **长期切换门槛**：仅当 `PianoWifi` 在 Wi-Fi 7 MLO/AWDL 上的工程成本显著高于维护 `ath12k` 垫片，且实验分支在 `muyu` 实机通过连续休眠唤醒、GICv3 MBI、吞吐与内存压测后，才考虑将默认驱动切换至 `Ath12kWifi`。
