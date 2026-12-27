<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# A4：SM8635 预测型 cpuidle 调控器与 `l3-off` 门控诊断

> **净室声明：** 参考机制：TEO/menu 空闲预测思路，未复制代码。仅借鉴公开的概念（将实际测得的空闲驻留时长与计划的下次定时器距离比较，统计提前非定时器唤醒 / intercept 分桶，并在近期频繁短唤醒时限制进入过深状态）。

本文档说明：
1. SM8635（`muyu`）上 `l3-off` 深度空闲态的全部硬前提条件（依据当前 `local/` 内核补丁队列）。
2. 为何 `winZ`（CP1）实机测量中 8 核 `l3-off` 驻留全为 **`0.0%`**。
3. 无堆分配、无浮点、纯 C11 独立头文件 [MuyuCpuidleGov.h](../../drivers/common/power/MuyuCpuidleGov.h) 的调控算法、默认关闭开关与诊断计数器设计。
4. 主机单元测试与后续 XNU 集成路径。

---

## 1. SM8635 `l3-off` 硬前提条件

依据 [muyu-sm8635-cpuidle-psci-powerdown.patch](../../kernel/patches/xnu-12377.121.6/local/muyu-sm8635-cpuidle-psci-powerdown.patch)、[muyu-sm8635-pm-audit-fixes.patch](../../kernel/patches/xnu-12377.121.6/local/muyu-sm8635-pm-audit-fixes.patch)、[muyu-wave18-cpuidle-and-deny-exec.patch](../../kernel/patches/xnu-12377.121.6/local/muyu-wave18-cpuidle-and-deny-exec.patch) 与 [muyu-cpuidle-raw-residency-sysctl.patch](../../kernel/patches/xnu-12377.121.6/local/muyu-cpuidle-raw-residency-sysctl.patch)，当前 SM8635 四档空闲状态表如下：

| Level | 名称 | PSCI `power_state` | 范围 | E 核（0..2）`entry/exit/res` (μs) | P/X 核（3..7）`entry/exit/res` (μs) |
| :---: | :--- | :--- | :--- | :--- | :--- |
| 0 | `wfi` | `0x00000000` | 单核 | `0 / 0 / 0` | `0 / 0 / 0` |
| 1 | `pc` | `0x40000003` | 单核掉电（bit 30） | `250 / 900 / 3200` | `400 / 1100 / 4011` |
| 2 | `rail-pc` | `0x40000004` | 单核掉电（bit 30） | `550 / 1200 / 6700` | `550 / 1250 / 7951` |
| 3 | `l3-off` | `0x41000044` | 全 8 核域（无 CX 塌缩） | `750 / 2350 / 9144` | `750 / 2350 / 9144` |

> **注：** `muyu-sm8635-pm-audit-fixes.patch` 将 `rail-pc` 的保守退出延迟从原始 DT 的 `750/1050 μs` 上调至 `1200/1250 μs`（避免低于 `pc` 的 `900/1100 μs`），并移除了 `rail-pc` 的簇掩码门控（`rail-pc` 为每核掉电），将域级全空闲掩码专门留给 `l3-off`。

进入 `l3-off`（Level 3）必须**同时**满足以下全部条件：

1. **全 8 核同时空闲（Cluster / All-CPU Idle Mask）：** `(idle_mask & all_mask) == all_mask`（`all_mask = 0xff`，涵盖 E 核 0..2、P 核 3..6、X 核 7）。只要有任意 1 核在跑，`l3-off` 即被拒绝，退回 `rail-pc`（Level 2）。
2. **最小驻留时间 `≥ 9,144 μs`：** 不仅本核距下次定时器的距离须 `≥ 9,144 μs`，而且 `all_until`（全 8 核中最早到期的定时器）距当前时间也必须 `≥ 9,144 μs`。
3. **LLCC v50 ISLAND1（SCID 12）检查通过：**
   - SM8635 LLCC v50 广播基址 `0x25800000`、`TRP_ATTR` 偏移 `0x21000`、`bank0 common` `0x25034000`（4 banks，`3328 KiB`）。
   - SCID 12 必须满足 `ATTR0` 保留路数 `== 0x1fffu`（13 路）且 `ATTR2` 附加路数 `== 0`。
   - `piano_llcc_early` 默认为 `0`（避免无意写入未验证寄存器）；若 `piano_llcc_live` 开启，内核在满足其他全部 `l3-off` 条件后通过 `piano_pm_pick_domain_island()` 实时回读校验。
   - 历史修复：`muyu-sm8635-cpuidle-psci-powerdown.patch` 曾临时绕过 `piano_llcc_live` 与 `!p->ss3_ok` 检查，已在 `muyu-sm8635-pm-audit-fixes.patch` 中恢复。
