# NativeMetal V2 (`AIR -> NIR -> IR3 -> PM4`) on `muyu`

本文档记录将 Xiaomi Pad 7 Pro（`muyu`，SM8635 / `cliffs`，Adreno 735 `chip_id = 0x43030b00`）图形栈从 `m2v + Turnip` 双跳架构切换为零 Vulkan 直出管线 **NativeMetal V2** 的离线构建、适配、双轨切换与验证结果。所有操作均未触及平板持久化分区。

## 1. 架构切换与基线备份

| 项目 | 旧栈 (`m2v + Turnip`) | 新栈 (`NativeMetal V2`) |
| --- | --- | --- |
| Metal Bundle | `NativeAdrenoMetal.bundle` (`cb1d8e1f...`) | `NativeAdrenoMetalV2.bundle` (`1823a283...`, `14.42 MiB`) |
| 着色器编译路径 | Metal AIR -> `metal2vulkan` -> SPIR-V -> Turnip NIR -> IR3 | Apple AIR (`mtlb_parser` / `bitcode_reader`) -> `air-to-nir` -> Mesa `FD735` NIR/IR3 (`85fda3b3`) |
| 命令编码路径 | `NativeAdrenoMetal` -> Turnip Vulkan ICD -> MSM/XNU | Rust `metal-plan` + C++ `pm4-a740` -> Rust `backend-xnu-adreno` |
| 运行时动态库依赖 | `libvulkan_freedreno.dylib` + `NativeAdrenoMetal` | **零 Vulkan / 零 Turnip / 零 Homebrew**（仅 macOS 系统库与静态链接 Mesa 编译器） |
| 内核选择器 (`boot-arg`) | 默认 / `muyu-gpu-metal=1` -> `NativeAdrenoMetal` | `muyu-gpu-metal=2` -> `NativeAdrenoMetalV2` |

Switching 前已创建完整可回滚备份：
- 基线分支与提交：`experiment/openbsd-qwz` @ `f5bdfdb6a5f41e12811e98b27f525256f7ec078a`
- 只读备份分支与标签：`backup/m2v-turnip-20261214`、`backup/pre-nativemetal-v2-20261214`（`52c791f568fb4d88ed1684fb1730e9ad5a787efb`）
- 离线 Git Bundle：`/Users/yujiale/muyu-build/backups/xiaomipad7pro-macos-pre-nativemetal-20261214.bundle`（`git bundle verify` 通过）
- 当前开发分支：`feat/native-metal-v2`

## 2. 上游锁定与 Adreno 735 (`0x43030b00` / `FD735`) 适配摘要

