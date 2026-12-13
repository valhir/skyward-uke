<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# xiaomipad7pro-macos

> **接手 Wi-Fi 任务请先读 [WCN7850 操作与交接 README](README-WIFI.md)。** 下方 Phase 0 路线图保留了项目早期规划。Wi-Fi 的实机进度、离线验证和下一步以交接文档及 [驱动流程核查](docs/WIFI-MUYU-FLOW.md) 为准。

在 **小米平板 7 Pro（代号 `muyu`，Qualcomm SM8635 / 骁龙 8s Gen 3，Adreno 735，12 GB + 256 GB UFS 4.0）** 上原生运行 macOS 的研究与移植仓库。

> **当前阶段：Phase 0 调研与基线建立**（目标：**Phase 1 MVP 先跑通进入 macOS 桌面**）。
> 本仓库仅保存研究文档、源码、配置与补丁，**不包含也不分发**任何 Apple 系统文件、原厂固件或本机身份/校准数据。

## 核心文档

- [Phase 0 技术调研报告与 MVP 路线图](docs/RESEARCH-PHASE0.md)：上游生态地图、SM8750 vs SM8635 vs SM7675 硬件对照表、双路线架构评估、安全红线、本机编译环境体检与实机采样清单。
- [移植证据台账](porting.toml)：按子系统记录每个硬件事实的来源、验证状态（`unknown` / `upstream-verified` / `host-verified` / `device-verified`）与下一步动作。

## 核心参考源（双源融合）

| 角色 | 参考仓库 | 取用内容 |
| --- | --- | --- |
| 工程骨架与 macOS 27.3 系统层 | 本地 `/Users/yujiale/onepluspad-2pro-macos` (`erhai`, SM8750) | 五平面分层、`board.toml` 契约、macOS 27.3 XNU 通用补丁、APFS 系统卷零修改叠加、安全安装/回退思路 |
| `muyu` 同机底层硬件事实 | `yehua123-oos/UniXNU-muyu` / `bozibz/UniXNU-muyu-17-build` | SM8635 (`cliffs`) 硬件验证表（UFS `0x177000`、触控 `0xa90000`、GPU MMIO/GMU、TSENS 温控、刷机避坑手册） |
| 同芯片族 macOS 桌面参考 | `iOSNJBrepo/macOS-uke` (`uke`, SM7675) | 已跑通完整 macOS 26.5 Finder 桌面 + Adreno 732 (`gen71100`) Metal + NT36532 触控 |
| 板级 UEFI 基础 | `Project-Silicium/Mu-Silicium` (`muyuPkg` / `PalawanPkg`) | SM8635 `MemoryMapLib`、3200×2136 GOP、`muyu.dsc` / `muyu.fdf` |

## 阶段里程碑

1. **Phase 0（当前）**：完成生态与硬件差量调研、配齐主机环境、**在不动任何分区的前提下**采集本机完整备份与硬件快照（live DTB、GPT、面板型号、原厂固件）。
2. **Phase 1（MVP 进桌面）**：确定路线（macOS 27.3 极简 7 模块骨架 vs macOS 26.5 `uke` 改配）→ 打通 UEFI + XNU EL1 8 核 + `NativeUfs` + GOP 显示 + Novatek 触控 → 实机进入 Finder 桌面。
3. **Phase 2（图形加速与温控安全）**：基于 `Allenwdk/NativeAdreno` (`0x43030b00` / `gen71100`) + `macOS-uke` 适配 Adreno 735 Metal 加速，并落地 TSENS 温度监控与基础降频保护。
4. **Phase 3（外设与持久化）**：USB 网络/外设、WCN7850 Wi‑Fi/BT、电池/充电、音频、小米键盘盖、独立分区与多系统启动菜单。
