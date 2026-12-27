<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# SM8635（`muyu`）动态内存表设计与迁移方案（8 GB / 12 GB 通用）

> [!WARNING]
> **设计与主机原型阶段，未经过实机验证。** 本文档与 [muyu_memory_dynamic.py](../../tools/muyu_memory_dynamic.py)、[muyu_memory_oracle.py](../../tests/boot/muyu_memory_oracle.py) 仅完成了主机合成 oracle 测试与本机只读输入对拍，**未**修改现有静态构建链路，也**未**在 `muyu` 真机上验证运行时动态 FDT 解析。

## 1. 背景与“8 GB 覆盖 12 GB 构建”事故根因

当前仓库仍采用**构建期静态内存表**，同一份物理内存布局被同时固化到两个产物中：

1. [tools/build](../../tools/build) 默认读取 `$MUYU_INPUTS/muyu-memory.json` 和 `$MUYU_INPUTS/muyu-stock-dtb.dtb`（未显式传 `--memory-map` / `--dtb` 时静默回退到这两个共享默认文件名）。
2. [tools/boot/boot-stage-darwin.py](../../tools/boot/boot-stage-darwin.py) 调用 [muyu-memory.py](../../tools/muyu-memory.py) 将静态 `MemoryMapLib.c` 行与 `ErhaiMemory.h`（`MAIN_BASE`、`MAIN_SPAN`、`MAIN_USABLE`、`DdrBanks`、`MainHoles`、`OutsideInput`、`OutsideEligible`）编译进 `muyu.fd` / `muyu-esp.fd`。
3. [tools/boot/boot-build-kc.py](../../tools/boot/boot-build-kc.py) 调用 [fw-prepare-diagnostic.py](../../tools/firmware/fw-prepare-diagnostic.py) 渲染 DDR banks 并通过 `update_adt()` 把静态 `/chosen` 内存属性写入 `boot.img` / `BOOT.BIN`。
4. [DarwinLoader.c](../../boot/darwin/DarwinLoader.c) 启动时用 `match_chosen()` 严格比对 ADT 与编译进 FD 的静态表，仅在两者一致时继续启动。

### 事故根因

- **共享默认路径易被静默覆盖**：按 [README.md](../../README.md) 与 [INSTALL.md](../INSTALL.md) 的说明，提取 8 GB 机型 FDT 时若写入同一个 `$MUYU_INPUTS/muyu-memory.json` / `$MUYU_INPUTS/muyu-stock-dtb.dtb`，后续任何未显式指定 `--memory-map` / `--dtb` 的 12 GB 构建都会静默使用 8 GB 内存图（且 `firmware_version()` 会将其摘要作为缓存键重新打包 FD）。
- **跨容量静态表不仅浪费内存，而且存在致命安全风险**：在 SM8635（`muyu`）8 GB 与 12 GB 两个规格的脱敏结构对比中，两者的高地址不可分配空洞（non-granted holes）**并不同位**：
  - **8 GB 样本**：2 段 DDR bank（总计 8.000 GiB：`2 GiB` 低地址 + `6 GiB` 高地址），17 段 HLOS 授权，扣除合并保留区后可用约 `7.34 GiB`；高地址 `main` 范围 `0x880000000..0xa00000000`，含 3 段空洞（`0x8afb00000..0x8b0000000`、`0x8b9f00000..0x8ba100000`、`0x8bbf00000..0x8c0000000`）。
  - **12 GB 样本**：3 段 DDR bank（总计 12.000 GiB：`2 GiB` 低地址 + `4 GiB` + `6 GiB` 高地址），17 段 HLOS 授权，扣除合并保留区（含顶部 `1 MiB` 保留 `0xafff00000..0xb00000000`）后可用约 `11.303 GiB`；高地址 `main` 范围 `0x880000000..0xafff00000`，含 3 段空洞（`0x8af900000..0x8b0000000`、`0x8b7f00000..0x8b8100000`、`0x8b9f00000..0x8c0000000`）。
  - **致命错配**：12 GB 的 2 MiB 空洞（`0x8b7f00000..0x8b8100000`）在 8 GB 样本中属于**已授权可用 RAM**。若把 8 GB 静态镜像误用于 12 GB 机器，XNU 会把该空洞当作普通内存分配并触发异常；反之，若把 12 GB 静态镜像误用于 8 GB 机器，则会越过物理 DDR 顶部多映射 `4 GiB`。
