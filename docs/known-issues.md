<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 已知问题与验证边界

- 旧设备记录缺少成套的源码版本、镜像摘要或 UTC 时间，不能用于当前版本验收。参见 [台账](../porting.toml) 和 [Wi-Fi 归档](wifi/wifi-history.toml)。
- Linux 卷工具锁中的 APFS 补丁已经随仓库提供并逐项锁定摘要；仍需在 Linux 构建环境针对锁定提交执行 dry-run。
- 厂商输入来自官方底包提取，但没有独立开源上游发布页。`pins/firmware.lock.toml` 的 `[unverified_vendor]` 段只记录文件名，不伪造提交或 SHA-256；其他锁项按其记录提供提交或摘要。详见 [固件锁](../pins/firmware.lock.toml)。
- 旧版 `mac-address-wifi0` 的板级占位值与 `PianoWifi::boardMac()` 内建占位值不一致，缺失身份时可能被误归类为设备自身地址。当前板级配置已与两个驱动的内建占位值对齐。运行时身份来源与格式待对照 muyu 实时 FDT/厂商模块核实。真实 MAC 不得写入仓库或台账。
- 霍尔引脚待对照 muyu 实时 FDT/厂商模块核实。功放和主背光分别使用 GPIO 44/45 与 52/53，需验证并发传输、停机和恢复。
- 系统睡眠默认禁用。PSCI 空闲状态、LLCC、唤醒源、亮灭屏和降频保护待对照 muyu 实时 FDT/厂商模块核实。温控极限分支应先使用合成数据验证。
- 需回归 DPU 模式切换和带宽、GPU 双环恢复、编解码并发、ADSP 拆分后的音频与电源、USB 角色切换以及无线共存。
- daily 配置尚无设备验收。当前仅提供 [临时 RAM 引导](INSTALL.md) 流程。
