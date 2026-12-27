<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# XNU 12377.121.6 遗留补丁清理计划

用 `python3 tools/checks/check-patch-series.py --legacy-risk` 复核分组和序号。序号按
[series](../../kernel/patches/xnu-12377.121.6/series) 跳过空行、注释，从 1 数起，
与文件名前缀可能不同。分类取自 [CLASSIFICATION.toml](../../kernel/patches/xnu-12377.121.6/CLASSIFICATION.toml)。
本次将三类补丁的新增行与全部 158 项中靠后的同路径上下文、删除行比对，再检查跨文件符号。
以下为静态审查，未应用补丁。只读报告复核清单，依赖判定由人工复核。

| 分类 | 总数 | 可归档评审候选 | 暂留 |
| --- | ---: | ---: | ---: |
| sm8750_erhai_legacy | 13 | 1 | 12 |
| early_debug_wave | 13 | 1 | 12 |
| s2idle_rpmh_llcc | 37 | 0 | 37 |

## 优先评审的两项诊断

- 34 在 `iokit/Kernel/IOUserClient.cpp` 的 `is_io_connect_method` 内以局部表去重打印。它调用既有的 `virt_iokit_log_enabled`，须保留上游开关。
- 58 在 `IOKitBSDInit.cpp` 内以局部 `busyIter` 打印最多 80 个忙服务及其客户。

二者后续均无同路径修改，未引入供后续调用的新接口。先核对外部日志采集是否匹配
`iokit: %s call` 或 `!BSD busy`，再逐项评审。当前可归档的是诊断说明，尚无证据保证删除整项安全。
保留原文、顺序和清单。若外部依赖不明，将该项退回暂留。

## 后续补丁阻断项

箭头指向使用上游接口或引用上游修改行的后续补丁。仅上下文重合也会影响移除评审，不能据此断言运行时依赖。
表内路径按补丁目标文件名缩写。

| 序号及下游 | 文件与证据 |
| --- | --- |
| 6 → 8、85 | arm_init.c 等的启动面包屑及 `port_crumb`，同项还有 kalloc 防护 |
| 14 → 17、18 | exception.c 崩溃 PC 输出与 sys_generic.c 的 stderr 取样长度 |
| 19 → 20 → 60、147 | exception.c 的 pc-sample 扩展到 cpu.c 的 `virt_wfi_ticks` 和空闲路径 |
| 28 → 76，29 → 30 | debug.c 的 `virt_panic_spin` 分支，k27_stall.c 的检查器与 rtclock.c 的 `k27_stall_tick` |
| 52 → 55 → 56、62 | machine_routines.c 的 `ml_psci_conduit`、复位定时器及 GH_WDT 所有权。52 还受检查器中三项 veil 前置约束 |
| 54 → 57 → 73 | serial_console.c 的 PSTORE_SIG、重复头及 `console_pstore_cap` 计算 |
| 56 → 62、84，59 → 91、102、127 | machine_routines.c 重启原因和 RTC 偏移，piano_rtc.h 计数跨进位重读 |
| 60 → 61 → 63 → 114 | piano_pm.c 的 cpuidle 初始化、系统睡眠、`piano_llcc_trp`。63 的取消窗口还在 125 与 IOCPU.cpp 联动 |
| 62 → 63、84，67 → 68 → 102 | watchdog 统一管理、启动保护与 IOPlatformExpert.cpp 关机钩子上下文 |
| 65 → 73、95 | pe_init.c 的 `PE_boot_args_report` 与 kern_sysctl.c 合并参数导出，两种长度契约均需保留 |
| 70 → 71、126 | sys_pipe.c 的 pipe2 返回槽 ABI 与 vfs_syscalls.c 的 flags 校验 |
| 77 → 81、133 | serial_console.c 的 `console_report_panel_reset` 调用及映射字段 |
| 91 → 117、123 | piano_pm.c 的唤醒源与 `piano_gpio_hall` 配置 |
| 102 → 113 → 131、158 | machine_routines.c 串行化 SPMI 访问、`piano_sdam_read8` 和写回路径 |
| 103 → 128 → 131 | kern_shutdown.c 和 machine_routines.c 的关机超时、正常重启及原因记录 |
| 114 → 115 → 157 | piano_pm_blockers.h 与 piano_pm.c 的 ISLAND1 验证及广播视图替换 |
| 116 → 119、120 → 122 → 124 | piano_rpmh.h 的 TCS 完成条件、槽位快照、DISP RSC 输出和 MMCX 保留 |
| 117 → 118 → 121 → 131 | piano_pm.c 的轮询源、`piano_sdam2_write_forensics` 参数扩展与原因字节共用 |
| 123 → 131 | piano_pm.c 引入 piano_ipcc.h，后续仍以该 include 为上下文 |
| 136 → 137 → 138 → 140 | piano_pm.c 的 `allow_pd` 分支、空闲率输出及 PC 采样 |
| 139 → 140 → 141 → 143 | piano_pm.c 的 `sigp_d`、sched_amp_common.c 的 IPI 调优及 sfi.c 统计 |

