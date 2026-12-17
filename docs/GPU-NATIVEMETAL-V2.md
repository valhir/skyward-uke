# NativeMetal V2 (`AIR -> NIR -> IR3 -> PM4`) on `muyu`

本文档记录将 Xiaomi Pad 7 Pro（`muyu`，SM8635 / `cliffs`，Adreno 735 `chip_id = 0x43030b00`）图形栈从 `m2v + Turnip` 双跳架构切换为零 Vulkan 直出管线 **NativeMetal V2** 的离线构建、适配、双轨切换与验证结果。所有操作均未触及平板持久化分区。

## 1. 架构切换与基线备份

| 项目 | 旧栈 (`m2v + Turnip`) | 新栈 (`NativeMetal V2`) |
| --- | --- | --- |
| Metal Bundle | `NativeAdrenoMetal.bundle` (`cb1d8e1f...`) | `NativeAdrenoMetalV2.bundle` (`a62fe3ff...`, `14.43 MiB`) |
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

版本锁定见 [pins/native-metal-v2.lock.toml](../pins/native-metal-v2.lock.toml)，**在 Wave 47-B/C 冻结基线之上完成 Wave 48–53 架构级与编码热路径升级**——全套 **42 个补丁**（`0001`–`0042`，在 `791d574 wave47c-review-cleanup baseline` 之上叠加 Wave 50 `27bc745`、Wave 51 `ba036f7`、Wave 52 `52a0bb9` 与 Wave 53 `ac818f6 wave53-heap-layout-fast-r3d-and-p3-dedup baseline`）按顺序定义在 [userland/native-metal-v2/patches/series](../userland/native-metal-v2/patches/series)，并由 [userland/native-metal-v2/README.md](../userland/native-metal-v2/README.md) 索引，与 `pins/native-metal-v2.lock.toml` 逐项、同序一致：
- 基础适配补丁：[0001-adreno735-gen71100-support.patch](../userland/native-metal-v2/patches/0001-adreno735-gen71100-support.patch) 与 [0002-cap-vs-fs-constlen-256.patch](../userland/native-metal-v2/patches/0002-cap-vs-fs-constlen-256.patch)。
- 性能与收尾补丁序列：`0003`–`0035`（覆盖 120 Hz、GMEM/SYSMEM、FB-fetch、DCVS/温控协同、PSO/DAG/UCHE、compact bindless 与 Wave 45–46 紧凑渲染流/切片直出）。
- Wave 47-A/B/C（`0036`–`0038`）：C11/ObjC 门禁回绿与 heap 纹理分段计时（`0036`）、叶锁 `heap_suballoc` 解耦与 UBWC/Tiled63 布局去重（`0037`）、审查清理与告警归零（`0038`）。
- Wave 48（KMD，提交 `5f5ca03`）：[`MuyuGpu.cpp`](../drivers/soc/gpu/macos/MuyuGpu.cpp) 实现 Modern Submit ABI Methods 19/20/21 manifest 提交与 `surface_gen` 追踪，支持双环抢占（启动参数 `sheng-gpu-preempt=1`）。
- Wave 49（Display ↔ GPU，提交 `f4984b0`）：[`DpuFlip.h`](../drivers/soc/display/PianoDpu/DpuFlip.h) / [`DpuSmmu.h`](../drivers/soc/display/PianoDpu/DpuSmmu.h) / [`NativeGopDisplay.cpp`](../drivers/soc/display/NativeGopDisplay/NativeGopDisplay.cpp) 落地 PianoDpu 硬件光标管线（双 2 MiB SMMU 光标槽 + spare DMA 混合）与 2-plane UBWC4零拷贝扫出（启动参数 `piano-dpu-cursor=1 piano-dpu-ubwc=1`）。
- Wave 50（AIR / 缓存 / 3D VSC）：[0039-wave50-adaptive-constlen-air-cache-a735-vsc.patch](../userland/native-metal-v2/patches/0039-wave50-adaptive-constlen-air-cache-a735-vsc.patch)（图形 `max_const_frag` 提升至 `480` vec4 并于 `newRenderPipelineStateWithDescriptor:` 链接溢流时克隆 FS 启用 `NM_AIR_FLAG_SAFE_CONSTLEN` -> Mesa `max_const_safe=256` 重试；`air_cache` 默认跳过逐条 `F_FULLFSYNC` 阻塞并改由 `NM_AIR_CACHE_FSYNC=1` opt-in 控制，版本号升级至 `air-to-nir-v36-a740noep-a750r3-up67-c480`；`emitter.cpp` 修复 A735 多瓦片瞬态深度 + 线性 `LOAD` 颜色 pass 保留 HW VSC GMEM，使用 `vsc_max_draws_limit()`）。
- Wave 51（编码热路径拍平，提交 `16bad2a`）：[0040-wave51-encode-hotpath-flatten.patch](../userland/native-metal-v2/patches/0040-wave51-encode-hotpath-flatten.patch)（Rust `metal-plan` 复用 `DagScratch.items` / `PrepareScratch.{coalesce_target_ranges,gmem_checks,resolve_descs}` 且单 pass 跳过 SYSMEM 合并扫描；FFI 新增 `nm_v2_batch_replay_and_commit_with_seeds` 合一尾批 replay 与 commit；ObjC `_executeCommitOnSubmitQueue` 尾批直出走融合路径并补充渲染热设置器/绘制方法参数 `__unsafe_unretained` 标注）。
- Wave 52（Rust `p1` 与 ObjC `rp`/`drw`/`set` 拍平，提交 `3accc43`）：[0041-wave52-p1-r3d-and-objc-rp-drw-fastpath.patch](../userland/native-metal-v2/patches/0041-wave52-p1-r3d-and-objc-rp-drw-fastpath.patch)（Rust `metal-plan` 新增 `MetaLookupCache` 跨 DAG/DS 预扫/Pass 2 复用查找、`DagKeySummary` + `dag_lists_collide_fast` O(1) 不相交拒绝与 `max_level==0` 单次 Kahn 短路，以及 `early_a732_zero_draw_clear` 让 A732 合法 `0-draw` Clear+Store `r3d_clear` pass 提前走 SYSMEM 旁路；ObjC `renderCommandEncoderWithDescriptor:` 新增严格单色 1x 无 D/S 无 resolve 快速路径直出 `NM_V2_RSTREAM_BEGIN_PASS_1C` 且跳过 1.5 KiB 多 MRT 栈零初始化，`endEncoding` 简化 0-draw/单色清理，新增 4 项 `setBytes` MRU 去重、`setFragmentTexture` 反射掩码脏标记过滤，以及 `_flushDrawStateAndCommitDraw:` 紧凑流直读 `drawTail`；严格不引入任何堆纹理对象池/去重且零返回值 `__unsafe_unretained`）。
- Wave 53（heap 布局缓存/叶锁、`0-draw` 快速路径与 `p3` 根去重）：[0042-wave53-heap-layout-fast-r3d-and-p3-dedup.patch](../userland/native-metal-v2/patches/0042-wave53-heap-layout-fast-r3d-and-p3-dedup.patch)（ObjC `NMV2Heap` 新增 8 项 `_layoutCache` 缓存 1x 单 mip 单 slice 色彩纹理布局、`desc.*` 单次读取、跳过 `!hasMip` 的 256B `mipLayout` 零初始化/拷贝、预填 `NMV2Texture` POD 缓存并保留 `[desc copy]`；Rust `create_heap_subresource_prevalidated` 消除直接堆子分配的重复 `resources.get` 查找、`nm_v2_resource_alloc_in_heap` 优先走叶锁 `d.heap_suballoc` 快速路径并严格保留 UBWC `!has_heap_overlap` 与 `d.inner -> d.heap_suballoc` 锁序、`nm_v2_resource_make_aliasable` 对 pending view token 走无 `d.inner` 队列、`batch_builder` Pass 5 新增 `0-draw` 单色 `Clear+Store` 快速路径 `fast_zero_draw_clear`，以及 Phase 3 `view_cache_scratch` 按 `root_tok.id` 合并 `access` 掩码）。
- **XNU 内核 + Clutch 调度 + 交互 CPU DVFS 流畅度波次**：
  - 内核侧合入上游 `yzddmr6/onepluspad-2pro-macos` 已验证干净合入的 **13 个 XNU 性能与调度补丁**（位于 `kernel/patches/xnu-12377.121.6/local/` 并按序追加至 [kernel/patches/xnu-12377.121.6/series](../kernel/patches/xnu-12377.121.6/series)）：`makedefs-pass-assembler-with-cpp-in-SFLAGS_GEN`、`config-strip-DEVELOPMENT-sanitizer-and-debug-tracking-overhe`（剥离 DEVELOPMENT UBSan、`iotracking`/`lock_stats`/`proc_ref_debug` 等调试开销）、`vm-scale-4-KiB-macOS-free-page-reserve-limits-to-16-KiB-pari`、`arm64-keep-shared-region-TLB-global-on-bare-metal-and-gate-i`（`XNU_VM_GUEST=0` 全局共享区 TLB）、`arm64-ccidx-cache-info`、`arm64-hotpath-cache-idle`、`arm64-pmap-remove-batch`、`host-vm-stats-newer-revision`、`arm64-user-ssbs-default`、`arm64-commpage-crypto-from-isar0`、`arm64-inner-shareable-normal-memory`（Inner Shareable 内存/页表遍历）、`work_interval-serve-instance-start-update-finish` 与 `sched-keep-the-compositor-s-thread-groups-critical-and-fix-c`（将 WindowServer `CA_RENDER_SERVER`/`FRAME_COMPOSITOR` 标为 `CRITICAL | STRICT_TIMERS` 并修复 Clutch pending 间隔老化），并清理旧目标文件后全量重编无 UBSan 的 XNU 内核与全部 native kext。
  - KMD / CPU DVFS 侧：[`MuyuThermalGuard.h`](../drivers/soc/gpu/macos/MuyuThermalGuard.h) `computeSmartDomainCpuPcts` 将 `touchActive || sustainedDrag || compositorBusy` 交互期间的 `dom1` (`P-A720`) 与 `dom2` (`Prime-X4`) 即时拉升至 `basePct` / `effPrime`（仍受 `SmoothThermalState` 85/89/93°C 与 `ThermalGuardState` 92/99/105°C 限频钳位，后台负载仍锁定 58/48/40% SRB 电压墙下方）；[`MuyuGpu.cpp`](../drivers/soc/gpu/macos/MuyuGpu.cpp) 将活跃期 `IOSleep(200)` 替换为 `IOLockSleepDeadline` `50 ms`（空闲保持 `1000 ms`），使触控唤醒响应 `< 1 ms`、活跃轮询提速 4×。
