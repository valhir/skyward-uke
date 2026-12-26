<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# XNU 12377.121.6 补丁索引

`series` is 主补丁顺序（series 当前 230 项；另有 3 个独立平台补丁，共 233 个补丁文件）。审计覆盖 `sm8750/` 的 23 项和 `local/` 的 155 项。逐项摘要与风险见 [CLASSIFICATION.toml](CLASSIFICATION.toml).

## 分类

分类按主要变更意图填写，风险栏独立注明来源平台假设。`generic_k27` 为通用 k27；`mixed_page` 为页大小、映射或 4K/16K 几何；`sm8635_cliffs` 为 muyu/SM8635 专项；`sm8750_erhai_legacy` 为带 piano/SM8750 假设的历史条目；`early_debug_wave` 为早期调试或 wave 调优；`s2idle_rpmh_llcc` 为休眠、电源状态、RPMh、LLCC 或唤醒链路。

目录来源不等于硬件适配证明。SM8750 项目的 Affinity、Gunyah、PSCI、PMIC、LLCC 与板级布局假设不能直接推断适用于 SM8635。local 项目的 piano 命名及 SM8750 来源的 RPMh/PDC/LLCC、GPIO、SDAM 与寄存器地址也须逐项审查。所有 SM8635 硬件事实缺口统一标注“待对照 muyu 实时 FDT/厂商模块核实”。本索引是补丁文本静态审阅，不表示硬件验证或应用成功。

## 重叠与顺序

标题、变更路径和补丁文本审阅未发现可断定为完全重复的条目。调试 framebuffer、内存窗口与外部内存范围、PMIC RTC/SDAM、多轮 s2idle/RPMh/LLCC 有连续扩展和潜在交互，不能据此认定重复或可交换。`series` 是权威应用顺序，勿据分类重排。

| 路径 | 数量 | 应用方式 |
| --- | ---: | --- |
| `droidvm/` | 49 | `series` 顺序 |
| `veil/` | 3 | `series` 顺序 |
| `sm8750/` | 23 | `series` 顺序，目录仅表示来源历史 |
| `local/` | 154 | `series` 顺序，含 SM8635 专项及通用/混合页/电源工作 |
| `platform/` | 3 | 不在 `series`，由 `kernel.py` 单独应用 |

## 近期移植注记（Wave 3：高收益 XNU 补丁评估与默认关闭移植）

`series` 第 176–179 项新增 4 笔高收益补丁（除只读遥测外均**默认关闭**，待 CP3 A/B 与过夜浸泡验证）：

- `local/cshash-native4k-stats.patch`：只读 `sysctl vm.cs_native4k_stats` 与 `csb_native4k_touched` 位图，零行为变更；同时统计单线程与 `cs-native4k-threads=N` 并行预哈希耗时。
- `local/cshash-native4k-lazy.patch`（`cs-lazy=0` 默认关）：合并 UniXNU `cshash-native4k-lazy.patch` 与 `memwired-cs-lazy-page-chunks.patch`（31 块单页 chunk），按需验证 16 KiB 块；保留 `cs-native4k-skip=1` 优先权。
- `local/memwired-kc-segment-release.patch`（`kc-segment-release=0` 默认关）：含 `vm_pages_radix_startup()`，开启 `kc-segment-release=1` 可回收约 40 MiB wired KC `__LINKEDIT`/`__BOOTDATA`/`__KLD`/`__KLDDATA`。
- `local/xnuconfig-macos-idle-compressor.patch`（`vm-idle-compress=0` 默认关）：仅移植第 2 部分 `VM_idle_compress`（第 1 部分已在第 146 项），默认不启动线程。

注：`switch-dyld-shared-region-lazy-cow.patch` 上游新文件标注 `GPL-2.0-only`（与 `APSL-2.0` 不兼容），未移植；完整清单与 CP3 计划见 [WAVE3-XNU-HIGH-PATCHES.md](../../../docs/WAVE3-XNU-HIGH-PATCHES.md)。

## 近期移植注记（UX3：混合共享着色器缓存视图）

`series` 第 169 项新增 `local/gpucache-system-shader-cache-view.patch`（改编自 `UniXNU` `gpucache-system-shader-cache-view.patch`），与构建期内嵌 `air-cache.nmpack` 组成“出厂只读包 + 运行期增量共享目录”混合模型；挂载强制 `MNT_RDONLY | MNT_NOEXEC | MNT_NOSUID | MNT_NODEV` 且不改动 `security/mac_file.c`（保留 `7bd1199` 对 `exec` mmap 放行的撤回）。详见 [GPU-SHADER-CACHE-HYBRID.md](../../../docs/GPU-SHADER-CACHE-HYBRID.md)。

## 近期移植注记（UX1：19.2 MHz → 24 MHz 时基快路径）

`series` 第 165–167 项引入了 UX1 时基优化三件套（均通过 `xnu-tree sync` 顺序应用校验与 `arm64-apple-darwin` 汇编检查）：

