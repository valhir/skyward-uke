<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# xiaomipad7pro-macos

在小米平板 7 Pro（`muyu`，Qualcomm SM8635 / Snapdragon 8s Gen 3，Adreno 735）上原生运行 macOS 的研究与移植项目。

仓库包含驱动源码、XNU 与用户态补丁、板级配置和验证文档。项目仍在开发中，功能状态按子系统分别记录；主机测试通过不代表已在设备上验证。

> 仓库不包含或分发 Apple 系统文件、原厂固件、本机身份数据或校准数据。

## 当前进度

[台账](porting.toml) 按五级记录证据。planned 表示待落实或待核实，code-written 表示已有代码，host-verified 表示已有主机侧记录，ram-verified 和 installed-verified 分别表示临时启动和持久安装验收。历史记录只适用于对应版本。星号表示旧设备观察或上游记录缺少完整的本机验收证据，详情保留在台账和 [Wi-Fi 历史](docs/wifi/wifi-history.toml)。

<!-- status:start -->
| 子系统 | 证据等级 | 下一步 |
| --- | --- | --- |
| 主机构建环境 | host-verified | 重新核对 SDK、工具链和锁文件 |
| 原厂硬件资料 | planned * | 对照实时 FDT 复核霍尔传感器和 Wi-Fi 引脚 |
| UEFI 与 DarwinBoot | code-written * | 复核内存布局与长启动参数 |
| CPU 与 GIC | code-written * | 检查八核运行与中断分发 |
| 内存管理 | code-written * | 记录桌面负载下的 vm_stat 与 vnode 上限 |
| UFS 存储 | code-written * | 检查只读路径、超时恢复和批次回调 |
| 显示输出 | code-written * | 验证光标、夜览、色彩恢复与长稳 |
| 触控 | code-written * | 验证亮灭屏恢复、DMA 与 IRQ 重装 |
| Adreno 735 与 Metal | code-written * | 验证双环恢复、调频和图形应用 |
| 温度监测 | code-written * | 只读核对传感器和电池温度来源 |
| 温控策略 | code-written * | 用合成采样验证降频和紧急停机计时 |
| 纯 RAM 引导 | code-written * | 复核易失 Data 与临时启动回退 |
| 诊断 | planned * | 复核面板诊断，保持存储写窗关闭 |
| USB 主机 | code-written * | 验证主机和设备角色切换及退出 |
| 蓝牙 | code-written * | 验证断连、重连与 Wi-Fi 共存 |
| 电源和充电 | code-written * | 核对电池布局与限充回滞 |
| 音频 | host-verified | 复测双工播放、录音和停机释放 |
| 物理按键 | code-written * | 对比短按、长按和策略退出 |
| 背光 | code-written * | 验证双灯调光与音频并发 |
| 电源策略 | code-written * | 验证回调撤销和按键唤醒 |
| 视频编解码 | code-written * | 验证并发会话和失败后重开 |
| DPU 模式切换 | host-verified | 核对 DPU 10.x 图层掩码和带宽 |
| Wi-Fi | code-written | 复核 PMF、IGTK 和 WPA3-SAE |
| CPU 空闲态 | code-written | 核对 PSCI 状态、延迟限制和 LLCC |
| MuyuAdspCore | code-written | 验证重试、退出与音频和电源并发 |
<!-- status:end -->

详细操作、验证条件和限制可能随开发变化，请优先查阅专项文档。[Wi-Fi 操作与交接](docs/wifi/README.md) 是 Wi-Fi 当前交接入口。

## 文档导航

- [构建](docs/BUILDING.md) · [仅限纯 RAM 验证](docs/INSTALL.md) · [启动参数](docs/boot-args.md) · [已知问题](docs/known-issues.md)
- [变更记录](CHANGELOG.md) · [贡献指南](CONTRIBUTING.md) · [安全报告](SECURITY.md) · [许可证](LICENSE) · [组件来源](NOTICE)

- [完整文档索引](docs/README.md) · [驱动目录说明](drivers/README.md) · [工具索引](tools/README.md)

- [Wi-Fi 操作与交接](docs/wifi/README.md)：历史设备记录及待测项、离线验证、构建交付物和后续步骤。
- [Wi-Fi 驱动流程核查](docs/wifi/WIFI-MUYU-FLOW.md)：驱动与固件流程分析及验证边界。
- [Adreno 735 原生 Metal 路线](docs/GPU-NATIVEMETAL-V2.md)：GPU 驱动和用户态补丁开发记录。
- [Phase 0 调研与早期路线图（归档）](docs/archive/RESEARCH-PHASE0.md)：硬件差异、上游参考与项目早期规划；部分阶段描述已过时。
- [移植证据台账](porting.toml)：子系统硬件事实、来源与验证等级。
- [板级配置](boards/muyu/board.toml)：`muyu` 板级参数来源。

## 驱动文档

- [Wi-Fi](drivers/soc/wifi/PianoWifi/README.md) · [蓝牙](drivers/soc/bluetooth/README.md) · [电源与电池](drivers/soc/power/README.md) · [温控 (MuyuThermal)](drivers/soc/thermal/README.md)
- [音频](drivers/board/muyu/audio/README.md) · [触控](drivers/board/muyu/touch/README.md) · [物理按键](drivers/board/muyu/input/README.md) · [背光](drivers/board/muyu/backlight/README.md)
- [显示与 DPU](drivers/soc/display/README.md) · [USB Host / DWC3](drivers/soc/usb/host/README.md) · [ADSP (MuyuAdspCore)](drivers/soc/adsp/README.md) · [UFS (NativeUfs)](drivers/soc/ufs/README.md)
- [视频硬解 (PianoVideo)](drivers/soc/video/PianoVideo/README.md) · [电源策略 (PianoPolicy)](drivers/common/policy/README.md)

## 参考项目

同样面向 muyu 的 [yehua123-oos/UniXNU-muyu](https://github.com/yehua123-oos/UniXNU-muyu) 是独立的参考项目。这里的构建目标是 macOS 27.3，镜像、源码版本和验证结论应分别核对。

项目借鉴了 SM8750 平板的 macOS 移植工程、`muyu`/SM8635 硬件资料、SM7675 上游 macOS 桌面与 Adreno Metal 实现，以及 Project-Silicium 的板级 UEFI 工程。具体来源和使用范围请查阅 [调研报告](docs/archive/RESEARCH-PHASE0.md)。

## 开发与验证

仓库级测试入口 [`tools/test-host.sh`](tools/test-host.sh) 支持 `--list` 查看全部主机测试、`--all` 执行全套（覆盖子系统运行脚本与独立测试源）以及 `--run FILTER...` 按路径子串筛选；用法详见 [工具索引](tools/README.md#主机测试与自动化检查)。

驱动目录中的 `tests/` 和 `run-host-tests.sh` 提供部分主机侧测试。请根据对应子系统 README 运行测试并查看设备验证要求；不要把主机侧测试结果视为硬件验收。

构建前核对目标版本、补丁清单和本地修改。设备实验仅限已授权的纯 RAM 临时启动。
