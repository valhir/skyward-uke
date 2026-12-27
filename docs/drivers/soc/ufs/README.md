<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# NativeUfs

`NativeUfs.cpp` 是 UFS 服务和块设备实现；`NativeUfs.json` 是同目录驱动描述。`Root*.h`、`TransferPoll.h`、`UfsAsyncQueue.h`、`UfsCpuQos.h` 与 `UfsSleepClocks.h` 将 root-window 读写、诊断、发布、异步队列、CPU QoS 和睡眠时钟策略拆成可审阅的辅助单元。

该驱动复用 [`common/block-io/`](../../../../drivers/common/block-io/) 的块 I/O 队列与磁盘身份代码，并使用 [`common/smmu/`](../../common/README.md#common-驱动组件) 的 SM8750 SMMU 所有权锁。设备匹配、传输、root-window 和电源策略仍属于 UFS 本身，不移入 common。

`tests/` 当前包含异步队列（`async_queue.cpp`）、root publication（`root_publication.cpp`）和睡眠时钟（`sleep_clocks.cpp`）的独立主机测试源码，尚无目录专属运行脚本；仓库统一测试入口 `tools/test-host.sh --all`（或 `tools/test-host.sh --run ufs`）会自动发现并编译运行这三项测试。来源和许可证见源文件 SPDX 标记、`LICENSE` 与相邻 `.license` 文件。
