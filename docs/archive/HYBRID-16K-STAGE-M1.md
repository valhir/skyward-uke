# SM8635 16 KiB 混合页表 Stage M1 补丁规格与 SMMU 批处理审计

> 日期：2026-12-20。本文为 `host-only` 离线源码审计与补丁规格草案，未修改 `kernel/`、`tools/`、`drivers/soc/gpu/kits/ArmSmmu4K/` 或 `drivers/soc/display/PianoDpu/DpuSmmu.h`，未执行设备启动或分区写入，不构成 `ram-verified` / `installed-verified` 证据。
>
> 参考上游补丁：`UniXNU/UniXNU` 的 `patches/xnu-12377/arm64-bcm2837-16k-option.patch`（已只读拉取至会话 scratch 核对，未入仓）。前序审计见 [MIXED-PAGES-AUDIT.md](MIXED-PAGES-AUDIT.md)。

## 1. `aperturePage()` 子页修复（已在本轮落地）

### 1.1 缺陷根因

提交 `ecf1290` 在 [DpuFlip.cpp](../../drivers/soc/display/PianoDpu/DpuFlip.cpp) 中去掉了 `page_size == 4096` 与 `pa >> 12` 硬编码，但在 `aperturePageForSize()` 中将对齐条件写为 `(pa & (ps - 1)) != 0`。当 CPU 页为 16 KiB（`ps = 16384`）而 DPU/SMMU 硬件页表仍为 4 KiB 时，同一 16 KiB 物理页内的 `+4K`（`+0x1000`）、`+8K`（`+0x2000`）、`+12K`（`+0x3000`）三个子页会被误拒，`surfaceCleanPhysical()` 对这些子页的校验也会失败。

### 1.2 最小修复