- `local/arm64-el0-timebase-fasttrap.patch`（`onepluspad-2pro-macos@397ba248a5d08c67629e6df9cad98dafbc975bf2`）：选用 EL0 快路径陷阱而非 `UniXNU@8b3aae6` 的 `timebase-user-scaled-read.patch`（后者原地改写已签名 `dyld`/`libsystem_kernel` 代码页，依赖本仓缺失的 4 笔签名重校验前置补丁且绑定精确 10 字指令模式；详见下方 PR #398 注记）。本补丁保持 `USER_TIMEBASE_NONE`（零代码签名风险、4K/16K 通用），在 `EL0_64_VECTOR` 溢出 512 B NEON/30 GPR 与切换 PAC key 前以 `isb sy + CNTVCT_EL0` 和精确 `5/4` 移位加法直接返回 `mach_absolute_time`（`-3`）与 `mach_continuous_time`（`-4`），并读取 `kdc_emit`/`kdbg_typefilter` 以在 `tailspind` 常驻运行下保持命中。
- `local/kperf-timebase-scale-no-division.patch`（重锚自 `UniXNU@8b3aae67a55853b8d060969c579f9af28c20c454`）：在 `droidvm_virtual_timebase()` 预计算 `ml_timebase_scale_den_shift`（`log2(den)`）与 `ml_timebase_scale_num_inverse`（`ceil(2^64 / num)`），消除内核 `timebase_from_counter()` 与 `ml_set_decrementer()` 的运行期除法（位级等价）。
- `local/xnuconfig-timebase-trap-count.patch`（重锚自 `UniXNU@8b3aae67a55853b8d060969c579f9af28c20c454`）：在 `sleh.c` 按 CPU 128 字节对齐统计慢路径陷阱并导出只读 `sysctl machdep.timebase_traps`，`locore.s` 快路径零额外开销。配合 `tools/bench/timebase-probe.{c,sh}` 可在 CP1 实机启动后验证快路径命中率、单次延迟、单调性、精度与 WindowServer CPU 占比。

仅当 CP1 实测显示 EL0 fast-trap 自身仍占显著 WindowServer CPU 时，再评估成套移植 `timebase-user-scaled-read.patch` + 4 笔代码签名重校验补丁栈。

## 近期移植注记（O3-B）

`series` 第 160–164 项引入了 `O1-E` 推荐的 5 笔 P1 补丁（均与第 159 项 `local/arm64-bcm2837-16k-option.patch` 触及的文件零重叠，且在只读参考树拷贝上连同 `arm64-bcm2837-16k-option.patch` 顺序通过 `git apply --check --whitespace=error`）：

- `local/config-adopt-macos-vm-options-and-encrypted-swap.patch` 与 `local/vm-restore-macos-swap-budget-and-kva-bounded-compressor.patch`（`onepluspad-2pro-macos@129356f`、`25bd370+39b76e8`）：**必须成对保留与回归**（前者置 `CONFIG_JETSAM=0`/`CONFIG_FREEZE=0` 并启用 `ENCRYPTED_SWAP`，后者恢复 `VM_MAX_SWAP_FILE_NUM=100` 并通过 `vm_compressor_fit_kva()` 按运行时剩余 KVA 的 50% 动态裁剪）。
- `local/vm-scale-compressor-free-reserved-limit-4k-parity.patch`（`onepluspad-2pro-macos@62ecd36`）：`((PAGE_SHIFT == 12) ? 512 : 128)`，4K 下恢复 2 MiB 对等阈值，16K 下保持 128 页。
- `local/persona-serve-pidinfo-by-audit-token.patch`（`onepluspad-2pro-macos@7e14606`）：新增 `PERSONA_OP_PIDINFO_AUDIT_TOKEN` (`10`)，消除 `secinitd` `ENOSYS`。
- `local/macos-swapin-io-priority.patch`（`UniXNU@ffab0a3`）：对 `native-apfs-root=1` / `native-ufs-root=1` 默认启用按需 swap-in 临时 `THROTTLE_LEVEL_TIER0` 提权（本仓 `vm_compressor=2` 默认不触发；`vm_compressor=4` 时可用 `vm-swapin-io=0` 关闭），并由 `osfmk/arm64/sleh.c` 在下次 user abort/SVC 入口清零 `iotier_override`；两个 sysctl 位于 `#if COMPRESSOR_PAGEOUT_CHEADS_MAX_COUNT > 1` 内且在 `#if DEVELOPMENT || DEBUG` 之外。

以上 5 笔仅完成离线静态审查、补丁叠加检查与 `vm_compressor_kva_policy.h` 主机单测，**尚待 `colima` XNU 编译（4K 与 `mixed16k`）及实机回归验证**。

## 上游 `UniXNU` PR #398（`a722990`）冲突核查注记

已离线核查 `UniXNU/UniXNU` PR #398（提交 `a722990f8239f7ce26d47bc04941f7ce69fa44e6`，`profiles/os/macos-27.3-26C5035r/patches/xnu-12377/cshash-timebase-fixup-revalidation.patch`，许可证 `BSD-2-Clause-Patent`），**当前未移植、不强塞入 `series`**：

