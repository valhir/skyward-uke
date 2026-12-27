<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Common 驱动组件

`common/` 放被多个驱动复用的基础实现与契约。板级或 SoC 驱动仍拥有硬件生命周期和设备匹配；共享目录不意味着把调用方驱动合并成一个包。

| 目录 | 内容与使用边界 |
|---|---|
| [`block-io/`](../../../drivers/common/block-io/) | `BlockIOQueue.h` 提供带并发和完成派发策略的块 I/O 队列，`BlockBarrier.h` 定义有序屏障，`DiskIdentity.h` 提供磁盘身份辅助。NativeRamBlock 与 NativeUfs 共用队列/身份代码；设备具体策略仍留在各自驱动中。主机并发测试入口为 [block-io/tests/run-host-tests.sh](../../../drivers/common/block-io/tests/run-host-tests.sh)。 |
| [`crypto/`](../../../drivers/common/crypto/) | SoftwareAES 的实现、ABI 和上游来源记录；来源及许可证见 `ORIGIN.toml`、`LICENSE` 与相邻许可文件。 |
| [`include/`](../../../drivers/common/include/) | 跨驱动共享稳定契约与通信协议头文件（`Sm8750Spmi.h`、`Sm8750Firmware.h`、`Sm8750ScmLock.h`、`Sm8750MmVotes.h`、`Sm8750PowerContract.h`、`Sm8750AdspContract.h`、`Sm8750UsbcContract.h`、`PianoPerfInput.h`、`Sm8750DisplayFollow.h`、`PianoGpuQualificationDisplay.h`、`MuyuGpuUbwc.h`）。 |
| [`log/`](../../../drivers/common/log/) | `LogLine.h` 的轻量日志行格式化基础代码；当前测试源码在 `tests/`，未设独立运行器。 |
| [`network/`](../../../drivers/common/network/) | PianoNullEthernet 驱动及其上游代码；`include/` 保存随项目分发的网络内核接口声明和逐文件许可信息。 |
| [`platform/`](../../../drivers/common/platform/) | 平台服务缺失或受限时使用的 stand-in，以及只读诊断适配；测试源码在 `tests/`，未设独立运行器。 |
| [`policy/`](../../../drivers/common/policy/) | Sm8750Policy 的跨驱动电源键与交互策略；由板级输入、背光、触控服务协作，测试入口见组件 README。 |
| [`ramblock/`](../../../drivers/common/ramblock/) | NativeRamBlock 虚拟块设备及稀疏、易失、持久化覆盖层等介质策略；队列和磁盘身份复用 `block-io/`。测试源码在 `tests/`，未设独立运行器。 |
| [`smmu/`](../../../drivers/common/smmu/) | SM8750 Apps SMMU 所有权锁及 DRAM stage-1 映射辅助；由 USB、UFS、Wi-Fi 等子系统消费。测试源码在 `tests/`，未设独立运行器。 |

新增共享代码前，应确认至少两个调用方需要同一稳定契约；若代码包含单个硬件实例的匹配、启动或电源策略，应留在该驱动目录。来源和许可证按 [`drivers/README.md`](../README.md#来源与许可记录) 约定记录。
