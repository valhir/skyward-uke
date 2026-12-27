# NativeMetal V2 (`AIR -> NIR -> IR3 -> PM4`) on `muyu`

本文档记录将 Xiaomi Pad 7 Pro（`muyu`，SM8635 / `cliffs`，Adreno 735 `chip_id = 0x43030b00`）图形栈从 `m2v + Turnip` 双跳架构切换为零 Vulkan 直出管线 **NativeMetal V2** 的离线构建、适配、双轨切换与验证结果。下文各轮的存储与日志配置分别记录。

## 2026-12-18 RAM 回归记录（`1057a86e` HFI 竞争已定位并闭环）

- **历史失败包**（`ram-integration-1218/live/{0.log,9.log}`，NVRAM SHA-256 `6b7b16ab` 模式 0 / `1057a86e` 模式 9）：
  - 模式 9（`sheng-gpu-delay=0`）：在 `ArmCpu` 启用从核前提前于单核 `cpu0` 早期 `bsd_init` 阶段发出首条 HFI 性能命令（`0x7f`、`P6 g1 k0 e0 t4 n1 167ms`、`S6 ph7 h1 f100 H1 r11 a0 c0 v1`）。`AdrenoHfiStartup.c` 原实现先做 `clock_check(50 ms)` 后轮询 MSGQ，导致 `probeThread` 被抢占 `167 ms` 后即使硬件可能已回复仍触发 `AdrenoHfiStartupTimeout` 并毒化/复位 GMU，阻塞 `gpuOn()`。
  - 模式 0 与模式 9 共现 `WindowServer` 反复 `AMFI: Denying core dump`：已核实与 `QSEED full-panel scaling: unsupported boot geometry` 无关（通过基线同样打印，且模式 0 `piano-dpu=0` 时依然崩溃）；根本原因为 `collection.py` 未编入软件 `IOAccelerator`（无 `NativeSoftGpu`），当 `sheng-gpu-power=0` 或 `0x7f` 阻断导致无 `AGXAccelerator` 发布时，macOS 27.3 `WindowServer` 因 `MTLCreateSystemDefaultDevice() == nil` 中止。模式 0 中 `MuyuThermal` 独立温控运行正常。