- **现有静态脚本的两个额外缺陷（已在本原型修复，原脚本未改动）**：
  1. [muyu-memory.py](../../tools/muyu-memory.py) 使用 `split('};', 1)[0]` 解析 [muyu.dts](../../boards/muyu/muyu.dts) 的 `reserved-memory { ... }`，会在第一行子节点 `gunyah-hyp@80000000 { ... };` 处提前截断，**静默丢弃** `framebuffer@e3940000`、`llcc-lpi@ff800000` 与 `ramoops@a7000000`。本原型 [muyu_memory_dynamic.py](../../tools/muyu_memory_dynamic.py) 改用括号配平解析并剥离注释，完整提取全部 4 项板级保留区。
  2. [muyu-memory.py](../../tools/muyu-memory.py) 未完整校验 FDT 头部对齐、边界、`totalsize` 上限、`FDT_END` 闭合、`reg` 16 字节对齐、`uint64` 溢出，且未显式分类 `no-map` / `reusable` / `size`-only 动态节点。

### 与上游 `onepluspad-2pro-macos` 提交 `89751fa` 的对照

上游在 `89751fa`（`boot: keep only the memory map computed at boot`）中删除了构建期静态内存图，由启动固件与 `DarwinLoader` 在每次开机时直接解析 ABL 传入的实时 FDT，使单份产物通吃 12 GB / 16 GB 机型。必须严格区分**通用解析算法**与 **SM8750（`erhai`）专属细节**：

| 维度 | 通用算法（可复用） | `muyu` / SM8635 专属（须保留） | `erhai` / SM8750 专属（**禁止盲抄**） |
| --- | --- | --- | --- |
| FDT 解析 | v16/v17 头部校验、`/memreserve/`、单遍属性顺序无关遍历、`#address-cells == 2 && #size-cells == 2`、深度跟踪上限 `16`（总遍历深度 `256`） | 仅接受 ABL 运行态 FDT（必须含 `/ddr-regions` 与非空 `/memory`），拒绝预注入前的原厂静态 DTB | 任何硬编码 12 GB / 16 GB 容量假设 |
| 板级保留区 | 将板级 DTS `reserved-memory` 无条件并入 `retained`，防止精简 FDT 漏节点 | 由 [muyu.dts](../../boards/muyu/muyu.dts) 自动生成 `MuyuBoardReserved.h`（`gunyah-hyp`、`framebuffer`、`llcc-lpi`、`ramoops`） | `boards/erhai/erhai.dts` 的地址与 `ERHAI_RAMOOPS_*` 魔数 |
| `fd_map` `Ramoops` 行 | 校验 `DXE_Heap`、`SplitBoot` 拆分、`ABL_Boot`、`XNU_RAM` 及 DDR 区间零重叠 | [fw-stage-profile.py](../../tools/firmware/fw-stage-profile.py) 已将 `FD_Reserved`（`0xA7000000..0xA7100000`）标为 `Reserv, UNCACHED_UNBUFFERED_XN`；须**先检查是否已被完整覆盖，再决定是否追加** | 上游 `em_build_fd_plan()` 无条件追加 `Ramoops` 行（在 `muyu` 上会与 `FD_Reserved` 重叠，触发 SEC `ValidateMemoryMap` 失败） |
| Base `MemoryMapLib.c` 布局 | `other_usable` / `other_fixed` / `dxe_heap` / `split_boot` 分类接口 | `Kernel` `0xA8000000..0xC0000000`、`DXE_Heap` `0xC0000000..0xD3A00000`（见 [fw-stage-profile.py](../../tools/firmware/fw-stage-profile.py)） | `uefi-erhai.patch` 的基表地址及传感器/DSP/视频 carveout |

> [!NOTE]
> [Handoff.h](../../boot/darwin/Handoff.h)（`struct handoff` 偏移 `+0x30` 的 `const void *fdt`）与 [shim.c](../../boot/darwin/shim.c)（`handoff.fdt = fdt;`）已经向 UEFI 透传了实时 FDT 指针并有 `HANDOFF_HAS(h, fdt)` 保护，无需为动态内存表改动 `boot_a` shim ABI。

## 2. 通用动态内存表规则与分类策略

### 2.1 输入源与节点语义

