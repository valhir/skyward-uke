<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 上游缺失关键补丁与调度/排空深度审计（O1-E）

> **审计范围与状态声明**：本文基于 **2026-12-20** 的**纯离线静态审计**编写，对照本仓 `kernel/patches/xnu-12377.121.6/`、`drivers/soc/thermal/`、`userland/native-metal-v2/`、离线 `xnu` 源码树（`ac9718fb`）及已归档的脱敏实测日志；**未执行**任何 `adb`/`fastboot`/`ssh`、**未修改**任何分区/镜像/`scratch-data-nmv2-115g.img`、**未构建**或刷写任何新内核/用户态包。文中全部建议方案均标注离线验证状态，未实机复核前不得视为已通过。
>
> **上游参考基线**（复用离线克隆/补丁快照，未引入任何专有二进制或设备身份信息）：
> - `onepluspad-2pro-macos` (`erhai`) `v0.13.1`（`9cf8c02`）
> - `UniXNU` `ffab0a3`（`macos-swapin-io-priority.patch`）
> - `NativeMetal` 本地基准 `9ab2d5a` + 本仓 `0001..0008`（另对照离线 `PR #84` 独立草案）

---

## 0. 核心结论与优先级矩阵（P0 / P1 / P2）

| 优先级 | 事项 | 建议动作 | 关键依据 |
| --- | --- | --- | --- |
| **P0** | **`nm_v2_ws_drain_pending_submits()` 水线收窄（草案）** | **立即立项为 `0009`（排在 `PR #84` 零 ABI 草案之后）** | 窗口 C 实测 `WS-Metal fin=173/157828`（均 `~912 us`/次）对比 `SubmitManifestFlex dispatch mean=39 us`，主瓶颈在用户态 `fin`/`enc` 与全队列排空尾延迟，内核锁非主瓶颈 |
| **P0** | **先放宽/实验 `MuyuThermal` CPU 档位（低风险对照）** | **先于 `sched_perfcontrol` v5 执行** | 实测 `dom0/1/2` 在 Battery/Unknown 下被 `limitTargets={95,70,60}` 锁死在 `1478/2074/2150` MHz（`req=1478/2074/1901`，`srb=0x1` 抬升 `dom2`）；AC 下 `80/70/72` 仍距 `2803/3014` MHz 留有 `+18.7%/+30.8%` 余量；直接拖慢 `WindowServer` 单线程 `CGXRunOneEventPass` |
| **P1** | **`vm-scale-compressor-free-reserved-limit-4k-parity.patch`** | **立即移植（独立低风险）** | 本仓已有 `vm-scale-4-KiB-*`（4x 缩放 `RESERVED/MIN/TARGET`）但遗漏 `COMPRESSOR_FREE_RESERVED_LIMIT`（仍 `128` 页 = `512 KiB`，非 `512` 页 = `2 MiB`）；补齐 4 KiB 字节对等，零依赖冲突 |
| **P1** | **`config-adopt-macos-vm-options-and-encrypted-swap.patch` + `vm-restore-macos-swap-budget-and-kva-bounded-compressor.patch`** | **成对立即移植（须联合回归）** | 消除 `CONFIG_JETSAM`/`CONFIG_FREEZE` 残留与明文 swap；本仓 `-DXNU_VM_GUEST=0`（`ZONE_MAP_VA_SIZE=24 GiB`）使 `vm_compressor_fit_kva()` 的运行时 50/50 KVA 裁剪在 12 GB 4 KiB 下尤为关键；**不可只移其中一笔** |
| **P1** | **`persona-serve-pidinfo-by-audit-token.patch`** | **立即移植（兼容 `26C5035r` 与 `26C62`）** | 当前底本 `26C5035r` 的 `libsystem_containermanager` 已在调用 `__persona(10, ...)`；仅约 40 行新增逻辑，复用现存 `proc_find_audit_token()`，消除 `secinitd` 高频 `ENOSYS` |
| **P1** | **`macos-swapin-io-priority.patch`（`UniXNU@ffab0a3`）** | **随 VM/swap 成对评估后移植（可先开关控）** | 本仓未覆盖；兼容 `native-ufs-root=1`，直接调用现有 `set_thread_iotier_override()`，仅 ~30 行；需核查返回用户态清除 `iotier_override` 路径与 `DEVELOPMENT \|\| DEBUG` 条件宏 |
| **P2** | **`MuyuThermal` 接入 `erhai` `sched_perfcontrol` v5** | **待 CPU 放宽实验与 120 fps 稳定后再评估** | XNU 树已具备 `sched_perfcontrol_register_callbacks`（v5），无需额外内核补丁，但需重写 EPSS 3 域 + `srb=0x1` 快速切换锁模型（区别于 `erhai` 2 域 SCMI FastChannel） |
| **P2** | **`codesign-pass-exec-and-the-caller-in-launch-constraint-data.patch`** | **迁往 `26C62` 前置必备（当前 `26C5035r` 可选预留）** | 对 `26C5035r` AMFI 无害但非必需；迁 `26C62` 时缺失该 3 个导出符号会导致 AMFI 无法链接 |
| **P2** | **`bsd-mount-the-Preboot-volume-before-launchd-instead-of-a-Sys.patch`** | **暂不单独移植；随 `26C62` + `Preboot` 布局切换协同重构** | 与本仓 `tools/build-support/kernel.py`（`XNU_OWNER_UNION_SYSTEMOS=1`、`XNU_OWNER_CACHE_STARTUP=1`）、`boards/muyu/board.toml`（缺 `owner-preboot-uuid`/`boot-uuid`）及 `local/muyu-deep-audit-fixes.patch` 存在直接语义与源码冲突 |

---

## 1. VM / Swap 4 笔上游补丁审计

### 1.1 总对照表

| 补丁 | 上游来源 / 提交 | 目标文件 | 本仓等价覆盖 | 4 KiB vs 16 KiB 适用性 | 建议 |
| --- | --- | --- | --- | --- | --- |
| `config-adopt-macos-vm-options-and-encrypted-swap.patch` | `onepluspad-2pro-macos` `129356f`（`kernel/patches/xnu-12377.121.6/local/`） | `config/MASTER.arm64.bcm2837`, `osfmk/vm/vm_compressor.c` | **未覆盖**（仍沿用 iOS `VM_BASE`） | 两者皆适用（OS 策略，与页大小无关） | **立即移植**（与 `vm-restore` 成对） |
| `vm-restore-macos-swap-budget-and-kva-bounded-compressor.patch` | `onepluspad-2pro-macos` `25bd370` + `39b76e8`（`kernel/patches/xnu-12377.121.6/local/`） | `osfmk/vm/{vm_compressor.c,vm_compressor_backing_store.c,vm_compressor_kva_policy.h,vm_compressor_xnu.h,vm_kern.c}` | **未覆盖**（`VM_MAX_SWAP_FILE_NUM` 仍被 `droidvm/0006` 压至 `5`） | **4 KiB 更紧迫**（运行时按 `avail_va/2` 裁剪；16 KiB/大 VA 下自然放行） | **立即移植**（强依赖 `config-adopt`） |
| `vm-scale-compressor-free-reserved-limit-4k-parity.patch` | `onepluspad-2pro-macos` `62ecd36`（`kernel/patches/xnu-12377.121.6/local/`） | `osfmk/vm/vm_compressor_xnu.h` | **部分覆盖/遗漏**（本仓已补 `vm_pageout.c` 4x，未补此宏） | **4 KiB 专属修复**（`PAGE_SHIFT == 12 ? 512 : 128`，16 KiB 自动取 `128`） | **立即移植** |
| `macos-swapin-io-priority.patch` | `UniXNU` `ffab0a3`（`profiles/os/macos-27.3-26C5035r/patches/xnu-12377/`） | `osfmk/vm/vm_compressor.c`, `bsd/vm/vm_unix.c` | **未覆盖**（零命中） | 两者皆适用（I/O 调度策略） | **按需/随 swap 回归移植**（先配合 `vm-swapin-io` 对比测试） |