4. **RPMh 睡眠投票无阻塞：** 无挂起 active TCS 或阻止域掉电的 RPMh 投票（在调控器中由 `MUYU_CPUIDLE_BLK_RPMH` 标记诊断）。
5. **延迟保持约束（Latency Holds）：** `piano_cpuidle_latency_hold(max_exit_us)` 维护全局最紧退出延迟上限 `piano_latency_us`（`muyu-sm8635-pm-audit-fixes.patch` 已补齐关中断 + `simple_lock` 保护）。`l3-off` 的 `exit_us = 2,350 μs`，任何 `< 2,350 μs` 的持锁请求都会阻断 `l3-off`。
6. **未被 PSCI 禁用 & `allow_pd` 上下文约束：**
   - 连续 16 次 `PSCI_E_INVALID` 或连续 64 次 `< 10 μs` 空返回会置 `disabled[level] = 1`。
   - `muyu-wave18-cpuidle-and-deny-exec.patch` 修正了 `PSCI_E_DENIED` 回退：当 `l3-off`（Level 3）返回 `PSCI_E_DENIED` 时，优先回退到 `rail-pc`（Level 2，前提是 `!pc->disabled[2]`），否则再降到 `pc`（Level 1）。
   - `allow_pd == false`（park/suspend 原地恢复）路径在 `muyu-sm8635-pm-audit-fixes.patch` 中截断所有带 `PIANO_PM_POWER_DOWN`（bit 30）的状态。

---

## 2. 为什么 `winZ`（CP1）上 `l3-off` 是 `0.0%`

依据 [POWER-BASELINE.md](../plans/POWER-BASELINE.md) 的 `winZ` 实机基线（`Balanced` profile，`<tablet-ip>`）：

| 核簇 | `wfi` | `pc` | `rail-pc` | **`l3-off`** | 唤醒频率 |
| :--- | :---: | :---: | :---: | :---: | :---: |
| E 核（0..2） | `33.2%` | `2.8%` | `47.0%` | **`0.0%`** | **`2,070 wakes/s`**（`timer=1,558/s`, `ipi=512/s`） |
| P 核（3..6） | `10.9%` | `10.2%` | `75.1%` | **`0.0%`** | `772 wakes/s` |
| X 核（7） | `6.0%` | `5.5%` | `87.0%` | **`0.0%`** | `87 wakes/s` |
| **全机合计** | — | — | — | **`0.0%`** | **`2,929 wakes/s`**（`timer=1,974/s`, `ipi=955/s`） |

核心原因非常清晰：

- **时间尺度完全不匹配：** 全机每秒 `2,929` 次唤醒意味着任意核平均每 `~0.34 ms` 就唤醒一次（单核平均空闲约 `2.7 ms`），比 `l3-off` 要求的 **`9.144 ms`** 短了一个数量级。
- **E 簇抖动锁死全机掩码：** E 簇承受了 `2,070 wakes/s`（占总唤醒 `70.7%`），即使 X 核已达 `87.0% rail-pc`、P 核已达 `75.1% rail-pc`，只要 CPU0..2 中任意一核因定时器或跨核 IPI 处于运行态，`all_mask = 0xff` 就无法凑齐（诊断中对应 `blocked_by_peer_busy` 与 `blocked_by_timer`）。
- **用户态与驱动轮询叠加：** CP1 窗口包含 `Activity Monitor`（`10.5%`）+ `sysmond`（`10%`）开销，且当时尚未合入 `kill-idle-wakes`（`f276899`：Wi-Fi 500→62.5 Hz、触控 20→2 Hz、输入 40→10 Hz、GPU mailbox 62.5→15.6 Hz）。
- **缺少门控可观测性：** `machdep.piano_cpuidle_raw`（`muyu-cpuidle-raw-residency-sysctl.patch`）已能精确报告各态驻留 ns，但尚未区分“为什么没进 `l3-off`”（究竟卡在 `timer`、`peer_busy`、`latency`、`llcc`、`rpmh` 还是近期短唤醒预测）。

---

## 3. 净室预测型调控器设计（`MuyuCpuidleGov.h`）