1. **物理 DDR Bank（`/ddr-regions/region<N>`）**：
   - 属性名严格匹配 `region[0-9]+`，长度须 `>= 16` 字节，取前 16 字节作为大端 `<addr64 size64>`；其后厂商附加字节忽略。
   - 全部有效 bank 排序后不得重叠，总数 `1..16`。
2. **HLOS 授权区间（顶层 `device_type = "memory"` 且 `status` 缺省或为 `ok`/`okay`）**：
   - `reg` 长度必须为 16 的整数倍；跳过占位零长度元组 `(a, 0)`，但合并后 HLOS 授权集合不得为空。
   - **每个授权字节必须完全落在 `/ddr-regions` 物理 bank 内**（`subtract(hlos, banks) == []`）。
3. **保留区间（保守并集）**：
   - 合并 FDT `/memreserve/` 表、全部启用的 `/reserved-memory/` 静态 `reg` 子节点，以及 [muyu.dts](../../boards/muyu/muyu.dts) 的板级固定保留区。
   - `/reserved-memory/` 子节点按绑定属性严格分类：
     - `no-map`：硬性不可映射 carveout，**保留**。
     - `reusable`：原厂 Linux CMA / 可回收区；因 XNU 不运行 Linux CMA 协议，按保守策略**保留**（与现行 [muyu-memory.py](../../tools/muyu-memory.py) 及上游 `ErhaiMemoryFdt.c` 一致）。
     - 无 `no-map` 也无 `reusable` 的静态 `reg`（如 `splash_region`、`ramoops_region`）：**保留**。
     - **同时设置 `no-map` 与 `reusable`**：违反 devicetree 绑定规范，**硬拒绝**。
     - 仅有 `size` 无 `reg` 的动态分配节点：记录为 `reserved_dynamic`，不扣减物理地址区间。
     - `status` 非 `ok`/`okay`：忽略并计数。
     - 既无 `reg` 也无 `size` 的节点：默认记录为 `reserved_unknown`，在 `--reject-unknown-reserved` 严格模式下**硬拒绝**。

### 2.2 页对齐、低/高地址切分与不变量

- 保留区间向外按 `4 KiB` 页对齐取整：`[a & ~0xFFF, (b + 0xFFF) & ~0xFFF)`。例如真机常见的非页对齐日志区（如 `2 KiB`）会保守锁定其所在完整 `4 KiB` 页。
- 扣减保留区后的空闲区间向内按 `4 KiB` 页对齐收缩：`[(a + 0xFFF) & ~0xFFF, b & ~0xFFF)`。
- 按 `4 GiB`（`0x100000000`）切分为 `outside`（`<= 4 GiB`）与 `main`（`>= 4 GiB`）；**禁止**任何空闲区间跨越 `4 GiB` 边界。
- `main` 非空且 `main[0].start` 必须 `2 MiB` 对齐；`span = [main[0].start, main[-1].end)`，`excluded = span \ main`。
- 容量硬上限（对齐现有 XNU 与 `MemoryHandoff.inc` 契约）：`banks <= 16`、`main <= 64`、`excluded <= 64`、`outside <= 128`、`fd_rows <= 128`、`fdt_totalsize <= 16 MiB`。
- 终局不变量：任意板级固定保留区字节均不得出现在 `outside` 或 `main` 中；`plan_fd_map()` 输出的所有 DDR 行（`>= 0x80000000`）两两零重叠；`Ramoops` 必须被已有 `Fixed + uncached` 行完整覆盖或单独追加一次。

### 2.3 安全防御（Fail-Closed，拒绝猜测）

遇到以下任一异常时解析器与启动加载器必须直接返回失败并拒绝启动，**不得**回退到硬编码的 8 GB 或 12 GB 默认值：

