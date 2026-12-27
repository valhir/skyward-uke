<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 文档索引

仅保留面向使用与构建的核心手册；历史调试记录、审计草稿与内部笔记已移出工作树（可在 Git 历史中检索）。

- [项目首页](../README.md)
- [架构总览](ARCHITECTURE.md)：L0/L1/L2 分层归属、活跃 Profile、图形双栈与历史命名前缀
- [图形栈总览](GRAPHICS.md)：TurnipMetal（默认）与 NativeMetal V2（回退/对照）
- [本机构建](BUILDING.md)：离线计划、环境依赖与构建命令
- [纯 RAM 验证](INSTALL.md)：临时纯 RAM 引导与回退步骤
- [引导链架构](BOOT-CHAIN.md)：UEFI、Stage 0 邮箱与 `macos_nvram` 启动保护
- [启动参数与预算](boot-args.md)：常用 boot-args、`mixed16k` 预算与长度上限
- [已知问题](known-issues.md)：当前已知限制与待核实硬件项
- [移植证据台账](../porting.toml)：各子系统证据等级与来源