## 因功能或契约暂留

| 序号 | 仍需保留或拆开审查的内容 |
| --- | --- |
| 16、30、36 | kern_exec.c 的 exec-log 和重启日志、rtclock.c 的 stall-panic、exception.c 的 sample-name 与 IOService.cpp 资源等待诊断。相同文件后续仍有修改，先查日志和参数消费者 |
| 53、71、72、95 | start.s 和 machine_routines.c 的 MPIDR 一致性、sys_pipe.c 返回值、kern_descrip.c 的 FD_CLOFORK、kern_sysctl.c 完整启动参数接口 |
| 93、124、125、127 | piano_pm.c 复位限时和显示投票、IOPMrootDomain.cpp 开盖取消、piano_rtc.h 三次重试上限 |
| 131、135、142 | PMIC 原因字节、piano_rpmh.h 与 piano_pm.c 成对地址修正、cpu.c 等的 CleanPoC_DcacheRegion |
| 143、149、156 | sched_prim.c 的 preempt IPI 节流、caches.c 的 arm64_icache_pipt_state、sched_clutch.c 的关键组计分。均改变行为 |
| 157、158 | LLCC、SDAM 修正和 machine_routines.c 等多文件边界检查，末项无下游也不能据此移除 |

## 硬件常量交叉复核

以下均为补丁文本中的历史假设或更改值，所有 SM8635 硬件缺口均**待对照 muyu 实时 FDT/厂商模块核实**。
来源名称和删除行不代表最终生效值。三类中未定位到可单独归属 oneplus 的新增硬件常量。

| 序号 | SM8750 / erhai 假设及覆盖关系 |
| --- | --- |
| 53、55、56、59、62、68 | Aff2 掩码 0xFFFFFF、Gunyah 看门狗、SPMI 0x0C400000、SDAM PPID 0x071 的 0x48、RTC 通道及 PSCI conduit。区分标准调用号与平台支持 |
| 60、61、63、114、115、136、157 | PSCI 状态、LLCC SCID 12，旧 OR/AND 视图 0x26800000 / 0x26C00000，后续改动涉及 0x25800000 和早期编程开关 |
| 77、91、117、123、125 | erhai-panel-reset-reg 的 GPIO98 日志、Hall 与键盘覆盖、PDC 0x0B220000、IPCC 0x00406000 / INTID 261、TLMM +0x0c 清除语义 |
| 116、119、120、122、124、135 | DRV2 从 0x16520000 改至 0x17A20000，仍须独立核对 TCS 0xD00、IRQ、DISP RSC 时钟与 MMCX 睡眠票 |
| 102、113、118、121、128、131、157、158 | RTC 偏移、SDAM2 取证区从 erhai 0x68 到 muyu 0x50 的变更、原因位与重启字段须按 PPID 分开核对，避免偏移重叠。纯 RAM 审查不执行写入 |
