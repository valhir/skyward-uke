# NativeMetal V2 (`AIR -> NIR -> IR3 -> PM4`) on `muyu`

本文档记录将 Xiaomi Pad 7 Pro（`muyu`，SM8635 / `cliffs`，Adreno 735 `chip_id = 0x43030b00`）图形栈从 `m2v + Turnip` 双跳架构切换为零 Vulkan 直出管线 **NativeMetal V2** 的离线构建、适配、双轨切换与验证结果。所有操作均未触及平板持久化分区。

## 1. 架构切换与基线备份

| 项目 | 旧栈 (`m2v + Turnip`) | 新栈 (`NativeMetal V2`) |
| --- | --- | --- |
| Metal Bundle | `NativeAdrenoMetal.bundle` (`cb1d8e1f...`) | `NativeAdrenoMetalV2.bundle` (`974d9c6a...`, `14.40 MiB`) |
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

版本锁定见 [pins/native-metal-v2.lock.toml](../pins/native-metal-v2.lock.toml)，全套 **36 个补丁**（`0001`–`0036`，Wave 46 冻结功能基线 `ac32ba4 wave45-46 baseline` 之上叠加 Wave 47-A 门禁修复与 heap 纹理分段计时插桩 `231bf09 wave47-gate-green baseline`）按顺序定义在 [userland/native-metal-v2/patches/series](../userland/native-metal-v2/patches/series)，并由 [userland/native-metal-v2/README.md](../userland/native-metal-v2/README.md) 索引，与 `pins/native-metal-v2.lock.toml` 逐项、同序一致：
- 基础适配补丁：[0001-adreno735-gen71100-support.patch](../userland/native-metal-v2/patches/0001-adreno735-gen71100-support.patch) 与 [0002-cap-vs-fs-constlen-256.patch](../userland/native-metal-v2/patches/0002-cap-vs-fs-constlen-256.patch)。
- 性能与收尾补丁序列：`0003`–`0035`（覆盖 120 Hz、GMEM/SYSMEM、FB-fetch、DCVS/温控协同、PSO/DAG/UCHE、compact bindless 与 Wave 45–46 紧凑渲染流/切片直出）。
- Wave 47-A 门禁回绿与分段计时：[0036-wave47-gate-green-heap-tex-subtimers.patch](../userland/native-metal-v2/patches/0036-wave47-gate-green-heap-tex-subtimers.patch)（修复 `command_batch.h` C11 `<stdbool.h>` 与 ObjC 返回值 `__unsafe_unretained`；在 `nm_v2_ws_telemetry_enabled()` 门控下为 heap 纹理分配路径加入 ObjC/Rust/dealloc 分段计时，零渲染行为改动）。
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

## 3. 离线验证结果（Wave 47-A 门禁与插桩实测）