[MuyuCpuidleGov.h](../../drivers/common/power/MuyuCpuidleGov.h) 是完全自包含的 C11 独立头文件（仅依赖 `<stdbool.h>`、`<stddef.h>`、`<stdint.h>`）：

- **零堆分配 / 零浮点：** 全部状态保存在固定大小的 `struct muyu_cpuidle_gov` 内（可直接放内核静态 BSS），所有衰减均为整数右移（`>>= 1`，每 `64` 次观测衰减一次）。
- **默认关闭门控：** `piano-cpuidle-gov=0`（默认 `MUYU_CPUIDLE_GOV_MODE_LEGACY`）严格维持现有固定阈值行为，仅采集门控诊断计数；置 `piano-cpuidle-gov=1` 启用预测型状态上限。
- **每核历史环 + 提前唤醒直方图（净室 TEO/menu 思路）：**
  - 每核维护 8 槽环形缓冲（记录 `duration_us` 与 `was_intercept`）和 4 档 residency 分桶（`intercept_bins[0..3]` 与 `hit_bins[0..3]`）。
  - 当 `!timer_woke` 且 `bin(measured_us) < bin(planned_us)` 时记为一次提前非定时器唤醒（intercept）。
  - **关键区分：** 正常短**定时器**唤醒（`timer_woke == true`）不计为 intercept，避免后续突然出现长静默窗口时被误压制在浅层。
  - **状态上限判定：** 若最近 8 槽中严格超过半数为短 intercept，或累计低于候选态的 intercept 数超过实际达到/超过候选态的次数，则逐级向下回退；当环形缓冲满 8 槽且零短 intercept 时允许立即从旧历史中恢复进入深态。
- **安全边界防护：** `muyu_cpuidle_gov_safe_delta_us()` 拒绝零增量、时间倒退（`end <= start`）与超过 `UINT64_MAX >> 1` 的回绕跨度，计入 `clamped_zero_delta`，绝不发生无符号下溢或污染预测器。
- **每核 + 每域（E/P/X）诊断计数器：**
  - `selected[0..3]`：各态选中次数
  - `blocked_by_timer`：本核或 `all_timer_us` 不满足驻留阈值
  - `blocked_by_peer_busy`：`all_mask` 未全部空闲
  - `blocked_by_latency`：`exit_us > latency_limit_us`
  - `blocked_by_llcc`：LLCC SCID 12 未保留（`0x1fff` / `bonus=0`）
  - `blocked_by_rpmh`：RPMh 阻塞标志置位
  - `blocked_by_predicted_short`：预测器认为近期短唤醒过多，主动降档
  - `blocked_by_disabled`：PSCI 错误 / 快速返回禁用该档位
  - `intercepts` / `hits` / `clamped_zero_delta`

---

## 4. 验证与后续集成步骤

主机单元测试 [test_muyu_cpuidle_gov.c](../../tests/kernel/test_muyu_cpuidle_gov.c) 在 `-std=c11 -Wall -Wextra -Werror -Wpedantic -Wshadow -Wconversion -fsanitize=address,undefined` 下覆盖 7 组场景：

1. 默认关闭（`mode=0`）保持固定阈值行为，非法模式值安全回退为 `0`；
2. 周期短中断风暴（E 核 800 μs / 4000 μs、P 核 4500 μs）稳定留在 `wfi`/`pc`；
3. 长静默窗口进入 `l3-off`、短定时器不误触发压制、风暴结束后 8 次安静周期自动恢复、64 次观测自动右移衰减；
4. 他核忙（`idle_mask=0xfe`）与他核早定时器阻断 `l3-off` 并准确计入 `blocked_by_peer_busy` / `blocked_by_timer`；
5. 延迟保持（`2000`/`1000`/`500 μs`）分级阻断 `l3-off`/`rail-pc`/`pc`；
6. LLCC、RPMh、PSCI disabled 阻断与 `9143`/`9144 μs` 精确边界；
7. 零增量、时间倒退、回绕与越界 CPU ID 安全防护。

**后续 XNU 集成建议（单独 PR）：**
- 在 `osfmk/arm64/piano_pm.c` 解析 `piano-cpuidle-gov=0/1` boot-arg（默认 `0`），并接入 `muyu_cpuidle_gov_select_ts()` / `muyu_cpuidle_gov_record_ts()`；
- 在 `machdep.piano_cpuidle_raw` 或新只读 sysctl 中导出每核与 E/P/X 域的 `blocked_by_*` 与 `selected[0..3]` 计数，供 `muyu-powertop` 直接定位 `l3-off=0.0%` 的真实瓶颈。