- **前置栈缺失**：本仓 `series`（164 项）与参考树均未引入上游 4 笔前置补丁（`patches/xnu-12377/native-text-fixup.patch`、`timebase-user-scaled-read.patch`、`cshash-signed-text-revalidation.patch`、`cshash-compressed-text-revalidation.patch`），不存在 `cs_text_fixup_hash()`、`cs_text_fixup_signed_copy()`、`ml_timebase_user_scaled()`、`ml_timebase_user_fixup()`。在参考树及 `/tmp` 叠加 `#159`–`#164` 后的树上执行 `git apply --check --whitespace=error` 均在 `bsd/kern/ubc_subr.c:6984` 失败（本地 `cs_validate_hash()` 位于第 6215 行，多级哈希 `cs_update` 位于第 6373 行）；上游 `tests/codesign/test_text_fixup.py` 亦直接抽取上述缺失函数，无法在当前 `ubc_subr.c` 上编译运行，故暂不落盘。
- **当前不触发该 `EBADEXEC (85)` 缺陷**：本仓 `droidvm/0042`（`droidvm-timebase-hz=24000000` 在 19.2 MHz 计数器上确实生成 `ml_timebase_scale_num=5`、`ml_timebase_scale_den=4`）只在内核侧缩放计数器，`user_timebase_type()` 返回 `USER_TIMEBASE_NONE`（用户态走 trap，仅保留 `CNTKCTL_EL1` EL0 读取位），**不会原地改写 `/usr/lib/dyld` 或 `libsystem_kernel` 代码页**，因此 `load_dylinker()` → `cs_validate_range(vp, NULL, ...)` 仍哈希未修改原字节。
- **后续准入条件**：仅当后续决定移植 `timebase-user-scaled-read.patch`（`timebase-user=1` 原地注入 `add x0, x0, x0, lsr #2` 消除 `mach_absolute_time` trap）时，**必须成套引入** `cshash-signed-text-revalidation.patch`、`cshash-compressed-text-revalidation.patch`、`cshash-timebase-fixup-revalidation.patch`（以及 `native-text-fixup.patch` 或无 `cs_text_fixups` 依赖的等价 `cs_timebase_fixup_*` 恢复逻辑）与 `tests/codesign/test_text_fixup.py` / `text_fixup_probe.h`，否则原生 16 KiB 页首启时 `/usr/lib/dyld` 初始 16 KiB 页（`0x120000 + 0x2574`）被 PID 1 改写后，PID 2 会在 `cs_validate_range()` 触发 `EBADEXEC (85)`。

更改 `series` 后核对文件和同文件顺序。更改 `platform/` 后检查 `tools/build-support/kernel.py` 和 `tools/build` 的应用及缓存键。版本锁定见 [kernel.lock.toml](../../../pins/kernel.lock.toml)，操作说明见 [kernel README](../../README.md)。

## SM8635 s2idle 地址修正与隔离门控注记（`series` #183）

- `local/muyu-sm8635-s2idle-addrs.patch`（`APSL-2.0`）：基于 `muyu-stock-abl.dtb` 全量审计修正残留 SM8750 地址与偏移（`PDC spi_cfg 0x17400000+0xf0`、`qcom,pdc-ranges` 与 `SPMI INTID 513`、`DISP_RSC tcs-offset 0x1c00` 与 `size 0x10000`、`sram@c3f0000` 边界断言 `0x400`），无条件拒绝 `GPIO 97`（`winZ11` 实测 `INTR_CFG=0x702`、`WAKEUP_PRESENT=0`）PDC 唤醒配置，并新增默认 `0`（显式 opt-in）的 `piano-sleep-pdc=0/1`、`piano-sleep-disp-rsc=0/1`、`piano-sleep-rpmh-flush=0/1` 隔离门控（由 `machdep.piano_sleep` 输出 `pdc=/disp_rsc=/rpmh_flush=`）。
- 注意：`drivers/soc/usb/host/common/PianoIrq.h:366` 与 `drivers/soc/display/common/PianoIrq.h:369` 仍留有 `kPdcSpiCfg = 0x164400f0`（待独立驱动清理任务处理）。

## SM8635 启动链 BCM 撤回与 `xo.lvl` 唤醒投票注记（`series` #184）

- `local/muyu-sm8635-s2idle-bcm-all.patch`（`APSL-2.0`）：洁净室移植 `erhai-full` 提交 `77e8098`（启动链 `ACTIVE` TCS + 未使用 HLOS BCM 睡眠撤回）与 `bfbe2088`（`xo.lvl` `wake_val=3, sleep_val=0`）机制（零 GPL 代码复制），严格置于默认关闭（`0`）的 `piano-sleep-bcm-all=1` 之下（默认 `0` 零行为变更）；全部候选 BCM（19 项）与 ARC（13 项）均在初始化时严格对照 SM8635 `cmd-db`（`0x81c60000`）解析，缺失项跳过并打印；保留 `mmcx.lvl` 与 `lcx.lvl`/`lmx.lvl` ADSP handover 语义，并在 `machdep.piano_sleep` 输出 `bcm_all=0/1 (withdrawn=N)`。

## SM8635 `rpmh-stats-v4` 动态扫描注记（`series` #185）

- `local/muyu-sm8635-rpmh-stats-v4.patch`（`APSL-2.0`）：新增洁净室边界安全头 `osfmk/arm64/piano_rpmh_stats.h`，在 `sram@c3f0000`（`0x400`）内按 4 字节对齐扫描 `"aosd"` / `"cxsd"` / `"ddr "`（兼容 `"ddr\0"`）并原子缓存发现偏移，消除 SM8750 硬编码 `PIANO_RPMH_RECORDS = 0x48` 与固定 32 字节步长假设；拒绝 `0xffffffff` 未上电或伪造标签，在 `machdep.piano_sleep` 输出 `rpmh aosd <cnt> entries <s.ms> s, cxsd ..., ddr ... [@0xXX/0xYY/0xZZ]` 并收敛 `ml_io_map` 长度为 `0x400`。

## Wave A `wa1-xnu-perf-fixes` 性能、ISA 与 `mixed16k` 预清理注记（`series` #186–#190）

