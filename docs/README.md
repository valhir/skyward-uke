<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 文档索引

## 核心手册

- [项目首页与当前概览](../README.md)
- [架构总览](ARCHITECTURE.md)：L0/L1/L2 分层归属、图形双栈与历史命名前缀说明
- [图形栈总览](GRAPHICS.md)：TurnipMetal（默认）与 NativeMetal V2（回退/对照）
- [本机构建](BUILDING.md) · [纯 RAM 验证](INSTALL.md)
- [引导链架构](BOOT-CHAIN.md) · [启动参数与预算](boot-args.md)
- [已知问题与验证边界](known-issues.md)
- [移植证据台账](../porting.toml)：按子系统记录硬件事实、来源和验证等级

## 规划与专项文档（`docs/plans/`）

- [Adreno 735 Native Metal v2](plans/GPU-NATIVEMETAL-V2.md)
- [升级与演进计划](plans/UPGRADE-PLAN.md)：对照 `UniXNU-sheng` 与 `UniXNU-xiaomipad8pro` 的分阶段改进路线（Phase A–D）
- [驱动重构计划](plans/DRIVER-REFACTOR-PLAN.md)：六个驱动的拆分顺序、内部命名迁移、测试与回滚方案
- [上游同步总览](plans/UPSTREAM-SYNC.md) · [外设路线图](plans/PERIPHERALS-ROADMAP.md) · [产品化闭环规范](plans/PRODUCTIZATION-PLAN.md)
- [MuyuCore 配置](plans/MUYUCORE.md) · [动态内存表方案](plans/MUYU-DYNAMIC-MEMORY.md) · [Project Overlay 方案](plans/PROJECT-OVERLAY-PLAN.md)
- [持久化安全契约](plans/PERSIST-SAFETY-CONTRACT.md) · [功耗基线](plans/POWER-BASELINE.md) · [P2 功耗配置](plans/P2-POWER-PROFILE-PLAN.md)
- [AWDL / AirDrop 计划](plans/AWDL-AIRDROP-PLAN.md) · [USB-NCM 实验链路](plans/USB-NCM-LAB.md) · [disabled-jobs 与生态评估](plans/DISABLED-JOBS-AND-ECOSYSTEM-PLAN.md) · [下一轮构建清单](plans/NEXT-BUILD-CHECKLIST.md)

## Wi-Fi

- [操作与交接](wifi/README.md)：当前实机结果、离线交付物和后续操作入口
- [驱动流程核查](archive/wifi/WIFI-MUYU-FLOW.md)：上电、接收与入网流程索引
- [Boot 与复测历史](archive/wifi/WIFI-MUYU-FLOW-HISTORY.md)：Boot 55–88 等历史实验记录
- [QWZ 研究记录](archive/wifi/WIFI-QWZ.md)
- [QWZ RXDMA 主索引](archive/wifi/WIFI-QWZ-RXDMA.md)：正文拆为 [第 1–20 节](archive/wifi/WIFI-QWZ-RXDMA-01-20.md)、[第 21–38 节](archive/wifi/WIFI-QWZ-RXDMA-21-38.md)、[第 39–60 节](archive/wifi/WIFI-QWZ-RXDMA-39-60.md)、[第 61–83 节](archive/wifi/WIFI-QWZ-RXDMA-61-83.md)

## 子系统驱动与用户态

[驱动目录布局说明](drivers/README.md) 介绍板级实现、SoC 服务和公共组件的职责边界：

- [Wi-Fi](drivers/soc/wifi/PianoWifi/README.md) · [蓝牙](drivers/soc/bluetooth/README.md) · [显示与 DPU](drivers/soc/display/README.md) · [视频硬解（PianoVideo）](drivers/soc/video/PianoVideo/README.md)
- [电源](drivers/soc/power/README.md) · [温控（MuyuThermal）](drivers/soc/thermal/README.md) · [USB Host / DWC3](drivers/soc/usb/host/README.md)
- [ADSP（MuyuAdspCore）](drivers/soc/adsp/README.md) · [UFS（NativeUfs）](drivers/soc/ufs/README.md) · [电源策略（Sm8750Policy）](drivers/common/policy/README.md)
- [音频](drivers/board/muyu/audio/README.md) · [触控](drivers/board/muyu/touch/README.md) · [背光](drivers/board/muyu/backlight/README.md) · [按键](drivers/board/muyu/input/README.md)
- [用户态组件文档索引](userland/README.md) · [内核补丁清单](kernel/README.md) · [工具文档](tools/README.md)

## 归档（`docs/archive/`）

- [历史归档文档](archive/)（波次日记、旧 Wi-Fi 调试流水、历史性能 JSON、[设计草稿 ideas](archive/ideas/INDEX.md)）
- [XNU 遗留补丁清理计划](archive/PATCH-CLEANUP-PLAN.md)
- [收官纯 RAM 验证清单](archive/RAM-CLOSEOUT.md)
