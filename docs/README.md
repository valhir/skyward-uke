<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 文档索引

## 项目与移植状态

- [项目首页与当前概览](../README.md)
- [移植证据台账](../porting.toml)：按子系统记录硬件事实、来源和验证等级。
- [XNU 遗留补丁清理计划](archive/PATCH-CLEANUP-PLAN.md) 列出归档候选、后续依赖和硬件核实项。
- [升级与演进计划](UPGRADE-PLAN.md)：对照 `UniXNU-sheng` 与 `UniXNU-xiaomipad8pro` 的分阶段改进路线（Phase A–D）。
- [收官纯 RAM 验证清单](archive/RAM-CLOSEOUT.md)：无持久写入、无调试日志的纯 RAM 验收矩阵（温控、图形、视频与 Wi-Fi）。

## GPU / 图形

- [Adreno 735 Native Metal v2](GPU-NATIVEMETAL-V2.md)

## Wi-Fi

- [操作与交接](wifi/README.md)：当前实机结果、离线交付物和后续操作入口。
- [驱动流程核查](archive/wifi/WIFI-MUYU-FLOW.md)：上电、接收与入网流程索引。
- [Boot 与复测历史](archive/wifi/WIFI-MUYU-FLOW-HISTORY.md)：Boot 55–88 等历史实验记录。
- [QWZ 研究记录](archive/wifi/WIFI-QWZ.md)
- [QWZ RXDMA 主索引](archive/wifi/WIFI-QWZ-RXDMA.md)：保留原章节锚点，正文拆为 [第 1–20 节](archive/wifi/WIFI-QWZ-RXDMA-01-20.md)、[第 21–38 节](archive/wifi/WIFI-QWZ-RXDMA-21-38.md)、[第 39–60 节](archive/wifi/WIFI-QWZ-RXDMA-39-60.md)、[第 61–83 节](archive/wifi/WIFI-QWZ-RXDMA-61-83.md)。

## 子系统驱动文档

[驱动重构计划](DRIVER-REFACTOR-PLAN.md) 记录六个驱动的拆分顺序、内部命名迁移、测试与回滚方案。

[驱动目录布局说明](drivers/README.md) 介绍板级实现、SoC 服务和公共组件的职责边界。驱动实现、启动参数和测试说明放在各组件目录的 README 中：

- [Wi-Fi](drivers/soc/wifi/PianoWifi/README.md)
- [蓝牙](drivers/soc/bluetooth/README.md)
- [电源](drivers/soc/power/README.md)
- [温控（MuyuThermal）](drivers/soc/thermal/README.md)
- [显示与 DPU](drivers/soc/display/README.md)
- [视频硬解（PianoVideo）](drivers/soc/video/PianoVideo/README.md)
- [USB Host / DWC3](drivers/soc/usb/host/README.md)
- [ADSP（MuyuAdspCore）](drivers/soc/adsp/README.md)
- [UFS（NativeUfs）](drivers/soc/ufs/README.md)
- [电源策略（Sm8750Policy）](drivers/common/policy/README.md)
- [用户态组件文档索引](userland/README.md)
- [历史归档文档](archive/)（波次日记、旧 Wi-Fi 调试流水、历史性能 JSON）
- [音频](drivers/board/muyu/audio/README.md)
- [触控](drivers/board/muyu/touch/README.md)
- [背光](drivers/board/muyu/backlight/README.md)
- [按键](drivers/board/muyu/input/README.md)
