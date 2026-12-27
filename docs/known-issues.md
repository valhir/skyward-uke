<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 已知问题与验证边界

## 当前限制

- **刷新率选项**：显示面板默认 **120 Hz**，支持在系统设置中切换 **60 Hz / 120 Hz**；90 Hz 存在切组失锁风险已移除，144 Hz 尚未开放（`待对照 muyu 实时 FDT/厂商模块核实`）。
- **硬件光标**：`piano-dpu-cursor` 默认 `1`（DMA0 硬件光标）；若遇跨 LM 边界 `underrun` 或花屏，可传 `piano-dpu-cursor=0` 应急退回软件光标。
- **内置双麦录音**：`Wcd9395.cpp`（`GPL-2.0-only`）已与 `MuyuAudioBackend` 解耦，当前内置双麦模拟通道暂返回不可用，待按 BSD 净室重写。
- **系统睡眠**：`s2idle` 最深层（`aosd`/`cxsd`/`ddr`）与部分唤醒源仍未收口；板级默认允许定时唤醒上限 `piano-sleep-max=86400`，常规验证建议保持屏幕常亮或先做短时休眠测试。
- **尚未带起的外设**：前后摄像头（`MuyuCamera` 仅骨架，后续走 CMIOExtension）、USB-C 外接显示 DP Alt-Mode（`PianoDp` 仅骨架未注册）、小米焦点触控笔。
- **官方底包厂商输入**：`pins/firmware.lock.toml` 的 `[unverified_vendor]` 段仅记录文件名，不伪造上游提交或 SHA-256。
- **Data 种子容量**：`tools/build-muyu-volumes.sh` 默认 `--data-mib 2048`（2 GiB），桌面日常持久化场景建议使用更大稀疏种子以免触发 `ENOSPC`。
- **旧 `/Library/GPUBundles` 残留**：旧版 `macos_data` 若残留图形插件副本会遮蔽新版本，迁移时运行 [`tools/migrations/retire-legacy-gpubundles.sh`](../tools/migrations/retire-legacy-gpubundles.sh)。
- **`boot_a` 安全边界**：未完整验证 Stage 0 链式引导 Android 与回滚路径前，切勿将纯 UEFI 镜像直接刷入原厂 `boot_a`。

## 硬件核实边界

以下 SM8635 硬件细节仍标注为 `待对照 muyu 实时 FDT/厂商模块核实`：

- 运行时 `mac-address-wifi0` 身份来源与格式（真实 MAC 严禁写入仓库或台账）
- 霍尔传感器引脚、功放与背光并发停机/恢复边界
- PSCI 空闲态、LLCC、PDC/RPMh 映射与唤醒源

## 证据口径

- 主机测试与离线门禁不等同于当前版本的真机验收。
- 各子系统证据等级以 [`porting.toml`](../porting.toml) 为准，历史 Wi-Fi 观察见 [`docs/wifi/wifi-history.toml`](wifi/wifi-history.toml)。