### 1.2 逐项深度核对

#### (1) `config-adopt-macos-vm-options-and-encrypted-swap.patch`
- **上游来源**：`onepluspad-2pro-macos@129356f`，路径 `kernel/patches/xnu-12377.121.6/local/config-adopt-macos-vm-options-and-encrypted-swap.patch`。
- **解决的真实问题**：
  - `MASTER.arm64.bcm2837` 源自 `MASTER.arm64.iPhoneOS`，保留了 iOS `VM_BASE`（`vps_dynamic_prio`、`jetsam`、`freeze`、`phantom_cache`、`config_secluded_memory`、`config_cs_validation_bitmap`、`config_map_ranges`），且缺失 `encrypted_swap`。
  - 在 `vm_compressor=4` 启用桌面 swap 后导致三项失配：① `ENCRYPTED_SWAP` 未编入，`swapfile*` 以明文落盘而 `macx_swapinfo()` 仍上报 `(encrypted)`（且 `CONFIG_FREEZE` 下使用无 SEP 支持的 `PROTECTION_CLASS_C`）；② `CONFIG_JETSAM` 保留 ~170 条 iOS 杀进程/压内存路径，可用 swap 时仍会误杀且 `vm_compressor_low_on_space()` 清空 `should_swap`；③ `CONFIG_FREEZE` 把 `vm_swap_get_max_configured_space()` 叠加到 `compressor_pool_size`，迫使 `VM_MAX_SWAP_FILE_NUM` 降至 `5`。
  - 改为直接采用 `MASTER.arm64.MacOSX` 的 `VM_BASE`：`[ vm_pressure_events memorystatus config_code_decryption encrypted_swap config_deferred_reclaim VM_EXTRA ]`（`encrypted_swap` 使用 corecrypto AES-XTS 每启动临时 256-bit 密钥，无 SEP 依赖），并用 `#if CONFIG_JETSAM` 包裹 `droidvm/0003` 添加的 `compressor_is_thrashing = false` 占位变量防 `-Wunused-variable`。
- **本仓覆盖与冲突核对**：
  - 核查 `kernel/patches/xnu-12377.121.6/local/config-strip-DEVELOPMENT-sanitizer-and-debug-tracking-overhe.patch`：该补丁仅删去 `VM_DEV` 中的 `ubsan_minimal`，未改动 `VM_BASE`（仍为 iOS 版本）。
  - 核查 `local/config-take-the-code-signing-and-security-options-of-MacOSX.patch`：仅对齐代码签名与安全选项，未迁移 `VM_BASE`。
  - 核查 `droidvm/0003-macOS-target-fixes-use-KDK-headers-instead-of-stubs.patch`（`L1287`）：已存在 `bool compressor_is_thrashing = false;`，与本补丁 hunk 精确对齐。
  - **上下文兼容性**：`config-adopt` 的 diff 上下文已是去除 `ubsan_minimal` 后的 `VM_DEV`，顺序位于 `config-strip-DEVELOPMENT-*` 之后即可干净套用。
- **风险与前置检查**：关闭 `CONFIG_JETSAM` / `CONFIG_FREEZE` 后须在构建期确认全仓自定义/移植补丁（含 `muyu-wave*`）无未保护的 jetsam/freeze 符号引用，并在 12 GB + 8 GB 下验证 `vm_swap_encrypt()`/`corecrypto` 吞吐及 `memorystatus` 行为。
- **建议**：**立即移植**（必须与 `vm-restore` 绑定同一波内核回归）。

#### (2) `vm-restore-macos-swap-budget-and-kva-bounded-compressor.patch`
- **上游来源**：`onepluspad-2pro-macos@25bd370`（并由 `39b76e8` 移除仅 jetsam 可达的 compressor re-fit），路径 `kernel/patches/xnu-12377.121.6/local/vm-restore-macos-swap-budget-and-kva-bounded-compressor.patch`。
- **解决的真实问题**：
  - 恢复 macOS 默认 `VM_MAX_SWAP_FILE_NUM = 100`（解除 `droidvm/0006` 强制的 `5` = 5 GiB swap 硬上限），并清理 macOS 分支下不再使用的 `VM_*_SWAP_FILE_SWAP_ENABLED_NUM` / `VM_SWAP_MIN_VOLUME_CAPACITY` 占位宏（源自 `droidvm/0003` `L1300-L1302`）。
  - 新增纯 C 策略头 `osfmk/vm/vm_compressor_kva_policy.h`（可主机单测）与 `vm_compressor_fit_kva(avail_va)`，在 `osfmk/vm/vm_kern.c` 的 `kmem_add_extra_claims()` 内按**实际剩余内核 VA**（`free_size - other_claims`）执行 **50/50 预算切分**（`compressor_size <= avail_va / 2`），确保 `kmem_ptr`/`kmem_data` 至少保留一半剩余 KVA；若显式传入 `vm_compression_limit` 启动参数则优先遵从。
