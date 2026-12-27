<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Native Metal v2 补丁索引

基于上游 `UniXNU/NativeMetal` (`7b8620cbd28a257d87d67d1ce3298dd4ad7f8911`，含 PR #95 `f99ddcd` + PR #96 `a21c97d`)：

- **PR #96 (`a21c97d`)**：Turnip/Metal 对齐的并行着色器编译 + single-flight 去重（`nm_air_shader_clone`、`std::shared_ptr<NmAirCompiler>`、`_airInFlight` / `_airInFlightMu`）。
- **PR #95 (`f99ddcd`)**：锁外 `clean_dcache_range_unlocked`、`plan_msaa_sysmem_clear_prepass()` 的 `sample_count > 1` 守卫、RW buffer 一致性修复、`ResourceLeaseSet::recent` `64 → 256`、`logical_size_bytes` 私有 UBWC4 池化、`supportsBackgroundAppRole`、以及 IOKit `QUERY` `params_flags` `DPU_UBWC_MODE_SHIFT`（bits `10..11`，取代沙盒易拒的 `machdep.opd2404_dpu_ubwc_scanout` sysctl 主路径）。

`patches/series` 定义应用顺序；`pins/native-metal-v2.lock.toml` 的 `[nativemetal].patches` 与之逐项、同序一致（当前 **22** 个 NativeMetal 补丁；原 `0016` 因存在 3 处已证实正确性缺陷已从 `series` 移除）。Mesa `ir3` 补丁位于 [`mesa-patches/`](../../../userland/native-metal-v2/mesa-patches/)（当前 **6** 个，见 [`mesa-patches/README.md`](mesa-patches/README.md)）。

| 序号 | 文件 | 主题 |
| --- | --- | --- |
| 0001 | `0001-feat-a735-port-Adreno-735-0x43030b00-FD735-support-o.patch` | Adreno 735 (`0x43030b00` / Mesa FD735) 1.5 MiB GMEM、`0x17a000` / `0xc0000` CCU、`gen7_11_0` magic regs、`has_early_preamble=false` 与设备标识 |
| 0002 | `0002-perf-a735-adaptive-max_const_frag-480-with-SAFE_CONS.patch` | 图形 `max_const_geom=256`、`max_const_frag=480` + VS/FS 超限 `NM_AIR_FLAG_SAFE_CONSTLEN` 重试与 `NM_AIR_CACHE_FSYNC=1` |
| 0003 | `0003-feat-a735-WS-DBGC-telemetry-host-mock-v229-parity-an.patch` | `ca-metal-stats=1` WindowServer DBGC 轻量遥测桥、`NM_V2_HOST_TEST` mock-backend 对 `v229` 线性拷贝门控及 Mesa `85fda3b36405` 构建对齐 |
| 0004 | `0004-muyu-UBWC4-scanout-support-for-3200x2136-and-UBWI-in.patch` | Xiaomi Pad 7 Pro `3200x2136` 显示面板 UBWC4 尺寸匹配与原地 `"UBWI"` 元数据注册 |
| 0005 | `0005-feat-a735-unlock-HW-VSC-GMEM-MSAA-tiled63-preamble-c.patch` | 解锁 A735 HW-VSC、GMEM 保留、原生 MSAA、`tiled63_mips`、`small_cs_tile63`、HiDPI WindowServer UBWC4 与 4 KiB `kern.bootargs` 缓冲修复（保留 PR #95 `nm_v2_dpu_ubwc_scanout_mode(st->_dev)`） |
| 0006 | `0006-fix-muyu-query-machdep.opd2404_dpu_ubwc_scanout-sysc.patch` | 在 PR #95 IOKit `QUERY` (`DPU_UBWC_MODE_SHIFT`) 优先路径返回 0 时，按 `machdep.opd2404_dpu_ubwc_scanout` → `hw.unixnu_dpu_ubwc_scanout` → `hw.opd2404_dpu_ubwc_scanout` 顺序回退 |
| 0007 | `0007-feat-muyu-harden-sandbox-shader-cache-fallback-trim-.patch` | 加固 App Sandbox 着色器缓存回退、回收空闲 small-buf slab，并增加跨进程 `gpu-reclaim` |
| 0008 | `0008-perf-objc-narrow-WS-finishExternalUpdate-drain-to-pe.patch` | 收窄 `WindowServer` `finishExternalUpdate` 排空至 per-epoch `_submitSeq` 水线 |
| 0009 | `0009-perf-a735-Turnip-0047-GMEM-SYSMEM-bandwidth-selectio.patch` | Turnip 0047 GMEM→SYSMEM 带宽选择（`NATIVE_METAL_A735_BW_SYSMEM`） |
| 0010 | `0010-perf-objc-tune-ca-free-wakeup-lead-to-1000-us-for-lo.patch` | `ca-free-wakeup` 提前量调优至 `1000 us`（保留 PR #95 动态 `effRefresh`） |
| 0011 | `0011-fix-air-guard-ir3_spill-OOM-on-large-gfx-uber-s.patch` | 大型图形 uber-shader 的 `ir3_spill` OOM 防护 |
| 0012 | `0012-feat-air-bump-compiler-revision-for-0011-and-prefer-.patch` | 为 `0011` 升版编译器修订并优先读取只读缓存 |
| 0013 | `0013-fix-air-fall-back-to-spill-for-graphics-shaders-that.patch` | 超出 W64 寄存器的图形着色器回退 spill |
| 0014 | `0014-feat-air-bump-cache-revision-tag-for-Mesa-ir3-opt-pa.patch` | 为 Mesa `ir3` 优化补丁升级缓存修订标签 |
| 0015 | `0015-perf-a735-enable-HW-VSC-retention-for-FB-fetch-GMEM-.patch` | 为 FB-fetch GMEM pass 启用 HW-VSC 保留（由 `0022` 改为默认关闭、仅 `NATIVE_METAL_ENABLE_A735_FB_VSC=1` 显式开启） |
| 0017 | `0017-perf-objc-pool-CB-slot-retain-tables-expand-useMemo-.patch` | 池化 CB slot/retain 表、扩展 `useMemo[64]`、精简 compute `useResource` |
| 0018 | `0018-feat-a735-add-A-B-toggles-for-UCHE_CACHE_WAYS-RB_UNK.patch` | 增加 `UCHE_CACHE_WAYS`、`RB_UNKNOWN_8E09` 与 GMEM depth CCU A/B 开关 |
| 0019 | `0019-feat-air-add-A735-preamble-A-B-toggles-and-compact-v.patch` | 增加 `NM_AIR_A735_PREAMBLE_CONSTS` / `NM_AIR_A735_EARLY_PREAMBLE` A/B 开关及紧凑 `v122` 标签 |
| 0020 | `0020-feat-objc-add-FramePacing-C-hook-fallback-for-MTL_HU.patch` | 移植 `yzddmr6/onepluspad-2pro-macos` `5310534` (MIT) 的 `FPCommandBuffer{Created,Committed,Scheduled,Completed}` C hook 兜底（经 `dlsym` 零额外链接参数解析，含 `mach_absolute_time` 换算与 `_fpCompleted` 单次完成保护；`FPMTLMetricsServiceInternal` 存在时不重复上报） |
| 0021 | `0021-feat-air-bump-compiler-revision-to-v123-for-Mesa-ir3.patch` | 将 `nm_air_compiler_revision()` 由 `air-to-nir-v122-*` 升至 `air-to-nir-v123-*`，使旧 AIR 缓存失效以匹配新增 Mesa `ir3` 补丁 `0004`–`0006` |
| 0022 | `0022-fix-a735-PR-91-98-correctness-6-pt-barrier-sync-VSC-.patch` | PR #91（`UCHE_CACHE_WAYS=0x0`、`emit_a740_sysmem_clear_sync` 完整 `CCU_RESOLVE_CLEAN + CACHE_CLEAN + WMW + WFI + CACHE_INVALIDATE7`）、PR #98（`BRANCHSTACK <= 64`）、A735 6 点 barrier/sync 与 `vsc_bo` 分配、`synchronizeResource:` UCHE 失效、`a740_ubwc_uche_ok` 默认关闭、以及 `0015` FB-fetch GMEM 改为默认 SYSMEM（`NATIVE_METAL_ENABLE_A735_FB_VSC=1` opt-in） |
| 0023 | `0023-fix-render-air-disable-fake-XR10-zero-reused-RTs-sam.patch` | 禁用伪 XR10（`supportsExtendedXR10Formats` 返回 `NO`）、修复复用纹理脏像素泄漏（默认 zero-clear，`<32K px` `MTLHeap` 走 UBWC4 GPU-timeline 初始化）、3D `depthPlane` UBWC4 子视图（单 mip 复用 `_newUbwc3dSliceView:`、多 mip 计算校验偏移并调用 `nm_v2_resource_set_ubwc_explicit`）、`MTLCompareFunctionNever` 返回 `0.0`、逐位精确 `BLIT_COPY_TEXTURE`、`unnormalized_coords`/LOD clamp（含 `NaN -> 0.0f` 净化）、`air_to_nir` `f16` 舍入后缀与 16-bit smooth/noperspective varying 宽度，并升版编译器缓存标签至 `air-to-nir-v124-z31-*` |

## FD735 `load_shader_consts_via_preamble` 说明

在 pinned Mesa `85fda3b36405bcaea8bffc64aa4f2651dc90770d` 的 `src/freedreno/common/freedreno_devices.py` 中，`FD735` (`0x43030B00`) 继承 `[a7xx_base, a7xx_gen2, GPUProps(enable_tp_ubwc_flag_hint = True)]`（非 `a7xx_gen3`），上游默认 `load_shader_consts_via_preamble = False`。当前补丁 `0019` 仍保留 `NM_AIR_A735_PREAMBLE_CONSTS` 三态 A/B 开关（默认 `1` 以维持既有 `0005` 基线，设 `0` 可对齐上游 `a7xx_gen2` 做实机对比）。

## 构建与参考

- 项目背景与验证边界见 [GPU Native Metal v2 路线](../../plans/GPU-NATIVEMETAL-V2.md)。
- 构建脚本见 [`tools/build-native-metal-v2.py`](../../../tools/build-native-metal-v2.py)。
- KMD 侧 `NativeAdrenoParamsDpuUbwcModeShift` (`bits 10..11`) 由 `drivers/soc/gpu/drivers/Adreno740/` 在 `NativeAdrenoMethodQuery` 前锁外刷新 `machdep.opd2404_dpu_ubwc_scanout` 并通过 `params->flags` 广播。