- `local/arm64-bcm2837-enable-range-tlbi.patch`（`APSL-2.0`）：在 `BCM2837.h` 启用 `__ARM_RANGE_TLBI__`（对齐 `VMAPPLE.h:49`），恢复 ARMv8.4 `TLBI RVAE1IS/RVALE1IS` 与 `pmap_clear_refmod_range_options()`，解决 128 页批处理在 4K 页上绕过 `ASIDE1IS` 引发的 512x–2048x TLB shootdown 放大。
- `local/vfs-restore-firmlink-lockfree-fastpath.patch`（`APSL-2.0`）：写端在 `NAME_CACHE_LOCK()` 下以 `release` 发布 `v_fmlink`，在 `vnode_getfirmlink()` 与 `vfs_lookup.c`（`lookup_handle_found_vnode` 与 `..`）恢复无锁 `v_fmlink == NULL` 快路径，消除 8 核争用全局 `NAME_CACHE_LOCK_SHARED()` 与双倍 `vnode_lock_spin`。
- `local/arm64-commpage-pauth-ecv-mte-fixes.patch`（`APSL-2.0`）：在 `commpage.c` 补充检测 `ID_AA64ISAR1_EL1.APA` 与 `ID_AA64ISAR2_EL1.APA3`（正确上报 SM8635 `FEAT_PAuth`/`PAuth2`/`FPAC`/`FPACCOMBINE`）；在 `BCM2837` 屏蔽 `FEAT_ECV`（防止 Gunyah 拦截 `CNTVCTSS_EL0` 造成 EL0 `SIGILL`）；并将全部 `FEAT_MTE*` 门控于 `HAS_MTE`。
- `local/arm64-mixed16k-io-map-and-idle-compress-fixes.patch`（`APSL-2.0`）：`ml_io_unmap()` 对齐 `trunc_page(addr)` / `round_page(addr + sz)`（`sz == 0` 直接返回），早期 `io_map()` 使用 `alloc_size = round_page(size + start_offset)`，`VM_IDLE_COMPRESS_SUBBATCH_PAGES` 改为按字节定义 `((16u * 1024u * 1024u) / PAGE_SIZE)`。
- `local/arm64-baremetal-guards-and-hotpath-offload.patch`（`APSL-2.0`）：`veil/0051` 守卫改为按值判断 `XNU_VM_GUEST || XNU_OWNER_UNION_SYSTEMOS`；缓存 `exec-log`、`mount-log`、`union-hide-lower`；`droidvm/0019` `timer_resync_deadlines()` 诊断门控于 `virt_pc_sample_period != 0`；`MUYU_KFEAT_DEFAULT` 改为 `0x003Fu`（默认关闭纯遥测位 6/7/8，可经 `muyu-kfeat=0x01ff` 开启）。
- 上游 `UniXNU` PR #408/#409（`c0748a3` / `2f32611`，`__NATIVE_RODATA` 映射与保护）：核查为 **N/A**。本仓构建链不使用 `XnuPrelink`（且当前 `kernel.macho` `__TEXT` 仅 `0x88000` 字节，无 `__NATIVE_RODATA` 段），暂不合入死代码。

## `mixed16k` 外部 DRAM 虚拟地址对齐修复注记（`series` #191）

- `local/arm64-mixed16k-outside-va-round-twig.patch`（`APSL-2.0`）：在 `osfmk/arm64/arm_vm_init.c` 将 `arm_vm_outside_va = under - ROUND_L1(length)` 改为 `ROUND_TWIG(length)`。16K 页下 `ARM_TT_L1_SIZE` 为 64 GiB，`ROUND_L1(2 GiB)` 得出 `0xffffffdf00000000 < 0xffffffe100000000`，导致在 `console_pstore_init()` 前早期确定性 panic；`arm_vm_outside_base`/`arm_vm_outside_end` 已在 `arm_vm_outside_init()` 按 `ARM_TT_TWIG_SIZE` 对齐且 `pmap_adopt_outside_page()` 动态调用 `pmap_expand()`。

## Wave C `wc1-xnu-s2idle-rpmh-forensics` s2idle 生命线、取消与卡死诊断注记（`series` #192–#195）

- `local/muyu-sm8635-s2idle-rtc-wdt-feed.patch`（`APSL-2.0`）：核实 `muyu-live-fdt.dtb` 中 `pmk8550@0/rtc@6100`（`0x061`/`0x062`）、`spmi0_bus` PDC pin 1 → GIC INTID 513 及 `sdam@7100` 保留区（`restart@48`、`wr_thermal-flag@58`、`alarm-log@76..0x7b`）；门控于 `piano-sleep-pdc=1` 下通过 PMK8550 RTC 闹钟每 10 s 喂 32 s Gunyah WDT（wrap-safe 32 位算术，重装失败时回退 `PIANO_WAKE_TIMER`），并加 `_Static_assert` 确保 `PIANO_SLEEP_SDAM_OFFSET`（`0x50..0x57`）与 Stage 0/原厂偏移零冲突。
- `local/muyu-sm8635-xo-lvl-wake-guard.patch`（`APSL-2.0`）：注：#184（`muyu-sm8635-s2idle-bcm-all.patch`）已实现启动链 `ACTIVE` TCS 与未使用 HLOS BCM 撤回及 `xo.lvl` `wake=3/sleep=0`（默认 `piano-sleep-bcm-all=0`）；本补丁在 `piano_rpmh_cache_update()` 中进一步保护 `xo.lvl` 不被运行期更新覆盖。
- `local/muyu-sm8635-honour-sleep-cancel.patch`（`APSL-2.0`）：移除 `piano-sleep-cancel` 启动参数门控，只要 `piano-sleep=1` 管理休眠即响应驱动取消请求（窗口外与冻结后仍拒绝）。
- `local/muyu-sm8635-cpu-stuck-diag.patch`（`APSL-2.0`）：新增洁净室 `osfmk/arm64/piano_stuck_policy.h` 及 `sleh_irq`/idle/park 无锁面包屑，在 park 异常与 boot-guard CPU 卡死时打印 `piano-stuck:` 诊断（`SIGPnop` 20 ms 等待对齐 SM8635 `llcc-off` 4400 us 退出延迟），并在三次 boot-guard 复位前保留 pstore 控制台供 `machdep.piano_last_console` 读取。注：崩溃取证三件套（`machdep.piano_last_reset` #132、`machdep.piano_last_panic` #134、`machdep.piano_last_console` #134）已在系列中并核对 SM8635 `sdam@7100`。

