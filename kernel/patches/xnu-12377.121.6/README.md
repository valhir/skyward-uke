<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# XNU 12377.121.6 补丁索引

`series` 是 `tools/xnu-tree` 派生树使用的主补丁顺序（当前 143 项）。应用顺序以文件为准；下表只按目录说明来源与职责。

| 目录 | 内容 | 应用方式 |
| --- | --- | --- |
| `droidvm/` | macOS 目标适配、启动诊断、VM 与系统调用兼容补丁 | 由 `series` 按序应用 |
| `veil/` | VM 客体 TLB、电源关闭与地址空间补丁 | 由 `series` 按序应用 |
| `sm8750/` | SM8750 平台补丁及 macOS 27.3 兼容补丁 | 由 `series` 按序应用；目录名保留来源历史，muyu 适配另见 `local/muyu-*` |
| `local/` | 本项目内存映射、启动/诊断、休眠电源与 SM8635 专项修改 | 由 `series` 按序应用 |
| `platform/` | XNU 基础平台差异：SPI 计数、Cliffs 架构 IRQ 与 ADT 选项 | **不在 `series` 中**；由 `tools/build-support/kernel.py` 构建阶段单独应用 |

修改 `series` 时确认每个列出的文件存在。修改 `platform/` 时同步检查 `tools/build-support/kernel.py` 与 `tools/build` 的应用和缓存键逻辑，不能把这些补丁误判为未使用文件。版本及上游锁定见 [kernel.lock.toml](../../../pins/kernel.lock.toml)，XNU 树操作说明见 [kernel README](../../README.md)。