| 验证项 | 命令 / 范围 | 实际观测结果 |
| --- | --- | --- |
| C11 头文件严格检查 | `cc -std=c11 -Wall -Werror -I schema/include -fsyntax-only /tmp/probe.c`（及全部 4 个公开头） | **PASS**（exit 0，补齐 `command_batch.h` `<stdbool.h>` 后 `command_batch.h`/`fence_contract.h`/`resource_contract.h`/`rpc_protocol.h` 全过） |
| Schema 契约校验 | `python3 tools/verify_schemas.py` | **PASS**（`PASS: 4 schemas validated (34 structs, 0 implicit padding)`、`PASS: C++ schema_layout_test (Contracts 1-5 + ABI v1.1 3D, ASan/UBSan clean)`、`native_metal_schema` 4/4 passed、`PASS: All cross-language schema contract checks green`） |
| 修改 crate 严格 Rust | `RUSTFLAGS="-D warnings" cargo test -p native-metal-schema -p metal-plan -p backend-xnu-adreno` | **PASS**（`4 + 67 + 25 = 96/96` 全过，0 告警，含 `muyu_a735_device_info_must_match_exact_geometry`） |
| Rust FFI (`host-mock`) | `cargo test -p native-metal-v2-ffi --features host-mock -- --test-threads=1` | **PASS**（`48/48` 全过，含新增 `wave47a_heap_tex_timing_gate_and_reset`；注：该 crate 存量有 15 条既有未使用字段/变量告警，未加 `-D warnings`） |
| C++ PM4 + Shim ASan/UBSan | `tools/run_cpp_tests.py` / `pm4_a740_test` + `compiler_shim_test` + `c11_cabi_check` | **`pm4_a740_test` PASS**、**`compiler_shim_test` PASS**、**`c11_cabi_check` PASS**（ASan/UBSan clean）；`tools/run_cpp_tests.py` 因上游硬编码 `/home/rinnrei/Project/23-Temp/sheng-gpu-golden-capture/tools/cffdump` 缺失而退出码 1（属上游既有限制） |
| ObjC++ Host Runtime | `python3 tools/run_objc_tests.py` | **PASS**（`ALL NMV2 OBJC++ HOST RUNTIME TESTS PASSED`，零 `-Werror` 失败） |
| KMD 主机测试 | `muyu_thermal_host.cpp`、`muyu_gpu_dcvs_host.cpp`、`muyu_rpmh_cmddb_host.cpp`（ASan/UBSan） | **PASS**（全过）；`muyu_ifpc_pwrup_host.cpp` 因 `NativeAdrenoRing.cpp`/`NativeAdrenoPwrup.cpp` 依赖 `<IOKit/IOLib.h>` 与 SDK 冲突在 host 上未链接（待测/未验证） |
| `arm64e` PAC 与签名审计 | `build-native-metal-v2.py`、`rust-pac-rewrite.py`、`codesign -d --verbose=4` | **PASS**：`AUDIT PASS: 50 jump-table br preserved, 55 tail-call br + 598 blr routed through PAC trampolines`；`Mach-O 64-bit bundle arm64e`；`Page size=4096`；`CDHash=45b7723771ee5ce2d84ee8b2cc6f0cff75e881aa` |
| 36 补丁全序列净合入验证 | `git apply --check && git apply`（`0001..0036` @ 干净 `aaaa1f9b` 临时 worktree） | **PASS**：`APPLIED_PATCHES=36`，且 `diff -rq --exclude=.git --exclude=target --exclude=__pycache__` 与 `nmv2-work/src`（`231bf09`）退出码 0（零差异） |

## 4. 构建产物与当前部署状态（`/Users/yujiale/muyu-build/native-metal-v2/`）

- **当前启动方式**：**仅使用易失性 RAM 启动镜像**通过 `fastboot boot /Users/yujiale/muyu-build/native-metal-v2/boot-native-metal-v2-ram.img`（携带 `muyu-gpu-metal=2 ca-metal-stats=1 data-persist=2 data-store-flatten=0 piano-reset-after=240`）引导，**尚未持久化刷写到 ESP `BOOT.BIN` 或平板 UFS 分区**。平板持久化分区中的原有内容未受影响。
- `boot-native-metal-v2-ram.img` 受单次 `fastboot boot` 240 MiB 上限约束，`scratch-data-nmv2-ram.img` 基于干净底包仅注入 `NativeAdrenoMetalV2.bundle` 与 `Library/GPUBundles/NativeAdrenoMetalV2.publish`。