- **控制变量复测通过**（[boot-nmv2-hfi-ctrl.img](file://$BUILD_ROOT/native-metal-v2/boot-nmv2-hfi-ctrl.img) `9d2d8fc5...`，`sheng-gpu-delay=1 ifpc=0 preempt=1`，NVRAM SHA-256 `6910af4ecf606a922ad6864b164beb2e6d2f1fbe16bc2ea04dda1beac90f8003`）：
  - 只读 HFI 首命令诊断输出：`MuyuGpu: HFI cold-start status=0 proto=0 stage=8 polls=12 cmd1_polls=2 elapsed=3168us cmd1=165us budget=(polls=1000 wait=100us cmd=50000us tot=2000000us) cmd1_q0=0/0->60/60 cmd1_q1=0/0->4/4`（`P0 g8 kde e0 t0 n6 3ms`）。
  - 零 WindowServer 崩溃、零 AMFI core dump；`23` 次 `AGXAccelerator` 打开（`gl=1`、`NativeSandboxGrantAll` 移除）全部返回 `0`；`117/117` 活跃心跳 `F0/G0`（`q9367`）；**`2,922 / 2,922`（100%）UBWC4 零拷贝翻转**、**`18 / 18` `hw-cursor`（`0 refused`）**、`0 copied` / `0 underrun`；滚动窗 `cadence 6` 达成 **`926 flips (92.5/s，峰值 118 fps)`、`iv p50 = 8,500 us`（120 Hz 占 `91.7%`）**；`MuyuThermal` 峰值 `soc=88.0°C (9832 mW)` `band=1` `gpuCap=0`、`23/23` DCVS `tcap=0`。
  - 叠加对照 `fe94fd20`（`ifpc=1, preempt=1, gl=1`）同步实证 `3,163/3,163` UBWC4 翻转、`100%` 空闲 IFPC 与零崩溃。
- **永久修复（已入库并经 ASan/UBSan + KC 验证）**：
  1. [AdrenoHfiStartup.c](../../drivers/soc/gpu/kits/AdrenoFirmware/AdrenoHfiStartup.c)：轮询循环先 `check_health + AdrenoHfiPoll`，仅在 `AdrenoHfiEmpty` 时检查 `clock_check`（不放大 50 ms 超时预算、保留失败毒化与零盲重发原则，新增 `muyu_hfi_startup_host` 4 个主机用例覆盖）。
  2. [GpuPowerProbe.cpp](../../drivers/soc/gpu/package/GpuPowerProbe.cpp)：`probeThread()` 在 `delay` 之后等待 `armcpu_smp_running` / `processor_avail_count > 1`（最长 `1500 ms` 有界等待），避免显式 `sheng-gpu-delay=0` 撞上单核早期 `bsd_init`。

## 1. 架构切换与基线备份

| 项目 | 旧栈 (`m2v + Turnip`) | 新栈 (`NativeMetal V2`) |
| --- | --- | --- |
| Metal Bundle | `NativeAdrenoMetal.bundle` (`cb1d8e1f...`) | `NativeAdrenoMetalV2.bundle` (`3f95f1fa...`, `14.90 MiB` / `15,628,176 B`, CDHash `b0fb59a219c2759d3b87e5c9974a4fb61913b6d4`) |
| 着色器编译路径 | Metal AIR -> `metal2vulkan` -> SPIR-V -> Turnip NIR -> IR3 | Apple AIR (`mtlb_parser` / `bitcode_reader`) -> `air-to-nir` -> Mesa `FD735` NIR/IR3 (`85fda3b3`) |
| 命令编码路径 | `NativeAdrenoMetal` -> Turnip Vulkan ICD -> MSM/XNU | Rust `metal-plan` + C++ `pm4-a740` -> Rust `backend-xnu-adreno` |
| 运行时动态库依赖 | `libvulkan_freedreno.dylib` + `NativeAdrenoMetal` | **零 Vulkan / 零 Turnip / 零 Homebrew**（仅 macOS 系统库与静态链接 Mesa 编译器） |
| 内核选择器 (`boot-arg`) | 已清理旧双跳用户态栈 | **默认** -> `NativeAdrenoMetalV2` + `IOGLBundleName=AppleMetalOpenGLRenderer`（`muyu-gpu-gl=0` 可关闭） |

Switching 前已创建完整可回滚离线备份（分支与临时标签收口后已并入 `main` 单分支，历史基线提交 hash 保留在 Git 历史中）：
- 切换前基线提交：`f5bdfdb6a5f41e12811e98b27f525256f7ec078a` / `52c791f568fb4d88ed1684fb1730e9ad5a787efb`
- Wave 53 / PR #73 基线提交：`964e6bf`
- 离线 Git Bundle：`$BUILD_ROOT/backups/xiaomipad7pro-macos-pre-nativemetal-20261214.bundle`（`git bundle verify` 通过）
- 当前唯一主分支：`main`

## 2. 上游锁定与 Adreno 735 (`0x43030b00` / `FD735`) 适配摘要

版本锁定见 [pins/native-metal-v2.lock.toml](../../pins/native-metal-v2.lock.toml)，**已从 PR #73 (`aaaa1f9b`) 变基至 `UniXNU/NativeMetal` `main` @ `9ab2d5afa41a32601cbdb9a6d870a22409c403e9`（合入 PR #74 + PR #75）**——将此前 Wave 01–53 的 42 个补丁精简重构为 **7 个高内聚补丁**（`0001`–`0007`，按顺序定义在 [userland/native-metal-v2/patches/series](../../userland/native-metal-v2/patches/series)，并由 [userland/native-metal-v2/README.md](../userland/native-metal-v2/README.md) 索引，与 `pins/native-metal-v2.lock.toml` 逐项、同序一致）：
- [0001-feat-a735-port-Adreno-735-0x43030b00-FD735-support-o.patch](../../userland/native-metal-v2/patches/0001-feat-a735-port-Adreno-735-0x43030b00-FD735-support-o.patch)：Adreno 735（`0x43030b00` / `FD735`、`1.5 MiB` GMEM、3 CCU、`0x17a000` / `0xc0000`、Gen7 硬件寄存器与 `a732_3d_multitile_demote` 渲染策略、AIR `has_early_preamble=false`）适配。
- [0002-perf-a735-adaptive-max_const_frag-480-with-SAFE_CONS.patch](../../userland/native-metal-v2/patches/0002-perf-a735-adaptive-max_const_frag-480-with-SAFE_CONS.patch)：自适应 `max_const_frag=480`（配合 FS 溢出克隆启用 `NM_AIR_FLAG_SAFE_CONSTLEN` -> `256` 重试，`-c480` 缓存版本号）与默认跳过逐条 `F_FULLFSYNC`（改由 `NM_AIR_CACHE_FSYNC=1` opt-in）。
- [0003-feat-a735-WS-DBGC-telemetry-host-mock-v229-parity-an.patch](../../userland/native-metal-v2/patches/0003-feat-a735-WS-DBGC-telemetry-host-mock-v229-parity-an.patch)：`ca-metal-stats=1` DBGC `WS-Metal` 遥测桥接、v229 `host-mock` 测试补齐（`NM_V2_HOST_TEST` 作用域隔离），以及针对固定上游 Mesa `85fda3b36405` 的 `ir3_pipeline.cpp` 编译/链接兼容修复（移除 `ir3_nir_cap_icache_loop_unroll`，内联 no-op `ir3_sched_set_tight_sy_cap` 并跳过无效 tight-sy 重试）。
- [0004-muyu-UBWC4-scanout-support-for-3200x2136-and-UBWI-in.patch](../../userland/native-metal-v2/patches/0004-muyu-UBWC4-scanout-support-for-3200x2136-and-UBWI-in.patch)：Xiaomi Pad 7 Pro `3200x2136` CSOT O81 显示面板 `nativeSize` 匹配与原地 `"UBWI"` 20B 物理页元数据注册（覆盖首帧打标与复用路径，`backend-xnu-adreno` `send_scanout_link` + `mock` 单元测试）。
- [0005-feat-a735-unlock-HW-VSC-GMEM-MSAA-tiled63-preamble-c.patch](../../userland/native-metal-v2/patches/0005-feat-a735-unlock-HW-VSC-GMEM-MSAA-tiled63-preamble-c.patch)：全面解除对抗审查发现的 A735（`0x43030b00`）人工限流与启动排障阻塞（保留 `A740` 默认行为与 `has_early_preamble=false`）：
  - `pm4-a740/src/emitter.cpp`：A735 默认解锁 HW-VSC（`vsc_max_draws_limit = 4096`，对齐 A750）、排除 `a740_prefer_sysmem_1x`、对 HW-VSC pass 开启 `keep_a750_vsc_transient`、删除 `a732_3d_multitile_demote` 并保护 `post_color_tile_limit` / `a740_high_tile_color_demote` 避免体生成后重回 SYSMEM（新增 `muyu_a735_hw_vsc_gmem_retained` 回归）。
  - `air-to-nir/src/air_to_nir_cabi.cpp`：为 `NM_AIR_CHIP_ADRENO_732` 默认开启 `load_shader_consts_via_preamble=true`（仍保持 `has_early_preamble=false` 规避 `a7xx_gen2` HW-VSC 勘误）。
  - `NativeAdrenoMetalV2.mm`：解锁 A735 原生 MSAA（`single_sample=NO`）、`tiled63_mips=YES`、`small_cs_tile63=YES`；8 GiB 机型 `recommendedMaxWorkingSetSize` 按 `min(phys * 3 / 8, 2560 MiB)` 释放；放宽 HiDPI WindowServer UBWC4 扫出上限至 `<= 60 MiB` 与 `640..4352 x 480..2944`（保持普通应用缩放纹理走安全延迟队列 + `"DPUQ"`）；将 3 处 `kern.bootargs` 缓冲从 `1024/2048 B` 扩至 `4096 B` 修复 `2541 B` 合并参数 `ENOMEM` 导致 `ca-triple-buffer=1`/`ca-free-wakeup=1`/`ca-metal-stats=1` 静默失效的问题；在 `initWithAcceleratorPort:` 加入一次性 WindowServer 发现诊断 marker（`0x41470001`/`0x414700ee`/`0x414700ef`）；并在 `nm_v2_clone_compiled_function` 复制 `_binningVariant` / `_binningVariantAttempted` 修复带 Mesa AIR 编译器的 ObjC 测试反射断言。
- [0006-fix-muyu-query-machdep.opd2404_dpu_ubwc_scanout-sysc.patch](../../userland/native-metal-v2/patches/0006-fix-muyu-query-machdep.opd2404_dpu_ubwc_scanout-sysc.patch)：修复 `NativeGopDisplay` 早期启动静态区写异常（`Unexpected fault in kernel static region` @ `_sysctl_register_oid_locked`, `esr=0x9600004f`）——因 `_sysctl__hw_children` 位于只读 `__DATA_CONST`，内核侧改挂可变 `_sysctl__machdep_children`，用户态 `nm_v2_dpu_ubwc_scanout_mode` 优先查询 `machdep.opd2404_dpu_ubwc_scanout`（保留 `hw.` 回退）。
- [0007-feat-muyu-harden-sandbox-shader-cache-fallback-trim-.patch](../../userland/native-metal-v2/patches/0007-feat-muyu-harden-sandbox-shader-cache-fallback-trim-.patch)：用户态沙盒着色器缓存回退 + BO 空闲裁剪 + 跨进程 OOM 回收（`0001`–`0006` 保持字节不变）：
  - `nm_v2_pick_writable_cache_dir` 增补容器化应用沙盒 `<userCaches>/<bundleId>/com.apple.metal/<subName>` 与 `<userCaches>/com.apple.metal/<subName>` 探活；为 AIR（`nm_v2_air_legacy_cache_dirs`）和 MSL（`nm_v2_msl_legacy_cache_dirs` + `nm_v2_msl_extract_cached_mtlb`）补齐旧缓存目录只读回退，且在只读沙盒可写目录缺失时仍计算 SHA-256 摘要。
  - 为 `NMV2SmallBufferSlab` 增加 `_idleSinceNs` 与 `kNMV2SmallBufIdleTtlNs = 2000 ms`，将 `_trimExpiredSmallBufSlabsAtNs:` 接入 `_sweepExpiredIoSurfaceRoots` 与 `unloadShaderCaches`，空池时返回 `UINT64_MAX` 不触发额外唤醒；Rust 侧空闲池裁剪周期同步调至 `2000 ms`。
  - 在 `NMV2DeviceState` 注册 Darwin 通知 `org.unixnu.muyu.gpu-reclaim`（在 `dealloc` 中 `notify_cancel` 清理）；`BoAlloc` / `PVT_MEM` 分配失败走 `_reclaimGpuMemoryForAllocFailure`：先清理本地空闲池，再限流（`250 ms`）广播通知并短等待其它 GPU 进程释放空闲 BO 后重试，不触碰在扫 DPU/IOSurface 与 UBWC4 首次初始化不变式。
- **上游 PR #74 + PR #75 核心特性（直接由 `9ab2d5af` 继承）**：`ca-triple-buffer=1` / `ca-free-wakeup=1` / `finishExternalUpdate:` WindowServer PRI 79R 异步 offload、`<32K px` `MTLHeap` 纹理走 `TILE6_3`、`heap_root_idle` 无锁重叠检查、GPU 时间线延迟 UBWC4 初始化、AIR v115 编译优化及 Bloom 过滤器提交优化。
- **KMD PR #36–#38 移植（`drivers/soc/gpu/drivers/Adreno740/`，跳过 PR #39 `gpu_render_sched` 与 GL broker）**：
  - PR #38：[`NativeAdrenoVm.cpp`](../../drivers/soc/gpu/drivers/Adreno740/NativeAdrenoVm.cpp) `observeStreamsChecked()` 对 `CP_SMMU_TABLE_UPDATE` 期间的瞬态 `ArmSmmu4KStateMismatch` 执行有界重试（最多 64 次，`native_adreno_smmu_observe_diag[12]`）。
  - PR #36：新增 [`NativeAdrenoPhysPageIndex.h`](../../drivers/soc/gpu/drivers/Adreno740/NativeAdrenoPhysPageIndex.h) 与物理页索引 `phys_index_` / `AliasEdge` 追踪，实现无别名导入时的 O(pages) preflight。
  - PR #37：[`NativeAdrenoUserClient.cpp`](../../drivers/soc/gpu/drivers/Adreno740/NativeAdrenoUserClient.cpp) / [`NativeAdrenoMemory.cpp`](../../drivers/soc/gpu/drivers/Adreno740/NativeAdrenoMemory.cpp) / [`NativeAdrenoSubmit.cpp`](../../drivers/soc/gpu/drivers/Adreno740/NativeAdrenoSubmit.cpp) / [`NativeAdrenoPublish.cpp`](../../drivers/soc/gpu/drivers/Adreno740/NativeAdrenoPublish.cpp) 引入 Fix A（非 compositor 且缓存支持的客户端读写导入可请求 WB-IS，`NativeAdrenoParamsImportRwCoherent = 128`，对 WindowServer / uncached / non-IS 拒绝）与 Fix B（两阶段无锁 `dc civac` 完成退休：`NativeAdrenoRetireWorker` 持锁 `beginRetireCompleted` -> 释放 `g.lock` 执行物理 span 并行 `acquireDeviceWrites` -> 回锁 `finishRetireCompleted`、单环顺序阻塞、全域提交互斥与有界 `WaitFence` 超时处理）。
- 历史 Wave 01–53 及 XNU + Clutch 调度 + 交互 CPU DVFS 基线说明：
  - 内核侧保留前述 13 个 XNU 性能与调度补丁（无 UBSan 156 补丁内核 + `CA_RENDER_SERVER`/`FRAME_COMPOSITOR` `CRITICAL | STRICT_TIMERS`）及 Wave 48–49 KMD/Display（Methods 19/20/21、`sheng-gpu-preempt=1`、[`NativeGopDisplay.cpp`](../../drivers/soc/display/NativeGopDisplay/NativeGopDisplay.cpp) / `PianoDpu`）改进。
  - KMD / CPU DVFS 侧：[`MuyuThermalGuard.h`](../../drivers/soc/thermal/MuyuThermalGuard.h) `computeSmartDomainCpuPcts` 将交互期间 `dom1`/`dom2` 拉升并受 85/89/93°C 与 92/99/105°C 温控钳位；[`MuyuGpu.cpp`](../../drivers/soc/gpu/macos/MuyuGpu.cpp) `IOLockSleepDeadline` 50 ms 活跃轮询；RAM 包 CPU DVFS 基线调回 `muyu-cpufreq=80 muyu-cpufreq-mid=70 muyu-cpufreq-prime=72`。
- 上游主干：`UniXNU/NativeMetal` (`main` @ `9ab2d5afa41a32601cbdb9a6d870a22409c403e9`，PR #74 + #75)
- 芯片参数参考：`Allenwdk/NativeMetal` (`feat/a735-bringup` @ `d3eaca6c8faf0c87b8176e7aae148ea77a66ee7d`)
- Mesa 编译器与反汇编器：`85fda3b36405bcaea8bffc64aa4f2651dc90770d`（tree `b72ff1eb2138026ed6aba524770899faabf7d7c8`，包含 `FD735` 定义）
- PAC 改写脚本：`Allenwdk/UniXNU` [`userland/native-metal-v2/rust-pac-rewrite.py`](../../userland/native-metal-v2/rust-pac-rewrite.py)（启用 `--retag-uuid`）

Adreno 735（`a7xx_gen2`，对应头文件常量 `NM_ADRENO732_CHIP_ID` = `0x43030b00`）核心差异：
- **GMEM / CCU 几何**：`1.5 MiB` GMEM（`1,572,864` B / `0x180000`），3 个 CCU，`NM_A732_GMEM_COLOR_CCU_OFFSET = 0x17a000`，`NM_A732_SYSMEM_COLOR_CCU_OFFSET = 0xc0000`。
- **硬件寄存器魔数**（`IbWriter`）：`UCHE_CACHE_WAYS = 0`、`TPL1_DBG_ECO_CNTL1 = 0x00040724`、`PC_UNKNOWN_9E24 = 0x01585600`、`RB_DBG_ECO_CNTL = 1`。
- **编译器与渲染策略**：`air-to-nir` 禁用 `has_early_preamble`（`a7xx_gen2` 约束），`pm4-a740` 启用 `a732_3d_multitile_demote` 混合策略与零绘制线性 SYSMEM 路由（Wave 50 修复瞬态深度 + 线性 `LOAD` 保持 HW VSC GMEM）；在 `nm_air_compiler_create()`（Gen7）中 `max_const_geom = 256`、`max_const_frag = 480`（Wave 50，计算管线 `max_const_compute = 512`，版本号 `v36-...-c480`），配合链接溢流时克隆 FS 使用 `NM_AIR_FLAG_SAFE_CONSTLEN`（`max_const_safe = 256`）避免 `QuartzCore` `fixed_frag_lph_cpf` 与 `fixed_vert_lph_gen` 合并超 `512` 返回 `-13`。
- **KMD 兼容性与工程化收尾**：[`MuyuGpu.cpp`](../../drivers/soc/gpu/macos/MuyuGpu.cpp) 支持 ABI v2（Methods 1..18）及 Modern Submit ABI（Methods 19/20/21 manifest 提交与 `surface_gen`，`5f5ca03`）；`AGXAccelerator::start` 无条件挂载 `MetalPluginName="NativeAdrenoMetalV2"` 并默认挂载 `IOGLBundleName="AppleMetalOpenGLRenderer"`（保留 `muyu-gpu-gl=0` 逃生开关，旧 `m2v + Turnip` 及 `muyu-gpu-metal` 选择器已在清理旧图形栈时移除）；[`MuyuGpu.cpp`](../../drivers/soc/gpu/macos/MuyuGpu.cpp) 与 [`GpuPowerProbe.cpp`](../../drivers/soc/gpu/package/GpuPowerProbe.cpp) 移除了未使用的 iPadOS/ForSheng 桩与冗余 `NativeSandboxGrantAll`（XNU 仅按 `NativeSandboxGrantProcess="WindowServer"` 放行，`AGXDeviceUserClient` 常规客户走系统 Seatbelt + `type` 校验）；[`NativeAdrenoProfile.cpp`](../../drivers/soc/gpu/drivers/Adreno740/NativeAdrenoProfile.cpp) 与主机测试对齐 `0x43030b00` 为 `Adreno735` / `gen71100`；[`drivers.py`](../../tools/build-support/drivers.py) `gpu_driver()` 已清零全部 7 个 `-Wno-*` 编译屏蔽。
- **默认参数转正与逃生开关（同步记录于 [`boards/muyu/board.toml`](../../boards/muyu/board.toml) `[gpu.defaults]`）**：`sheng-gpu-power=9`（`=0` 关闭）、`muyu-gpu-gl=1`（`=0` 关闭 OpenGL-over-Metal）、`muyu-gpu-llcc=3`（`=0` 关闭）、`sheng-gpu-dcvs=1`（`=0` 关闭）、`sheng-gpu-ifpc=1`（`=0` 关闭）、`sheng-gpu-acd=1`（`=0` 关闭）、`sheng-gpu-preempt=1`（`=0` 单环 FIFO，`=2` 双环普通抢占）、`sheng-gpu-owned-coherent=1`（`=0` 关闭）、`sheng-gpu-delay=1`（`=0` 取消延迟）、`piano-dpu=2`（`=0` 关闭），以及 flip 模式下 `piano-dpu-ubwc=2`（`=0` 关闭）与 `piano-dpu-cursor=1`（`=0` 关闭）。（注：`board.toml` `[gpu.defaults]` 仍保留 `metal_plugin = "NativeAdrenoMetalV2"` 等声明，`MuyuGpu.cpp` 已不再解析 `muyu-gpu-metal`。）
- **Publish 标志**：`NativeAdrenoMetalV2.mm` 启动检查 `Library/GPUBundles/NativeAdrenoMetalV2.publish`。注：PR #75 首版 RAM 镜像（Dec 17 20:02 `272244b6...`）因 `stage-metal-seed.py` 漏传 `--publish-marker NativeAdrenoMetalV2.publish`，导致 `initWithAcceleratorPort:` 返回 `nil`、WindowServer 回退打开 `IOGPUAccelerator type=0x5 -> 0xe00002c7` 并连续崩溃循环（`AMFI: Denying core dump`）。现已在构建流程强制注入并只读挂载复核 `NativeAdrenoMetalV2.publish`。
- **120/144 Hz 零拷贝显示闭环升级（`GopLayerRoles` + `DpuSlices` + 端到端 UBWC4 + Band-1 温控拐点）**：
  - **2 层 IOMFB 与硬件光标角色（`hw-cursor`）**：[`NativeGopDisplay.cpp`](../../drivers/soc/display/NativeGopDisplay/NativeGopDisplay.cpp) 与 [`GopCompose.h`](../../drivers/soc/display/NativeGopDisplay/GopCompose.h)、[`GopLayerRoles.h`](../../drivers/soc/display/NativeGopDisplay/GopLayerRoles.h) 将 `IOMFBNumLayers.MaxNumLayers` 提升至 `2`（支持 `native-gop-display-layers` 覆写），发布 `IOMFBRGBSupportsCursorOnSCLregionKey=true` 并禁用 YUV 拆层（`IOMFBYUVSupportKey=false` / `IOMFBYUV420UnSupported=true` / `IOMFBYUVPackedUnSupported=true`），按几何动态识别光标层与主平面，在 DMA4 拒绝时无损回退合成路径。
  - **SM8635 `DpuSlices` 与时间轴反馈**：[`DpuSlices.cpp`](../../drivers/soc/display/PianoDpu/DpuSlices.cpp)、[`DpuRefresh.h`](../../drivers/soc/display/PianoDpu/DpuRefresh.h)、[`DpuModeSwitch.h`](../../drivers/soc/display/PianoDpu/DpuModeSwitch.h) 与 [`SwapChainTimeline.h`](../../drivers/soc/display/SwapChainTimeline.h) 实现 CSOT O81（`htotal=572/477`, `vtotal=2310/4620`, `158,558,400 Hz`）60/120 Hz VFP 与 144 Hz HFP 切换及 `PresentFeedbackTracker` / 硬件 VSync 边沿反馈，解决 `ErhaiDpuBoard.h` 与 `pianodpu::slices` 命名空间冲突（重命名为 `kBoard*`）。
  - **端到端 UBWC4 零拷贝扫出协议与 `"DPUQ"` 实显槽位校验（`Metal V2 ↔ KMD ↔ NativeGopDisplay ↔ PianoDpu`）**：新增 [`MuyuGpuUbwc.h`](../../drivers/common/include/MuyuGpuUbwc.h)；[`NativeAdrenoPublish.cpp`](../../drivers/soc/gpu/drivers/Adreno740/NativeAdrenoPublish.cpp) 使用独立叶锁 `g.ubwc_lock` 维护 64 槽 PA 索引注册表（兼容 4 KiB 临时探测 BO 与伴随描述符释放），并新增 32 槽 DPU 实显 PA 环追踪（`native_adreno_dpu_note_pa` / `native_adreno_dpu_pa_seen` / `native_adreno_ubwc_forget_pa` 同步清理）；[`NativeAdrenoUserClient.cpp`](../../drivers/soc/gpu/drivers/Adreno740/NativeAdrenoUserClient.cpp) 在 `setMetadata` 处理 `"DPUQ"` (4 B，仅在 `native_adreno_dpu_pa_seen(pa)` 命中时返回成功，否则返回 `kIOReturnNotFound`)、`"UBWC"` (28 B 伴随)、`"UBWI"` (20 B 原地) 并严格校验 `4096/256/64` 对齐；[`MuyuGpu.cpp`](../../drivers/soc/gpu/macos/MuyuGpu.cpp) 记录 `gMetalPluginName` 并打印 `MuyuGpu: %s reads MetalPluginName (%s)` 诊断日志、暴露 `"muyu-gpu-ubwc"` 平台查询；[`NativeGopDisplay.cpp`](../../drivers/soc/display/NativeGopDisplay/NativeGopDisplay.cpp) 暴露 `machdep.opd2404_dpu_ubwc_scanout` sysctl 并在 `dpuFlip()` 查询填充双平面 UBWC4 请求（默认开启 `piano-dpu-ubwc=2`）。
  - **GPU DCVS L11 Turbo 解锁与双环抢占（`sheng-gpu-preempt=2`）**：[`MuyuGpuDcvsPolicy.h`](../../drivers/soc/gpu/package/MuyuGpuDcvsPolicy.h) 将 `kDragTurboHoldNs` 扩至 `250 ms`，下调高频/拖拽 Turbo 门限（`turboHighStreak >= 45%`、`dragDeadlineStreak >= 40%`，单窗 `>75%` 或 `runNs >= 24 ms` 或 `deadlineBoost && >=45%` 立即冲 L11，降档门限 `<=32%` 连 4 窗），并在外部纯 RAM 打包脚本（`pack-nmv2-ram.py`，位于构建目录）中通过 `sheng-gpu-preempt=2` 启用双环抢占（内核驱动默认仍为 `1`）。
  - **Band-1 交互 CPU 温控拐点调整**：[`MuyuThermalGuard.h`](../../drivers/soc/thermal/MuyuThermalGuard.h) 将 Smooth Band 1（`85–89°C`）钳位调整为 `dom0=58%, dom1=65%, dom2=64%`（保持 `dom0 <= 58%`, `dom1 <= 65%`，提高交互 Prime-X4 预算至 `64%`）。

## 3. 离线验证结果（对抗审查全修 + Patch `0005` + 门禁全绿实测）

| 验证项 | 命令 / 范围 | 实际观测结果 |
| --- | --- | --- |
| Display GOP 主机测试 | `c++ -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined ... gop_host.cpp` | **PASS**（`ok: 2592 checks, 0 failures`，含 `testLayerRoles()`） |
| Display DPU SM8635 主机测试 | `c++ -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined ... muyu_dpu_host.cpp` | **PASS**（`ALL SM8635 PIANODPU HOST TESTS PASSED!`，含 VFP 60/120 Hz 与 HFP 144 Hz 切换及 underrun 回退） |
| KMD & 独立温控主机测试（ASan/UBSan） | `bash drivers/soc/gpu/include/tests/run.sh --sanitize`、`bash drivers/soc/gpu/macos/tests/run-host-tests.sh`、`bash drivers/soc/thermal/tests/run-host-tests.sh` | **PASS**：`gpu_display_adversarial_host`（`213 checks, 0 failures`）、`spmi_lock_host`、`scm_lock_host`、`wcn_rails_host`、`mm_votes_host`、`gpu_preset_host`、`extra_ram_host`、`muyu_gpu_dcvs_host`、`muyu_gpu_llcc_host`、`muyu_ifpc_pwrup_host`（含 `Adreno735` / `gen71100`）、`muyu_submit_manifest_host`、`muyu_hfi_startup_host`（含 `167ms` 抢占延后 ACK 与毒化拒绝重发 4 用例）、`muyu_thermal_host`、`governor_host`、`muyu_rpmh_cmddb_host` 全部 PASSED |
| `MuyuGpu` 零告警屏蔽 KC 构建 | `python3 tools/build --output $BUILD_ROOT/native-metal-v2 --inputs $MUYU_INPUTS --persistent-data collection` | **PASS**：移除 `gpu_driver()` 全部 7 个 `-Wno-*` 参数并在严格 `-Wall -Wextra -Werror` 下无告警编译全部 48 个目标文件；`MuyuThermal` (341)、`MuyuGpu` (2701)、`PianoDpu` (363)、`NativeGopDisplay` (873) 无错链接；KC 内验证含 `IOGLBundleName` / `AppleMetalOpenGLRenderer` / `Adreno735` / `NativeAdrenoMetalV2` / `MuyuGpu: HFI cold-start status=` 且无 `NativeSandboxGrantAll` / `Adreno732` |
| C11 头文件严格检查 | `cc -std=c11 -Wall -Werror -I schema/include -fsyntax-only` (`command_batch.h`) | **PASS**（exit 0） |
| Schema 契约校验 | `python3 tools/verify_schemas.py` | **PASS**（`4 schemas validated (35 structs, 0 implicit padding)`、`C++ schema_layout_test`、`native_metal_schema` 4/4、跨语言全绿） |
| Rust 核心 3 crate（严格 `-D warnings`） | `RUSTFLAGS="-D warnings" cargo test -p native-metal-schema -p metal-plan -p backend-xnu-adreno` | **PASS**（`4 + 24 + 50 = 78/78`，0 告警） |
| Rust FFI crate（保留上游未改代码） | `cargo test -p native-metal-v2-ffi -- --test-threads=1` | **PASS**（`39 passed; 0 failed`） |
| C++ PM4 + Shim ASan/UBSan | `compiler_shim_test` 与 `pm4_a740_test`（`-fsanitize=address,undefined`） | **PASS**（含 `muyu_a735_gmem_profile`、`muyu_a735_hw_vsc_gmem_retained` 与 `NM_ADRENO732_CHIP_ID` shim 用例） |
| ObjC++ Host Runtime（双模式全绿） | `python3 tools/run_objc_tests.py` 及 `--mesa-src ... --mesa-build ...` | **PASS**（两种编译模式均 `ALL NMV2 OBJC++ HOST RUNTIME TESTS PASSED`，含 `NM_AIR_CHIP_ADRENO_732` MSAA 与 `_binningVariant` clone 校验） |
| `arm64e` PAC 与 seed 挂载复核（Patch `0007` + `MuyuThermal` 独立拆分最新包） | `build-native-metal-v2.py`、`stage-metal-seed.py`、`tools/build --persistent-data collection`、`pack-nmv2-ram.py` | **PASS**：`AUDIT PASS: 51 jump-table br preserved, 55 tail-call br + 607 blr routed through PAC trampolines`；`Page size=4096`；`CDHash=b0fb59a219c2759d3b87e5c9974a4fb61913b6d4`；`stage-metal-seed.py` 输出 `+2 CDHash(es): 21734427bf754036fe5a3dda9340414c4f437e8e b0fb59a219c2759d3b87e5c9974a4fb61913b6d4` 并注入 `NativeAdrenoMetalV2.publish`；`collection-persistent.log` 确认 `MuyuThermal`（341 pointers）与 `MuyuGpu`（2713 pointers）均无错链接；`pack-nmv2-ram.py` 生成 `175,108,096 B`（`167.00 MiB`）纯 RAM 启动镜像 |
| 7 补丁全序列净合入验证（Patch `0007`） | `git apply --check && git apply`（`0001`–`0007` @ 干净 `9ab2d5af` 临时 worktree）+ `diff -rq` | **PASS**：7 条补丁依次无冲突合入，`diff -rq` 输出空（`PARITY_CHECK_7=PASS`），`0001`–`0006` SHA-256 字节零变化 |
| Patch `0007` 用户态离线全套门禁 | `command_batch.h` C11 严格检查、`verify_schemas.py`、`RUSTFLAGS="-D warnings" cargo test`、`cargo test -p native-metal-v2-ffi -- --test-threads=1`、`run_objc_tests.py`（标准 + `--mesa-src/--mesa-build` 双模式） | **PASS**：C11 exit 0；Schema 4/4；Rust 严格 3 crate `4+50+24=78/78`（0 告警）；FFI `39/39`；ObjC++ 双模式 `ALL NMV2 OBJC++ HOST RUNTIME TESTS PASSED`（含 `test_small_buf_slab_idle_trim`、`test_cross_process_gpu_reclaim_notify`、`test_sandbox_metal_cache_and_legacy_fallback`） |

## 4. 构建产物与当前部署状态（`$BUILD_ROOT/native-metal-v2/`）

- **当前启动方式**：**仅构建易失性 RAM 启动镜像**（`boot-native-metal-v2-ram.img`，`167.00 MiB < 240 MiB`）。本版 `pack-nmv2-ram.py` 已**移除**已转正的默认 GPU/OpenGL/UBWC4/hw-cursor 显式 boot-arg（仅保留 `piano-dpu=2 piano-dpu-flip=4 piano-dpu-cadence=10 ca-metal-stats=1 ca-free-wakeup=1` 等与 `data-persist=2 data-store-flatten=0 piano-reset-after=240`），用于纯 RAM 验证默认开启行为，**尚未刷入设备或写入 ESP `BOOT.BIN` / UFS 分区**。
- **纯 RAM 对比与 20 分钟长稳验证命令（零写入持久化分区）**：
  - 240 s 自动复位的默认转正校验：`fastboot boot $BUILD_ROOT/native-metal-v2/boot-native-metal-v2-ram.img`
  - 20 分钟桌面应用矩阵与长稳包（`piano-reset-after=1200`、默认全开 + HFI 永久修复）：`fastboot boot $BUILD_ROOT/native-metal-v2/boot-nmv2-soak-20m.img`
  - 桌面应用矩阵**待实机逐项实测**（启动 `boot-nmv2-soak-20m.img` 后记录）：OpenGL 应用渲染与 `ioreg -r -c AGXAccelerator -l | grep -E "MetalPluginName|IOGLBundleName|NativeSandboxGrant"`、Chrome WebGL2 / WebGPU、Safari WebGPU、VS Code（Electron）、Patch `0007` `~/Library/Caches/com.apple.metal` 与容器目录二次启动命中，以及 10–15 分钟长稳无掉帧/花屏/OOM。

| 文件 | 大小 (B) | SHA-256 |
| --- | ---: | --- |
| `boot-native-metal-v2-ram.img`（`240s` 默认栈） | 175,108,096 | `a3affb02725e8edc62f96c928d7e2b4847cd2516e6d119b08f0debf79c844f7f` |
| `boot-nmv2-soak-20m.img`（`1200s` 应用矩阵/长稳） | 175,108,096 | `b59cb68e462b2cc40a8dd230e238462db93fe3daf6e817eac76597495ccfc7fe` |
| `kernelcollection-persistent.bin` | 112,771,072 | `1fa407217c49037b6fdd3b12100ad96829ce1146afb45dc2f3eaece709ce669c` |
| `scratch-data-nmv2-ram.img` | 58,178,544 | `77126e1e8c71bc127a3997389171ad42d95a77aab5254483f93242c80ae8350a` |
| `apple-gpu-nmv2.trustcache` | 451,340 | `9dfc999ed92e5a82abdadec2f94fa2701970c639894bc376ca4340277b237812` |
| `muyu.fd` | 3,145,728 | `95ee72818af751b9b2d546af2aaadc8b5f6f72a030306cedad4ee508d508929a` |
| `graphics/NativeAdrenoMetalV2.bundle/Contents/MacOS/NativeAdrenoMetalV2` | 15,628,176 | `3f95f1fac02bee0a3a1c642151323c248c3c06fcb10f164daf3e660255f795f3` |

### Wave 47-A `WS-Metal` heap 纹理分配分段遥测字段说明
仅当 `WindowServer` 且内核启动参数包含 `ca-metal-stats=1` 时，`logPassEmitPeriodic` 会在现有遥测通道附带 3 行短字段（关闭时零开销）：
- `htc=<calls>/<ok>/<fail> rc=<dealloc_cnt>/<dealloc_us> al=<alias_cnt>/<alias_us>`
- `hto=<allocOffset_us>/<layout_us>/<ffi_total_us>/<objc_alloc_copy_us>`
- `htr=<rust_calls>/<ubwc_inits> <lock_wait_us>/<in_lock_us>/<ubwc_memset_us>/<pw_lock_us>`

## 5. 真机验证记录与日志边界

在平板 `<target-unit>`（`muyu` 槽位 `_a`）全程仅使用 `fastboot boot` + `data-persist=2 data-store-flatten=0` 零写入 UFS 实测（注：原始 `DBGC` 设备日志保存于对话与本地转储目录，未纳入本 Git 仓库）：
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
- **PR #75 首版（Dec 17 20:02 `272244b6...`）实机反馈**：实机启动出现 WindowServer 反复崩溃黑屏（`WindowServer opens IOGPUAccelerator type=0x5 -> 0xe00002c7`、`opens MetalPluginName`、`AMFI: Denying core dump for pid ...`），已定位为 `scratch-data-nmv2-ram.img` 遗漏 `NativeAdrenoMetalV2.publish` 标志文件所致。
- **240 s 集成验收实测（`boot-native-metal-v2-ram.img` `65e6d52c...`，NVRAM `DBGC` `414,422` B / `3,763` 行，SHA-256 `4c22db3cb5b3e574b94f5cebce436265ad6090c200f9349bbe98ac121481a724`，Patch `0007` + 独立 `MuyuThermal` `seenDisplayOn` 修复）**：
  - 稳定性与挂载：`WindowServer`（`46.76 s`）与 15+ 系统/沙盒进程（`Finder`、`System Settings`、`GeneralSettings`、`NotificationCenter`、`WallpaperAgent`、`VTDecoderXPCService` 等）正常打开 `NativeAdrenoMetalV2`（`0` 崩溃、`0` AMFI 转储、`0` GPU recovery / hang / fault / timeout）；`WS-Metal #1024` 稳态 `wsa=256/0/256`（100% 异步）、`htx=7,424/55,095`（`7.42 us/纹理`）。
  - 显示零拷贝与 120 Hz：INTF1/INTF2 实测 `119.877 Hz`；**`554 / 554`（100%）`ubwc` 零拷贝翻转**、**`30 / 30` `hw-cursor`（`req 30 refused 0`）**、**`0 copied` / `0 underrun`**（`hw-latch 553 / hw-vsync 230 / fallback 2`）；活跃滚动窗 `cadence 6` 达成 `318 flips (31.7/s，峰值 102 fps)`，**`iv p50 = 8,500 us`（`88.1%` 落在 120 Hz 档）**、`p95 = 16.75 ms`、`p99 = 33.50 ms`（桌面启动并发编译期 `cadence 4` 出现过单次 `173.1 ms` fence wait 尖刺，稳态回落至均值 `671 us`）。
  - 硬件电源、LLCC 与温控：`LLCC v50` `banks=4` `scid1/9/11=ok(0x2->0x1)` + `GBIF_SCACHE cntl0=0x2500 / cntl1=0x1294a529` 校验通过；31/31 活跃心跳全 `F0/G0`（`87` 次 `gx-off`，`q5393/f1524`）；23 个 DCVS 窗口全 `tcap=0 pcap=0 ecap=0`（空载 `ifpc=100% / 255 MHz`，活跃冲至 `1100 MHz L11`）；`MuyuThermal` `seenDisplayOn` 修复后无早停 park，峰值 `soc=77.3°C (9523 mW)` 全程 `stage=0 gpuCap=0`、`MuyuBusDcvs` `12x H<->M kr=0`。
- **生态补齐与默认转正纯 RAM 冒烟实测（`boot-native-metal-v2-ram.img` `95e5ad35...`，NVRAM `DBGC` `441,048` B / `4,021` 行，SHA-256 `fe94fd20b8828ffaee8790438a81c680644c910a2a602fb6d0411f5dc455dd36`）**：
  - **无显式开关默认启动验证**：`boot-args` 不含 `sheng-gpu-power` / `muyu-gpu-metal` / `muyu-gpu-gl` / `muyu-gpu-llcc` / `sheng-gpu-dcvs` / `sheng-gpu-ifpc` / `sheng-gpu-preempt` / `piano-dpu-ubwc` / `piano-dpu-cursor`，系统仍按默认自动拉起 `MuyuGpu: starting Adreno 735 (SM8635 cliffs, gen7_11_0) bring-up mode=9`、`AGXAccelerator started on NativeAdrenoGpu (MetalPluginName NativeAdrenoMetalV2, track=2, gl=1)`、`IFPC enabled`、`DCVS armed`、`SM8635 LLCC v50 activate (banks=4): scid1/9/11=ok`、`GBIF_SCACHE enabled` 及 `hw-cursor=1 ubwc=1`。
  - **去 `NativeSandboxGrantAll` 与客户端挂载**：WindowServer（`43.42 s`）与 `Finder`、`System Settings`、`GeneralSettings`、`System Information`、`WallpaperLegacyExte`、`VTDecoderXPCService`、`avconferenced`、`NotificationsSettin` 等共 `27` 次 `AGXAccelerator type=0x4147 -> 0` + `1` 次 `0x4148 -> 0` 全部放行，**`0` GPU MACF 拒绝 / `0` 崩溃 / `0` AMFI 转储**；`WS-Metal #5376` 累计 `s=188674`，`htx=4002/29117`（`7.28 us/纹理`）。
  - **高负载 DCVS、显示零拷贝与温控**：INTF1/INTF2 `119.861 Hz`，累计 **`3,163 / 3,163`（100%）`ubwc` 零拷贝翻转**、**`23 / 23` `hw-cursor`（`0 refused`）**、**`0 copied` / `0 underrun`**；活跃窗 `cadence 8` `559 flips (54.3/s，峰值 91 fps)`，`iv p50 = 8,500 us`（120 Hz）。50/50 活跃心跳全 `F0/G0`（`q9792`、`68` 次 `gx-off`、`0` recovery/hang/fault）；高负载窗 `DCVS 10s: busy=52% ifpc=0% avg=1029MHz top11=62% tcap=0`；`MuyuThermal` 峰值 `soc=90.7°C (9989–12763 mW)` 时平滑切至 CPU `band=2`（`dom=58/48/40`），全程 `gpuCap=0` / `tcap=0`。
  - **待测项（本次 240 s 冒烟未覆盖）**：实际启动 OpenGL / Chrome WebGL2 / WebGPU / Safari WebGPU / VS Code 应用验证渲染输出与 `com.apple.metal` 沙盒着色器缓存命中率，以及放宽 `piano-reset-after` 后的 15 分钟连续长稳与 `muyu-reclaim` 高压内存回收验证。

## 6. 实机 10 分钟稳定性验收清单与回退路径

临时 RAM 启动验证（零写入 UFS）：

```bash
fastboot boot $BUILD_ROOT/native-metal-v2/boot-native-metal-v2-ram.img
```

10 分钟连续负载验收标准（交互滚动 + Safari/WebKit + System Settings + Finder + 3D/视频 + 多窗口切换）：
1. **稳定性与容错**：`0` GPU recovery / reset、`0` SMMU fault、`0` GPU page/opcode fault、`0` 进程因 GPU/Shader 缓存崩退。
2. **显示零拷贝与 UBWC**：`PianoDpu` / `NativeGopDisplay` `0` UBWC error、`0` copied（无线性降级拷贝）、活跃滚动期 `120 Hz` 帧间隔 `p50 <= 9 ms`。
3. **内存与跨进程回收**：Wired 内存长稳无只增不减；闲置 `2000 ms` 后小块 BO slab/缓冲池自动退还，高压下 `org.unixnu.muyu.gpu-reclaim` 生效无 OOM 黑屏。
4. **沙盒着色器缓存**：Safari / Finder / System Settings 二次冷启动命中 `com.apple.metal` 沙盒持久化缓存（或旧路径只读回退），无持续卡顿。

回退路径：
1. **设备易失启动回退（断电/超时重启）**：因未刷写 ESP `BOOT.BIN` 或 UFS 分区，触发 `piano-reset-after=240` 看门狗或重启后设备即回到既有持久化系统状态。
2. **Git 历史提交参考**（仓库已收敛至 `main` 单分支并移除旧 `userland/metal`、`userland/turnip`）：
   - Wave 53 / PR #73 节点提交：`964e6bf`
   - 冻结里程碑提交：`d11d854`（Wave 47-B 实机基线 + Wave 47-C 审查清理 + KMD 测试闭环，38 补丁）
   - 切换前基线提交：`52c791f568fb4d88ed1684fb1730e9ad5a787efb` / `f5bdfdb6a5f41e12811e98b27f525256f7ec078a`
3. **离线 Git Bundle 恢复**：从 `$BUILD_ROOT/backups/xiaomipad7pro-macos-pre-nativemetal-20261214.bundle` 克隆或解包恢复。

## 7. 内置只读共享着色器缓存与后续 TODO

- **当前方案（`0012` + `0013` + `tools/pack-air-cache-overlay.py`）**：
  - 将设备上由 `WindowServer`、`replayd`、`Safari`、`WebKit.GPU` 在 `-nospill2` 下生成的 `.nmir3` 项打包进 `System/Library/Extensions/NativeAdrenoMetalV2.bundle/Contents/Resources/air-cache.nmpack`（`NMAIRPK1` 只读共享 `mmap`）并附带 `air-cache.provenance.json`（记录来源镜像、bundle SHA、编译器版本号、条目数与 pack SHA）。
  - 查找顺序（`0012`）：只读 `seedPack` → `sysCacheDir` → `seedDir` → 进程可写 `cacheDir`。
  - **为何设备生成的缓存目前可接受**：`nm_air_cache_compute_key()`（`air_cache.cpp:580`）和 `decode_cache_blob()`（`air_cache.cpp:1037-1040`）同时对 `nm_air_compiler_revision()` 做哈希与精确字符串比对，版本号（如 `-nospill2`）一变旧缓存即自动失效，不会错用过期 IR3。
- **长期 TODO（本轮不做）**：在主机侧直接从 seed 中的系统 `metallib` 离线编译生成 `air-cache.nmpack`（参考 `UniXNU-sheng` 的 `stage-priming-ios-cache.py` 与 `stage-quartzcore-ios-cached-image.py`），消除首次设备预热依赖。
- **`ir3_spill::compute_next_distance()` 内存调研结论（暂不打 `0014`）**：
  - 根因：`mesa-nativemetal/src/freedreno/ir3/ir3_spill.c:287-322` 为每个基本块分配两个长度为 `definitions_count` 的稠密 `unsigned` 数组（`next_use_start` / `next_use_end`，共 `8 * block_count * definitions_count` 字节），且 `compute_block_next_distance()`（`ir3_spill.c:205,241,257-265`）每次迭代全量 `memcpy` + 线性扫描；实测 `fixed_frag_lph_cpf spec=Xghfc` 冷编译峰值 `2.20 GiB` / `>38 s`（`WebKit.GPU` 达 `1.98 GiB` / `~45 s`）。
  - 好消息：除 `ir3_spill.c:70-71, 205, 241, 258-262, 275-276, 290-297` 外，外部仅在 `ir3_spill.c:1349` 读取一次 `next_use_start[def->name]`，**完全局限在 `ir3_spill.c` 单文件内**。
  - 可行改造方向：改用按块 `live_in` / `live_out` 稀疏索引的 `(def, dist)` 数组或哈希表，将空间与单轮迭代复杂度从 `O(blocks * definitions_count)` 降至 `O(blocks * avg_live_defs)`（预期峰值可从 `2.2 GiB` 压至 `<50 MiB`）。
  - **本轮未直接打 `0014` 的原因**：`ir3_spill.c` 位于锁定的上游 Mesa 仓库（`manifests/mesa_pin.json` `85fda3b36405bcaea8bffc64aa4f2651dc90770d`），不在 `NativeMetal` 补丁序列内；修改需维护独立 Mesa 补丁并重编双端 `libfreedreno_ir3.a`，存在引入回归风险，按“做不稳只交调研结论”策略留待下一波专项落地。
