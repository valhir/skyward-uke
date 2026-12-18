<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# P0 收口审计

审计时间为 2026-12-18 UTC。工作区在审计前已有大量未提交驱动、工具和文档改动。本文件只记录分组建议，不代表这些改动已由本次任务提交。

## 分组建议

以 [纯 RAM 预检与分组提交清单](RAM-COMMIT-GROUPS.md) 的完整 14 组为准。审计时共 223 个候选路径，提交前仍需逐组复核。`tools/check-pins.py` 仅归入「构建系统与离线工具」组，复核镜像与 APFS 时交叉检查其校验结果。

## 安全审计结论

- 未执行 fastboot flash、erase 或 set_active。
- 本轮没有设备操作，没有提升任何 porting.toml 设备证据等级。
- pins/kernel-build.lock.toml 中已移除不适用于 muyu 的 onepluspad-2pro-mainline/erhai linux_boot 条目。后续如需要 Linux 启动输入，必须新增针对 muyu 的公开锁定来源。
- pins/firmware.lock.toml 的 unverified_vendor 条目仍缺独立上游摘要。厂商固件保留在仓库外，本地缓存哈希不能证明来源。
- APFS 三个缺失补丁已从公开上游恢复，并在 pins/image-tools.lock.toml 增加逐补丁 SHA-256。补丁仍须在 Linux 构建环境中针对锁定提交做 dry-run 验证。

## 当前源码核对

PianoDpu 当前已使用 activeMixers() 读取 SM8635 DPU 10.x 的 CTL_LAYER* 字段，voteModeBandwidth() 已包含门控和预算检查。升级计划已同步为当前源码状态。当前阻塞项为厂商固件独立来源摘要、纯 RAM 真机证据和 SM8635 硬件缺口。后者待对照 muyu 实时 FDT/厂商模块核实。
