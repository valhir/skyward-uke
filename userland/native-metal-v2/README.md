<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Native Metal v2 补丁索引

基于上游 `UniXNU/NativeMetal` (`9ab2d5afa41a32601cbdb9a6d870a22409c403e9`，含 PR #74 + PR #75，已自带 `ca-triple-buffer=1` / `ca-free-wakeup=1` / `finishExternalUpdate:` WindowServer PRI 79R 异步 offload / `<32K px` `TILE6_3` 小纹理 / `heap_root_idle` 快速路径 / lazy UBWC4 / AIR v115)。

`patches/series` 定义应用顺序；`pins/native-metal-v2.lock.toml` 的 `[nativemetal].patches` 与之逐项、同序一致。当前两处均列出 8 个补丁：

| 序号 | 文件 | 主题 |
| --- | --- | --- |
| 0001 | `0001-adreno735-gen71100-support.patch` | Adreno 735 (`0x43030b00` / Mesa FD735) 1.5 MiB GMEM、`0x17a000` / `0xc0000` CCU、`gen7_11_0` magic regs、`has_early_preamble=false`、A735 多瓦片降级与设备标识 |
| 0002 | `0002-a735-adaptive-constlen-and-air-cache-fsync.patch` | 图形 `max_const_geom=256`、`max_const_frag=480` + VS/FS 超限 `NM_AIR_FLAG_SAFE_CONSTLEN` 重试（`-c480` 缓存版本号）与 `NM_AIR_CACHE_FSYNC=1` opt-in 落盘同步 |
| 0003 | `0003-a735-ws-telemetry-and-build-parity.patch` | `ca-metal-stats=1` WindowServer DBGC (`MuyuGpu` `0x4148` selector 9) 轻量遥测桥、`NM_V2_HOST_TEST` mock-backend 对 `v229` 纯 GPU 线性拷贝的条件门控，以及移除未定义 `ir3_nir_cap_icache_loop_unroll` 调用以匹配 pin 定 Mesa `85fda3b36405` |
| 0004 | `0004-muyu-ubwc4-scanout-support.patch` | Xiaomi Pad 7 Pro `3200x2136` CSOT O81 显示面板 UBWC4 尺寸匹配与原地 `"UBWI"` 20B 物理地址元数据注册（含 `backend-xnu-adreno` 编码与 `mock` 测试） |
| 0005 | `0005-a735-unlock-gmem-vsc-msaa-ubwc.patch` | 解锁 A735 HW-VSC（`max_draws=4096`）、GMEM 保留（删 `a732_3d_multitile_demote` 等）、原生 MSAA、`tiled63_mips`、`small_cs_tile63`、`load_shader_consts_via_preamble=true`（保留 `has_early_preamble=false`）、`recommendedMaxWorkingSetSize` `min(phys*3/8, 2560 MiB)`、HiDPI WindowServer UBWC4（`<= 60 MiB`、`640..4352 x 480..2944`）、4 KiB `kern.bootargs` 缓冲修复、`0x41470001`/`0x414700ee`/`0x414700ef` WindowServer 发现诊断 marker 及 `_binningVariant` clone 修复 |
| 0006 | `0006-muyu-ubwc-sysctl-machdep.patch` | 将 UBWC4 模式查询切换至可变 `machdep.opd2404_dpu_ubwc_scanout` sysctl（保留 `hw.opd2404_dpu_ubwc_scanout` 回退），配合内核 `NativeGopDisplay` 避免注册只读 `__DATA_CONST` `_sysctl__hw_children` 触发静态区写异常 |
| 0007 | `0007-muyu-sandbox-cache-bo-idle-trim-and-oom-reclaim.patch` | 加固 App Sandbox 下的着色器缓存目录回退（`~/Library/Containers/<bundleId>/Data/Library/Caches`）、回收空闲 small-buf slab，并增加跨进程 `gpu-reclaim`（含 `nmv2_objc_runtime_test.mm` 回归测试） |
| 0008 | `0008-air-loop-iv-sr-dominance-fix.patch` | 回移上游 `UniXNU/NativeMetal` `2c77683`（PR #84）：在 `loop_iv_strength_reduce` 中将循环内标量 `u32 load_const` 于 `preheader` 折叠或重物化，保持 SSA dominance，避免逆序 `nir_opt_dce` / `ir3` `compile_assert` 崩溃 |

> [!NOTE]
> 已知差异（第 2 波发现，暂未修改以免破坏锁摘要）：`0001-adreno735-gen71100-support.patch` 在干净上游 `9ab2d5afa41a32601cbdb9a6d870a22409c403e9` 上存在 `tools/run_cpp_tests.py:12` 上下文差异，待后续专门波次重新核对基线后再决定是否更新补丁与锁摘要。

历史 Wave 1–53（PR #73 `aaaa1f9b` + 42 补丁）已打 tag `gpu/nativemetal-v2-wave53-pr73-20261217` 保留回滚路径。项目背景与验证边界见 [GPU Native Metal v2 路线](../../docs/GPU-NATIVEMETAL-V2.md)。构建脚本见 [`tools/build-native-metal-v2.py`](../../tools/build-native-metal-v2.py)。