| 文件 | 大小 (B) | SHA-256 |
| --- | ---: | --- |
| `boot-native-metal-v2-ram.img` | 174,563,328 | `ba7a8d9a3dce1de3a630b2decfb56d7c43f5c6976dd45fe4394025db27106abf` |
| `kernelcollection-persistent.bin` | 112,820,224 | `8ae96b9aaa5d0ccc615a6596f18bdca3e1b548f6e4450e0e4e717e3bed17ffc5` |
| `scratch-data-nmv2-ram.img` | 57,584,576 | `9c5173e5f4215bbaaf453a573d68e4decab36440ff6cb2016726d8d008f6667c` |
| `apple-gpu-nmv2.trustcache` | 451,316 | `02e8dc11f7916615bd871bdadee3e15da53e041fc1e2c69e4dbd125b5b7c0f5e` |
| `muyu.fd` | 3,145,728 | `95ee72818af751b9b2d546af2aaadc8b5f6f72a030306cedad4ee508d508929a` |
| `graphics/NativeAdrenoMetalV2.bundle/Contents/MacOS/NativeAdrenoMetalV2` | 15,099,664 | `974d9c6a53cf15dd159b5049ec4d90b487b391d9531e6a8974fc5d223c2283d4` |

### Wave 47-A `WS-Metal` heap 纹理分配分段遥测字段说明
仅当 `WindowServer` 且内核启动参数包含 `ca-metal-stats=1` 时，`logPassEmitPeriodic` 会在现有遥测通道附带 3 行短字段（关闭时零开销）：
- `htc=<calls>/<ok>/<fail> rc=<dealloc_cnt>/<dealloc_us> al=<alias_cnt>/<alias_us>`
- `hto=<allocOffset_us>/<layout_us>/<ffi_total_us>/<objc_alloc_copy_us>`
- `htr=<rust_calls>/<ubwc_inits> <lock_wait_us>/<in_lock_us>/<ubwc_memset_us>/<pw_lock_us>`

## 5. 真机验证记录与日志边界

在平板 `117cdd7a`（`muyu` 槽位 `_a`）全程仅使用 `fastboot boot` + `data-persist=2 data-store-flatten=0` 零写入 UFS 实测（注：原始 `DBGC` 设备日志保存于对话与本地转储目录，未纳入本 Git 仓库）：
- 早期 `gpu-nmv2-01..07` 阶段已通过 `0002-cap-vs-fs-constlen-256.patch` 解决 `fixed_frag_lph_cpf` 常量超限（`532 > 512`）并实现桌面点亮（`19` 个用户态客户端运行、零 `AMFI` 崩溃、零 GPU Fault）。
- Wave 46 冻结镜像在本次 `fastboot boot`（旧版 `boot-native-metal-v2-ram.img`、`b680c3f5...`）提取的 NVRAM `DBGC` 中：零崩溃 / 零挂起，`42.4 s` 打开 `AGXAccelerator type=0x4147 -> 0`，`72.7 s` 输出首帧；活跃窗帧间隔 `p50 = 8.50 ms`（120 Hz），`soc` 峰值 `89.2°C` 时仅触发 CPU 平滑降频（`gpuCap=0` / `tcap=0`）。
- Wave 47-A 新包（`boot-native-metal-v2-ram.img`、`ba7a8d9a...`）的 `htc`/`hto`/`htr` heap 纹理分配分段计时：**待测**（尚待上机 `fastboot boot` 并抓取 NVRAM `DBGC`）。

## 6. 上机试跑与完整回退路径

临时 RAM 启动验证（零写入 UFS）：

```bash
fastboot boot /Users/yujiale/muyu-build/native-metal-v2/boot-native-metal-v2-ram.img
```

回退路径：
1. **设备易失启动回退（断电/超时重启）**：因未刷写 ESP `BOOT.BIN` 或 UFS 分区，触发 `piano-reset-after=240` 看门狗或重启后设备即回到既有持久化系统状态。
2. **Git 标签 / 分支回退**：
   - `git checkout backup/pre-nativemetal-v2-20261214`（tag `52c791f568fb4d88ed1684fb1730e9ad5a787efb`）
   - `git checkout backup/m2v-turnip-20261214`（分支 `f5bdfdb6a5f41e12811e98b27f525256f7ec078a`）
3. **离线 Git Bundle 恢复**：从 `/Users/yujiale/muyu-build/backups/xiaomipad7pro-macos-pre-nativemetal-20261214.bundle` 克隆或解包恢复。
