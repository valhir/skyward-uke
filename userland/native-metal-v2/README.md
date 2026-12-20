<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Native Metal v2 补丁索引

基于上游 `UniXNU/NativeMetal` (`9ab2d5afa41a32601cbdb9a6d870a22409c403e9`，含 PR #74 + PR #75，已自带 `ca-triple-buffer=1` / `ca-free-wakeup=1` / `finishExternalUpdate:` WindowServer PRI 79R 异步 offload / `<32K px` `TILE6_3` 小纹理 / `heap_root_idle` 快速路径 / lazy UBWC4 / AIR v115)。

`patches/series` 定义应用顺序；`pins/native-metal-v2.lock.toml` 的 `[nativemetal].patches` 与之逐项、同序一致。当前两处均列出 17 个补丁（注：`0009`–`0016` 回移自 `PR #84` `2c77683`，`0017` 收窄 `WindowServer` `finishExternalUpdate` 排空水线；`0009`–`0017` 均**未重种入平板 / 未实机验证**）：

| 序号 | 文件 | 主题 | 状态 |
| --- | --- | --- | --- |
| 0001 | `0001-adreno735-gen71100-support.patch` | Adreno 735 (`0x43030b00` / Mesa FD735) 1.5 MiB GMEM、`0x17a000` / `0xc0000` CCU、`gen7_11_0` magic regs、`has_early_preamble=false`、A735 多瓦片降级与设备标识 | 基线 |
| 0002 | `0002-a735-adaptive-constlen-and-air-cache-fsync.patch` | 图形 `max_const_geom=256`、`max_const_frag=480` + VS/FS 超限 `NM_AIR_FLAG_SAFE_CONSTLEN` 重试（`-c480` 缓存版本号）与 `NM_AIR_CACHE_FSYNC=1` opt-in 落盘同步 | 基线 |
| 0003 | `0003-a735-ws-telemetry-and-build-parity.patch` | `ca-metal-stats=1` WindowServer DBGC (`MuyuGpu` `0x4148` selector 9) 轻量遥测桥、`NM_V2_HOST_TEST` mock-backend 对 `v229` 纯 GPU 线性拷贝的条件门控，以及移除未定义 `ir3_nir_cap_icache_loop_unroll` 调用以匹配 pin 定 Mesa `85fda3b36405` | 基线 |
| 0004 | `0004-muyu-ubwc4-scanout-support.patch` | Xiaomi Pad 7 Pro `3200x2136` CSOT O81 显示面板 UBWC4 尺寸匹配与原地 `"UBWI"` 20B 物理地址元数据注册（含 `backend-xnu-adreno` 编码与 `mock` 测试） | 基线 |
| 0005 | `0005-a735-unlock-gmem-vsc-msaa-ubwc.patch` | 解锁 A735 HW-VSC（`max_draws=4096`）、GMEM 保留（删 `a732_3d_multitile_demote` 等）、原生 MSAA、`tiled63_mips`、`small_cs_tile63`、`load_shader_consts_via_preamble=true`（保留 `has_early_preamble=false`）、`recommendedMaxWorkingSetSize` `min(phys*3/8, 2560 MiB)`、HiDPI WindowServer UBWC4（`<= 60 MiB`、`640..4352 x 480..2944`）、4 KiB `kern.bootargs` 缓冲修复、`0x41470001`/`0x414700ee`/`0x414700ef` WindowServer 发现诊断 marker 及 `_binningVariant` clone 修复 | 基线 |
| 0006 | `0006-muyu-ubwc-sysctl-machdep.patch` | 将 UBWC4 模式查询切换至可变 `machdep.opd2404_dpu_ubwc_scanout` sysctl（保留 `hw.opd2404_dpu_ubwc_scanout` 回退），配合内核 `NativeGopDisplay` 避免注册只读 `__DATA_CONST` `_sysctl__hw_children` 触发静态区写异常 | 基线 |
| 0007 | `0007-muyu-sandbox-cache-bo-idle-trim-and-oom-reclaim.patch` | 加固 App Sandbox 下的着色器缓存目录回退（`~/Library/Containers/<bundleId>/Data/Library/Caches`）、回收空闲 small-buf slab，并增加跨进程 `gpu-reclaim`（含 `nmv2_objc_runtime_test.mm` 回归测试） | 基线 |
| 0008 | `0008-air-loop-iv-sr-dominance-fix.patch` | 回移上游 `UniXNU/NativeMetal` `2c77683`（PR #84）：在 `loop_iv_strength_reduce` 中将循环内标量 `u32 load_const` 于 `preheader` 折叠或重物化，保持 SSA dominance，避免逆序 `nir_opt_dce` / `ir3` `compile_assert` 崩溃 | 基线 |
| 0009 | `0009-ib-writer-hotpath-inline.patch` | 回移 PR #84 (`draft-A`)：`IbWriter` 预算/发包/占位热路径内联并拆分 `noinline grow_words_slow`（剔除 PR #76 `last_pkt_was_wfi_` 与 A750 专属 barrier 拆分，零页大小/芯片假设） | 已闭环启用（离线主机测试通过；未重种入平板/未实机验证） |
| 0010 | `0010-prebuilt-render-pipeline-ffi.patch` | 回移 PR #84 (`draft-B1` + 最小 FFI/ObjC 接线)：`Arc<PrebuiltRenderPipeline>` + 24 B `PlannedRenderPipelineEntry::Cached` + `inline_render_pipelines` side arena + `NmV2CachedRenderPipeline` create/destroy FFI（`catch_unwind` 包裹，`NmV2DrawBundle` 末尾 +16 B 零隐式填充）+ ObjC `_rustCachedPso`（含 `_sdsEpoch`/`_binningSdsEpoch` 校验与 slab retain；排除 PR #85 `0x1F`、`is_small_aliased_t63`、`has_pending_ubwc_flag_inits`） | 已闭环启用（离线主机测试通过；未重种入平板/未实机验证） |
| 0011 | `0011-resource-leaseset-64-and-heap-idx.patch` | 回移 PR #84 (`draft-B2`)：`ResourceLeaseSet` 16→64 槽直映缓存 + `ResourceRegistry::heap_subresources` 索引（覆盖全部插入/移除路径） | 已闭环启用（离线主机测试通过；未重种入平板/未实机验证） |
| 0012 | `0012-sysctl-2s-cache-muyu.patch` | 回移 PR #84 (`draft-C1`)：`nm_v2_dpu_ubwc_scanout_mode()` 增加 2s 原子缓存，保留补丁 `0006` 的 `machdep.opd2404_dpu_ubwc_scanout` 优先与 `hw.opd2404_dpu_ubwc_scanout` 回退（未盲拷 `hw.unixnu_dpu_ubwc_scanout`） | 已闭环启用（离线主机测试通过；未重种入平板/未实机验证） |
| 0013 | `0013-unlocked-host-import-and-status-poll-ffi.patch` | 回移 PR #84 (`draft-C2` 净化 + 最小 FFI 接线)：在 macOS tunnel 模式下将 `prepare_host_import`/`execute_prepared_host_import_tunnel_raw`/`finish_prepared_host_import` 接入 `resource_alloc_impl`（受 `NATIVE_METAL_DISABLE_UNLOCKED_ALLOC=1` 控制），并在 `status_page_ptr` 为空时将 `poll_status_tunnel_raw`/`apply_polled_status` 接入 `nm_v2_wait_fence`（锁外执行 IOKit 调用；不拉 PR #78/#79 `FastMutex`/`pending_heap_ops`；剔除混入的 PR #85 `0x1F` 测试改动与 `opt_ptr`/`opt_tok` hunk） | 已闭环启用（离线编译+主机测试通过；tunnel 真机路径未实机验证/未重种入平板） |
| 0014 | `0014-no-cpu-map-contract-placeholder.patch` | 回移 PR #84 (`draft-C3` + 三端 schema 同步 + 移自 `draft-C2` 的 `opt_ptr`/`opt_tok` hunk)：在 `schema/resource_contract.schema`、`schema/include/native_metal/resource_contract.h`、`schema/rust/src/resource.rs` 同步定义 `NO_CPU_MAP = 1 << 7` (128)，并在 `backend-xnu-adreno` 预留 `no_cpu_map` 处理路径 | **契约占位 / 默认关闭**（FFI 与 ObjC 均未启用 `0x20`；在 `nm_v2_resource_reset_ubwc_flags` 完成 GPU-timeline 延迟清零闭环前**严禁**打开 `0x20`；未重种入平板/未实机验证） |
| 0015 | `0015-encoder-slim.patch` | 回移 PR #84 (`draft-C4a`)：将 `_scratchPhysAcc`、`_useMemo[32]`（epoch O(1) 复位）、`_pendingIndexedDraws[64]`、`_pendingIndexedOffsets[64]` 移入 CB 复用 `NMV2RenderSlotTable`，含 `endEncoding` 先 flush 再清 `_slots` 修复 | 已闭环启用（离线主机测试通过；未重种入平板/未实机验证） |
| 0016 | `0016-vmobj-cache.patch` | 回移 PR #84 (`draft-C4b` 含 PR #78 前置)：IOSurface `vmObjectId` 延迟解析与 `vmObjQueried` 一次性缓存（复用 `NMV2PhysRange` 既有 4 B 尾填充，仍 48 B）+ `nm_v2_inherit_iosurface_root_vmobj` | 已闭环启用（离线主机测试通过；未重种入平板/未实机验证） |
| 0017 | `0017-ws-drain-submitseq-watermark.patch` | 收窄 `WindowServer` `finishExternalUpdate` 排空：按 `begin..finish` epoch 记录 `_wsExtUpdateEpoch` / `_wsExtUpdateTargetSeq` / `_wsExtUpdateNeedsFullDrain`，仅等待本帧参与队列追平 `targetSeq`（滞留 `_enqueuedOrder` 且 `_submitSeq==0`、嵌套/未配对/超时 `>=150 ms` 或缓存开关 `NM_V2_WS_FULL_DRAIN=1` 时强制回退全排空），循环防挂起并补 `host-mock` 单测 | 已闭环启用（离线主机通过，未重种入平板/未实机验证） |

> [!NOTE]
> 已知差异（第 2 波发现，暂未修改以免破坏锁摘要）：`0001-adreno735-gen71100-support.patch` 在干净上游 `9ab2d5afa41a32601cbdb9a6d870a22409c403e9` 上存在 `tools/run_cpp_tests.py:12` 上下文差异，待后续专门波次重新核对基线后再决定是否更新补丁与锁摘要。

历史 Wave 1–53（PR #73 `aaaa1f9b` + 42 补丁）已打 tag `gpu/nativemetal-v2-wave53-pr73-20261217` 保留回滚路径。项目背景与验证边界见 [GPU Native Metal v2 路线](../../docs/GPU-NATIVEMETAL-V2.md)。构建脚本见 [`tools/build-native-metal-v2.py`](../../tools/build-native-metal-v2.py)。
