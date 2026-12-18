<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# xiaomipad7pro-macos

在小米平板 7 Pro（`muyu`，Qualcomm SM8635 / Snapdragon 8s Gen 3，Adreno 735）上原生运行 macOS 的研究与移植项目。

仓库包含驱动源码、XNU 与用户态补丁、板级配置和验证文档。项目仍在开发中，功能状态按子系统分别记录；主机测试通过不代表已在设备上验证。

> 仓库不包含或分发 Apple 系统文件、原厂固件、本机身份数据或校准数据。

## 当前进度

状态严格分层记录，避免将主机编译/单测通过误读为硬件验收：

- **已写代码**：源码已合入 `main`，尚未建立完整主机回归或实机验收。
- **主机单测通过（ASan/UBSan）**：通过 [`tools/test-host.sh`](tools/test-host.sh) 严格编译与 ASan/UBSan 检查，**不代表硬件验收**。
- **纯 RAM 实机验证**：仅通过 `fastboot boot` + `data-persist=0` 易失性 RAM 启动在 `117cdd7a` 观察到实机行为（未刷写持久分区）。
- **已装盘验证**：在 `macos_esp` / `macos_root` / `macos_data` 持久分区或可复现装盘流水线中验收（当前全线尚未进入该阶段）。
- **待验证**：目标能力尚未实现或尚缺主机/实机对照证据。

| 子系统 | 代码与默认值 | 主机单测（ASan/UBSan） | 纯 RAM 实机验证 | 已装盘验证 | 待验证 |
| --- | --- | --- | --- | --- | --- |
| 基础平台与存储（`ARMPlatformStandIn` / `NativeUfs` / `NativeRamBlock` / `SoftwareAES` / `PianoNullEthernet`） | 已写代码；`NATIVE_UFS_SM8635=1` 默认开启 | 通过（`ufs` / `ramblock` / `platform`） | 已验证（UFS 4.0 GPT 与 31 受保护分区边界、VolatilePool） | 未验收 | 持久根分区装盘流水线 |
| 内存预算与引导（`tools/build` / `boot-build-kc.py` / `board.toml`） | 已写代码；`vm_compression_limit=655360`（2.5 GiB @ 4K）+ `kern.maxvnodes=32768` 默认开启 | 通过（`boot_args_test.py`、`identity.c`） | 待验证（新参数 `vm_stat` / 长稳对比） | 未验收 | 纯 RAM 桌面与 4K 视频下 `vm_stat` 实测 |
| 显示与 DPU（`NativeGopDisplay` / `PianoDpu`） | 已写代码；`piano-dpu=2`、`ubwc=2`、`cursor=1` 默认开启（`tools/build` seeded 默认附 `flip=4`）；`DpuSlices` 默认关闭 | 通过（`gop_host`、`gop_shot_host`、`muyu_dpu_host`） | 已验证 B1b（240 s、`3,163` 次 100% UBWC4 零拷贝翻转 + 硬件光标） | 未验收 | 15 分钟桌面长稳；`DpuSlices`（DPU 10.x `CTL_LAYER_ACTIVE` 与 SM8635 DSI 复位时钟核对） |
| Adreno 735 / Metal（`MuyuGpu` + `NativeMetal V2`） | 已写代码；`sheng-gpu-power=9`、`NativeAdrenoMetalV2`、`gl=1` 默认开启 | 通过（`gpu/include`、`gpu/macos`） | 已验证（240 s 冒烟 + HFI 冷启动修复） | 未验收 | `desktop`（TestUFO / Chrome / Safari WebGPU / WebGL2 / VS Code）与 15 分钟长稳 |
| 温控与调频（`MuyuThermal`） | 已写代码；独立 kext，`muyu-thermal-off=0` 默认采温，调频/总线/unproxy/停机默认 `0` | 通过（`thermal` 3 组测试） | 部分验证（模式 0/9 35 路 TSENS + 3 域 EPSS 读回 + unproxy `kr=0`） | 未验收 | 同条件 `thermal-0` vs `thermal-9`、Park/唤醒、AC 往返、钳位与逐项转正 |
| 视频硬解（`PianoVideo`） | 已写代码；`piano-video=6`、`vt=1`、`hevc10=1`、`av110=1` 默认开启，`vp9=0` 默认关闭 | 通过（12 项视频测试） | 已验证 L1–L6、4K60/VT-RAM 与 AV1 4K | 未验收 | `video-vt-live` 多会话调度 / AV1 Main10 `P010` / IOSurface 零泄漏，`video-vt-vp9`（`vp9=1`） |
| Wi-Fi（`PianoWifi` / `PianoWifiEthernet`） | 已写代码；`piano-wifi=8`、`en0=1`、`iovaEnabled` (level ≥ 5) 默认开启 | 通过（14 组测试 + supplicant 自测） | 已验证 Boot 86g（WPA2 / DHCP / 公网 / HE 80 MHz 1201 Mbps） | 未验收 | Boot 87 PMF/IGTK 加固与 Boot 88 WPA3-SAE（`wifi-boot87-88.img`）、`awdl0` |
| 蓝牙（`Sm8750Bluetooth`） | 已写代码；`sm8750-bt=5` 默认开启 | 通过（9 项蓝牙测试） | 已验证（BLE / A2DP / HFP 宽带录音） | 未验收 | 睡眠唤醒重连与 Wi-Fi 共存 |
| ADSP / 电源 / 音频 / USB（`MuyuAdspCore` / `MuyuPower` / `MuyuAudio*` / `PianoUsbHost` / `PianoDwc3`） | 已写代码；Stage 2/3 拆分完成，`usbhost=6` / `power=2` / `audio=192` 默认开启，`piano-usb=0` | 通过（`power`、`audio`、`usb/host`、`PianoDwc3`） | 拆分前各功能与 `PianoDwc3` ACM 已验证；**拆分后待重测** | 未验收 | `split-nousb`（`piano-usbhost=0`）音频/电源回归、USB 角色切换、AW88261 IV 保护 |
| 触控 / 按键 / 背光 / 策略（`MuyuTouch` / `PianoInput` / `MuyuBacklight` / `PianoPolicy`） | 已写代码；全部默认开启 | 通过（`touch`、`input`、`backlight`、`policy`） | 已验证（60/120/240 Hz 触控、3 键、双灯调光、假息屏） | 未验收 | 接入真系统睡眠（`s2idle`） |
| 缺失子系统（真睡眠 `MuyuSleep` / 键盘套 / OSK / 传感器 / DP / 摄像头） | 未实现（仅占位头或 `sleep-disabled=1`） | — | — | 未验收 | 全部硬件适配与验证 |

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
