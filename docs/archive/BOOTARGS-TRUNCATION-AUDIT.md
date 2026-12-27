<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Boot-Args 截断全仓排查报告

日期：2026-12-21  
结论：**内核与驱动不存在 512 字节截断问题**；仅用户态 `kern.bootargs` sysctl 按 XNU ABI 裁剪至 1024 字节，已修复 2 处读取 `kern.bootargs` 的工具脚本。

## 1. 机制核实

| 层级 | 来源 | 实际长度限制 | 行为 |
| --- | --- | --- | --- |
| DarwinBoot 交接行 | `boot_args.CommandLine` | 1023 B (`BOOT_LINE_LENGTH = 1024`) | 仅放前段参数 |
| XNU 早期合并缓冲 | [0066-k27-piano-boot-args-the-ADT-s-tail-appended-to-the-boot-args.patch](../../kernel/patches/xnu-12377.121.6/sm8750/k27/0066-k27-piano-boot-args-the-ADT-s-tail-appended-to-the-boot-args.patch) | **4096 B** | `PE_init_platform(FALSE)` 在 `SecureDTInit()` 之后、任意 `TUNABLE` 与 kext 加载之前，将 `/chosen/piano-boot-args` 追加到 `CommandLine` 后写入 4096 B 缓冲 |
| `PE_boot_args()` / `PE_parse_boot_argn()` / `PE_parse_boot_arg_str()` | 同上 | **4096 B** | 读取合并后的完整缓冲；末尾参数（如 `muyu-thermal-performance=1`、`muyu-power-current-sign=*`、`muyu-touch-doze-rearm=1`）均完整可见 |
| `kern.piano_bootargs` | [0076-k27-export-merged-piano-boot-args.patch](../../kernel/patches/xnu-12377.121.6/sm8750/k27/0076-k27-export-merged-piano-boot-args.patch) | **4096 B** | 向用户态导出完整合并行 |
| `kern.bootargs` | `PE_boot_args_clip()` | 1024 B | 仅为用户态固定缓冲兼容性在完整参数边界截断 |

## 2. 实机验证（`winZ6`，2026-12-21）

- `sysctl -n kern.piano_bootargs | wc -c`：**1779 B**
- `sysctl -n kern.bootargs | wc -c`：**1020 B**（按整词边界截断，符合 `0066` 设计）
- 末尾参数 `muyu-thermal-performance=1` 已在 `machdep.muyu_thermal` 输出中确认生效（`profile=performance`）。
- 末尾参数 `muyu-power-current-sign=2` 已在 `MuyuPower` 中确认生效（`sign=cp`）。
- 末尾参数 `muyu-touch-doze-rearm=1` 已在 `machdep.muyu_touch_stats` 中确认生效（`doze_mode=1`）。
- 例外：`static_if_init()` 在 DT 初始化前运行，因此 `validation_disables`、`serverperfmode`、`lcks`、`wdt` 等 static-if 键必须留在前段 `CommandLine`。

## 3. 全仓排查结果与修复

- `drivers/` 下共有 **162** 处 `PE_parse_boot_arg*` 调用（含 7 处 `PE_parse_boot_arg_str`），均通过 `PE_boot_args()` 读取 4096 B 合并缓冲，**不会**因超过 512 B 或 1024 B 而截断。
- `tools/` 下发现 **2** 处用户态脚本仍直接读取被裁剪的 `kern.bootargs`，已改为优先读取 `kern.piano_bootargs`：
  - [tools/bench/timebase-probe.sh](../../tools/bench/timebase-probe.sh#L33)
  - [tools/macos-lab/muyu-lab](../../tools/macos-lab/muyu-lab#L759)
- 结论：无需禁止驱动调用 `PE_parse_boot_argn()`；后续 MuyuCore 第二步继续按计划逐步迁往 `MuyuConfig::get()` 以统一 ADT/boot-args/sysctl 优先级。