- 上游主干：`UniXNU/NativeMetal` (`main` @ `aaaa1f9b3eea57bfb38d30433fcd37c8b524a5e9`，PR #70-#73)
- 芯片参数参考：`Allenwdk/NativeMetal` (`feat/a735-bringup` @ `d3eaca6c8faf0c87b8176e7aae148ea77a66ee7d`)
- Mesa 编译器与反汇编器：`85fda3b36405bcaea8bffc64aa4f2651dc90770d`（tree `b72ff1eb2138026ed6aba524770899faabf7d7c8`，包含 `FD735` 定义）
- PAC 改写脚本：`Allenwdk/UniXNU` [`userland/native-metal-v2/rust-pac-rewrite.py`](../userland/native-metal-v2/rust-pac-rewrite.py)（启用 `--retag-uuid`）

Adreno 735（`a7xx_gen2`，对应头文件常量 `NM_ADRENO732_CHIP_ID` = `0x43030b00`）核心差异：
- **GMEM / CCU 几何**：`1.5 MiB` GMEM（`1,572,864` B / `0x180000`），3 个 CCU，`NM_A732_GMEM_COLOR_CCU_OFFSET = 0x17a000`，`NM_A732_SYSMEM_COLOR_CCU_OFFSET = 0xc0000`。
- **硬件寄存器魔数**（`IbWriter`）：`UCHE_CACHE_WAYS = 0`、`TPL1_DBG_ECO_CNTL1 = 0x00040724`、`PC_UNKNOWN_9E24 = 0x01585600`、`RB_DBG_ECO_CNTL = 1`。
- **编译器与渲染策略**：`air-to-nir` 禁用 `has_early_preamble`（`a7xx_gen2` 约束），`pm4-a740` 启用 `a732_3d_multitile_demote` 混合策略与零绘制线性 SYSMEM 路由（Wave 50 修复瞬态深度 + 线性 `LOAD` 保持 HW VSC GMEM）；在 `nm_air_compiler_create()`（Gen7）中 `max_const_geom = 256`、`max_const_frag = 480`（Wave 50，计算管线 `max_const_compute = 512`，版本号 `v36-...-c480`），配合链接溢流时克隆 FS 使用 `NM_AIR_FLAG_SAFE_CONSTLEN`（`max_const_safe = 256`）避免 `QuartzCore` `fixed_frag_lph_cpf` 与 `fixed_vert_lph_gen` 合并超 `512` 返回 `-13`。
- **KMD 兼容性**：[`MuyuGpu.cpp`](../drivers/soc/gpu/macos/MuyuGpu.cpp) 支持 ABI v2（Methods 1..18）及 Modern Submit ABI（Methods 19/20/21 manifest 提交与 `surface_gen`，`5f5ca03`）。`AGXAccelerator::start` 读取 `muyu-gpu-metal`（回退 `sheng-gpu-metal`，默认 `1`），当值为 `2` 时将 `MetalPluginName` 覆写为 `NativeAdrenoMetalV2`。
- **Publish 标志**：`NativeAdrenoMetalV2.mm` 启动检查 `Library/GPUBundles/NativeAdrenoMetalV2.publish`。

## 3. 离线验证结果（Wave 53 门禁实测）

| 验证项 | 命令 / 范围 | 实际观测结果 |
| --- | --- | --- |
| C11 头文件严格检查 | `cc -std=c11 -Wall -Werror -I schema/include -fsyntax-only /tmp/probe_w53.c` | **PASS**（exit 0，`C11_PROBE_OK`） |
| Schema 契约校验 | `python3 tools/verify_schemas.py` | **PASS**（`4 schemas validated (34 structs, 0 implicit padding)`、`C++ schema_layout_test` clean、`native_metal_schema` 4/4 passed） |
| 工作区全部 Rust crate（严格 `-D warnings`） | `RUSTFLAGS="-D warnings" cargo test -p native-metal-schema -p metal-plan -p backend-xnu-adreno` 与 `RUSTFLAGS="-D warnings" cargo test -p native-metal-v2-ffi -- --test-threads=1`，及 `arm64e --release` | **PASS**（`4 + 70 + 25 + 52 = 151/151` 全部通过、**0 告警**；含 Wave 53 新增 `wave53_zero_draw_clear_fastpath_matches_general_payload_and_relocs`、`wave53_uncontended_heap_alloc_leaf_lock_ubwc_and_causal_drain`、`wave53_p3_view_cache_scratch_dedups_heap_root_bo`） |
| C++ PM4 + Shim ASan/UBSan | `pm4_a740_test` + `compiler_shim_test`（`-fsanitize=address,undefined`）；（注：`tools/run_cpp_tests.py` 上游硬编码 Linux `/home/rinnrei/.../cffdump`，macOS 退出码 1 未改） | **`compiler_shim_test` PASS**、**`pm4_a740_test` PASS**（ASan/UBSan clean） |
| AIR -> NIR -> IR3 单元测试（Wave 50 基线） | `test_air_v6_unit`（ASan/UBSan + host Mesa） | Wave 50 未改动 `air-to-nir` 源码以外的既有 3 项旧失败；Wave 53 未触及 `cpp/air-to-nir` |
| ObjC++ Host Runtime（含活体 AIR） | `python3 tools/run_objc_tests.py --mesa-src .../mesa-nativemetal --mesa-build .../mesa-host` | **PASS**（`ALL NMV2 OBJC++ HOST RUNTIME TESTS PASSED`，零 `-Wignored-qualifiers` / `-Werror` 失败） |
| Display / KMD 主机测试与 Clean KC | `muyu_dpu_host`、`gop_host`、`bash drivers/soc/gpu/macos/tests/run-host-tests.sh`、`tools/build kernel` + `--persistent-data collection` | **PASS**：Display `muyu_dpu_host` / `gop_host` (`2553 checks, 0 failures`)；KMD **5/5 PASSED**（ASan/UBSan 含 `muyu_thermal_host` 新交互 DVFS 用例）；XNU `156` 补丁全数合入、`IOPlatformExpert.cpo.json` 已确认无 `-fsanitize=undefined`、76 符号表检查通过生成全新 `kernelcollection-persistent.bin`（`cb59b93b...`） |
| `arm64e` PAC 与签名审计 | `build-native-metal-v2.py`、`rust-pac-rewrite.py`、`codesign -d --verbose=4` | **PASS**：`AUDIT PASS: 50 jump-table br preserved, 55 tail-call br + 599 blr routed through PAC trampolines`；`Mach-O 64-bit bundle arm64e`；`Page size=4096`；`CDHash=f3467d1011a9bdd44837e70cc39b7eddd280fee9` |
| 42 补丁全序列净合入验证 | `git apply --check && git apply`（`0001`–`0042` @ 干净 `aaaa1f9b` 临时 worktree）+ `diff -rq` 与 `series == lock` 校验 | **PASS**：`SERIES_LOCK_OK: 42 entries exact match`、`ALL_42_PATCHES_APPLIED_CLEANLY`、`DIFF_RQ_ZERO_DIFFS`、`0001`–`0041` 未改动 |

## 4. 构建产物与当前部署状态（`/Users/yujiale/muyu-build/native-metal-v2/`）

- **当前启动方式**：**仅构建易失性 RAM 启动镜像**（`boot-native-metal-v2-ram.img`，携带 `muyu-gpu-metal=2 sheng-gpu-preempt=1 piano-dpu-cursor=1 piano-dpu-ubwc=1 ca-metal-stats=1 muyu-cpufreq=95 muyu-cpufreq-mid=85 muyu-cpufreq-prime=95 muyu-cpufreq-idle=15 vm_compressor=2 data-persist=2 data-store-flatten=0 piano-reset-after=240`），**尚未刷入设备或写入 ESP `BOOT.BIN` / UFS 分区**。本轮 XNU + 交互 CPU DVFS 镜像待下一步 `fastboot boot` 上机实测，**当前状态为待实机验证**（RAM 易失启动仍沿用 `k27-deny-exec` 与 `vm_compressor=2`，未触及 UFS 持久化 `launchd` `disabled.plist` 或磁盘交换）。
- `kernelcollection-persistent.bin` 已清缓存全量重编为无 UBSan 156 补丁版（`cb59b93b...`）；`scratch-data-nmv2-ram.img` 继续保留已注入的 Wave 53 `NativeAdrenoMetalV2.bundle` 与 `.publish` 标记。

| 文件 | 大小 (B) | SHA-256 |
| --- | ---: | --- |
| `boot-native-metal-v2-ram.img` | 174,854,144 | `e59956d9a5473817cb76a920101bfe277442d0344f5d93f1015316cc60316dd1` |
| `kernelcollection-persistent.bin` | 112,771,072 | `cb59b93b92fcad51afa38cde4a80b17c3bd10f57bad09454c233dfbdb2d27fe6` |
| `scratch-data-nmv2-ram.img` | 57,924,608 | `5ff11b69e543e0807770e37f98e580bbcffd8b99233e1903bf6dce27ed0b7056` |
| `apple-gpu-nmv2.trustcache` | 451,316 | `c7b322aa4a1a2e0dbd25f61e8bade05fc31bf5d608bbfc2d846a939a9a32bfc0` |
| `muyu.fd` | 3,145,728 | `95ee72818af751b9b2d546af2aaadc8b5f6f72a030306cedad4ee508d508929a` |
| `graphics/NativeAdrenoMetalV2.bundle/Contents/MacOS/NativeAdrenoMetalV2` | 15,134,688 | `a62fe3ff57e6a9651a13dd19c39c651658c7b75eff065357f10345b7038b285a` |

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
- **Wave 48–51 实机遥测（`boot-native-metal-v2-ram.img`，NVRAM `DBGC` 458,463 B，NVRAM SHA-256 `e99c09aa886199815a85ffb8d476834376c75add02fc93790b9fe64263a38d2f`）**：
  - 稳定性与启动：零崩溃 / 零 panic / 零核心转储；`44.11 s` 打开 `AGXAccelerator`，`74.28 s` 输出首帧；53/53 活跃 GPU 心跳均为 `F0` + `G0`（63 次 `gx-off`）；`soc` 峰值 `85.2°C` 时 `gpuCap=0` / `tcap=0`（GPU 零降频）；`4,608+` 次 WS 提交、`3,399` 次零拷贝 `'&BGA'` 翻转（`0 copied`、`0 refused`）。注：`hw-cursor=1 ubwc=1` 已启用，触屏场景实测 `0 hw-cursor`、`0 ubwc`（WindowServer 仍发送线性 `'&BGA'` plane 0）。
  - 帧率与延迟：高负载滚动窗 `PianoDpu: cadence 8` 达成 `901 flips (89.8/s)`，帧间隔 `p50 = 8.50 ms`（`80.0%` 为 120 Hz 帧）、`p95 = 16.75 ms`、`p99 = 17.00 ms`、`mean = 10.14 ms`，`arrive p95 = 9.50 ms / p99 = 11.75 ms`。
  - 稳态滚动 CPU/GPU 耗时分解（8 个 256-CB 窗口 `#2560..#4352`，`avg cb=1.7`，`1,792` 个 CB 共 `48.8` pass/CB：`r3d=35.0/CB`、`t1=38.9/CB`、`sl=23.6/CB`、`d01=36.6/CB`）：ObjC 编码均耗 `4,210 us/帧`（`rp=710`、`drw=779`、`set=880`、`end=89`、`res=452`、`oth=1,301`），Rust 提交均耗 `2,236 us/帧`（`enc=1,287 us/CB`：`p1=725`、`p2e=281`、`p3=259`、`io=123`）。
- **Wave 52 实机遥测（`0041` 包，`boot-native-metal-v2-ram.img` `95dd0233...`，NVRAM `DBGC` 425,901 B / 3,954 行，NVRAM SHA-256 `1a63f28e51d4f828999f1d542442e8d0d2c8938ed47f251fb847a2416d9f17fa`）**：
  - 稳定性与温控：零崩溃 / 零 panic / 零核心转储 / 零 GPU Fault；`41.99 s` 打开 `AGXAccelerator type=0x4147 -> 0`，`72.35 s` 输出首帧；36/36 活跃 GPU 心跳均为 `F0` + `G0`（58 次 `gx-off`）；`1,387` 次零拷贝 `'&BGA'` 翻转（`0 copied`）；`soc` 峰值 `86.8°C` 时仅触发 CPU `band=1` `cpuCap=65/70/55%` 两次，`gpuCap=0` / `tcap=0`（GPU 零降频）。滚动活跃窗 `PianoDpu: cadence 6/7` 达成 `329 / 363 flips`，帧间隔 `p50 = 8.50 ms`（120 Hz）。
  - 重载窗口归一化均值（`#1280..#2048`，共 `1,024` 个 CB、`59.73` pass/CB、`42.29` `r3d`/CB，较 Wave 48–51 的 `48.8` pass/CB 重 **+22.4%**）：按 pass 归一化，`p1/pass` 由 `14.85 -> 12.96 us`（**-12.7%**，未降频 `#1280/#1536` 为 `11.57 / 11.33 us`），`enc/pass` 由 `26.37 -> 23.13 us`（**-12.3%**），`rp/pass` `6.69 us`、`drw/pass` `8.80 us`、`set/pass` `10.12 us`、`end/pass` `0.99 us`；heap 纹理分配均耗 `11.19–12.78 us/张`（含 `makeAliasable` 回收 `1.45–1.67 us` 共 `12.78–14.45 us/张`）。
- **Wave 53 实机遥测（`0042` 包，`boot-native-metal-v2-ram.img` `45105ba4...`，NVRAM `DBGC` `423,556` B / `3,883` 行，NVRAM SHA-256 `d14e4787a6afaa4dde7f8c7bb1a3f5c3becbe2d907013510157fffd7124b9739`）**：
  - 稳定性与温控：零崩溃 / 零 panic / 零核心转储 / 零 GPU Fault；`45,971 ms` 打开 `AGXAccelerator type=0x4147 -> 0`，`76,367 ms` 输出首帧；38/38 活跃 GPU 心跳均为 `F0` + `G0`（另有 55 次 `gx-off`，共 93 条）；9 个 cadence 窗口合计 `1,504` 次翻转；全程 `MuyuThermal: stage=0 band=0`（`soc` 峰值 `80.0°C`、`gpu` `59.6°C`、`gpuCap=0` / `tcap=0`）。
  - 重载 5 窗（`#1024,#1536,#1792,#2048,#2304`，合计 `40,867/40,867` 次 heap 纹理分配、`fail=0`）：`il` **`1.46 us/张`**（`-46.5%`）、`ffi` **`5.64 us/张`**（`-14.2%`）、`lay` **`1.37 us/张`**、单张分配合计 **`11.19 us/张`**（含 `makeAliasable` 回收共 **`12.80 us/张`**）；`p1` `741–845 us/CB`，`p3` `256–308 us/CB`。
  - 瓶颈归因（推动随后 XNU + DVFS 波次）：活跃滚动期 GPU 仅忙 `29–38%`（`cadence 8` `460 flips (45.9/s)`、`iv p50=16.75 ms p95=25.25 ms p99=41.75 ms`、`arrive p50=11.50 ms`；`cadence 9` `388 flips (38.7/s)`、`iv p50=17.00 ms`、`arrive p50=16.25 ms`），而全核 CPU 持续处于 `busy=99/99/99%`（`upd=8,079–11,288 us/帧`）。
- **XNU 内核 + Clutch 调度 + 交互 CPU DVFS 波次（当前 RAM 镜像 `boot-native-metal-v2-ram.img` `e59956d9...`）**：13 个 XNU 性能优化与 Clutch 调度补丁、无 UBSan 全量内核+kext 重编、`MuyuThermalGuard`/`MuyuGpu` 交互 DVFS 升级及 `95/85/95` boot-args 均已离线构建通过，**待实机验证**。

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