## Wave 2 `wt/z32-xnu-ecosync` / `wt/z32-wifi-mhi-lqm` 上游生态同步注记（`series` #196–#198）

- `local/native-wifi-association-event.patch`（`APSL-2.0`，移植自 `UniXNU@6071e03b`）：放宽 `KEV_VENDOR_APPLE && KEV_IEEE80211_CLASS` 事件至 `MCLBYTES` 避免 540B macOS 27 关联事件被截断。

- `local/bindfs-stable-fsid-uuid-and-ls-store-persist.patch`（`APSL-2.0`，移植自 `UniXNU@4a8355fa`）：为启动期 `native_bindfs_boot_mount` / `BINDM_FORCE_ROOT` 挂载按 `f_mntonname` 分配确定性 FNV-1a `f_fsid` 与 RFC-4122 v5 `ATTR_VOL_UUID`，避免重启后 LaunchServices/IconServices 缓存失效；`mixed16k` 安全。
- `local/shutdown-initproc-fault-and-proc-rele-guard.patch`（`APSL-2.0`，移植自 `UniXNU@6c8423f`）：在 `get_system_inshutdown()` 置位期间阻止 PID 1 触发退出 panic，并为 `proc_shutdown()` 的 `proc_rele(p)` 增加 NULL 守卫（`kern_shutdown.c` hunk 按 #104 后重锚至第 616 行）；`mixed16k` 安全。
- 暂缓/不合入核查：`arm64-memorystatus-idle-warn.patch`（`UniXNU` 依赖 `CONFIG_JETSAM=1`，本仓 #161 已置 `CONFIG_JETSAM=0`，待 `colima` XNU 树验证 `#if CONFIG_JETSAM` 范围）；`native-rodata-segment.patch` 仍为 N/A（无 `XnuPrelink` / `__NATIVE_RODATA`）；`aks-keybag=1` `_copyin`（`6f1f593` + `3154bcd`）与 USB `8e85e37`（`8e73cb6`）已合入；`PianoDp` 仅含 `DpFake.h` 无 `DMA4` 竞争。

## Wave 34 `wt/z34-xnu-no-assert-workloop` 断言裁剪、workloop 纵深防御与 `sched_amp` E 核隔离注记（`series` #199–#201）

- `local/xnu-dev-no-assertions.patch`（`APSL-2.0`，洁净室参考 `AFK-surf/xnulinux#203`）：移除 `KERNEL_DEV` 中的 `mach_assert`（保留 `development`、`config_xnupost`、`config_proc_resource_limits`、`config_ext_paniclog` 及全部 `SYSCTL_*(_debug, ...)`；`proc_ref_debug` 已在 #146 移除），将 `iokit/conf/Makefile.template` 的 `CFLAGS_DEVELOPMENT` 改为 `-DIOASSERT=0`，并将 `osfmk/ipc/ipc_port.h` 的 `160`/`144` 静态断言改为 `#if MACH_ASSERT`。
- `local/arm64e-workloop-active-eventsource.patch`（`APSL-2.0`，重锚自 `UniXNU` `patches/xnu-12377/arm64e-workloop-active-eventsource.patch`）：在 #93（`OSMetaClassBase::_ptmf2ptf` 14 指令 vfpthunk 解析）后补加纵深防御，确保 `IOInterruptEventSource` 与 `AppleUSBRequestCompleter` 在非 `kPassive` 时始终视为 active。
- `local/sched-amp-keep-critical-tg-off-ecores.patch`（`APSL-2.0`）：因 `CONFIG_SCHED_EDGE_OPT_OUT=1`，当前启用 `sched_amp`（`ecore_set`=CPU0–2，`pcore_set`=CPU3–7），#157 中的 `sched_clutch_ui_critical_interactivity_floor()` 未编入；补齐 `recommended_pset_type()`、`should_spill_to_ecores()` 与 `sched_amp_steal_thread()` 对 `THREAD_GROUP_FLAGS_CRITICAL` 的无锁检查。

## 长休眠 PON/RTC 与 SDAM2 启动回读加固注记（`series` #203）

- `local/muyu-sm8635-s2idle-pon-rtc-hardening.patch`（`APSL-2.0`）：对照 `muyu-stock-dtb.dtb` 与 `muyu-live-fdt.dtb` 核实 `pon_hlos@1300/pwrkey`（`<0x00 0x13 0x07 0x03>`，`EDGE_BOTH`）与 `rtc@6100`（`<0x00 0x62 0x01 0x01>`，`EDGE_RISING`）；修复 `piano_handle_spmi_irq()` 中 `pon_hit` 优先于 `rtc_hit`（并发时清零 RTC 闹钟并重查 `PON_PIC_IRQ_STATUS`，并发外部 APID 时退出休眠）；校验 `piano_qpnpint_unmask()` 写入与 `EN_SET` 回读（失败时 `mask_clear` 防硬件残留武装）且仅成功后置 `piano_pdc_pon_armed`；加固 `piano_rtc_read_raw()`（3 次进位校验）与 `piano_rtc_alarm_next()`（RW/CTRL/EN 回读与 `now_after < target_s` 校验，失败回退 `PIANO_WAKE_TIMER`）；新增 `piano_s2idle_rtc_final()` 钳位 `<= INT32_MAX - 1`（`0x7ffffffeu`）；启动期快照并打印 `SDAM2` 8 字节取证并在 `machdep.piano_sleep` 追加 `rtc_feeds`/`rtc_fail` 与 `prev` 字段。

