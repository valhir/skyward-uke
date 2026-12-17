<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Wi-Fi 离线工具

Wi-Fi 专项分析脚本按用途分组。命令从仓库根目录运行；涉及原厂固件或实机日志的脚本会从仓库外的 `../muyu-private-dump/` 读取输入。

- [`boot/`](boot/)：Boot 矩阵、逐轮构建对照和日志审计。
- [`firmware/`](firmware/)：Q6 固件布局、FWLOG、athdiag、崩溃转储和初始化审计。
- [`rxdma/`](rxdma/)：RXDMA、SRNG、DMAC、UMAC/WBM、QMI/WMI 路径交叉核对。
- [`qwz/`](qwz/)：OpenBSD QWZ 对照工具及其主机模拟 C++ 适配层。

先运行脚本的 `--help`，并阅读对应的 [Wi-Fi 流程记录](../../docs/WIFI-MUYU-FLOW.md) 或 [RXDMA 文档索引](../../docs/WIFI-QWZ-RXDMA.md)。主机静态分析不等于设备验证；输出、固件和原始日志应保存在仓库外。

旧的 `tools/wifi-*.py`、`tools/qwz-rxdma-port.cpp` 与 `tools/qwz-rxdma-shim.h` 路径保留为符号链接兼容入口。新文档和代码请使用本目录下的实际路径。
