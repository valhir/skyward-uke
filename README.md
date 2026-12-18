<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# xiaomipad7pro-macos

在小米平板 7 Pro（`muyu`，Qualcomm SM8635 / Snapdragon 8s Gen 3，Adreno 735）上原生运行 macOS 的研究与移植项目。

仓库包含驱动源码、XNU 与用户态补丁、板级配置和验证文档。项目仍在开发中，功能状态按子系统分别记录；主机测试通过不代表已在设备上验证。

> 仓库不包含或分发 Apple 系统文件、原厂固件、本机身份数据或校准数据。

## 当前进度

| 子系统 | 已知进展 | 状态说明 |
| --- | --- | --- |
| Wi-Fi（WCN7850） | 已完成扫描、关联、WPA2 入网、DHCP/DNS 与公网连通；Wi-Fi 6 2×2 传输有实机记录；`piano-wifi=8` / `piano-wifi-en0=1` 已默认开启 | Boot 86g 已实机验证；Boot 87 加固和 Boot 88 WPA3-SAE 交付物已离线验证，尚待设备验证 |
| 蓝牙（WCN7850） | 耳机配对、A2DP 播放、HFP 麦克风录音；`sm8750-bt=5` 已默认开启 | 已实机验证 |
| 内建音频 | 扬声器播放、双麦克风采集及全双工（`muyu-audio=192` 默认开启）；Stage 3 已拆分为 `MuyuAudioBackend` + `MuyuAudioOutput` | 拆分前已实机验证；Stage 3 拆分后已完成主机验证，待关闭 USB Host 复测 |
| 电源与充电 | 电池状态、充电管理与快充相关功能 | 已实机验证，细节见驱动文档 |
| USB、按键、背光与触控 | 多项设备交互及外设场景 | 已有实机验证，逐项状态见对应文档 |
| Adreno 735 / Metal | NativeMetal V2（补丁 `0001`–`0007`）+ OpenGL-over-Metal (`gl=1`) + UBWC4/hw-cursor `120 Hz` + 独立 `MuyuThermal` | 默认转正纯 RAM 冒烟已实机验证（240 s、`3,163` 次 100% UBWC4 零拷贝翻转、零告警/零故障）；桌面 WebGL/OpenGL 应用矩阵与 15 分钟长稳待测 |
| 视频硬解（Iris 3.0 / PianoVideo） | L1–L6/V6 实机底座打通（`piano-video=6` / `piano-video-vt=1` 默认开启）；共享 V3 多会话预算调度（最多 4 路、`13.5 Mpx` / `896 MiB`、双 4K `dsta` 直接 `-12910` 退软解）、AVC/HEVC 8K30、AV1 Main8/Main10 (`P010`) 4K60、VP9 Profile 0/2 解析及 IOSurface 零泄漏回收已接入 | 12 项主机 ASan/UBSan 回归全过；`vt-live` 与 `vt-vp9` 易失性 RAM 镜像已打包，待 `117cdd7a` 实机多会话与 VP9 验证后默认开启 VP9（当前 `piano-video-vp9=0`） |

详细操作、验证条件和限制可能随开发变化，请优先查阅专项文档。[Wi-Fi 操作与交接](docs/wifi/README.md) 是 Wi-Fi 当前交接入口。

## 文档导航

- [完整文档索引](docs/README.md) · [驱动目录说明](drivers/README.md) · [工具索引](tools/README.md)

- [Wi-Fi 操作与交接](docs/wifi/README.md)：最新设备结果、离线验证、构建交付物和后续步骤。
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

项目借鉴了 SM8750 平板的 macOS 移植工程、`muyu`/SM8635 硬件资料、SM7675 上游 macOS 桌面与 Adreno Metal 实现，以及 Project-Silicium 的板级 UEFI 工程。具体来源和使用范围请查阅 [调研报告](docs/archive/RESEARCH-PHASE0.md)。

## 开发与验证

仓库级测试入口 [`tools/test-host.sh`](tools/test-host.sh) 支持 `--list` 查看全部主机测试、`--all` 执行全套（覆盖子系统运行脚本与独立测试源）以及 `--run FILTER...` 按路径子串筛选；用法详见 [工具索引](tools/README.md#主机测试与自动化检查)。

驱动目录中的 `tests/` 和 `run-host-tests.sh` 提供部分主机侧测试。请根据对应子系统 README 运行测试并查看设备验证要求；不要把主机侧测试结果视为硬件验收。

仓库基于 `main` 单分支维护，工作区可能包含尚未提交的修改。构建、刷写或设备实验前，请先检查目标版本、补丁清单及对应交接文档。