版本锁定见 [pins/native-metal-v2.lock.toml](../pins/native-metal-v2.lock.toml)，**功能基线已于 Wave 47-B 正式冻结收尾，Wave 47-C 完成代码审查清理**——全套 **38 个补丁**（`0001`–`0038`，Wave 46 冻结功能基线 `ac32ba4` 之上叠加 Wave 47-A `231bf09`、Wave 47-B `559795f` 与 Wave 47-C `791d574 wave47c-review-cleanup baseline`）按顺序定义在 [userland/native-metal-v2/patches/series](../userland/native-metal-v2/patches/series)，并由 [userland/native-metal-v2/README.md](../userland/native-metal-v2/README.md) 索引，与 `pins/native-metal-v2.lock.toml` 逐项、同序一致：
- 基础适配补丁：[0001-adreno735-gen71100-support.patch](../userland/native-metal-v2/patches/0001-adreno735-gen71100-support.patch) 与 [0002-cap-vs-fs-constlen-256.patch](../userland/native-metal-v2/patches/0002-cap-vs-fs-constlen-256.patch)。
- 性能与收尾补丁序列：`0003`–`0035`（覆盖 120 Hz、GMEM/SYSMEM、FB-fetch、DCVS/温控协同、PSO/DAG/UCHE、compact bindless 与 Wave 45–46 紧凑渲染流/切片直出）。
- Wave 47-A 门禁回绿与分段计时：[0036-wave47-gate-green-heap-tex-subtimers.patch](../userland/native-metal-v2/patches/0036-wave47-gate-green-heap-tex-subtimers.patch)（修复 `command_batch.h` C11 `<stdbool.h>` 与 ObjC 返回值 `__unsafe_unretained`；在 `nm_v2_ws_telemetry_enabled()` 门控下为 heap 纹理分配路径加入 ObjC/Rust/dealloc 分段计时）。
- Wave 47-B heap 子分配锁解耦与布局去重：[0037-wave47b-heap-suballoc-lock-split-and-layout-dedup.patch](../userland/native-metal-v2/patches/0037-wave47b-heap-suballoc-lock-split-and-layout-dedup.patch)（`nm_v2_resource_alloc_in_heap` 遇 `d.inner.lock()` 争用改走叶锁 `heap_suballoc` 维护活跃区间重叠与 UBWC 首用清零，并在 `commit`/单资源路径入口因果 drain；`heap_children` 内联范围，消除 ObjC 与 Rust 侧重复 UBWC4/Tiled63 布局计算）。
- Wave 47-C 代码与风格审查清理：[0038-wave47c-review-cleanup-warnings-and-fallback-timing.patch](../userland/native-metal-v2/patches/0038-wave47c-review-cleanup-warnings-and-fallback-timing.patch)（修复 `nm_v2_resource_alloc_in_heap` 死堆 `Fallback` 遥测双计、`drain_pending_destroys_opts` 批量移除 `heap_suballoc` 视图；清零 `native-metal-v2-ffi` 全量 Rust 告警与 ObjC `nm_v2_msl_cache_path` `-Wunused-function` 告警；零渲染行为改动）。
- 上游主干：`UniXNU/NativeMetal` (`main` @ `aaaa1f9b3eea57bfb38d30433fcd37c8b524a5e9`，PR #70-#73)
- 芯片参数参考：`Allenwdk/NativeMetal` (`feat/a735-bringup` @ `d3eaca6c8faf0c87b8176e7aae148ea77a66ee7d`)
- Mesa 编译器与反汇编器：`85fda3b36405bcaea8bffc64aa4f2651dc90770d`（tree `b72ff1eb2138026ed6aba524770899faabf7d7c8`，包含 `FD735` 定义）
- PAC 改写脚本：`Allenwdk/UniXNU` [`userland/native-metal-v2/rust-pac-rewrite.py`](../userland/native-metal-v2/rust-pac-rewrite.py)（启用 `--retag-uuid`）

Adreno 735（`a7xx_gen2`，对应头文件常量 `NM_ADRENO732_CHIP_ID` = `0x43030b00`）核心差异：
- **GMEM / CCU 几何**：`1.5 MiB` GMEM（`1,572,864` B / `0x180000`），3 个 CCU，`NM_A732_GMEM_COLOR_CCU_OFFSET = 0x17a000`，`NM_A732_SYSMEM_COLOR_CCU_OFFSET = 0xc0000`。
- **硬件寄存器魔数**（`IbWriter`）：`UCHE_CACHE_WAYS = 0`、`TPL1_DBG_ECO_CNTL1 = 0x00040724`、`PC_UNKNOWN_9E24 = 0x01585600`、`RB_DBG_ECO_CNTL = 1`。
- **编译器与渲染策略**：`air-to-nir` 禁用 `has_early_preamble`（`a7xx_gen2` 约束），`pm4-a740` 启用 `a732_3d_multitile_demote` 混合策略与零绘制线性 SYSMEM 路由；在 `nm_air_compiler_create()`（Gen7）中将图形管线 `max_const_geom` 与 `max_const_frag` 上限设为 `256` vec4（计算管线保持 `max_const_compute = 512`）并更新缓存版本号后缀 `-c256`，防止 `QuartzCore` `fixed_frag_lph_cpf` 在无 `safe_constlen` 回退时贪婪填满 `512` vec4 常量文件而导致 `nm_air_link_vs_fs` 与 `fixed_vert_lph_gen`（`20` vec4）合并超限返回 `-13`（`NM_AIR_ERR_IR3_COMPILE_FAILED`）。
- **KMD 兼容性**：[`MuyuGpu.cpp`](../drivers/soc/gpu/macos/MuyuGpu.cpp) 保留现有 ABI v2（Methods 1..18），`backend-xnu-adreno` 探测 Method 21/19 后平滑回退到传统 Method 5 `SUBMIT` 与 Method 6 `WAIT_FENCE`。`AGXAccelerator::start` 读取 `muyu-gpu-metal`（回退 `sheng-gpu-metal`，默认 `1`），当值为 `2` 时将 `MetalPluginName` 覆写为 `NativeAdrenoMetalV2`。
- **Publish 标志**：`NativeAdrenoMetalV2.mm` 启动检查 `Library/GPUBundles/NativeAdrenoMetalV2.publish`。

## 3. 离线验证结果（Wave 47-C 审查清理门禁实测）

| 验证项 | 命令 / 范围 | 实际观测结果 |
| --- | --- | --- |
| C11 头文件严格检查 | `cc -std=c11 -Wall -Werror -I schema/include -fsyntax-only /tmp/probe.c`（及全部 4 个公开头） | **PASS**（exit 0，`command_batch.h`/`fence_contract.h`/`resource_contract.h`/`rpc_protocol.h` 全过） |
| Schema 契约校验 | `python3 tools/verify_schemas.py` | **PASS**（`PASS: 4 schemas validated (34 structs, 0 implicit padding)`、`PASS: C++ schema_layout_test (Contracts 1-5 + ABI v1.1 3D, ASan/UBSan clean)`、`native_metal_schema` 4/4 passed、`PASS: All cross-language schema contract checks green`） |
| 工作区全部 Rust crate（严格 `-D warnings`） | `RUSTFLAGS="-D warnings" cargo test -p native-metal-schema -p metal-plan -p backend-xnu-adreno` 与 `RUSTFLAGS="-D warnings" cargo test -p native-metal-v2-ffi --features host-mock -- --test-threads=1`，及 `RUSTFLAGS="-D warnings" cargo check --release -p native-metal-v2-ffi --target aarch64-apple-darwin` | **PASS**（`4 + 67 + 25 = 96/96` + `49/49` = **`145/145` 全过，0 告警**；`arm64e --release` 同样 **0 告警**） |
| C++ PM4 + Shim ASan/UBSan | `tools/run_cpp_tests.py` / `pm4_a740_test` + `compiler_shim_test` + `c11_cabi_check` | **`pm4_a740_test` PASS**、**`compiler_shim_test` PASS**、**`c11_cabi_check` PASS**（ASan/UBSan clean）；`tools/run_cpp_tests.py` 因上游硬编码 `/home/rinnrei/Project/23-Temp/sheng-gpu-golden-capture/tools/cffdump` 缺失而退出码 1（属上游既有限制） |
| ObjC++ Host Runtime | `python3 tools/run_objc_tests.py` | **PASS**（`ALL NMV2 OBJC++ HOST RUNTIME TESTS PASSED`，零 `-Werror` 失败） |
| KMD 主机测试 | `bash drivers/soc/gpu/macos/tests/run-host-tests.sh`（覆盖 `muyu_gpu_dcvs_host`、`muyu_thermal_host`、`muyu_rpmh_cmddb_host`、`muyu_ifpc_pwrup_host`，`-std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined`；可由 `sh tools/test-host.sh` 自动发现；对应 KMD 清理提交 `db6d701` + `b7dbd2c`） | **PASS**（**4/4 全部通过**，零告警、ASan/UBSan clean） |
| `arm64e` PAC 与签名审计 | `build-native-metal-v2.py`、`rust-pac-rewrite.py`、`codesign -d --verbose=4` | **PASS**：`AUDIT PASS: 50 jump-table br preserved, 55 tail-call br + 598 blr routed through PAC trampolines`；`Mach-O 64-bit bundle arm64e`；`Page size=4096`；`CDHash=3b699da4c33ad7857b037c8f09e78bfd119dec17` |
| 38 补丁全序列净合入验证 | `git apply --check && git apply`（`0001..0038` @ 干净 `aaaa1f9b` 临时 worktree） | **PASS**：`APPLIED_COUNT=38`，且 `diff -rq -x '.git' -x 'target' -x '__pycache__' -x 'build'` 与 `nmv2-work/src`（`791d574`）退出码 0（`DIFF_EXIT=0`，零差异） |

## 4. 构建产物与当前部署状态（`/Users/yujiale/muyu-build/native-metal-v2/`）

- **当前启动方式**：**仅使用易失性 RAM 启动镜像**通过 `fastboot boot /Users/yujiale/muyu-build/native-metal-v2/boot-native-metal-v2-ram.img`（携带 `muyu-gpu-metal=2 ca-metal-stats=1 data-persist=2 data-store-flatten=0 piano-reset-after=240`）引导，**尚未持久化刷写到 ESP `BOOT.BIN` 或平板 UFS 分区**。平板持久化分区中的原有内容未受影响。
- Wave 47-C 包已完成用户态 `NativeAdrenoMetalV2.bundle` 重编与 RAM 镜像重打包并全量通过离线门禁；`kernelcollection-persistent.bin`（`8ae96b9a...`）复用既有一份，本轮 KMD 源码清理待下次内核容器重建 KC 时合入（实机最新真机遥测基线仍为 Wave 47-B）。
- `boot-native-metal-v2-ram.img` 受单次 `fastboot boot` 240 MiB 上限约束，`scratch-data-nmv2-ram.img` 基于干净底包仅注入 `NativeAdrenoMetalV2.bundle` 与 `Library/GPUBundles/NativeAdrenoMetalV2.publish`。

| 文件 | 大小 (B) | SHA-256 |
| --- | ---: | --- |
| `boot-native-metal-v2-ram.img` | 174,575,616 | `297ed698ddf50cab8e9fdeaacf55e58f3370c9fbf07abd5c843cc298145e1165` |
| `kernelcollection-persistent.bin` | 112,820,224 | `8ae96b9aaa5d0ccc615a6596f18bdca3e1b548f6e4450e0e4e717e3bed17ffc5` |
| `scratch-data-nmv2-ram.img` | 57,596,848 | `7f30d3966668fa041a191ad8fbb726e42932a3e5ad78def02e72a4976ccef795` |
| `apple-gpu-nmv2.trustcache` | 451,316 | `cc828acd4279586226c16651ec1a1d79c40cd1c18e8d40bc7c9583aabbe23958` |
| `muyu.fd` | 3,145,728 | `95ee72818af751b9b2d546af2aaadc8b5f6f72a030306cedad4ee508d508929a` |
| `graphics/NativeAdrenoMetalV2.bundle/Contents/MacOS/NativeAdrenoMetalV2` | 15,117,728 | `1823a2838499d7aff0ce565898d3894f3aa7b7738bc0e268eb5c015b10410670` |

### Wave 47-A `WS-Metal` heap 纹理分配分段遥测字段说明
仅当 `WindowServer` 且内核启动参数包含 `ca-metal-stats=1` 时，`logPassEmitPeriodic` 会在现有遥测通道附带 3 行短字段（关闭时零开销）：
- `htc=<calls>/<ok>/<fail> rc=<dealloc_cnt>/<dealloc_us> al=<alias_cnt>/<alias_us>`
- `hto=<allocOffset_us>/<layout_us>/<ffi_total_us>/<objc_alloc_copy_us>`
- `htr=<rust_calls>/<ubwc_inits> <lock_wait_us>/<in_lock_us>/<ubwc_memset_us>/<pw_lock_us>`

## 5. 真机验证记录与日志边界

在平板 `117cdd7a`（`muyu` 槽位 `_a`）全程仅使用 `fastboot boot` + `data-persist=2 data-store-flatten=0` 零写入 UFS 实测（注：原始 `DBGC` 设备日志保存于对话与本地转储目录，未纳入本 Git 仓库）：
- 早期 `gpu-nmv2-01..07` 阶段已通过 `0002-cap-vs-fs-constlen-256.patch` 解决 `fixed_frag_lph_cpf` 常量超限（`532 > 512`）并实现桌面点亮（`19` 个用户态客户端运行、零 `AMFI` 崩溃、零 GPU Fault）。
- Wave 47-A 包（`boot-native-metal-v2-ram.img`、`ba7a8d9a...`）真机实测 NVRAM `DBGC`（NVRAM SHA-256 `eb2175ec...`）：零崩溃 / 零挂起，`44.59 s` 打开 `AGXAccelerator type=0x4147 -> 0`，`74.83 s` 输出首帧；重载滚动活跃窗帧间隔 `p50 = 8.50 ms`（120 Hz），`soc` 峰值 `90.3°C` 时仅触发 CPU 平滑降频（`gpuCap=0` / `tcap=0`）。10 个窗口共 `44,534` 次 heap 纹理分配中稳态滚动（`41,562` 次）均耗 `19.23 us/张`：Rust `d.inner.lock()` 等锁 `7.11 us`（`37.0%`）、Rust 锁内 `3.12 us`（`16.2%`）、ObjC `alloc+copy+ivar` `3.49 us`（`18.2%`）、布局 `1.39 us`（`7.2%`）、`_allocateOffset` `0.86 us`（`4.5%`）、UBWC `write_bytes` `0.62 us`（`3.2%`）；`makeAliasable` 回收 `100%` 命中（`1.57 us`）、`dealloc` 回收 `0` 次。
- **Wave 47-B 冻结基线实测（`boot-native-metal-v2-ram.img`、`d7b948b5...`，NVRAM SHA-256 `e66761dc...`，正式冻结收尾）**：
  - 稳定性与温控：零崩溃 / 零挂起 / 零 GPU Fault / `0 timeouts`，`41.80 s` 打开 `AGXAccelerator type=0x4147 -> 0`，`72.01 s` 输出首帧；`33,427 / 33,427` 次 heap 纹理分配零失败（`fail=0`）；全程 `MuyuThermal: stage=0 band=0`（`soc` 峰值 `83.2°C`，CPU/GPU 双零降频，`gpuCap=0` / `tcap=0`）。
  - heap 纹理分配实测对比（稳态重载滚动窗口 `31,335` 次）：`lock_wait` 由 `7.11 -> 0.87 us/张`（**-87.8%，快 8.2×**），`in_lock` 由 `3.12 -> 2.74 us/张`（-12.2%），`lay` 由 `1.39 -> 1.29 us/张`（-7.2%），Rust FFI 总计由 `13.48 -> 7.24 us/张`（-46.3%），`_newHeapTextureWithDescriptor` 单张总计由 `19.23 -> 13.07 us/张`（-32.0%），含 `makeAliasable` 回收（`1.56 us/张`，100% 命中、`dealloc` 0 次）由 `20.79 -> 14.63 us/张`（-29.6%）；同等 `cb=2.0` 重载窗 `oth` 为 `1,530–1,666 us/帧`（`7,262–8,644` 次分配）。
  - 帧率与尾延迟：高负载滚动窗口 `PianoDpu: cadence 7` 达成 `555 flips (49.0/s)`，帧间隔 `p50 = 8.50 ms`（120 Hz 帧占比 `76.0%`，`419/551`），`p95` 从 `41.50 -> 17.00 ms`（-59%），`p99` 从 `91.64 -> 25.25 ms`（-72%），`mean = 10.54 ms`，`arrive p95 = 10.25 ms / p99 = 18.00 ms`。

## 6. 上机试跑与完整回退路径

临时 RAM 启动验证（零写入 UFS）：

```bash
fastboot boot /Users/yujiale/muyu-build/native-metal-v2/boot-native-metal-v2-ram.img
```

回退路径：
1. **设备易失启动回退（断电/超时重启）**：因未刷写 ESP `BOOT.BIN` 或 UFS 分区，触发 `piano-reset-after=240` 看门狗或重启后设备即回到既有持久化系统状态。
2. **Git 冻结与回退标签 / 分支**：
   - 冻结里程碑标签：`gpu/nativemetal-v2-freeze-20261216`（Wave 47-B 实机基线 + Wave 47-C 审查清理 + KMD 测试闭环，38 补丁）
   - `git checkout backup/pre-nativemetal-v2-20261214`（tag `52c791f568fb4d88ed1684fb1730e9ad5a787efb`）
   - `git checkout backup/m2v-turnip-20261214`（分支 `f5bdfdb6a5f41e12811e98b27f525256f7ec078a`）
3. **离线 Git Bundle 恢复**：从 `/Users/yujiale/muyu-build/backups/xiaomipad7pro-macos-pre-nativemetal-20261214.bundle` 克隆或解包恢复。
