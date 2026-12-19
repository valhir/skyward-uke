<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 变更记录

## 0.1.0 — 2026-12-19

- 调整 SM8635 板级 SDAM 布局、CPU 空闲策略与睡眠初始化，完成离线模型整理。
- 修复显示/GOP、DPU、图形、输入、音频、温控、电源策略、无线、存储及视频路径中的并发、诊断与错误处理问题。
- 新增离线 AWDL 合约模型、主机测试和相关门禁。
- 修正 FDT 内存节点处理、Debian 提取工具和音频校准摘要生成。
- 更新内核、卷和固件缓存检查，增加引导配置、离线门禁、隔离 T1 任务及纯 RAM 引导/提交分组文档。
- 台账升级至 schema 2，按证据分级，归档 128 条 Wi-Fi 历史记录。详见 [验证边界](docs/known-issues.md)。

验证状态：

- `host-verified`：3 项。
- `code-written`：20 项。
- `planned`：2 项。
- 当前版本 `ram-verified`：0 项。
- 当前版本 `installed-verified`：0 项。
- 主机测试和离线门禁不等同于当前版本真机验收。
