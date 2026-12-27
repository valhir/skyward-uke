<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Wi-Fi 离线工具

Wi-Fi 专项分析脚本按用途分组。命令从仓库根目录运行；涉及原厂固件或实机日志的脚本会从仓库外的 `../muyu-private-dump/` 读取输入。

- [`boot/`](../../../tools/wifi/boot/)：Boot 矩阵、逐轮构建对照和日志审计。
- [`firmware/`](../../../tools/wifi/firmware/)：Q6 固件布局、FWLOG、athdiag、崩溃转储和初始化审计。
- [`rxdma/`](../../../tools/wifi/rxdma/)：RXDMA、SRNG、DMAC、UMAC/WBM、QMI/WMI 路径交叉核对。
- [`qwz/`](../../../tools/wifi/qwz/)：OpenBSD QWZ 对照工具及其主机模拟 C++ 适配层。

先运行脚本的 `--help`，并阅读对应的 [Wi-Fi 流程记录](../../archive/wifi/WIFI-MUYU-FLOW.md) 或 [RXDMA 文档索引](../../archive/wifi/WIFI-QWZ-RXDMA.md)。主机静态分析不等于设备验证；输出、固件和原始日志应保存在仓库外。

所有分析脚本统一从本目录的分组子目录直接调用。