## 常规 `cpuidle` APC1 `rail-pc` 隔离注记（`series` #204）

- `local/muyu-sm8635-cpuidle-apc1-railpc-guard.patch`（`APSL-2.0`）：针对 `winZ36` B1 Boot 2 与 `winZ38b-16k` 上 `APC1`（`cpu3..cpu7`，掩码 `0xf8`）在常规 `cpuidle`（`s2idle_pd=0`）进入 `rail-pc`（`0x40000004`）后 5 核集体卡死（`pd=1`、`left=-1us`、`psci=0`、`affinity=0`）导致 `WindowServer` 不可运行的问题，在 `piano_pm_policy.h` 新增 `piano_cpuidle_cpu_max_level()` 并在 `piano_cpuidle_enter()` 按 `piano-cpuidle-apc1-railpc` 启动参数（默认 `0`，opt-in `=1` 用于 A/B 复测）将 `APC1`（`cpu >= 3`）钳位至 `pc`（`level 1`，`0x40000003`）；`APC0`（`cpu0..2`）与 `s2idle`（`piano_park_here()`/`piano_s2idle_loop()` 含 `piano-sleep-state=5` `llcc-off`/`rail-pc`）完全不受影响；在 `machdep.piano_cpuidle` 头部追加 `apc1_railpc=%u`（兼容 `powertop` 现有正则）。

## SM8635 `CXSD/AOSD` 发现、`sys-pm-vx` 只读转储、RTC SDAM 碰撞守卫与 `sched_amp` Prime 偏置注记（`series` #205–#208）

- `local/muyu-sm8635-rpmh-fastpath-bcm-all.patch`（`APSL-2.0`）：对照 `muyu-stock-dtb.dtb`（`apps_rsc@17a00000 drv-2` `qcom,tcs-config = <ACTIVE 3, SLEEP 2, WAKE 2, CTRL 0, FAST_PATH 1>` 与 `dcvs_fp` `MC4`/`SH5`），将 `PIANO_RPMH_TOTAL_TCS` 增至 `8u` 并新增 `PIANO_RPMH_FAST_PATH_TCS_BASE=7u`/`PIANO_RPMH_FAST_PATH_TCS_CNT=1u`（只读捕获 TCS 7，不应用至 `piano_rpmh_cache`、不误作 `WAKE`、不在 `flush` 中清零）；`MC4`/`SH5` 经 `piano_rpmh_is_fastpath_reserved_bcm_name()` 严格保留（不写入会发送 `SLEEP=0/WAKE=1` 的 `keepalives[]`，也移除出 `candidate_hlos_bcms()`，永不撤回至 `sleep_val=0`）；`piano_rpmh_candidate_hlos_bcms()` 保留 `IP0`（18 项）并移除 SM8750 遗留 `QUP2`/`UBW0`（同步移除 `keepalives` 中 `QUP2`），`piano_rpmh_candidate_arcs()` 移除 `gmxc.lvl`/`nsp2.lvl`；`bcm-all` 报告全量枚举 `SLV_BCM`/`SLV_ARC` 并显式打印 `qphy.lvl` 存在性。
- `local/muyu-sm8635-sys-pm-vx-ro.patch`（`APSL-2.0`）：对照 `muyu-stock-dtb.dtb` 核实 `sys-pm-vx@c320000`（`compatible = "qcom,sys-pm-violators", "qcom,sys-pm-cliffs"`、`reg = <0xc320000 0x400>`），新增默认关闭（`piano-sleep-vx=0`，未映射、零 MMIO 读写、`vx=off`）的严格只读 `io_map(..., VM_WIMG_IO, VM_PROT_READ, true)` 状态转储与 `osfmk/arm64/piano_sys_pm_vx.h`（无写回调、窗口校验与全 `0xffffffff` fail-closed）；新增 `piano_sys_pm_vx_emit_log()` 按 `<= 220 B`（含 `"piano-vx: <tag> "` 前缀与 `"\n"`，严格 `< 256 B`）分片输出，避免 16 个全宽 `0xdeadbeef` 项截断或丢失 `)`。
- `local/muyu-sm8635-rtc-sdam-collision-guard.patch`（`APSL-2.0`）：在 `osfmk/arm64/piano_rtc.h` 新增 `piano_rtc_sdam_offset_valid()` 并在 `0060` RTC 启动路径拒绝落在 `[0x40, 0x80)` 之外或与 `+0x48`、`+0x4a..+0x4b`、`+0x50..+0x57`、`+0x58`、`+0x62..+0x65`、`+0x70..+0x71`、`+0x76..+0x7b` 重叠的 `piano-rtc-sdam-offset`（告警并回退 `0x72u`）；3 次进位校验读循环已在 `#129` `piano_rtc_read_count()` 实现。
- `local/muyu-sm8635-sched-amp-prime-bias.patch`（`APSL-2.0`）：保持 `MAX_CPU_CLUSTERS=2` 不变，新增 `osfmk/kern/sched_amp_prime_bias.h` 及默认关闭启动参数/`sysctl` `muyu-amp-prime-bias`（`machdep.muyu_amp_prime_bias=0`）与 `muyu-amp-prime-mask`（`machdep.muyu_amp_prime_mask=0`，按 `topology_info.cpus[i].die_cluster_id` 最大值自动检测 SM8635 `cpu7` Prime X4），在 `sched_prim.c` idle-hint/idle fallback 与 `sched_rt.c` RT picker 三处 `pset_lock` 持锁点为 RT 与 `THREAD_GROUP_FLAGS_CRITICAL` 线程优先选择空闲 prime 核（无新锁，默认 `0` 零行为变更）。

