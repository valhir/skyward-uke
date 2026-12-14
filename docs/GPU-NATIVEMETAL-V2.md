# NativeMetal V2 (`AIR -> NIR -> IR3 -> PM4`) on `muyu`

本文档记录将 Xiaomi Pad 7 Pro（`muyu`，SM8635 / `cliffs`，Adreno 735 `chip_id = 0x43030b00`）图形栈从 `m2v + Turnip` 双跳架构切换为零 Vulkan 直出管线 **NativeMetal V2** 的离线构建、适配、双轨切换与验证结果。所有操作均未触及平板持久化分区。

## 1. 架构切换与基线备份

| 项目 | 旧栈 (`m2v + Turnip`) | 新栈 (`NativeMetal V2`) |
| --- | --- | --- |
| Metal Bundle | `NativeAdrenoMetal.bundle` (`cb1d8e1f...`) | `NativeAdrenoMetalV2.bundle` (`f562e69c...`, `14.16 MiB`) |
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

版本锁定见 [pins/native-metal-v2.lock.toml](../pins/native-metal-v2.lock.toml)，补丁见 [0001-adreno735-gen71100-support.patch](../userland/native-metal-v2/patches/0001-adreno735-gen71100-support.patch) 与 [0002-cap-vs-fs-constlen-256.patch](../userland/native-metal-v2/patches/0002-cap-vs-fs-constlen-256.patch)：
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

## 3. 离线验证结果

| 验证项 | 命令 / 范围 | 观测结果 |
| --- | --- | --- |
| Schema 契约校验 | `python3 tools/verify_schemas.py` | **PASS**（4 schemas、34 structs、0 padding；`schema_layout_test` ASan/UBSan + `native_metal_schema` 4 Rust 测试全绿） |
| 修改 crate 严格 Rust | `RUSTFLAGS="-D warnings" cargo test -p native-metal-schema -p metal-plan -p backend-xnu-adreno` | **PASS**（75/75：4 + 49 + 22，含 `muyu_a735_device_info_must_match_exact_geometry`） |
| 全工作区 Rust | `cargo test --workspace` | **PASS**（123/123：22 + 49 + 7 + 4 + 39 + 2；注：`-D warnings` 会在未改动的 `backend-linux-msm` / `native-metal-v2-ffi` 上游冗余告警处失败） |
| C++ PM4 + Shim ASan/UBSan | `pm4_a740_test` + `compiler_shim_test` | **PASS**（含 `test_uke_a732_gmem`、`test_uke_msaa_clear_sysmem_fallback`；另注：`tools/run_cpp_tests.py` 与 `verify_rust_cpp_e2e.py` 的 `cffdump` 在 `full_rd`/`split_rd`/`sysmem_3d.rd`/`gmem_3d.rd` 全过，但脚本保留了上游 PR #73 前的旧 token 期望 `CACHE_FLUSH7` / A740 1x `RM6_BIN_RENDER_START` / `BLIT_EVENT_LOAD`） |
| ObjC++ Host Runtime + Mesa AIR | `python3 tools/run_objc_tests.py --mesa-src ... --mesa-build ...` | **PASS**（`ALL NMV2 OBJC++ HOST RUNTIME TESTS PASSED`） |
| AIR -> NIR -> IR3 单元测试 | `test_air_v6_unit`（链接 Mesa `85fda3b3`） | `[PASS] muyu_a735_compiler_create_and_compile: chip=0x43030b00 ir3=128B`；另有 4 项 `UniXNU/NativeMetal` `aaaa1f9b` 上游陈旧断言（`v10` / `pr71` 期望 `v25`/`v34` 实为 `v35`、`r8b` 16M vs 64M 上限、`fc-harvest`） |
| KMD 主机测试 | `gpu_preset_host.cpp`（ASan/UBSan） | **PASS**（`gpu_preset_host: all passed (25 checks)`；注：`drivers/soc/gpu/include/tests/run.sh` 在既有 `spmi_lock_host.cpp` 缺失 `PianoWifi/SpmiObserver.h` 处失败） |
| `arm64e` PAC 与零 Vulkan 审计 | `rust-pac-rewrite.py --audit-only`、`file`、`otool -L`、`nm -u`、`codesign -d --verbose=4` | **PASS**：`50 jump-table br preserved, 55 tail-call br + 593 blr`；`Mach-O 64-bit bundle arm64e`；零 Vulkan/Turnip/m2v/Homebrew 依赖；`Page size=4096`；`CDHash=d4cc3a7468ec8387c5d8b9f3c64ff8e8bfac052d` |
| 补丁净合入验证 | `git apply --check` @ `aaaa1f9b` 独立 worktree | **PASS** |

## 4. 构建产物与打包说明（`/Users/yujiale/muyu-build/native-metal-v2/`）

`tools/boot-build-kc.py` 对单次 `fastboot boot` 临时 RAM 镜像强制限制在 `240 MiB`（`251,658,240` 字节）以内。双 bundle 种子（`143,494,624` B）与新版持久 KC（`112,820,224` B）合并会超出该上限，因此同时产出了两份数据种子：
- **`scratch-data-nmv2.img`**：保留 `NativeAdrenoMetal.bundle` + `NativeAdrenoMetalV2.bundle` + `NativeAdrenoMetalV2.publish`，供后续 **ESP `BOOT.BIN` / UFS** 双轨持久化部署与 `muyu-gpu-metal=1/2` 热切换使用。
- **`scratch-data-nmv2-ram.img`**：通过 `--remove-bundle NativeAdrenoMetal.bundle` 裁掉旧 bundle，仅供受 `240 MiB` 约束的单次易失 `fastboot boot` RAM 镜像装载；tablet 上原有持久化分区中的 `NativeAdrenoMetal.bundle` 未受任何影响。