- **本仓覆盖与关键放大因素**：
  - 核查 `kernel/patches/xnu-12377.121.6/droidvm/0006-bring-up-diagnostics-kalloc-empty-view-guard-macOS-t.patch`（`L400`）：本仓仍将 `VM_MAX_SWAP_FILE_NUM` 限制为 `5`。
  - **关键发现**：本仓 [tools/build-support/kernel.py](../../tools/build-support/kernel.py#L203) 编译参数为 **`-DXNU_VM_GUEST=0`**，因此 `veil/0052-vm-guest-zone-va-12g.patch`（仅 `#elif XNU_VM_GUEST` 时将 `ZONE_MAP_VA_SIZE` 从 `24 GiB` 降至 `12 GiB`）在本仓原生构建中**不生效**！12 GB 物理 RAM 的原生启动下 `ZONE_MAP_VA_SIZE` 仍占用 `24 GiB`，剩余 KVA 比 VM guest 更紧张——因此 `vm_compressor_fit_kva()` 对本仓 **4 KiB 12 GB** 布局尤为重要。
  - **4 KiB vs 16 KiB**：若未来迁至 16 KiB（`ARM_LARGE_MEMORY` 或更大 VA 窗口），当默认 `compressor_size <= avail_va / 2` 时函数原样返回、零副作用。
- **依赖与冲突点**：
  - **强依赖** `config-adopt-macos-vm-options-and-encrypted-swap.patch`（必须先置 `CONFIG_FREEZE=0` 与 `CONFIG_JETSAM=0`，否则 `VM_MAX_SWAP_FILE_NUM=100` 会再次撑爆 `compressor_map` VA）。
  - 补丁 `vm_compressor.c` 上下文依赖 `config-adopt` 修改后的同一文件版本（先 `config-adopt`、后 `vm-restore`）。
  - 须确认 `vm_compressor_kva_policy.h` 在 `collection.py` / XNU 构建依赖扫描下无需额外清单项。
- **建议**：**立即移植**（紧随 `config-adopt`，置于 `series` 中 `host-vm-stats-newer-revision.patch` 之后）。

#### (3) `vm-scale-compressor-free-reserved-limit-4k-parity.patch`
- **上游来源**：`onepluspad-2pro-macos@62ecd36`，路径 `kernel/patches/xnu-12377.121.6/local/vm-scale-compressor-free-reserved-limit-4k-parity.patch`。
- **解决的真实问题**：
  - 本仓 [vm-scale-4-KiB-macOS-free-page-reserve-limits-to-16-KiB-pari.patch](../../kernel/patches/xnu-12377.121.6/local/vm-scale-4-KiB-macOS-free-page-reserve-limits-to-16-KiB-pari.patch) 已将 `VM_PAGE_FREE_{RESERVED,MIN,TARGET}_LIMIT` 按 4x 缩放，但遗漏了 `osfmk/vm/vm_compressor_xnu.h:446` 的 `COMPRESSOR_FREE_RESERVED_LIMIT`（仍为 `128` 页）。
  - 4 KiB 页下 `128` 页仅 `512 KiB`（仅约 1 批 8 并发 64 KiB swapout），远低于 16 KiB Apple Silicon 的 `128 * 16 KiB = 2 MiB`。按 `(PAGE_SHIFT == 12) ? 512 : 128` 缩放后，恢复 `2 MiB` pageout 唤醒阈值、`4 MiB` swapout 裕度及 `(4*1700)+512 = 7312` 页（`28.56 MiB`）上限字节对等（上游 8 核实测 `kern.vm_page_free_reserved` 从 `904` 页/`3.53 MiB` 升至 `2565` 页/`10.02 MiB`）。
- **本仓覆盖与冲突核对**：
  - 经核查离线 `xnu` 树 `osfmk/vm/vm_compressor_xnu.h:443-447`，`COMPRESSOR_FREE_RESERVED_LIMIT` 确仍为 `128`。
  - 全仓补丁无冲突；仅改 3 行，独立于 `config-adopt`（`#elif defined(__arm64__)`），且切到 16 KiB 时自动退回 `128`。
- **建议**：**立即移植**（最小、最安全的一笔 VM 补丁）。

#### (4) `macos-swapin-io-priority.patch`
- **上游来源**：`UniXNU@ffab0a3`（提交说明：`fix(vm): enable swap-in I/O tier boost for native-ufs-root=1`），路径 `profiles/os/macos-27.3-26C5035r/patches/xnu-12377/macos-swapin-io-priority.patch`。
- **解决的真实问题**：
  - 用户态线程缺页触发按需 swap-in（`vm_compressor.c:4861` `vm_swap_get()`）时，低 I/O tier（如后台/限流线程）可能把持 `c_seg` busy 位并拖慢前台唤醒。补丁在 `current_task() != kernel_task` 时临时授予 `THROTTLE_LEVEL_TIER0`（`set_thread_iotier_override()`），并暴露 `vm.swapin_iotier_boost` 与 `vm.swapin_iotier_grants` 计数。
  - `ffab0a3` 修复使其同时识别 `native-apfs-root=1` 与 `native-ufs-root=1`（支持显式 `vm-swapin-io=0/1` 覆盖）。
- **本仓覆盖与依赖核对**：
  - 本仓 `kernel/patches/` 中**零覆盖**（无 `vm_swapin_iotier`）。
  - 离线 `xnu` 树确认 `set_thread_iotier_override()` 存在于 `osfmk/kern/thread_policy.c:2538` 与 `osfmk/kern/policy_internal.h:317`，`thread->iotier_override` 注释标明 `cleared on ret to user`。
  - **潜在编译/上下文风险**：
    1. `bsd/vm/vm_unix.c:694-706` 处于 `#if COMPRESSOR_PAGEOUT_CHEADS_MAX_COUNT > 1` 块内，且 `SYSCTL_SCALABLE_COUNTER` 写在 `#if DEVELOPMENT || DEBUG` **之外**；需确认 release 配置与本仓 `vm_unix.c` 补丁上下文一致，以及 `vm_compressor.c` 是否已包含 `<kern/policy_internal.h>` / `THROTTLE_LEVEL_TIER0` 声明与 `scalable_counter` 宏。
    2. 需确认本仓 `native-ufs-root=1` 下的 `ast` / syscall 返回边界确实执行 `iotier_override` 清零，避免优先级永久泄漏（补丁注释依赖“next user abort or syscall clears this operation-scoped grant”）。
- **4 KiB vs 16 KiB**：均适用（仅涉及 I/O 调度层级）。
- **建议**：**随 `config-adopt` + `vm-restore` 稳定后移植**（默认可用 `vm-swapin-io=0/1` 做 A/B 对比，关注 `vm.swapin_iotier_grants` 与 UFS 排队延迟）。

---

## 2. `26C62` 迁移 3 笔上游补丁审计

> 注：本仓当前锁存底本仍为 `26C5035r`（见 [docs/PRODUCTIZATION-PLAN.md](../plans/PRODUCTIZATION-PLAN.md#L171-L243)），本地无 `26C62` IPSW / `mac17j` / KDK。

### 2.1 总对照表

| 补丁 | 上游提交 | 对当前 `26C5035r` 影响 | 迁至 `26C62` 必要性 | 与 `Project Overlay` / `macos_data` 关系 | 建议 |
| --- | --- | --- | --- | --- | --- |
| `codesign-pass-exec-and-the-caller-in-launch-constraint-data.patch` | `onepluspad-2pro-macos` `1fc9d07` | 兼容但**非必需**（新增 3 个导出 getter 与 `struct launch_constraint_data` 尾字段，`26C5035r` AMFI 不读取） | **硬前置必备**（否则 `26C62` AMFI 因缺 3 个符号无法链接） | 无直接耦合；仅影响 exec/spawn 启动约束判定 | **迁 `26C62` 时移植**（或提前预留但须验证 ABI 无副作用） |
| `bsd-mount-the-Preboot-volume-before-launchd-instead-of-a-Sys.patch` | `onepluspad-2pro-macos` `cf3b9c2` | **直接破坏现行构建链**（移除 `SystemOS` union 与 `XNU_OWNER_CACHE_STARTUP` 逻辑，改读 `/chosen/owner-preboot-uuid`） | **高度相关但需配套重构**（取决于 `26C62` 是否仍维持 `SystemOS` union 或切至 Apple 原生 `Preboot/Cryptexes/OS` 盘布局） | 影响根目录/共享缓存来源与关机卸载顺序；不改变 `macos_data` 种子格式，但会牵动 `native_project_prepare()` 的上下文与注释 | **暂不移植；随 `Preboot` 卷架构切换 + `26C62` 迁移协同重构** |
| `persona-serve-pidinfo-by-audit-token.patch` | `onepluspad-2pro-macos` `7e14606` | **直接修复现行问题**（`26C5035r` `libsystem_containermanager` 已调用 `__persona(10, ...)`） | 同样适用（保留完整 syscall 语义） | 无耦合（纯进程/容器查询 syscall，减少 `secinitd` 错误日志噪音） | **立即移植** |

### 2.2 逐项深度核对

#### (1) `codesign-pass-exec-and-the-caller-in-launch-constraint-data.patch`
- **上游来源**：`onepluspad-2pro-macos@1fc9d07`，改动 `bsd/kern/kern_cs.c`、`bsd/kern/kern_exec.c`、`bsd/sys/codesign.h`、`bsd/sys/imgact.h`、`config/Private.exports`、`osfmk/kern/cs_blobs.h`、`security/mac_process.c`。
- **关键机制**：新增 3 个字段（`is_exec`、`caller_is_platform_binary`、`caller_is_xpc_launcher`）和 3 个 Private.exports 符号（`_launch_constraint_data_get_is_exec`、`_launch_constraint_data_get_caller_is_platform_binary`、`_launch_constraint_data_get_caller_is_xpc_launcher`）。在 `exec_activate_image()` 替换镜像前采样 `current_proc()` 是否为平台二进制及是否为 `com.apple.xpc.proxy` / PID 1 `com.apple.xpc.launchd`。
- **对 `26C5035r` 影响**：本仓补丁无直接冲突（仅需核对 `droidvm/0040` 与 `droidvm/0002` 对 `security/mac_process.c` 的改动无上下文漂移）。`26C5035r` AMFI 不引用这 3 个新符号，但增大 `struct launch_constraint_data`（1→4 字节）和 `struct image_params`（尾部追加 2 字节）；需确认无第三方 kext 依赖固定 `sizeof(struct launch_constraint_data)`。
- **迁至 `26C62` 必要条件与风险**：
  - 必需与 `26C62` `mac17j` 同步启用，否则内核集合链接阶段 AMFI 未定义符号直接失败。
  - **行为风险**：`26C62` AMFI 会对“非平台二进制、非 launchd/xpcproxy 发起的 exec”不信任父进程——若未来 Project Overlay 或用户态启动器通过非平台 helper 链式 `exec`，需确保 launch constraint 与 trustcache/平台标志符合预期。
- **与 `Project Overlay` / `macos_data` 关系**：无直接卷格式耦合；但 Project Overlay 中自编辅助工具（如 `project-links.sh` 调用链）若触发跨二进制 `exec` 且未正确签名/入 trustcache，在 `26C62` 更严格的约束检查下更容易暴露问题。

#### (2) `bsd-mount-the-Preboot-volume-before-launchd-instead-of-a-Sys.patch`
- **上游来源**：`onepluspad-2pro-macos@cf3b9c2`（917 行大补丁），改动 `kern_exec.c`、`kern_exit.c`、`sys_generic.c`、`kpi_vfs.c`、`vfs_attrlist.c`、`vfs_lookup.c`、`vfs_subr.c`、`vfs_syscalls.c`、`vfs_vnops.c`、`vm_unix.c`、`link_compat.c`。
- **对 `26C5035r` 的直接影响与冲突**：
  1. **构建宏冲突**：本仓 [tools/build-support/kernel.py](../../tools/build-support/kernel.py#L203-L205) 明确硬编码 `-DXNU_OWNER_UNION_SYSTEMOS=1` 与 `-DXNU_OWNER_CACHE_STARTUP=1`；本补丁彻底删除 `XNU_OWNER_UNION_SYSTEMOS` / `XNU_OWNER_CACHE_STARTUP` 分支、`union-hide-lower`、`k27-root-union-visible`、`virt_union_top()`、`virt_union_visflags()`、`virt_preboot_hidden()`、`vnode_rele_dead_past_zero` 及 `native_owner_shared_cache_carrier()`。
  2. **ADT / Board 合同缺失**：本仓 [boards/muyu/board.toml](../../boards/muyu/board.toml#L25) 仅提供 `owner-systemos-uuid`，**没有**补丁所必需的 `/chosen/owner-preboot-uuid` 与 `/chosen/boot-uuid`（上游说明缺失 `boot-uuid` 会让 launchd 的 `libignition` 直接中止！）。
  3. **源码硬冲突**：本仓 [muyu-deep-audit-fixes.patch](../../kernel/patches/xnu-12377.121.6/local/muyu-deep-audit-fixes.patch#L21-L113) 修改了 `bsd/kern/kern_exec.c` 的 `native_owner_systemos_volume_uuid()`（添加原子初始化保护）与 `bsd/vfs/vfs_lookup.c` 的 `lookup_handle_found_vnode()`；本补丁将前者重命名为 `native_owner_preboot_volume_uuid()`，并重写了 `vfs_lookup.c` 注释与分支，**直接产生 merge conflict**。
  4. **本仓现行 `series` 位置差异**：`muyu-deep-audit-fixes.patch` 在本仓位于 `series` 第 159 行（末尾），而 `erhai` 将 `bsd-mount-the-Preboot-*` 放在第 135 行（紧跟 `vfs-keep-the-SystemOS-and-Data-mounts-until-shutdown.patch`）。
- **迁至 `26C62` 必要条件与风险**：
  - 须同时切换镜像组装流程（从 `root.img + systemos.img` union 切到 Apple 原生 `System` + 含 `Cryptexes/OS/System/Library/dyld` 的 `Preboot` 卷）、更新 [boards/muyu/board.toml](../../boards/muyu/board.toml) 与 [tools/boot/boot-build-kc.py](../../tools/boot/boot-build-kc.py) 注入 `owner-preboot-uuid` 与 `boot-uuid`（并像 `erhai@80dec56` 一样从构建期 `disk.json` 读取 `root-match` UUID，避免新 build 找不到根卷）、移除 `kernel.py` 的旧宏、并将 `muyu-deep-audit-fixes.patch` 中的原子初始化保护迁入 `native_owner_preboot_volume_uuid()`。
  - **收益**：彻底摆脱脆弱的 `/` union 伪装与 `no-ignition` 全局标记，与 Apple `dyld`/`libignition`/Sandbox 原生契约对齐；`vfs-keep-the-SystemOS-and-Data-mounts-until-shutdown.patch` 的 `vfs_setmntsystem()` 已在补丁内平移至 `Preboot` 与 `Data` 卷，避免重启时 `SIGBUS` / `initproc exited`。
  - **附带 `stdio-log=NAME`**：若仅需诊断 `apfs_boot_util` 等早期进程 stdout/stderr，可单独摘出 `sys_generic.c` 的 ~50 行小函数，无需提前捆绑 `Preboot` 大重构。
- **与 `Project Overlay` / `macos_data` 关系**：
  - 本仓 [exec-mount-the-boot-bundle-s-project-image-over-its-own-dire.patch](../../kernel/patches/xnu-12377.121.6/local/exec-mount-the-boot-bundle-s-project-image-over-its-own-dire.patch) 仅将 `project-image` 挂在 `Data/private/var/db/project-image`，并分别对 `System/*`（read-only union）与 Data 子目录（read-only bindfs 覆盖）创建视图；**不依赖** `/` 上的 `SystemOS` union。本补丁保留了 `vfs_lookup.c` 中给 `native_project_view` / `native_staged_apps_prepare` 使用的 union 查找修复。
  - **不改变** `macos_data`（`data-persist=2`）的 `SHNGSEED2` 种子格式；但切换至 `Preboot` 会改变 `macos_root` 分区镜像结构与 `root_match_volume_uuid`，需同步重刷/重建系统卷并核查 `firmlinks` 与 `/System/Volumes/Preboot` 挂载点。

#### (3) `persona-serve-pidinfo-by-audit-token.patch`
- **上游来源**：`onepluspad-2pro-macos@7e14606`，改动 `bsd/kern/sys_persona.c`、`bsd/sys/persona.h`。
- **解决的真实问题**：`26C5035r` 的 `libsystem_containermanager` 调用 `kpersona_pidinfo_audit_token()` → `__persona(10, 0, info, token, &8, NULL)`；开源 XNU 仅处理 op `1..9`，导致 `secinitd` 高频输出 `Unable to obtain persona info for pid N: [78: Function not implemented]`（上游实测 25 分钟约 300 次）。
- **本仓覆盖与兼容性**：本仓 `kernel/patches/` 零改动 `sys_persona.c`/`persona.h`；离线 `xnu` 树已确认 `proc_find_audit_token()` 存在（`bsd/kern/kern_proc.c:526`、`bsd/sys/proc.h:294`），检查 PID version 防止 PID 复用，权限限定为 root 或进程自身，与 `PERSONA_OP_PIDINFO` 完全一致。
- **与 `Project Overlay` / `macos_data` 关系**：无直接依赖；仅改善 `secinitd`/容器管理器的运行时合规性与日志信噪比，同时适用于 `26C5035r` 与 `26C62`。
- **建议**：**立即移植**（低风险、直接收益）。

---

## 3. `MuyuThermal` `EPSS` 静态限频 vs `erhai` `sched_perfcontrol` v5 调度对接

### 3.1 `muyu` 现行限频链与实测证据核实

核对 [MuyuThermal.cpp](../../drivers/soc/thermal/MuyuThermal.cpp)、[Governor.h](../../drivers/soc/thermal/Governor.h)、[MuyuThermalGuard.h](../../drivers/soc/thermal/MuyuThermalGuard.h) 与脱敏日志（`ctrlC1-cpuonly` 及 `20261219T030751Z..040503Z`）：

1. **SM8635 实机 EPSS VLUT（由 `MuyuCpuFreq(dom*-vlut)` 日志逐项核实）**：
   - **dom0 (`E-A520`, CPU 0..2, `0x17d91000`, `lut=15`, max=`2016 MHz`)**：
     `0:365 MHz (0x218)` / `2:595` / `5:1018` / `8:1344 (0x2a4=676 mV)` / `9:1478 (0x2c0=704 mV)` / `10:1594 (0x320=800 mV, +96 mV 悬崖)` / `14:2016 (0x32c=812 mV)`。
   - **dom1 (`P-A720`, CPU 3..6, `0x17d92000`, `lut=20`, max=`2803 MHz`, `srb=0x1`)**：
     `0:480` / `1:634` / `5:1190` / `10:1709 (0x320=800 mV)` / `11:1824` / `12:1920` / `13:2074 (0x320=800 mV)` / `14:2189 (0x33c=828 mV)` / `15:2362 (0x348/0x34c≈840-844 mV)` / `19:2803 (0x3e8=1000 mV)`。
   - **dom2 (`Prime-X4`, CPU 7, `0x17d93000`, `lut=18`, max=`3014 MHz`, `srb=0x1`)**：
     `0:480` / `1:634` / `5:1210` / `7:1459` / `9:1766` / `10:1901` / `11:2150` / `12:2304 (0x324=804 mV)` / `13:2458 (0x33c=828 mV)` / `17:3014 (0x410=1040 mV)`。

2. **`live_MHz=1478/2074/2150` vs `request_MHz=1478/2074/1901` 的精确根因**：
   - 在 `muyu-cpufreq=80 / mid=70 / prime=72 / idle=15` 下，正常桌面温度 `40–55 °C` 远低于 `SmoothThermalState` 起限点 `85 °C`（`band=0`），**限频 100% 来自静态策略上限，而非热节流**。
   - **场景 A（`Profile::Battery` 或 `Profile::Unknown`，如电池供电或 `AppleSmartBattery` 遥测未就绪）**：
     [Governor.h:48-60](../../drivers/soc/thermal/Governor.h#L48-L60) `limitTargets()` 将目标强制钳制为 **`{95, 70, 60}`** → `dom=65/70/60`（`dom0` 另受 `kDom0InteractiveMaxPct=65` 限制）：
     - `dom0`: `targetLutIndex(15, 65) = 9` → **`1478 MHz`**（仅达 max `2016 MHz` 的 **73.3%**）；
     - `dom1`: `targetLutIndex(20, 70) = 13` → **`2074 MHz`**（仅达 max `2803 MHz` 的 **74.0%**，APC1 轨 `800 mV`）；
     - `dom2`: `targetLutIndex(18, 60) = 10` → **`req=1901 MHz`**；因 `dom1` 与 `dom2` 共享 APC1 且 `srb=0x1`（日志实证 `ctrlC1-cpuonly:558-559`：`dbg=0x31410b70`），共享轨电压将 `dom2` 硬件抬升到 `idx 11` = **`live=2150 MHz`**（仅达 max `3014 MHz` 的 **71.3%**，闲置 **`+864 MHz` / `+40.2%`** 算力余量！）。
   - **场景 B（`Profile::AC`，且无 `muyu-thermal-performance=1`）**：
     `limitTargets()` 为 `{95, 85, 80}` → `dom=65/80/72`：
     - `dom0`: `1478 MHz`（`idx=9`，仍被 `kDom0InteractiveMaxPct=65` 锁定）；
     - `dom1`: `targetLutIndex(20, 80) = 15` → **`2362 MHz`**（距 `2803 MHz` 差 **`+441 MHz` / `+18.7%`**）；
     - `dom2`: `targetLutIndex(18, 72) = 12` → **`req=2304 MHz`**（距 `3014 MHz` 差 **`+710 MHz` / `+30.8%`**；在 `wifi-boot87-88-diag` 见 `live=2458 MHz` 同样系 `srb=0x1` 抬升至 `0x33c`/`idx 13`）。
   - **补充观测（需与 `srb` 区分）**：在 `20261219` 部分 30 s 日志（`dpu-plan-diag:1766`、`dpu-plan-v2-diag:1773`、`wifi-trace-diag:1770`）亦见 `idx 12->12 live 2150MHz->2150MHz (req=2304MHz)`（`dbg=0x33c10d80`），以及 `dpu-nolossless-diag:1765` 见 `1094MHz->1094MHz`。无同轮 `busy_valid=1` 与 `clamp_episodes` 之前，**不得**将其直接定性为固件 LMh/DCVSH 钳位，更可能是 `step down` 切频过渡或空闲瞬态。
   - **对拖窗 `WindowServer` 的直接影响**：窗口 A/B 实测 `173/241`（`71.8%`）丢失 VSync 归因于 `late_arrival_before_flpreq`，其中 `ws_main_thread` `45.3%` 耗在单线程 `CGXRunOneEventPass`（[known-issues.md](../known-issues.md#L39-L42)）。由于 `boards/muyu/muyu.dts:32-39` 与 `droidvm/0021` 将 `cpu3..7` 统一标为 `'P'` cluster（`MAX_CPU_CLUSTERS=2`、`sched_amp`），`WindowServer` 单线程可能落在 A720（`2074/2362 MHz`）或 Prime-X4（`2150/2304 MHz`），直接承受 **18–40% 的峰值主频缺口**，且 `MuyuThermal` 采用 `50 ms` 轮询（非 context-switch 驱动）和 `2000 ms` `compositorBusy` 保持窗口。
   - **重要陷阱**：仅在 `boot-args` 把 `muyu-cpufreq` / `muyu-cpufreq-prime` 拉高到 `95`，**在 `Profile::AC` 下仍会被 `limitTargets={95,85,80}` 截断，在 `Profile::Battery`/`Unknown` 下仍会被 `{95,70,60}` 截断，且 `dom0` 仍被 `kDom0InteractiveMaxPct=65` 截断**！必须同时显式指定 `muyu-thermal-performance=1`（AC 下解锁 `{95,95,95}`）或在实验分支调整 `limitTargets()` 策略表。

### 3.2 `erhai` `sched_perfcontrol` v5 架构对照与接入评估

对照 `onepluspad-2pro-macos` 的 `drivers/soc/thermal/{Sm8750Thermal.cpp,SchedulerCallbacks.inc,Governor.h}`：

| 维度 | `muyu` 当前（`MuyuThermal`） | `erhai`（`Sm8750Thermal` + `sched_perfcontrol` v5） |
| --- | --- | --- |
| 频率控制面 | 3 域 **EPSS MMIO**（`0x17d91000/2000/3000`），`PERF_STATE` 寄存器直写 | 2 域 **SCMI FastChannel**（shmem + doorbell） |
| 拓扑与耦合 | **3 簇**（3×A520 + 4×A720 + 1×X4），`dom1`/`dom2` 共享 APC1 且 `srb=0x1` | **2 簇**（6×Perf + 2×Prime），无此 3 域 `srb=1` 映射 |
| XNU 调度器可见簇 | `MAX_CPU_CLUSTERS=2`（`cpu0..2='E'`, `cpu3..7='P'`），`sched_amp` | `MAX_CPU_CLUSTERS=2`（6+2），`sched_amp` |
| 触发路径 | 单内核线程 **`50 ms` 轮询** + 触摸/首帧唤醒，`compositorBusy` 保持 `2 s` | **`csw` + `QUANTUM_EXPIRY`** 实时回调 + PELT（32 ms 半衰期）+ per-CPU rq_util + 输入 boost（200 ms，排除 `IDLE/BG/UTILITY` 类） |
| 速率限制 | 状态变化/轮询周期控制，无亚毫秒限频 | 非对称 `upRateLimitUs=500 us` / `downRateLimitUs=5 ms` |
| 是否需要新内核补丁 | 否 | **否**（见下核实） |

**内核前置符号核实**（已在离线 `xnu` 树 `osfmk/` 逐一验证）：
- `sched_perfcontrol_register_callbacks()`（`osfmk/arm/machine_routines_common.c:185`）
- `SCHED_PERFCONTROL_CALLBACKS_VERSION_5`（`osfmk/arm/machine_routines.h:1142`）
- `sched_perfcontrol_inherit_recommendation_from_tg()`（`osfmk/kern/processor.c:2007`）
- `cpu_broadcast_xcall_simple()`（`osfmk/arm/cpu_common.c:371`）
- `erhai` 在 `series` 中亦**没有**新增 `sched_perfcontrol` v5 补丁（仅共享本仓已有的 `work_interval-serve-instance-start-update-finish.patch`）。

**接入 `sched_perfcontrol` v5 的改动范围与风险**：
1. 须在 `MuyuThermal` 中移植 `CallbackScope` 准入计数 + `IOSimpleLock` / `TryLock`（`QUANTUM_EXPIRY` 在 `splsched` 运行，严禁自旋阻塞等待）+ `unregisterPerfcontrol()` 广播同步。
2. 须重写 `coreDomain[8]` 为 **3 域映射**（`0..2→0`, `3..6→1`, `7→2`），适配 EPSS `PERF_STATE` 直写（实测 `slots=1`；若未来 `per_core_dcvs=1` 须覆盖全部槽位），并显式处理 `dom1`/`dom2` 的 `srb=0x1` 电压耦合并避免 `IOSleep()`（原 `applyCpuEpssMapped` 的日志分支有 `IOSleep(5)`，绝对不可进入 `csw`/`quantum` 路径！）。
3. **关键约束**：`sched_perfcontrol` 仅做“按需升频/降频与排除后台类 floor”，**不能替代** `muyu-cpufreq` / `limitTargets` 上限——若上限仍停在 `70/60` 或 `80/72`，再灵敏的 PELT 也超不过 `2074/2150` 或 `2362/2304 MHz`！且在 `cpu3..7` 共用 XNU `'P'` cluster 下，还需观察 `WindowServer` 频繁在 A720 与 X4 之间迁移时双域抖动。
4. 涉及 `splsched` 上下文写 MMIO 与 `CallbackScope` 停机同步，若出错会触发死锁或硬挂起（远高于纯参数实验风险）。

### 3.3 收益 / 复杂度 / 风险对比

| 方案 | 预计拖窗收益 | 改动范围 / 复杂度 | 风险等级 | 推荐顺序 |
| --- | --- | --- | --- | --- |
| **方案 A：放宽实验 `muyu-cpufreq` / `mid` / `prime` + `muyu-thermal-performance=1`（及按需调整 `limitTargets`）** | 立即将 `dom1` 由 `2074/2362` → **`2803 MHz`（`+18.7%~+35.1%`）**，`dom2` 由 `2150/2304` → **`3014 MHz`（`+30.8%~+40.2%`）**，直接缩短单线程 `CGXRunOneEventPass` | **极低**：纯 boot-args（AC 下）或 `Governor.h` 数行表项 + 单测 | **低**（保留 `SmoothThermalState` 85/89/93°C 与 `105/107°C` 硬件保护，可随时 `boot-args` 回滚） | **第 1 步（先测）** |
| **方案 B：移植 `erhai` `sched_perfcontrol` v5 + 3 域 EPSS 快速切换** | 改善**非交互/多负载能耗比**与突发起频延迟（`<1 ms` vs `50 ms`），对“持续拖窗期间一直处于 `compositorBusy`”的稳态峰值上限**不高于方案 A** | **高**：移植 `SchedulerCallbacks.inc` + PELT `Governor.h`、改造 3 域 EPSS 无睡眠快切、处理 `srb=1` 与 `splsched` TryLock、新主机测试 | **中高**（`csw`/`splsched` 路径缺陷直接导致死锁/panic；且 `WindowServer` 若在 A720/X4 迁移易引发锯齿） | **第 2 步（放宽验证与 120 fps 收口后）** |

> 建议：在授权实机窗口先做纯对照实验——记录 `80/70/72` vs `95/80/95 + muyu-thermal-performance=1`（AC 下，及观察 `dom0=65` 是否也构成瓶颈）的 `CGXRunOneEventPass` 耗时、失帧数、温度与 `clamp_episodes`。只有确认高上限稳态不触发热节流/过热后再推进 `sched_perfcontrol` v5 以回收空载/后台功耗。

---

## 4. `0003` `nm_v2_ws_drain_pending_submits()` 收窄改造草案

### 4.1 问题证据与源码现状定位

- **窗口 C 实测信号（由任务输入提供，未在本离线会话重新采集）**：
  - `WS-Metal fin=173/157828` → 单次 `finishExternalUpdate` 排空耗时均 **`~912 us`**；
  - `SubmitManifestFlex dispatch mean=39 us` → **内核锁/提交通道并非主瓶颈**，真正瓶颈在于用户态 `fin` 排空等待与 `enc` 编码耗时。
- **现行代码精确位置**（基准 `NativeAdrenoMetalV2.mm` + [0003-feat-a735-WS-DBGC-telemetry-host-mock-v229-parity-an.patch](../../userland/native-metal-v2/patches/0003-feat-a735-WS-DBGC-telemetry-host-mock-v229-parity-an.patch#L155-L176)）：
  - `0003` 仅在 `finishExternalUpdate:withFlags:debugInfo:` 外包裹计时（`nm_v2_ws_note_finish_ns`），未改变 `nm_v2_ws_drain_pending_submits()` 语义。
  - `nm_v2_ws_drain_pending_submits()`（`L22036-L22046`）遍历 **`gNmWsQueues` 中全部弱引用队列**，逐个调用 `[q _waitForPendingSubmissions]`（`L22009-L22018`）：
    ```objc
    while (_submitExecuting || _readyToSubmit.count > 0) {
        [_queueCond wait];
    }
    ```
  - **三项可收窄的浪费/缺陷**：
    1. **无关队列误等**：即使某个 WS 队列在本帧 `beginExternalUpdate..finishExternalUpdate` 内从未异步卸载过任何 CB，只要恰好有后台/跨线程 CB 正在执行，Thread 0 仍会被迫阻塞等待。
    2. **活队列尾追（tail-chasing）**：`while (_submitExecuting || _readyToSubmit.count > 0)` 没有水线；在等待本帧 CB `#N` 期间若任意线程继续提交 `#N+1..#N+k`，Thread 0 会一路多等。
    3. **未充分利用现存序列号**：`NMV2CommandQueue` **已经维护了** `_issuedSubmitSeq`（`L10948`、`L21695`）与 `_finishedSubmitSeq`（`L10949`、`L21458`、`L21784`、`L21943`、`L21952`），全部在 `_queueCond` 下更新！

### 4.2 最小代码草案（仅作设计草案，未写入 `userland/native-metal-v2/patches/`）

```objc
// 1. NMV2CommandQueue 新增字段（L10950 附近，全部受 _queueCond 保护）
    uint64_t _wsExtUpdateEpoch;          // 最近一次标记本帧异步卸载的 epoch
    uint64_t _wsExtUpdateTargetSeq;      // 本帧已进入 _readyToSubmit 的最高 _submitSeq
    BOOL _wsExtUpdateNeedsFullDrain;     // 若本帧异步卸载的 CB 仍卡在 _enqueuedOrder (seq==0)，回退全排空

// 2. NMV2CommandQueue 新增方法：标记本帧写入队列并记录水线（必须在 _commitBuffer:preferInline: 释放 _queueCond 前或返回后原子完成）
//    关键点：在 _commitBuffer:preferInline: 内部、持有 _queueCond 且已完成 _enqueuedOrder -> _readyToSubmit 迁移之后调用
- (void)_markWsExtUpdateIfNeeded:(NMV2CommandBuffer *)cb epoch:(uint64_t)epoch {
    if (epoch == 0ULL) return;
    if (_wsExtUpdateEpoch != epoch) {
        _wsExtUpdateEpoch = epoch;
        _wsExtUpdateTargetSeq = 0ULL;
        _wsExtUpdateNeedsFullDrain = NO;
    }
    if (cb->_queuedForSubmit && cb->_submitSeq > 0ULL) {
        if (cb->_submitSeq > _wsExtUpdateTargetSeq) {
            _wsExtUpdateTargetSeq = cb->_submitSeq;
        }
    } else {
        // cb 被未提交前驱阻塞在 _enqueuedOrder 中，此时尚无 _submitSeq；保守回退全排空
        _wsExtUpdateNeedsFullDrain = YES;
    }
}

// 3. 按水线等待（替换 _waitForPendingSubmissions 在 finishExternalUpdate 中的调用）
- (void)_waitForPendingSubmissionsUpTo:(uint64_t)targetSeq {
    if ([self _isOnSubmitQueue] || targetSeq == 0ULL) return;
    [_queueCond lock];
    while (_finishedSubmitSeq < targetSeq &&
           (_submitExecuting || _readyToSubmit.count > 0)) {
        _queueCondWaiters += 1u;
        [_queueCond wait];
        _queueCondWaiters -= 1u;
    }
    [_queueCond unlock];
}

// 4. beginExternalUpdate / finishExternalUpdate 挂钩（基于 gNmWsQueues + epoch 隔离）
static std::atomic<uint64_t> gNmWsExtUpdateEpoch{0ULL};
static std::atomic<uint64_t> gNmWsActiveExtEpoch{0ULL}; // 0 表示不在主线程 begin..finish 内

// beginExternalUpdate:
const uint64_t epoch = gNmWsExtUpdateEpoch.fetch_add(1ULL, std::memory_order_acq_rel) + 1ULL;
gNmWsActiveExtEpoch.store(epoch, std::memory_order_release);
gNmWsExternalUpdateStartNs.store(nowNs, std::memory_order_relaxed);
gNmWsInExternalUpdate.store(true, std::memory_order_release);

// _commitBuffer:preferInline:（当 wsAsyncOk 或 commitAndWaitUntilSubmitted 异步卸载分支调用，传入 wsEpoch）:
// 仅在 !preferInline && wsEpoch != 0ULL && _rtSubmitExecutor != nullptr 时于 _queueCond 锁内执行 [self _markWsExtUpdateIfNeeded:cb epoch:wsEpoch];
// （注：若 preferInline == YES 且走 inline，主线程退出时该 CB 已完成 _executeCommitOnSubmitQueue，仍需注意若 prefix 被阻塞交回 _submitQueue 则 _mark 同样应覆盖）
// （更简洁写法：只要是本帧主线程通过 wsAsyncOk / canAsync 卸载到 _commitBuffer:preferInline:NO，且 cb->_hasExternalIosurfaceWrite 或 hasGpuCommands，均传入 wsEpoch。）

// finishExternalUpdate 入口：
const uint64_t activeEpoch = gNmWsActiveExtEpoch.exchange(0ULL, std::memory_order_acq_rel);
gNmWsInExternalUpdate.store(false, std::memory_order_release);
nm_v2_ws_drain_pending_submits_for_epoch(activeEpoch);

// nm_v2_ws_drain_pending_submits_for_epoch(uint64_t epoch):
static void nm_v2_ws_drain_pending_submits_for_epoch(uint64_t epoch) {
    NSArray<NMV2CommandQueue *> *queues = nil;
    os_unfair_lock_lock(&gNmWsQueuesLock);
    if (gNmWsQueues && gNmWsQueues.count > 0) {
        queues = [gNmWsQueues allObjects];
    }
    os_unfair_lock_unlock(&gNmWsQueuesLock);
    if (epoch == 0ULL) {
        // begin..finish 未成对（或重入异常）：保守全排空所有队列
        for (NMV2CommandQueue *q in queues) [q _waitForPendingSubmissions];
        return;
    }
    for (NMV2CommandQueue *q in queues) {
        uint64_t targetSeq = 0ULL;
        BOOL needFull = NO;
        [q->_queueCond lock];
        if (q->_wsExtUpdateEpoch == epoch) {
            targetSeq = q->_wsExtUpdateTargetSeq;
            needFull = q->_wsExtUpdateNeedsFullDrain;
            if (needFull && targetSeq == 0ULL) {
                targetSeq = q->_issuedSubmitSeq; // 先抓取进入瞬间快照；若确有未入队 CB 则仍全排空
            }
            q->_wsExtUpdateEpoch = 0ULL;
            q->_wsExtUpdateTargetSeq = 0ULL;
            q->_wsExtUpdateNeedsFullDrain = NO;
        }
        [q->_queueCond unlock];
        if (needFull) {
            [q _waitForPendingSubmissions];
        } else if (targetSeq > 0ULL) {
            [q _waitForPendingSubmissionsUpTo:targetSeq];
        }
    }
}
```

> **可选诊断补充**：建议配合 `nm_v2_ws_telemetry` 增加 2 个计数（如 `fin_skip` = 跳过未写入队列次数、`fin_fb` = 回退全排空次数），以及在 `finishExternalUpdate` 末尾确认 `targetSeq` 与实际退出的 `_finishedSubmitSeq` 差值，避免盲调。

### 4.3 4 条安全不变量检查表

| # | 安全不变量 | 代码级证明与边界检查 | 失败时的保守处理 |
| --- | --- | --- | --- |
| **1** | **单令牌 FIFO 与 `_finishedSubmitSeq` 单调完备性** | `_submitExecuting` 互斥覆盖全部 3 条执行路径（`_takeOverReadyOnSubmitQueueUpTo` `L21458`、inline `L21784`、`_drainSubmitWorker` `L21943/L21952`）；合并提交（coalesce）的 leader+followers 均在同一次 `_executeCommitOnSubmitQueueWithCoalesced:` 返回后、`[_queueCond lock]` 内统一推进 `_finishedSubmitSeq`；晚到 shadow-root 回退（`L21771`）把 `item` 插回队首且**不**推进 `_finishedSubmitSeq`。因此 `_finishedSubmitSeq >= targetSeq` 严格等价于所有 `1..targetSeq` 的 CB 均已提交至内核。 | 若任一未来修改允许乱序完成或跳过更新 `_finishedSubmitSeq`，本假设失效；`host-mock` 须断言每条执行路径无遗漏更新。 |
| **2** | **未提交前驱与非主线程 IOSurface 写入封闭性** | 若本帧异步卸载的 CB 前面存在未提交前驱，`cb->_queuedForSubmit` 为 `NO`、`_submitSeq == 0`，`_markWsExtUpdateIfNeeded` 立即置 `_wsExtUpdateNeedsFullDrain = YES`；非主线程（`pthread_main_np() == 0`）的 `hasExtIosWrite` CB 已在 `L25267/L25289` 强制同步 `waitUntilScheduled`，且 `commitAndWaitUntilSubmitted`（`L25338`）同样限定主线程。因此不存在未计入 `targetSeq` 的隐式异步 IOSurface 写入。 | 任何 `!cb->_queuedForSubmit` 或 `hasShadowAtCommit` 异常分支一律置 `needFull = YES` 回退全排空。 |
| **3** | **无死锁 / 无永久等待 / 错误路径推进** | `_waitForPendingSubmissionsUpTo:` 在 `onSubmitQueue` 直接返回（防自死锁）；等待谓词同时包含 `(_submitExecuting \|\| _readyToSubmit.count > 0)`，即使异常路径导致 `_finishedSubmitSeq` 未达标也不会永久挂起；且 `_drainSubmitWorker` 与 inline 路径在错误返回后依然推进 `_finishedSubmitSeq` 并 `broadcast`。 | 注意若未来新增 `async` 异常丢弃分支，必须确保 `_finishedSubmitSeq` 仍推进或 `_readyToSubmit` 归空后唤醒等待者。 |
| **4** | **`begin..finish` 配对、嵌套与队列生命周期安全** | 若 `beginExternalUpdate` 被跳过/早退、或发生嵌套导致 `activeEpoch == 0`，入口处立即回退全排空所有 `gNmWsQueues`；`gNmWsQueues` 为 `weakObjectsHashTable`，快照取强引用 `NSArray` 后释放 `gNmWsQueuesLock`，不存在锁序反转（`gNmWsQueuesLock` 与 `_queueCond` 不嵌套持有）。若要防范 `begin` 中途 `finish` 漏抓，可在 `beginExternalUpdate` 嵌套深度 `> 1` 时直接记 `activeEpoch = 0`。 | 嵌套深度 `> 1` 或 `wsInExtUpdate` 超过 `150 ms`（`L25272`）时一律视为异常配对，回退全排空。 |

### 4.4 与 `PR #84` 及 `Project Overlay` 的上线顺序建议

1. **第 1 批（零 ABI / 离线已过测）**：先合入 `PR #84` 独立草案中的 **A / B2 / C1 / C4a / C4b**（`draft-C1` 已适配 `muyu` 补丁 `0006`），**暂缓** `C3`（缺 C header/schema 与延迟清零 FFI），`B1`/`C2` 补齐最小 FFI 接线后另行验证。
2. **第 2 批（独立补丁 `0009`）**：将本文 `nm_v2_ws_drain_pending_submits` 水线收窄单独作为 `0009-ws-drain-submitseq-watermark.patch`（配合 `NM_V2_WS_FULL_DRAIN=1` 紧急回退开关与 `fin_skip`/`fin_fb` 计数器），在 `host-mock` 新增 4 项单测（覆盖不变量 1–4，含无关队列并发忙碌、tail-chasing、未提交前驱、嵌套 `begin..finish`），再单独做纯 RAM 窗口 A/B 对比 `fin`（`912 us` → 目标值）与丢帧数。
3. **第 3 批（固化分发）**：待 `0008` + `PR #84` + `0009` 实机收敛后，统一重编 bundle 并封入 **Project Overlay**（含全量 Mach-O `trustcache` 校验，见 [PRODUCTIZATION-PLAN.md](../plans/PRODUCTIZATION-PLAN.md#L126-L168)），不再手动替换 `macos_data` 内旧二进制，避免 `SHNGSEED2` 种子哈希漂移与版本撕裂。

---

## 5. 对 `O-2` 的建议调整

基于本次审计，建议将下一阶段 `O-2` 编排顺序微调如下：

1. **先用纯参数实验拆开 CPU 限频瓶颈**：在 120 fps 冲刺窗口内，先跑一次 AC 态 `muyu-cpufreq=95 muyu-cpufreq-mid=80 muyu-cpufreq-prime=95 muyu-thermal-performance=1`（vs 现行 `80/70/72`）对照，并同步核查 `Battery`/`Unknown` 态 `limitTargets={95,70,60}` 对单线程 `CGXRunOneEventPass` 的影响；**暂不**把 `sched_perfcontrol` v5 拉进 120 fps 关键路径。
2. **把 `VM` 3 笔核心补丁合为一波独立内核测试**：`vm-scale-compressor-free-reserved-limit-4k-parity` + `config-adopt` + `vm-restore` 成组回归（并单列评估 `persona-serve-pidinfo-by-audit-token` 与 `macos-swapin-io-priority`），验证 12 GB + 8 GB 下 KVA 余量（提醒：本仓 `-DXNU_VM_GUEST=0` 下 `ZONE_MAP_VA_SIZE=24 GiB`！）与 encrypted swap 稳定性，再作为后续 16 KiB 迁移前置底座。
3. **独立排期 `0009` 水线收窄与 `PR #84`**：`PR #84` 的 `A/B2/C1/C4a/C4b` 与本文 `0009` 分别做单变量对照（`fin=173/157828` 可作为首要回归指标），避免与 `0008` 或 `MuyuThermal` 变动混叠归因。
4. **`26C62` 迁移保持独立里程碑**：只有备齐合法 `26C62` IPSW/KDK 并完成 `Preboot` + `boot-uuid` + `muyu-deep-audit-fixes.patch` 冲突消解与 `codesign-pass-exec-*` 合入后，才启动 `26C62` 切换；当前 `26C5035r` 继续保留 `SystemOS` union 方案不提前拆毁。
