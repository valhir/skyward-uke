<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# NativeUfs

`NativeUfs.cpp` 是 UFS 服务和块设备实现；`NativeUfs.json` 是同目录驱动描述。`Root*.h`、`TransferPoll.h`、`UfsAsyncQueue.h`、`UfsCpuQos.h` 与 `UfsSleepClocks.h` 将 root-window 读写、诊断、发布、异步队列、CPU QoS 和睡眠时钟策略拆成可审阅的辅助单元。

该驱动复用 [`common/block-io/`](../../common/block-io/) 的块 I/O 队列与磁盘身份代码，并使用 [`common/smmu/`](../../common/README.md#common-驱动组件) 的 SM8750 SMMU 所有权锁。设备匹配、传输、root-window 和电源策略仍属于 UFS 本身，不移入 common。

`tests/` 当前包含异步队列、root publication 和睡眠时钟的主机测试源码，尚无该目录专属运行器；测试是否由特定构建流程执行，以调用脚本为准。来源和许可证见源文件 SPDX 标记、`LICENSE` 与相邻 `.license` 文件。