| 文件 | 大小 (B) | SHA-256 |
| --- | ---: | --- |
| `boot-native-metal-v2-ram.img` | 245,620,736 | `130033cb96a8ba15ad237c09c31501e21a33bf99da0c47ba089b5c90afbf7fbb` |
| `kernelcollection-persistent.bin` | 112,820,224 | `62424cffc7079011b6ceee4893c88d412e6412ed1c6dac9c28206a425906cb7e` |
| `scratch-data-nmv2-ram.img` | 128,642,512 | `2c11764d4a78df72b84f7c5d5b98d44fd00e64b419dce7e3b80ab8648dab1710` |
| `scratch-data-nmv2.img`（双 bundle） | 143,494,624 | `6c170ec83a0291cf2905f5815907ef207d906b85f41fe835d93dabf10da61b4f` |
| `apple-gpu-nmv2.trustcache` | 451,492 | `80d267bbf12c373f4c9123e5b90d5efc4de7c5e68496524a4aa84bd7e9a8ad06` |
| `muyu.fd` | 3,145,728 | `95ee72818af751b9b2d546af2aaadc8b5f6f72a030306cedad4ee508d508929a` |
| `graphics/NativeAdrenoMetalV2.bundle/Contents/MacOS/NativeAdrenoMetalV2` | 14,851,584 | `f562e69cc25a41b3aabd78c2272a57d995695ddd4280de24ab1465f38882832e` |

## 5. 真机验证结果（易失性 RAM 启动 `gpu-nmv2-01..07`）

在平板 `117cdd7a`（`muyu` 槽位 `_a`）全程仅使用 `fastboot boot` + `data-persist=2 data-store-flatten=0` 零写入 UFS 实测：
- **问题定位（`gpu-nmv2-01..05`）**：初版真机启动中 `WindowServer` 于 `nm_air_compile` 阶段触发 `SIGABRT`；通过帧指针与 `QuartzCore` `abort_with_payload` 负载反汇编定位为 `fixed_vert_lph_gen` + `fixed_frag_lph_cpf`（`spec=PBGRA_Xghfc`）触发 `nm_air_link_vs_fs` 返回 `-13`（`20 + 512 = 532 > 512`）。合入 `0002-cap-vs-fs-constlen-256.patch` 后，`fixed_frag_lph_cpf` 收敛至 `constlen=256`、`pvt=0`、合并常量 `276 <= 512` 且链接返回 `NM_AIR_OK`。
- **桌面点亮与运行遥测（`gpu-nmv2-07`，180 s RAM 启动，`avail=8 running=7`）**：
  - `NativeRamBlock: Data is volatile this boot (state 7, data-persist=2)`（UFS 分区未修改）。
  - `MuyuGpu: AGXAccelerator started on NativeAdrenoGpu (MetalPluginName NativeAdrenoMetalV2, track=2)`。
  - `WindowServer`（`31555 ms`）零崩溃、`AMFI: Denying core dump` 为 `0` 次、全周期 `F0` 零 GPU Fault。
  - `NativeGopDisplay: first frame (swap 1); boot console released from the screen (at 58563 ms)`；累计 `751` 次 swap 提交、`747` 帧显示、`746` 次零拷贝直翻（`&BGA` plane 0）、`0` 丢帧、`0` 卡顿，早期桌面合成峰值速率 `at most 66 frames in a second`（`44..66 fps`）。
  - 累计 `5,402+` 次 GPU 提交（`q5402`，fence `f151f`），共 `19` 个 macOS 用户态客户端正常使用 Metal V2：`WindowServer`、`Installer Progress`、`MenuBarAgent`、`NotificationCenter`、`Assistive Control`、`iconservicesagent`、`ControlCenter`、`AccessibilityVisual`、`Siri AI`、`Finder`、`loginwindow`、`TextInputMenuAgent`、`CursorUIViewService`、`WallpaperAerialsExt`、`VTDecoderXPCService`、`avconferenced`、`com.apple.dock.extr`、`TextInputSwitcher`、`System Information`。

## 6. 上机试跑与回退命令

临时 RAM 启动验证（零写入 UFS，携带 `muyu-gpu-metal=2 data-persist=2 data-store-flatten=0 piano-reset-after=300`）：

```bash
fastboot boot /Users/yujiale/muyu-build/native-metal-v2/boot-native-metal-v2-ram.img
```

回退方式：
1. **断电/超时重启**：`300 s` 看门狗触发或正常重启后直接回到平板当前状态（未改写任何持久化分区）。
2. **切回 `m2v + Turnip` 临时启动**：`fastboot boot /Users/yujiale/muyu-build/metal-drag.VEm4Xx/boot-persistent.img`（默认 `muyu-gpu-metal=1`）。
3. **代码仓回退**：`git checkout backup/m2v-turnip-20261214` 或从 `/Users/yujiale/muyu-build/backups/xiaomipad7pro-macos-pre-nativemetal-20261214.bundle` 恢复。