在 [DpuFlip.cpp](../../drivers/soc/display/PianoDpu/DpuFlip.cpp#L328-L352) 引入具名硬件粒度常量 `kDpuSmmuPageBytes = 4096`：

- `validCpuPageSize(ps)` 保留 `ps >= kDpuSmmuPageBytes && (ps & (ps - 1)) == 0`。
- `aperturePageForSize()` 将对齐检查改为 `(pa & (kDpuSmmuPageBytes - 1)) != 0`，使 16 KiB CPU 页下的 `+0/+4K/+8K/+12K` 四个 SMMU 4 KiB 子页均通过对齐检查，且以 `ppnum_t(pa / ps)` 映射到所属同一 CPU 页号。
- 保留 `pn <= UINT32_MAX` 溢出防护；`arm_aperture_contains_pa(pa)` 继续接收字节级物理地址 `pa`；`ps == 4096` 时行为与原实现 100% 等价。
- `surfaceAttributes()`（[DpuFlip.cpp](../../drivers/soc/display/PianoDpu/DpuFlip.cpp#L622-L636)）已通过 `aperturePage(pa)` 与 `pmap_cache_attributes(ppnum_t(pa / ps))` 查询属性，无需额外改动；`surfaceCleanPhysical()`（[DpuFlip.cpp](../../drivers/soc/display/PianoDpu/DpuFlip.cpp#L637-L661)）复用 `aperturePage()`，同步解除误杀。

### 1.3 主机回归覆盖

[muyu_dpu_host.cpp](../../drivers/soc/display/PianoDpu/tests/muyu_dpu_host.cpp#L1463-L1506) 补充了：

- 4 KiB 下 `pa >> 12` 等价性与 `seenPa` 校验；
- 16 KiB 下 `kBase16k + {0x0000, 0x1000, 0x2000, 0x3000}` 四个子页全部通过且映射至同一 `ppnum_t`；
- 非 4 KiB 对齐偏移（`+0x0800`、`+0x1800`、`+0x3001`）仍拒绝；
- 非法 `page_size`（`0, 512, 2048, 12288, 16385`）拒绝；
- 最大合法 16 KiB 页内 `+0x3000` 子页（`ppnum_t == UINT32_MAX`）通过，`UINT32_MAX + 1` 溢出拒绝。

## 2. 适配本仓 XNU 27.3 树的 Stage M1 补丁规格

本仓 XNU 补丁序列为 [series](../../kernel/patches/xnu-12377.121.6/series)（159 行）。直接套用上游 `arm64-bcm2837-16k-option.patch` 会在 **4 个文件**上与现有补丁冲突或产生编译/启动级故障。下表给出逐文件精确适配规格：

| 目标文件 | 上游 hunk 位置 | 本仓既有修改与冲突/风险 | Stage M1 精确适配规格 |
|---|---|---|---|
| `makedefs/MakeInc.def` | `@@ -855,7 +855,8 @@` | [makedefs-pass-assembler-with-cpp-in-SFLAGS_GEN.patch](../../kernel/patches/xnu-12377.121.6/local/makedefs-pass-assembler-with-cpp-in-SFLAGS_GEN.patch#L25-L26) 已改为 `SFLAGS_GEN = -x assembler-with-cpp -D__ASSEMBLER__ -DASSEMBLER $(OTHER_CFLAGS)`，上游上下文直接冲突 | 保留 `-x assembler-with-cpp`，追加 `$(filter -DXNU_ARM64_16K_PAGES=1,$(CFLAGS_EXTRA))` |
| `pexpert/pexpert/arm64/BCM2837.h` | `@@ -34,4 +34,13 @@` | [0075-k27-user-va-47-bit.patch](../../kernel/patches/xnu-12377.121.6/sm8750/k27/0075-k27-user-va-47-bit.patch#L396-L402) 已无条件 `#define ARM_PARAMETERIZED_PMAP 1`（重复定义触发 `-Werror`）；[arm64-keep-shared-region-TLB-global-on-bare-metal-and-gate-i.patch](../../kernel/patches/xnu-12377.121.6/local/arm64-keep-shared-region-TLB-global-on-bare-metal-and-gate-i.patch#L124-L150) 修改了头上下文 | 在 `#if defined(XNU_ARM64_16K_PAGES) && XNU_ARM64_16K_PAGES` 块内 `#undef __ARM64_PMAP_SUBPAGE_L1__`、定义 `__ARM_16K_PG__ 1`、`HAS_ARM_INDEPENDENT_TNSZ 1`、`__ARM64_PMAP_KERN_SUBPAGE_L1__ 1`；`ARM_PARAMETERIZED_PMAP` 用 `#ifndef` 保护或复用 `0075` 既有定义 |
| `osfmk/arm64/start.s` | `@@ -373,6 +373,12 @@`（`create_l1_table_entry`） | **启动级致命风险**：[0010-user-VA-width-hardware-T0SZ-17-from-the-first-instru.patch](../../kernel/patches/xnu-12377.121.6/droidvm/0010-user-VA-width-hardware-T0SZ-17-from-the-first-instru.patch#L156-L192) 在页表池末尾预留 1 页作为 4 KiB 专用的单表项 TTBR0 L0 shim，并将该 L0 页写入 `TTBR0`；而在 16 KiB 页表下，47-bit TTBR0 起始层级就是 **L1**，套用 L0 shim 会导致多一级地址翻译直接崩溃。此外 `0054` 仅改 `reset_vector` 的 MPIDR 掩码（无冲突） | 1. 在 `create_l1_table_entry` 应用上游 `tst $0, #TTBR_SELECTOR` + `csel`，以 `ARM_PTE_T0_REGION_MASK`（TTBR0=47-bit）与 `ARM_PTE_T1_REGION_MASK`（TTBR1=39-bit）区分 L1 索引；2. 用 `#if !defined(XNU_ARM64_16K_PAGES) \|\| !XNU_ARM64_16K_PAGES` 屏蔽 `0010` 在 `start.s` 的三处 L0 shim 逻辑（预留 `sub $6, $6, PGBYTES`、写表项、`common_start` 偏移），16K 下直接将 `x25 & TTBR_BADDR_MASK` 传入 `set_mmu_ttb` |
| `osfmk/arm/pmap/pmap.c` | `@@ -125,7 +125,12 @@`、`@@ -328,6 +333,27 @@`、`@@ -2284,6 +2310,9 @@` | **必炸编译错误**：[0075-k27-user-va-47-bit.patch](../../kernel/patches/xnu-12377.121.6/sm8750/k27/0075-k27-user-va-47-bit.patch#L223-L228) 在 `pmap_max_64bit_offset()` 中引用 `piano_uva_max_offset`，但该变量声明（同文件 L53/L98）位于 `#if !__ARM_16K_PG__ && ARM_PARAMETERIZED_PMAP` 内，开启 `__ARM_16K_PG__=1` 会直接报未声明标识符。**运行期致命风险**：`0075` L143 通过 `piano_uva_needs_shim(root_level)`（`root_level != 0u`，见 L348-351）决定是否挂接 0010 的 `hw_tte` L0 shim；16 KiB 的 `pmap_pt_attr_16k` 根层级为 **L1（`1 != 0`）**，会误挂 L0 shim！ | 1. 应用上游 `PMAP_L1_MAX_ENTRY`（`ARM_PTE_T0_REGION_MASK`）、`bcm2837_16k_kernel_pt_attr`（`ARM_PTE_T1_REGION_MASK`）与 `kernel_pmap->pmap_pt_attr = &bcm2837_16k_kernel_pt_attr`；2. 将 `0075` L224 改为 `#if defined(XNU_TARGET_OS_OSX) && !__ARM_16K_PG__ && ARM_PARAMETERIZED_PMAP`；3. 将 `0075` L137-L199 的 `hw_tte` 分配、销毁与 `pmap_switch_user_ttb` 选表逻辑用 `#if !__ARM_16K_PG__` 保护（16K 直接 `set_mmu_ttb(pmap->ttep \| asid)`）；4. `0075` L236-L241 `pmap_user_va_bits()` 无条件 include 了 `pmap_uva47_policy.h`，可编译，但须确认 `PMAP_NULL` 返回 `64 - T0SZ_BOOT == 47` |

### 2.1 `TTBR0=47-bit` / `TTBR1=39-bit` 与 `proc_reg.h` / `vm_param.h` 核查

- [0010-user-VA-width-hardware-T0SZ-17-from-the-first-instru.patch](../../kernel/patches/xnu-12377.121.6/droidvm/0010-user-VA-width-hardware-T0SZ-17-from-the-first-instru.patch#L116-L135) 在 `osfmk/arm64/proc_reg.h` 中已设 `#ifdef __ARM_16K_PG__ #define T0SZ_HW T0SZ_BOOT #endif`，因此开启 16 KiB 后 `TCR_EL1_BASE` 与 `TCR_EL1_16KB` 在 `T0SZ` 字段上自动保持一致；同时 `0002` L4665 和 `0010` L101 已 `#undef __ARM64_PMAP_SUBPAGE_L1__`。
- Stage M1 必须以编译期 `_Static_assert` 或 `genassym.c` 校验 XNU 27.3 基线头在 `__ARM_16K_PG__=1` + `HAS_ARM_INDEPENDENT_TNSZ=1` + `__ARM64_PMAP_KERN_SUBPAGE_L1__=1` 组合下确为 **`T0SZ_BOOT == 17`（47-bit 用户 L1，2048 项 = 16 KiB）** 与 **`T1SZ_BOOT == 25`（39-bit 内核子页 L1）**。
- [0075-k27-user-va-47-bit.patch](../../kernel/patches/xnu-12377.121.6/sm8750/k27/0075-k27-user-va-47-bit.patch#L376-L385) 已将 `MACH_VM_MAX_ADDRESS_RAW` 设为用户 47-bit（`0x00007FFFFE000000ULL`），并将 `VM_USER_STRIP_MASK` 设为 `(-1ULL >> T0SZ_HW)`；16 KiB 下无需额外修改。
- [vm-scale-4-KiB-macOS-free-page-reserve-limits-to-16-KiB-pari.patch](../../kernel/patches/xnu-12377.121.6/local/vm-scale-4-KiB-macOS-free-page-reserve-limits-to-16-KiB-pari.patch#L25-L30) 与 [vm-align-64-bit-user-VA-placements-and-image-slides-to-16-Ki.patch](../../kernel/patches/xnu-12377.121.6/local/vm-align-64-bit-user-VA-placements-and-image-slides-to-16-Ki.patch#L46-L143) 均按 `PAGE_SHIFT == 12` 或 `!__ARM_16K_PG__` 守卫，16 KiB 下自动退回原生行为。
- [arm64-pmap-remove-batch.patch](../../kernel/patches/xnu-12377.121.6/local/arm64-pmap-remove-batch.patch#L17-L20) 已按 `pt_attr_leaf_size(pt_attr)` 参数化，兼容 16 KiB。

### 2.2 `start.s` 启动页表假设核查

除上述 `0010` L0 shim 外，检查 [0002-merge-our-port-diff-on-top-of-their-21-patches.patch](../../kernel/patches/xnu-12377.121.6/droidvm/0002-merge-our-port-diff-on-top-of-their-21-patches.patch#L4602-L4609) 与 [L4941-L4957](../../kernel/patches/xnu-12377.121.6/droidvm/0002-merge-our-port-diff-on-top-of-their-21-patches.patch#L4941-L4957)：

- `BOOTSTRAP_TABLE_SIZE` 在 `!__ARM_16K_PG__` 分支为 `ARM_PGBYTES * 16`（64 KiB），在 `__ARM_16K_PG__` 下落入 `#else` 为 `ARM_PGBYTES * 8`（128 KiB）。
- L4943 `add $6, x25, #(BOOTSTRAP_TABLE_BYTES >> 12), lsl #12` 在 `128 KiB`（4 KiB 整数倍）下数值正确，但建议注记或改用 `ARM_PGBYTES` 语义。
- L4955 `mov x2, #(BOOTSTRAP_TABLE_BYTES / ARM_PGBYTES)` 与 `lsl x2, x2, #(ARM_PGSHIFT - TTE_SHIFT)` 已按页大小参数化（`8 * (16384 / 8) = 16384` 个条目）。

### 2.3 构建入口联动（待 Stage M1 实施）

- [tools/build-support/kernel.py](../../tools/build-support/kernel.py#L203-L206) 的 `cflags` 当前未包含 `-DXNU_ARM64_16K_PAGES=1`。建议与 [tools/build](../../tools/build) 新增的 `--page-profile 4k|mixed16k`（默认 `4k`）联动透传，并把 `page_profile` 纳入 `kernel_version()` / `kernel_toolchain_version()` 摘要与独立构建产物目录，避免 4K/16K 缓存串用。

## 3. `CONFIG_XNU_NATIVE_CS_HASH_CACHE=n` 核查

**结论：本仓不存在 `CONFIG_XNU_NATIVE_CS_HASH_CACHE` Kconfig 符号；实际控制宏是 [tools/build-support/kernel.py](../../tools/build-support/kernel.py#L203) 硬编码的 `-DXNU_NATIVE_CS_HASH_CACHE=1`。且当前不能直接将该宏改为 `0`。**

- **硬链接阻断**：[NativeUfs.cpp](../../drivers/soc/ufs/NativeUfs.cpp#L2413-L2422) 无条件引用 `extern unsigned long cs_native4k_full_blocks, cs_native4k_page_checks, cs_native4k_ready_blobs, cs_validate_page_bad_hash;`。其中前三个符号仅在 `XNU_NATIVE_CS_HASH_CACHE=1` 时的 `bsd/kern/ubc_subr.c` 中定义（见 [0002-merge-our-port-diff-on-top-of-their-21-patches.patch](../../kernel/patches/xnu-12377.121.6/droidvm/0002-merge-our-port-diff-on-top-of-their-21-patches.patch#L2795-L2799)）。直接设为 `0` 会导致 `NativeUfs` 链接失败。
- **关联调试补丁**：[Trace-native-boot-trust-cache-queries-for-the-GPU-module.patch](../../kernel/patches/xnu-12377.121.6/local/Trace-native-boot-trust-cache-queries-for-the-GPU-module.patch#L17-L43) 也以 `DEVELOPMENT && XNU_NATIVE_CS_HASH_CACHE` 作为条件。
- **16 KiB 下的运行态旁路**：即使维持 `-DXNU_NATIVE_CS_HASH_CACHE=1`，在 `PAGE_SHIFT == 14` 下：
  - `cs_validate_codedirectory()`（`0002:2753-2757`）原生允许 `cd->pageSize == 12` 或 `14`；
  - `cs_native4k_prepare()`（`0002:2820-2822`）在 `blob->csb_hash_pageshift <= PAGE_SHIFT` 时立即 `return 0`；
  - `cs_validate_hash()`（`0002:2934` 及 `sm8750/k27/0067`、`0070`、`droidvm/0017`）仅在 `PAGE_SHIFT == 12 && blob->csb_hash_pageshift == 14` 时进入 4K pre-hash/skip 分支。
- **Stage M1 策略选择**：
  - 方案 A（最小改动）：保留 `-DXNU_NATIVE_CS_HASH_CACHE=1`，利用 `PAGE_SHIFT == 14` 自动旁路 pre-hash；
  - 方案 B（完全对齐上游 `CONFIG_XNU_NATIVE_CS_HASH_CACHE=n`）：在 `mixed16k` 下传 `-DXNU_NATIVE_CS_HASH_CACHE=0`，同时给 `NativeUfs.cpp:2413-2427` 增加宏条件编译或提供零值桩。

## 4. `vm_compression_limit` 字节换算核查

当前仓库实况与历史默认值核对如下：

- [tools/build](../../tools/build#L471)：`VM_COMPRESSION_LIMIT_4K = 655360`（2.5 GiB @ 4 KiB）；
- [tools/boot/boot-build-kc.py](../../tools/boot/boot-build-kc.py#L20)：`BASE_ARGS` 同为 `vm_compression_limit=655360`；
- [tools/checks/check-page-assumptions.py](../../tools/checks/check-page-assumptions.py#L123-L150)：硬性校验 `pages4 * 4096 == 5 * (1 << 29)`（2.5 GiB）且 `pages16 * 16384 == 2.5 GiB`；
- [UPGRADE-PLAN.md](../plans/UPGRADE-PLAN.md#L170)：记录历史 P0-2 已将旧默认 `1572864`（6 GiB @ 4 KiB）收紧至现行 `655360`（2.5 GiB @ 4 KiB，对齐 `UniXNU-sheng` 的 `163840 @ 16K`）。

| 场景 | 4 KiB 页数 | 总字节预算 | 等价 16 KiB 页数 | 未换算直接带入 16 KiB 后果 |
|---|---:|---:|---:|---|
| 现行默认（`tools/build`、`boot-build-kc.py`） | `655360` | 2.5 GiB | **`163840`** | 膨胀为 10 GiB（12 GB 机型极易 OOM） |
| 历史默认值 / 手动覆写值 | `1572864` | 6.0 GiB | **`393216`** | 膨胀为 24 GiB（超出 12 GB 物理 RAM） |
| 8 GB 覆写参考（[INSTALL.md](../INSTALL.md#L290)） | `393216` | 1.5 GiB | **`98304`** | 膨胀为 6 GiB |

Stage M1 的 `mixed16k` profile 必须按页数 `÷ 4` 生成 `vm_compression_limit`（现行默认 `655360 -> 163840`；若沿用旧 6 GiB 覆写则 `1572864 -> 393216`），并同步扩展 `tools/checks/check-page-assumptions.py` 支持 `4k|mixed16k` 双校验。

## 5. 其余 16 KiB 硬编码点核查

| 组件 | 关键位置 | 现有假设 | Stage M1 风险与动作 |
|---|---|---|---|
| `NativeRamBlock` | [NativeRamBlock.cpp](../../drivers/common/ramblock/NativeRamBlock.cpp#L99-L101), L238-268, L767, L835-848, L1151-1176, L1250-1384, L1472, L1736-1759 | `kRamBlockGranule = 4096u`；`volatileBudgetPages()`/`volatileReservePages()` 按 4096 B 计页（`data-volatile-mib * 256ULL`）；`volatileAllocChunk()` 以 `pages * 4096` 调 `IOMallocData`/`IOMallocAligned(..., 4096)` | 不可盲目将 `4096` 替换为 `PAGE_SIZE`（否则外部 MiB 参数与稀疏索引错位）。重点关注 16 KiB 内核下单个 4 KiB 块分配的内部碎片/kmem 统计口径 |
| `NativeUfs` | [NativeUfs.cpp](../../drivers/soc/ufs/NativeUfs.cpp#L66-L70), L318, L2413-2427, L2518-2564, L2839, L2896-2924 | `kUfsDmaGranule = 4096u` 与 `kUfsSmmuTcrFlags`（`TG0=0`）均带 `static_assert` 锁定为 4 KiB 设备粒度；L2839 `16384` 为 `maxioKiB`（16 MiB）上限 | 设备页保持 4 KiB 不动；仅需处理 §3 的 `cs_native4k_*` 强链接依赖（若启用 `XNU_NATIVE_CS_HASH_CACHE=0`） |
| `PianoVideo` | [PianoVideo.cpp](../../drivers/soc/video/PianoVideo/PianoVideo.cpp#L191-L224), L288-298, L724, L737, L1847；[VideoGeometry.h](../../drivers/soc/video/PianoVideo/VideoGeometry.h#L79-L175) | SMMU 固定 `kVideoIommuGranule = 4096`；L724 用 `& ~0x3fffull` 对齐；`VideoGeometry.h` 用 `alignedBytes16K()` | 与 CPU `PAGE_SIZE` 解耦良好；Stage M1 需实机复核 `tableAllocPages` 与 `IOBufferMemoryDescriptor` 物理段拆分成 4K 后的边界 |
| `PianoWifi` | [PianoWifi.cpp](../../drivers/soc/wifi/PianoWifi/PianoWifi.cpp#L109), L420, L2076, L2195, L2614；[WifiSmmuWindow.h](../../drivers/soc/wifi/PianoWifi/WifiSmmuWindow.h#L39-L69), L271-287 | `static_assert` 锁定 SMMU 与 IOVA granule 均为 4 KiB（`kIdr2Ptfs4k`）；`kStackBytes = 16384`、`kBounceBytes = 16384` 为固定缓冲大小；`bhieTable` 4 KiB | 无 `pmap` `>> 12` 依赖，设备端保持 4 KiB |
| `NativeMetal V2` 签名 | [build-native-metal-v2.py](../../tools/build-native-metal-v2.py#L323-L327) | 硬编码 `codesign --force --sign - --pagesize 4096` 并断言 `'Page size=4096' in sig_info` | `cs_validate_codedirectory`（`0002:2753`）允许 `cd->pageSize == 12`，但 Stage M1 须实测 macOS 27.3 AMFI/`dyld` 在 16 KiB 内核下是否接受 4 KiB 签名插件；必要时按 profile 增加 `--pagesize 16384` 产物或重签步骤 |
| `MuyuGpu / Adreno740`（参考） | [NativeAdrenoCpu.cpp](../../drivers/soc/gpu/drivers/Adreno740/NativeAdrenoCpu.cpp#L26-L70) | `cpuPage(pa) = pa / page_size`，`NativeAdrenoQueryCpu4K()` 已原生支持 `page_size == 16384`（`TG0=2, TG1=1`） | 无需修改页号换算，性能瓶颈在 §6 的 4 KiB SMMU 批处理 |

## 6. `ArmSmmu4K` 与 `DpuSmmu.h` 五项能力深度审计（O2-B 改造清单）

> 审计范围：`drivers/soc/gpu/kits/ArmSmmu4K/`、`drivers/soc/display/PianoDpu/DpuSmmu.h` 及调用上下文（只读）。

### 6.1 现状矩阵（精准到文件、函数、行号）

| 能力 | `ArmSmmu4K` 现状 | `DpuSmmu.h`（及调用点）现状 |
|---|---|---|
| **1. 2 MiB L2 block** | **不支持（强拒）**：[ArmSmmu4K.c](../../drivers/soc/gpu/kits/ArmSmmu4K/ArmSmmu4K.c#L53-L88)（`build_region`）仅生成 L3 4K 叶子；[ArmSmmu4KLive.c](../../drivers/soc/gpu/kits/ArmSmmu4K/ArmSmmu4KLive.c#L230-L242)（`walk`）与 [L265-L289](../../drivers/soc/gpu/kits/ArmSmmu4K/ArmSmmu4KLive.c#L265-L289)（`leaf_entry`）强制 `level < 3` 必须为 `physical \| 3u`；[ArmSmmu4KAudit.c](../../drivers/soc/gpu/kits/ArmSmmu4K/ArmSmmu4KAudit.c#L79-L83)（`walk`）对 `(d & 3) != 3` 直接报 `ArmSmmu4KStateMismatch` | **业务窗口不支持**：[DpuSmmu.h](../../drivers/soc/display/PianoDpu/DpuSmmu.h#L118-L122)（`buildTables`）仅对 `0x80000000..0xffffffff` 恒等区写入 1 GiB L1 `blockDesc`；所有 base/cursor 窗口强制预挂 L3 表（32 张/base slot，1 张/cursor slot），[mapL3Range()](../../drivers/soc/display/PianoDpu/DpuSmmu.h#L128-L149) 只写 4K `pageDesc` |
| **2. ARMv8 Contiguous Bit（bit 52 / 64 KiB）** | **不支持（且审计拒收）**：[ArmSmmu4K.c](../../drivers/soc/gpu/kits/ArmSmmu4K/ArmSmmu4K.c#L71-L76)（`build_region`）与 [ArmSmmu4KLive.c](../../drivers/soc/gpu/kits/ArmSmmu4K/ArmSmmu4KLive.c#L28-L36)（`descriptor`）未置 bit 52；[ArmSmmu4KLive.c](../../drivers/soc/gpu/kits/ArmSmmu4K/ArmSmmu4KLive.c#L245-L250) 与 [ArmSmmu4KAudit.c](../../drivers/soc/gpu/kits/ArmSmmu4K/ArmSmmu4KAudit.c#L87-L93) 做精确相等比对，置 bit 52 会触发 `ArmSmmu4KStateMismatch` | **不支持**：[DpuSmmu.h](../../drivers/soc/display/PianoDpu/DpuSmmu.h#L62-L72)（`kAf/kXn/kPxn`、`leafAttrs`、`pageDesc`）无 bit 52 定义与设置。注：4K granule 下 Contiguous Hint 需 **16 个连续 4 KiB 页（64 KiB 对齐）**，即 4 个连续 16 KiB CPU 页 |
| **3. 批量 TLB 失效** | **部分支持**：[ArmSmmu4KLive.c](../../drivers/soc/gpu/kits/ArmSmmu4K/ArmSmmu4KLive.c#L546-L558)（`update`）在 `map=1` 时跳过 TLB 失效；`map=0` 且 `changed <= ArmSmmu4KTlbPageLimit`（`512`，[ArmSmmu4KProgram.h](../../drivers/soc/gpu/kits/ArmSmmu4K/ArmSmmu4KProgram.h#L64)）时调用 [ArmSmmu4KSyncContextTlbPages()](../../drivers/soc/gpu/kits/ArmSmmu4K/ArmSmmu4KProgram.c#L203-L234) 逐 4K 页写 `TLBIVAL`（`cb+0x620`）+ **单次** `TLBSYNC`（`cb+0x7f0`），超出 512 页回退 `TLBIASID`（`cb+0x610`）。缺口：16 KiB 页会写 4 次 `TLBIVAL`；512 页上限仅覆 2 MiB | **不支持按页/按范围**：[DpuSmmu.h](../../drivers/soc/display/PianoDpu/DpuSmmu.h#L44-L45) 未定义 `TLBIASID`/`TLBIVAL`；[tlbSync()](../../drivers/soc/display/PianoDpu/DpuSmmu.h#L311-L320) 每次 [mapSlotPages()/unmapSlotPages()](../../drivers/soc/display/PianoDpu/DpuFlip.h#L1037-L1066) 都发全 bank `TLBIALL`（`cb+0x618`）+ `TLBSYNC`（刷掉另一扫描槽与恒等区 TLB） |
| **4. 连续物理区间 `dc cvac` 合并** | **表页已去重，未跨页合并；数据页部分合并**：[ArmSmmu4KLive.c](../../drivers/soc/gpu/kits/ArmSmmu4K/ArmSmmu4KLive.c#L535-L545) 每张修改的 4 KiB L3 表仅调一次 `publish_table_page(..., 4096)`（调用方 [NativeAdrenoSmmuMemory.cpp](../../drivers/soc/gpu/drivers/Adreno740/NativeAdrenoSmmuMemory.cpp#L102-L114) 校验 `bytes == 4096`，相干时仅 `dsb st`）。数据页侧 [NativeAdrenoCpu.cpp](../../drivers/soc/gpu/drivers/Adreno740/NativeAdrenoCpu.cpp#L107-L139)（`NativeAdrenoMaintainPhysicalPages`）虽每 64 页共用 `dsb sy`，但仍逐 4K 调 `pmap_valid_address` + `phystokv`（未合并相邻连续 VA 区间） | **表页反向过刷；数据页已合并**：[DpuSmmu.h](../../drivers/soc/display/PianoDpu/DpuSmmu.h#L123) 整表 clean 528 KiB；[mapL3Range()/unmapSlot()/unmapCursorSlot()](../../drivers/soc/display/PianoDpu/DpuSmmu.h#L147-L186) 每次固定 clean **整个 slot**（base 128 KiB = 32 张 L3 表），小修改也全槽 clean。[surfaceCleanPhysical()](../../drivers/soc/display/PianoDpu/DpuFlip.cpp#L637-L661) 已合并最多 64 个相邻 4K 页（256 KiB）做一次 `phystokv_range` + `cleanRange`，但 16K 下对同页子页重复调用 `aperturePage()` 四次 |
| **5. 4×4K 原子建拆（防半页暴露）** | **无组原子性（靠调用方 quiesce）**：[ArmSmmu4KLive.c](../../drivers/soc/gpu/kits/ArmSmmu4K/ArmSmmu4KLive.c#L277-L281)（`leaf_entry`）对新增空子表遵守“先清零+publish 再链父表”；但叶子写入（[L529-L545](../../drivers/soc/gpu/kits/ArmSmmu4K/ArmSmmu4KLive.c#L529-L545)）逐 4K 写 `*entry` 后再集中 publish，中途失败即 `state->poisoned = 1`（L580），已写部分留在表中。且禁止原地覆盖有效项（无 BBM 原语） | **无原子建拆/无 BBM**：[mapL3Range()](../../drivers/soc/display/PianoDpu/DpuSmmu.h#L144-L147) 使用普通非 `volatile`/非 atomic 写逐个覆盖 `l3[i]`，全部写完后才调一次 `clean()`，并在 [DpuFlip.h](../../drivers/soc/display/PianoDpu/DpuFlip.h#L1047) 才执行 `tlbSync`。安全性完全依赖上层 [SlotBank::victim()](../../drivers/soc/display/PianoDpu/DpuSmmu.h#L429-L439) 排除 `shown`/`pending` |

### 6.2 O2-B 改造清单、优先级与工作量评估

| 优先级 | 改造项 | 目标文件与函数 | 预估工作量 |
|---|---|---|---|
| **P0**（正确性/防撕裂与显式止损） | 1. `DpuSmmu.h::mapL3Range` / `unmapSlot` 改为按实际变更页（含 `guard`）最小区间 `clean`，描述符写入改为 `__atomic_store_n(..., __ATOMIC_RELEASE)` 或 `volatile uint64_t` + 发布前写屏障，并在覆盖前确保槽位未激活（或显式 invalid → clean → `tlbSync` → fill）。<br>2. `DpuFlip.cpp::surfaceCleanPhysical` 在 16 KiB 下按 `ppnum_t` 去重 `aperturePage()` 校验。<br>3. `ArmSmmu4KLive.c` 补充 16K 组（4×4K）对齐/子页一致性校验，明确部分写入失败时的 `poison` 与资源保留契约。 | `DpuSmmu.h`、`DpuFlip.cpp`、`ArmSmmu4KLive.c` | 1.5–2 人日 |
| **P1**（高收益 TLB/Cache 降开销） | 1. `ArmSmmu4K` 引入 **ARMv8 Contiguous Bit（bit 52 / 64 KiB）**：`ArmSmmu4K.c`、`ArmSmmu4KLive.c`、`ArmSmmu4KAudit.c` 同步编码与校验，确保跨属性/非 64K 对齐退化为普通 4K；`ArmSmmu4KProgram.c::ArmSmmu4KSyncContextTlbPages` 按 contiguous 步进减少 `TLBIVAL` 写次数，评估将 `ArmSmmu4KTlbPageLimit` 从 `512` 提至 `2048`（8 MiB）。<br>2. `DpuSmmu.h` 增加 `kTlbiAsid`（`0x610`）/ `kTlbiVal`（`0x620`）局部失效接口，替换日常槽位切换时的 `TLBIALL`（保留异常恢复/建表/拆表路径用 `TLBIALL`）。 | `ArmSmmu4K.c`、`ArmSmmu4KLive.c`、`ArmSmmu4KAudit.c`、`ArmSmmu4KProgram.c`、`ArmSmmu4KProgram.h`、`DpuSmmu.h`、`DpuFlip.h` | 2–3 人日 |
| **P2**（大块映射与区间维护） | 1. `ArmSmmu4K` 与 `DpuSmmu.h` 支持 **2 MiB L2 block**（含部分 unmap 的 Break-Before-Make：写 invalid → publish → `TLB` sync → 补建 L3 子表并保留其余 511 页）。<br>2. `NativeAdrenoCpu.cpp::NativeAdrenoMaintainPhysicalPages` 将相邻物理页合并为连续 `phystokv` 区间后执行单次 `dc cvac` 循环与单次 `dsb sy`。 | `ArmSmmu4K.c`、`ArmSmmu4KLive.c`、`ArmSmmu4KAudit.c`、`DpuSmmu.h`、`NativeAdrenoCpu.cpp` | 3–5 人日 |

### 6.3 O2-B 验收单测要求

1. **2 MiB L2 block**：2 MiB 对齐且物理连续、属性一致的区间生成 L2 block；未对齐、不足 2 MiB 或属性变化自动退化为 L3 4K；对 block 中间 4K/16K 执行 partial unmap 必须触发 BBM（可观测序列：`invalid -> publish -> TLB sync -> L3 table -> 剩余 511/508 页`）且 `Audit` 零错误。
2. **Contiguous Bit（bit 52）**：16 个连续 4K 页（4 个连续 16K 页）且 64 KiB 对齐、属性一致时全部置 bit 52；只给 15 页、物理断开、未 64 KiB 对齐或任意子页属性不同均不得置 bit 52；负例：`Audit` 注入单个子页清除 bit 52 或改写 AP/AttrIndx 必须返回 `ArmSmmu4KStateMismatch`。
3. **批量 TLB 失效**：MMIO 桩计数断言每次 batch 事务 `TLBSYNC` 恒为 1；64 KiB contiguous 失效减少 `TLBIVAL` 写入数；超过 `ArmSmmu4KTlbPageLimit` 回退 `TLBIASID`；`DpuSmmu` 槽位映射/卸载使用局部失效而非 `TLBIALL`。
4. **`dc cvac` 合并**：连续 256 KiB 物理区间只调用一次区间 `clean`（不退化为 64 次独立 4K 维护）；跨不连续页洞精确分段且不越界；`DpuSmmu` 小表面（如 64×64 cursor 或 1 MiB base）仅 clean 实际脏 L3 子范围与 guard 页，不再无条件刷整 128 KiB。
5. **4×4K 原子建拆**：故障注入 `publish_table_page` 在第 1 页/中途返回错误或 `TLBSYNC` 超时，断言函数不返回成功、`poisoned == 1` 且 `must_retain_resources == 1`；并发读桩校验 L2→L3 链接前子表已清零并 publish，且无任何未对齐/半页脏物理地址暴露。
