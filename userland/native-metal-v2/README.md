<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Native Metal v2 补丁索引

`patches/series` 定义 NativeMetal 源码树的应用顺序；`pins/native-metal-v2.lock.toml` 的 `[nativemetal].patches` 应与之逐项、同序一致。当前两处均列出 38 个补丁。

| 序号 | 范围 | 主题 |
| --- | --- | --- |
| 0001–0002 | 基础适配 | Adreno 735 / gen71100 支持与 shader 常量长度限制 |
| 0003–0011 | 启动与早期调优 | 120 Hz、WindowServer 缓冲与唤醒、遥测、GMEM / framebuffer fetch 调优 |
| 0012–0029 | 后续性能迭代 | GMEM / sysmem、clear 与 barrier、编码和 Objective-C 热路径、VSC、stall、framebuffer fetch 调优 |
| 0030–0035 | Wave 40–46 冻结收尾 | ObjC/commit/display-hold、GPU 气泡消除、UCHE/stream/PSO 缓存、温控/DAG、compact bindless、PM4 切片直出与紧凑渲染流 |
| 0036 | Wave 47-A 门禁与插桩 | 修复 `command_batch.h` C11 `<stdbool.h>` 与 ObjC 返回类型 `__unsafe_unretained` 门禁，新增 `nm_v2_ws_telemetry_enabled()` 门控的 heap 纹理分配分段计时（含 Rust/ObjC/dealloc） |
| 0037 | Wave 47-B heap 锁解耦与去重 | 将 `nm_v2_resource_alloc_in_heap` 与 `d.inner.lock()` 竞争解耦（叶锁 `heap_suballoc` + `commit` 批量 drain），内联 `heap_children` 范围并消除 UBWC4/Tiled63 重复布局计算 |
| 0038 | Wave 47-C 审查清理 | 修复死堆 `Fallback` 路径遥测双计、`drain_pending_destroys_opts` 批量回收 `heap_suballoc` 视图、清零 `native-metal-v2-ffi`（`host-mock` 15 条 + `arm64e --release` 4 条）Rust 告警与 `nm_v2_msl_cache_path` 未使用告警 |

`wave` 编号是开发迭代标签，不表示补丁可脱离该序列独立挑选。以补丁内容和实际验证记录判断效果，不从文件名推定设备验收状态。

项目背景与验证边界见 [GPU Native Metal v2 路线](../../docs/GPU-NATIVEMETAL-V2.md)。构建脚本见 [`tools/build-native-metal-v2.py`](../../tools/build-native-metal-v2.py)。