- FDT magic 错误、`totalsize` 越界或超过 `16 MiB`、版本不兼容、头偏移未对齐（`off_dt_struct % 4 != 0`、`off_mem_rsvmap % 8 != 0`）。
- `/memreserve/` 缺终止符或含非零基址+零长度条目；结构块缺 `FDT_END`、节点不配平、字符串未 NUL 终止或越界、未知 token。
- 缺 `/`、`/ddr-regions`、`/reserved-memory` 或有效 `/memory`（如误传入未经过 ABL 修补的原厂静态 DTB）。
- `/` 或 `/reserved-memory` 的 `#address-cells != 2` 或 `#size-cells != 2`。
- `reg` 长度非 16 字节整数倍、`/ddr-regions/region<N>` 短于 16 字节、`uint64` 加法溢出。
- DDR bank 重叠、HLOS 授权超出 DDR bank、存在跨越 `4 GiB` 的空闲区间、`main` 为空或首地址未 `2 MiB` 对齐。
- 任一数组超出容量上限（`16 / 64 / 64 / 128`），或严格模式下检测到重叠静态 `/reserved-memory` / 未知子节点 / 非页对齐保留区。
- `/reserved-memory/*` 同时声明 `no-map` 与 `reusable`。
- `FD` 规划阶段 `DXE_Heap` 无低地址交集、`Ramoops` 与可缓存/可用行冲突、或出现任意 DDR 行重叠。

## 3. 未来 C 端接入契约（`boot/darwin/`）

建议在后续接入波次新增板级独立文件 `boot/darwin/MuyuMemoryFdt.{h,c}`（由 [muyu_memory_dynamic.py](../../tools/muyu_memory_dynamic.py) 的 `--render-board-header` 生成 `MuyuBoardReserved.h`），API 与上游 `ErhaiMemoryFdt` 对齐并补齐 `muyu` 的 `Ramoops` 去重契约：