## Wave Z42 Track C（`ArmCpu @ 3c8744f` + 11 笔洁净室 XNU 12377 补丁）注记（`series` #213–#223）

- `platform/armcpu-spi-counts.patch` + `platform/armcpu-cliffs-arch-irq.patch`：升级锁定 `UniXNU/ArmCpu@3c8744fc103254033712706f8c45d31d4e386a72`（`BSD-2-Clause-Patent`），引入 `armcpu_psci_debug_wake()`（修复 `cpuidle=3` 下 `Debugger synch pending`）、永久 `kSpiStormLimit=16384`、SPI 脱离 CPU0 并避开 Prime X4（`cpu7`）以及外显 PSCI 保护；两笔 SM8635 cliffs 平台补丁零 fuzz 重锚，保留 `ARMCPU_SPI_SLOTS=64`（`uint64_t gSpiRoutes`）、`machdep.gic_spi_counts`、`armcpu_spi_set_enabled()`、`sheng-smp` 回退、Gunyah 未处理 SGI/PPI 守卫，并将 7 个 `weak_import` 钩子转为 `__attribute__((weak))` 默认定义以兼容 XNU `-Wl,-static` 静态链接。
- `local/darwin27-posix-spawnattr-layout.patch`（洁净室 `APSL-2.0`）：对齐 Darwin 27 `_posix_spawnattr` 8 字节布局（`0xac` `psa_task_security_policy`、`0xb0` `psa_use_sanitizers`、`psa_ports` `0xc0 -> 0xc8`），`copyin` 后清零 `psa_sec_flags`，并保留 `droidvm/0011` 在 `proc_set_kqworkloop_limits()` 的 `#ifdef BCM2837` 无操作旁路（匹配 stock macOS `26C5035r` / `VMAPPLE` 的 `CONFIG_PROC_RESOURCE_LIMITS=0`）。
- `local/pmap-batch-wimg-flush.patch` & `local/ntstat-tcp-v26-abi.patch`（改编自 `breezeczz/UniXNU-caihong@83d6ea5`，`BSD-2-Clause-Patent`）：`pmap_batch_set_cache_attributes_internal()` 在 `!APPLE_ARM64_ARCH_FAMILY` 下对齐 `pmap_sync_wimg()` 并使用 `FlushPoC_DcacheRegion()`（`DC CIVAC`）消除非一致 WCOMB 表面脏缓存行回写；`nstat_tcp_descriptor` 补齐 16 B `reserved_v26_uuid` 匹配 Darwin 26/27 360 B ABI。
- `local/rootvnode-union-refcount.patch`、`local/native-modload-lock-order.patch`、`local/owner-compat-inject.patch`、`local/kperf-static-if-builtin-args.patch`（移植自 `UniXNU/UniXNU@4a9aab7` PR #435，`BSD-2-Clause-Patent`）：平衡 union 挂载 `/` 的 `rootvnode` 引用计数、统一 `sKextLock -> sStalledClassesLock` 锁序、按白名单注入受控兼容 dylib 及支持 `PE_builtin_boot_args` 静态键回退。
- `local/droidvm-io-throttle-overflow.patch`（`Droid-VM-UniXNU/UniXNU-droidvm@53e6563`，`BSD-2-Clause-Patent`）：修复运行 24.9 天后 I/O throttle 定时延迟有符号 32 位溢出。
- `local/uke-idle-timer-rearm.patch`（`TongHuaQWQ/macOS-ForUke@3cbf985`，`BSD-2-Clause-Patent`）：保留 `idle_wfe_poll` 门控并给 `cpu_idle()` 近端定时器 WFE 加上 `rtcPop + 50 us` 期限与 `ClearIdlePop(FALSE)` 重装。
- `local/arm64-keep-a-cpuidle-level-through-pending-wakeups-drop-it-o.patch`（改编自 `yzddmr6/onepluspad-2pro-macos@c5dee36`，`APSL-2.0`）：仅在 PSCI `INVALID_PARAMETERS (-2)` 时通过 `piano_pm_level_off()` 禁用 `cpuidle` 等级（保留 `PSCI_E_INVALID` 供 `piano_s2idle_pd_suspend()` 使用），并同步 `PIANO_INTID_SPI_IPI` `1008/+8 -> 1004/+16` 对齐 `ArmCpu@3c8744f`。
- `local/iokit-rootdomain-lowpowermode-setting.patch`（洁净室 `APSL-2.0`）：在 `IOPMrootDomain::start()` 注册 `"LowPowerMode"` PM 设置键（`settingsArr`）并发布 `"LowPowerMode"` 特性。

## Wave Z53 XNU 性能与 4K 正确性修复注记（`series` #208/#214 加固 + #224–#226）

