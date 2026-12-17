<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Native Metal v2 补丁索引

`patches/series` 定义 NativeMetal 源码树的应用顺序；`pins/native-metal-v2.lock.toml` 的 `[nativemetal].patches` 应与之逐项、同序一致。当前两处均列出 42 个补丁。

| 序号 | 范围 | 主题 |
| --- | --- | --- |
| 0001–0002 | 基础适配 | Adreno 735 / gen71100 支持与 shader 常量长度限制 |
| 0003–0011 | 启动与早期调优 | 120 Hz、WindowServer 缓冲与唤醒、遥测、GMEM / framebuffer fetch 调优 |
| 0012–0029 | 后续性能迭代 | GMEM / sysmem、clear 与 barrier、编码和 Objective-C 热路径、VSC、stall、framebuffer fetch 调优 |
| 0030–0035 | Wave 40–46 冻结收尾 | ObjC/commit/display-hold、GPU 气泡消除、UCHE/stream/PSO 缓存、温控/DAG、compact bindless、PM4 切片直出与紧凑渲染流 |
| 0036 | Wave 47-A 门禁与插桩 | 修复 `command_batch.h` C11 `<stdbool.h>` 与 ObjC 返回类型 `__unsafe_unretained` 门禁，新增 `nm_v2_ws_telemetry_enabled()` 门控的 heap 纹理分配分段计时（含 Rust/ObjC/dealloc） |
| 0037 | Wave 47-B heap 锁解耦与去重 | 将 `nm_v2_resource_alloc_in_heap` 与 `d.inner.lock()` 竞争解耦（叶锁 `heap_suballoc` + `commit` 批量 drain），内联 `heap_children` 范围并消除 UBWC4/Tiled63 重复布局计算 |
| 0038 | Wave 47-C 审查清理 | 修复死堆 `Fallback` 路径遥测双计、`drain_pending_destroys_opts` 批量回收 `heap_suballoc` 视图、清零 `native-metal-v2-ffi`（`host-mock` 15 条 + `arm64e --release` 4 条）Rust 告警与 `nm_v2_msl_cache_path` 未使用告警 |
| 0039 | Wave 50 AIR/3D/缓存 | 图形 `max_const_frag=480` + link 溢流 `NM_AIR_FLAG_SAFE_CONSTLEN`（256 vec4）克隆重试、`NM_AIR_CACHE_FSYNC=1` opt-in 落盘同步、版本号升级至 `v36-...-c480`，及 A735 多瓦片瞬态深度 + 线性 `LOAD` 保持 HW VSC GMEM（`vsc_max_draws_limit()` / `post_has_transient_depth`） |
| 0040 | Wave 51 编码热路径拍平 | 复用 `DagScratch.items` / `PrepareScratch.{coalesce_target_ranges,gmem_checks,resolve_descs}`、单 pass 跳过 SYSMEM 合并扫描；新增 `nm_v2_batch_replay_and_commit_with_seeds` 合一尾批 replay 与 commit 锁/FFI 边界；渲染热路径参数 `__unsafe_unretained` 标注（零返回值限定符） |
| 0041 | Wave 52 `p1`/ObjC 热路径拍平 | Rust `metal-plan` 新增 `MetaLookupCache` 跨 DAG/DS 预扫/Pass 2 复用查找、DAG `DagKeySummary` + `dag_lists_collide_fast` O(1) 不相交拒绝与 `max_level==0` 单次 Kahn 短路、A732 `0-draw` Clear+Store `r3d_clear` 提前 SYSMEM 旁路；ObjC 新增严格单色 1x 无 D/S 无 resolve 快速路径（直出 `BEGIN_PASS_1C` 且避免 1.5 KiB 栈结构体零初始化）与 `0-draw` `endEncoding` 快速清理、`setBytes` 4 项 MRU 去重缓存、`setFragmentTexture` 反射掩码脏标记过滤，以及 `_flushDrawStateAndCommitDraw:` 紧凑流直读 `drawTail` |
| 0042 | Wave 53 heap 缓存/叶锁、`0-draw` 快速路径与 `p3` 根去重 | ObjC `NMV2Heap` 新增 8 项 `_layoutCache` 缓存 1x 单 mip 单 slice 色彩纹理布局、单次读取 `desc.*` 属性并预填 `NMV2Texture` POD 缓存（保留 `[desc copy]` 且跳过 `!hasMip` 的 `mipLayout` 零初始化/拷贝）；Rust `create_heap_subresource_prevalidated` 消除直接堆子分配的重复 `resources.get` 查找、`nm_v2_resource_alloc_in_heap` 优先走叶锁 `heap_suballoc` 快速路径（严格保留 UBWC `!has_heap_overlap` 与 `d.inner -> d.heap_suballoc` 锁序）、`batch_builder` Pass 5 新增 `0-draw` 单色 `Clear+Store` 快速路径（`fast_zero_draw_clear`），以及提交 Phase 3 按 `root_tok.id` 对 `view_cache_scratch` 合并去重 |

`wave` 编号是开发迭代标签，不表示补丁可脱离该序列独立挑选。以补丁内容和实际验证记录判断效果，不从文件名推定设备验收状态。

项目背景与验证边界见 [GPU Native Metal v2 路线](../../docs/GPU-NATIVEMETAL-V2.md)。构建脚本见 [`tools/build-native-metal-v2.py`](../../tools/build-native-metal-v2.py)。