- `mm_parse_fdt(const void *fdt, mm_size fdt_cap, const struct mm_range *board_reserved, mm_u32 board_reserved_count, struct mm_memory_layout *out)`：freestanding、零动态分配，与 [muyu_memory_dynamic.py](../../tools/muyu_memory_dynamic.py) 的 `extract_from_fdt()` 逐位一致；任何失败返回 `0`。
- `mm_build_fd_plan(const struct mm_memory_layout *layout, const struct mm_base_region *base_regions, mm_u32 base_count, mm_u64 ramoops_start, mm_u64 ramoops_end, struct mm_fd_plan *out)`：增加 `uncached` 标志检查，若 `FD_Reserved` 已完整覆盖 `[ramoops_start, ramoops_end)` 则不再追加重复 `Ramoops` 行；冲突或行超限返回 `0`。
- `DarwinLoader.c` 启动流：
  1. 检查 `HANDOFF_HAS(mHandoff, fdt) && mHandoff->fdt != NULL`，缺失立即拒启。
  2. 调用 `mm_parse_fdt()` 解析实时 FDT，合并 `kMuyuBoardReserved`。
  3. 仅当 ADT `/chosen` 占位属性存在时，原地/扩容写入 `dram-base`、`dram-size`、`darwinboot-dram-banks`、`darwinboot-memory-size`、`darwinboot-memory-excluded`、`darwinboot-memory-outside`（定长 `128 * 16` 字节），替代现有的编译期 `match_chosen()` 静态校验。**前置项**：[DarwinBundle.h](../../boot/darwin/DarwinBundle.h#L15) 的 `DARWIN_ADT_EXTRA_BYTES`（用于 [DarwinLoader.c](../../boot/darwin/DarwinLoader.c#L205) 计算 `tree_cap`）须从 **`256` 扩至 `4096`**（`256 -> 4096`），以容纳定长 `2048` 字节的 `darwinboot-memory-outside` 及其他动态 `/chosen` 属性扩容。
  4. `ExitBootServices()` 后继续复用 [MemoryHandoff.inc](../../boot/darwin/MemoryHandoff.inc#L82) 的 `finalize_outside()`（调用点 [DarwinLoader.c](../../boot/darwin/DarwinLoader.c#L353)）。**接线前置项**：当前实现在 [MemoryHandoff.inc](../../boot/darwin/MemoryHandoff.inc#L87-L88) 直接引用编译期全局 `OutsideEligible` 数组，须改为接收参数 `fdPlan.outside_eligible` 与 `fdPlan.eligible_count`。
- **双真机实时 FDT 确认项（2026-12-20，仅结构核实；动态解析尚未实机验证）**：
  - 8 GB 与 12 GB 实机 FDT 均确认：`ramoops_region` `0xa7000000`（`4 MiB` = `1 MiB pstore-console` + `3 MiB muyuPkg FD`）、`splash_region` `0xe3940000`（`43 MiB`）、`pmk8550@0/sdam@7100` 原厂子节点 `restart@48` / `wr_thermal-flag@58` / `alarm-log@76`。
  - 高地址不可分配空洞确认按 SKU 位移（具体区间见第 1 节）；12 GB 顶部 `1 MiB` `0xafff00000..0xb00000000` 保守保留。
- **已识别的后续审计项（暂未改动原文件）**：
  - [boards/muyu/muyu.dts](../../boards/muyu/muyu.dts#L26) 当前只声明 `ramoops@a7000000` 为 `0x100000`（`1 MiB`），而 [pins/firmware.lock.toml](../../pins/firmware.lock.toml) 与双真机实时 FDT 的 `ramoops_region` 均为 `0xA7000000..0xA7400000`（`4 MiB` = `1 MiB pstore-console` + `3 MiB muyuPkg FD`）。若未来遇到省略 `ramoops_region` 的精简 FDT，需核实是否应将板级 `ramoops` 声明扩至 `4 MiB`。
  - [VideoGeometry.h](../../drivers/soc/video/PianoVideo/VideoGeometry.h) 仍硬编码 `kMuyuTotalRamMiB = 12288u` / `kMuyuHlosUsableMiB = 11574u` 用于会话预算策略；动态内存接入后建议改为读取 `hw.memsize` 或 `darwinboot-dram-banks` 总容量，为 8 GB 机型自动收紧并发预算。
  - [VideoHw.h](../../drivers/soc/video/PianoVideo/VideoHw.h) 的保守 `kXnuDramEnd` 与 3 段高地址空洞目前覆盖了 8 GB 样本空洞，但 `kXnuDramEnd` 仍高于 8 GB 物理顶部 `4 GiB`；后续可考虑由 ADT 注入实际空洞列表以强化 Video SMMU 边界。

## 4. 兼容迁移路径与防误覆盖措施

1. **阶段 A（当前状态，零侵入）**：保留现有静态构建路径不变；使用独立原型 [muyu_memory_dynamic.py](../../tools/muyu_memory_dynamic.py) 的 `--check` 与 `--compare-json` 在构建前做只读预检，确认输入 FDT 为有效实时 `/sys/firmware/fdt` 且与目标机规格匹配。
2. **阶段 B（C 解析器 + ASan/UBSan 托管对拍）**：实现 `boot/darwin/MuyuMemoryFdt.{h,c}` 与 `MuyuBoardReserved.h` 生成流程，在主机端用纯合成 8 GB / 12 GB / 负例 FDT 与 [muyu_memory_dynamic.py](../../tools/muyu_memory_dynamic.py) 对拍至逐字段一致，并补充 `darwin_adt_set_chosen_property()` 单测。
3. **阶段 C（双轨切换与真机验证）**：在独立分支接入 `MemoryMapLib.c` 与 `DarwinLoader.c` 动态路径，分别在 **8 GB** 与 **12 GB** 真机上用**同一份** `muyu-esp.fd` + `BOOT.BIN` 启动验证（核验容量、空洞排除、视频/ADSP/ramoops 不冲突及冷重启回归）；通过前不移除静态构建选项。
4. **阶段 D（彻底根除“8 GB 覆盖 12 GB”事故）**：参照上游 `89751fa`，将 `tools/build`、`tools/boot/boot-stage-darwin.py`、`tools/boot/boot-build-kc.py` 从构建期 `--memory-map` 解耦，安装/打包阶段仅对实时 FDT 执行只读兼容性校验；同时不再要求用户把任何机型专属 `muyu-memory.json` 覆盖写入共享默认路径 `$MUYU_INPUTS/muyu-memory.json`。

## 5. 原型与测试使用说明

运行纯合成主机 oracle 测试（零外部依赖，不读取任何真机文件）：

```bash
python3 -B tests/boot/muyu_memory_oracle.py
```

对本机导出的实时 FDT 执行**只读**校验或与既有 JSON 对拍（不修改任何输入文件）：

```bash
python3 -B tools/muyu_memory_dynamic.py --fdt /path/to/live-fdt.dtb --check
python3 -B tools/muyu_memory_dynamic.py --fdt /path/to/live-fdt.dtb --compare-json /path/to/muyu-memory.json
```

> [!CAUTION]
> 请勿将真实设备的 `/sys/firmware/fdt`、`muyu-memory.json`、序列号、独特芯片 ID、MAC 或厂商私有转储提交到本仓库或测试 fixture。