- `local/pmap-batch-wimg-flush.patch`（`series` #214 加固，`APSL-2.0`）：保留非一致 DPU/GPU WCOMB 所需的 PoC 刷写，修复 Pass 1 `VM_WIMG_WTHRU` `||` 重言式与 `COPYBACK -> INNERWBACK` 过度刷写，并在 Pass 3 合并连续物理页且以单次前导 `dmb sy` + 尾随 `dsb sy` 批量执行 `dc civac`（SM8635 实机吞吐待对照 muyu 实时 FDT/厂商模块核实）。
- `local/muyu-sm8635-sched-amp-prime-bias.patch`（`series` #208 修正，`APSL-2.0`）：将 `muyu_amp_prime_bias` 默认值由误置的 `1` 恢复为 `0`，使全部分支预测提示与默认关闭策略一致（SM8635 X4/A720 OPP 对比待对照 muyu 实时 FDT/厂商模块核实）。
- `local/vfs-cache-virt-union-top.patch`（`series` #224，洁净室 `APSL-2.0`）：在 `virt_union_top()` 新增 16 槽无锁 seqlock 缓存（随挂载/卸载世代计数失效），并在 `attr_pack_common()` 与 `vn_stat_noauth()` 复用局部变量，消除热路径 `stat()`/`getattrlist()` 的 1–4 次 `VFS_ROOT()` + `vnode_put()`。
- `local/vm-preserve-transient-shared-cache-page-faults.patch`（`series` #225，`APSL-2.0`，移植自 `GuangYiDing/UniXNU@67d81121`）：在 4 KiB 内核的 16 KiB 共享缓存滑移读回路径中重建邻页缺页边界，并保留 `VM_FAULT_BUSY`/`VM_FAULT_INTERRUPTED` 瞬态返回。
- `local/iokit-disable-alloc-match-debug.patch`（`series` #226，洁净室 `APSL-2.0`）：将 `iokit/conf/Makefile.template` 的 `-DIOMATCHDEBUG=1 -DIOALLOCDEBUG=1` 设为 `0`，消除 IOKit 及全部 29 个 C++ kext 的 8 核全局 `debug_iomalloc_size` 原子缓存行争用。

## Wave Z53b s2idle PDC/SPMI 路由与停泊从核吞中断修复注记（`series` #227）

- `local/muyu-sm8635-s2idle-spi-park-and-swallow.patch`（`series` #227，洁净室 `APSL-2.0`）：在 `piano_s2idle_enter()` 停泊从核及关中断/关抢占前调用 `ArmCpu` 导出的 `armcpu_spi_park_to_boot(1)`，将全部已注册 SPI（含 `PIANO_PDC_SPMI_INTID=513` 与 `PIANO_IPCC_INTID=261`）路由至 CPU 0，并于所有正常唤醒及中止/取消退出路径在恢复中断与抢占后 1:1 配对调用 `armcpu_spi_park_to_boot(0)`（失败时拒绝启用 PDC SPI 并回退至 CPU 0 本地定时快速轮询）；收紧 `piano_swallow_pending()` 仅对 IPI（SGI `< 16` 或 ArmCpu SPI-IPI `1004..1019`）执行 `IAR1+EOIR1`，拒绝盲目 `EOIR1` 非 IPI 电平 SPI（改为经 `armcpu_spi_set_enabled(id, false)` 屏蔽并在持久挂起时避免紧循环重入 `llcc-off`）；在 `machdep.piano_sleep` 保留既有字段并新增 `pon_arm`/`rtc_arm`/`park`/`park_err`/`stray_spi` 诊断（实机休眠唤醒与 CXSD/AOSD/DDR 计数待对照 muyu 实时 FDT/厂商模块核实）。

## Wave Z54 Track 5 MacOSX 配置补齐与 PSCI `cpuidle` 延迟放行注记（`series` #228–#229）

- `local/config-take-the-rest-of-the-options-a-Mac-s-kernel-has.patch`（`series` #228，`APSL-2.0`，适配自 `erhai@bb625f3c`）：在 `config/MASTER.arm64.bcm2837` 补齐 7 项缺失的 `MASTER.arm64.MacOSX` 内核配置——`config_appledouble`（修复 exFAT/FAT `setxattr()` `ENOTSUP` / Finder `-1426`）、`config_arm_pfz`（启用 commpage `OSAtomicFifoEnqueue`/`Dequeue` PFZ，4K 与 `mixed16k` 通用）、`config_sched_auto_join`、`config_proc_udata_storage`、`config_delay_idle_sleep`、`config_user_notification`、`config_voucher_deprecated`。
- `local/arm64-suspend-CPUs-only-from-launchd-on.patch`（`series` #229，`APSL-2.0`，适配自 `erhai@c0db519e` + `afa79040`）：将 `PSCI_SET_SUSPEND_MODE(OS-initiated)` 与 `piano_cpuidle_cur` 从 0（WFI）放行至 `piano_cpuidle_max` 的时机延后至 `bsdinit_task()`（`vm_init_before_launchd()` 之后、启动 `launchd` 之前），并确保仅启 `piano-sleep=1` 时仍设置 OSI；以 `release`/`acquire` 配对发布 `piano_osi` 与 `piano_cpuidle_cur`，完整保留 SM8635 `deepest < 3` 门限、`piano-cpuidle-apc1-railpc` 限幅以及 `#227` s2idle SPI 停泊与吞中断不变量（SM8635 Gunyah PSCI 早期启动丢核概率与实机收益待对照 muyu 实时 FDT/厂商模块核实）。

## Wave Z54b `s2idle` PON 诊断与锁存兜底唤醒注记（`series` #230）

- `local/muyu-sm8635-s2idle-pon-diag-and-latch.patch`（`series` #230，`APSL-2.0`）：在 `piano_pdc_arm_s2idle()` 与 RTC feed/wake 回调中快照 PMK8550 PON（`PPID 0x013`）的 `SET_TYPE/POL/EN/RT_STS/LATCHED_STS` 及 SPMI PIC `ACC_ENABLE/IRQ_STATUS` 并在 `machdep.piano_sleep` 中输出 `pon(...)` 诊断；若 `RTC` 回调时发现 `RT_STS` 或 `LATCHED_STS` bit 7 置位（即使 PIC 未置位）立即清锁存并返回 `PIANO_WAKE_POWER_KEY`（SM8635 PON 中断行为待对照 muyu 实时 FDT/厂商模块核实）。
