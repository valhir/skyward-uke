<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 驱动目录布局

驱动按硬件适用范围分层，板级实现与可被其他驱动调用的服务接口可能分处不同目录。

- [`board/muyu/`](../../drivers/board/muyu/)：绑定小米平板 7 Pro 板级硬件的驱动实现与配置，例如音频、触控、按键和背光。
- [`soc/`](../../drivers/soc/)：SoC 或子系统级驱动，例如 Wi-Fi、蓝牙、GPU、UFS、USB、电源和显示服务。
- [`common/`](../../drivers/common/)：跨设备或跨子系统复用的队列、策略、内存块、平台和通信基础代码。

部分显示服务客户端接口位于 [`soc/display/`](../../drivers/soc/display/)，由板级或其他 SoC 驱动调用。例如 `PianoBacklightClient.h` 与 `PianoTouchClient.h` 是服务查找和调用接口；实现仍位于对应驱动包中。这种分层是接口与实现的边界，不代表重复驱动。

测试通常与实现放在同一子树的 `tests/` 目录。已提供的统一主机运行入口见 [`tools/README.md`](../tools/README.md)；目录存在测试源不代表它有独立运行器或已经通过。

## 子系统索引

- [`board/muyu/audio/`](board/muyu/audio/README.md)：板级音频前端、功放、采集与 Reach 音频路径。
- [`board/muyu/backlight/`](board/muyu/backlight/README.md)、[`board/muyu/input/`](board/muyu/input/README.md)、[`board/muyu/touch/`](board/muyu/touch/README.md)：板级背光、按键与触控。
- [`common/`](common/README.md)：跨驱动基础组件索引，包括块 I/O、密码、日志、网络、平台适配、策略、RAM block 与 SMMU；策略详见 [`common/policy/`](common/policy/README.md)。
- [`soc/adsp/`](soc/adsp/README.md)：`MuyuAdspCore` ADSP 固件加载、IPCC、SMEM/SMP2P、QMP/RPMh 与 GLINK 核心服务。
- [`soc/bluetooth/`](soc/bluetooth/README.md)、[`soc/power/`](soc/power/README.md)、[`soc/usb/host/`](soc/usb/host/README.md)、[`soc/wifi/`](soc/wifi/README.md)：SoC 无线、电源和 USB Host 驱动索引。
- [`soc/display/`](soc/display/README.md)：显示服务接口、DPU 和 GOP 实现及配置路径说明。
- [`soc/thermal/`](soc/thermal/README.md)：`MuyuThermal` 独立 TSENS 只读监测、CPU EPSS 策略接口与总线/电源协调。
- [`soc/ufs/`](soc/ufs/README.md)：UFS 驱动及 root-window、队列、电源和传输策略。
- [`soc/video/PianoVideo/`](soc/video/PianoVideo/README.md)：Iris 3.0 2-pipe 视频硬解与 VideoToolbox 虚拟化驱动。

### DWC3 主机与设备角色

`drivers/soc/usb/host/PianoDwc3/` 包含独立链接的设备模式 kext 及 gadget、控制器交接契约。只有在 `piano-usb-handoff=1` 且设备服务确认控制器已停机并让出后，`PianoUsbHost` 才能借用控制器。借用期间两侧共用固定的 stream `0x40` S1 域。离线 gadget 与交接测试位于 `drivers/soc/usb/host/PianoDwc3/tests/run-host-tests.sh`。在完成独立的实机设备模式与角色切换验证前，此集成仅有主机侧构建和单元测试覆盖。

## 来源与许可记录

新增或导入驱动代码时，在组件目录保留适用的 `LICENSE`、`NOTICE` 和上游要求的许可文件。对有明确上游来源的代码，使用现有来源记录（`UPSTREAM`、`PROVENANCE.md` 或 `ORIGIN.toml`）注明来源仓库、固定版本或提交、导入路径及本地修改；不同文件格式可因上游要求保留。第三方单文件或构建描述的许可信息可继续使用相邻的 `.license` 文件。自研代码遵循仓库 SPDX 标记约定；不要用仓库级说明替代源文件或上游许可证。
