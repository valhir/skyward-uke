<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Muyu (Xiaomi Pad 7 Pro, SM8635) 功耗基线对照表（M3）

本文记录同一台 `muyu`（SM8635 / cliffs）在**相同亮度、相同 120 Hz 刷新率、相同环境温度、纯电池供电**条件下，原厂 Android（M1 基线）与 macOS（winW/winF 已知值 + 待测 CP1 实时采集）的逐项对照模板，以及每项对应的工程假设和验证手段。

> [!IMPORTANT]
> **当前状态（2026-12-21）：**
> - Android M1 实机采集已完成（[android_baseline.py](../tools/powertop/android_baseline.py)，304.3 s 窗口，原始 JSON 存 `~/muyu-backup/android-m1-lit-120hz-300s.json`；注：AC 供电满电 100%，前 42 s 亮屏 `bl=451/4095` 120 Hz，后 ~260 s 灭屏超时）。
> - macOS 归因工具已就绪（[muyu-powertop](../tools/powertop/muyu-powertop)），原始驻留计数器内核补丁 [muyu-cpuidle-raw-residency-sysctl.patch](../kernel/patches/xnu-12377.121.6/local/muyu-cpuidle-raw-residency-sysctl.patch)（`machdep.piano_cpuidle_raw`）已合入 `winZ`，待 CP1 实机采集回填。
> - 下表中 `TBD` 项不得凭估计填入实测栏；已知 macOS 数据均注明来源。

## 1. 测量协议（保持可比性）

| 条件 | 要求 |
| --- | --- |
| 硬件 | 同一台 Xiaomi Pad 7 Pro（`muyu`），拔掉 USB 充电器（纯电池放电，记录 `percent` 与电池温度） |
| 屏幕 | 固定相同亮度（记录 nits 或原始背光值），固定 `120 Hz` 刷新率，静态桌面壁纸 |
| 无线 | 分两轮记录：① Wi-Fi 已连接、BT 开启（日常静止）；② 飞行/关闭 Wi-Fi/BT（隔离射频） |
| 预热与窗口 | 亮屏静止等待 `≥ 60 s` 后，连续采样 `30 s`（建议 `interval=1 s`），取均值并保存原始 JSON |
| Android 命令 | `python3 tools/powertop/android_baseline.py --window 15 --output m1-android.json --markdown` |
| macOS 命令 | `tools/powertop/muyu-powertop sample --duration 30 --interval 1 --json --output cp1-macos.json` |
| 差分测试 | `tools/powertop/muyu-powertop diff --toggle wifi,bt,refresh_rate,gpu_min_freq --settle 5 --duration 10 --apply` |

## 2. Android (M1) vs macOS (winW/winF + CP1) 对照总表

| 维度 | 指标 | 参考 / 目标 | Android M1（实测） | macOS 已知值（winW / winF） | macOS CP1（实测） | 差距与工程假设 |
| --- | --- | --- | --- | --- | --- | --- |
| **总功耗** | 亮屏静止整机功耗 | 0.6–1.2 W（不含高背光，参考典型骁龙平板） | **1.47–1.49 W**（亮屏 `bl=451/4095` 120 Hz，AC 满电 100%，`V×I`）；灭屏 **0–0.03 W**（AC 浮充） | **~5.1 W**（`load_mW=5086`） | **5.15–5.49 W**（`load_mW=5153–5494`，AC 满电 100%，含 Activity Monitor `10.5%` + `sysmond` `10%`） | 多出 ~3–4 W。主假设：高频轮询阻止深度空闲（P2/P3）+ Wi-Fi 无省电（P6）+ 120 Hz 静止扫描（P7）+ DDR/GPU 空闲档位过高（P9）。参考：`erhai`（8 Elite, 13.2"）空载 4.68 W，同样尚未进入 CX 塌缩。 |
| **电池遥测** | `Voltage` / `Current` / `battery_mW` | 与 `load_mW` 一致（误差 <5%） | 亮屏 `4391–4392 mV / 334–339 mA`（`power_now=10000 mW` 为充电输入上限）；灭屏 `4409–4411 mV / 0–7 mA` | `TBD`（`AppleSmartBattery` 已发布 `PowerTelemetryData`，见 [MuyuPowerSource.cpp](../drivers/soc/power/MuyuPowerSource.cpp)） | `4411 mV / 67 mA / battery_mW=84–402`, PD `5013 mV / 1109 mA / 5559 mW` | 验证电量计 `SystemLoad`、`BatteryPower` 与 `V×I` 符号和单位一致性；排查充电器/旁路功耗干扰。 |
| **温度** | 静止 SoC 最高温（TSENS） | ~30–35 °C（原厂静止典型值） | **23.9–24.2 °C**（电池亮屏）/ `23.2 °C`（灭屏） | **45.5 °C**（winW/winF 静止）；2026-12-18 RAM 短测：GPU mode 0 为 39.2–47.5 °C，mode 9 为 45.6–48.7 °C（[MuyuThermal README](../drivers/soc/thermal/README.md)） | **39.2–42.0 °C**（静止，35/35 TSENS 有效；GPU `37.2–37.6 °C`；拖窗峰值 `65.4 °C`） | 温度高既是持续功耗的结果，也会推高静态漏电形成正反馈。需同时记录 `soc`/`cpu`/`gpu`/`ddr`/`video`/`battery`（35 路 TSENS 全有效 `valid=35`）。 |
| **温度** | 电池 / PMIC 温度 | 环境 + 2–5 °C | `23.2–24.2 °C`（AC 满电静止） | 电池温度已发布；PMIC 暂无数据源（`pmic=-2049`，`PmicTempValid=false`） | `28.3–29.7 °C`（电池，`pmic=-2049`） | 仅作辅助热参考；`battery_deci_c` 过高需排查充电管理或 SoC 导热。 |
| **cpuidle（E 核 0..2）** | `wfi` / `pc` / `rail-pc` / `l3-off` 驻留 % | 静止时深度空闲 >85% | `WFI=24.99%`, `silver-c3=0.29%`, `silver-cluster0=53.14%`（304 s 混合窗口） | 已有 PSCI 三级状态（`pc` `0x40000003`、`rail-pc` `0x40000004`、`l3-off` `0x41000044`），仅日志输出累积 %，无原始 ns | `wfi=33.2%`, `pc=2.8%`, `rail-pc=47.0%`, **`l3-off=0.0%`**（10 s 增量） | P2/P3：实测 E 簇 **`2,070 wakes/s`**（`timer=1,558/s, ipi=512/s`），完全阻止进入 `l3-off`！ |
| **cpuidle（P 核 3..6）** | `wfi` / `pc` / `rail-pc` / `l3-off` 驻留 % | 静止时深度空闲 >90% | `WFI=8.83%`, `gold-c3=0.19%`, `gold-cluster1-c=86.07%` | `TBD`（`piano-cpuidle=3`） | `wfi=10.9%`, `pc=10.2%`, `rail-pc=75.1%`, **`l3-off=0.0%`**（`772 wakes/s`） | P4：若后台任务频繁落在 P 核，会显著抬高电压与漏电，且 SRB=1 会连带抬高 dom2。 |
| **cpuidle（X 核 7）** | `wfi` / `pc` / `rail-pc` / `l3-off` 驻留 % | 静止时深度空闲 >95% | `WFI=0.52%`, `gold-plus-c3=0.0%`, `gold-plus-clust=98.85%` | `TBD`（30 s RAM 短测曾见请求 2304 MHz、回读 2458 MHz） | `wfi=6.0%`, `pc=5.5%`, `rail-pc=87.0%`, **`l3-off=0.0%`**（`87 wakes/s`） | P4：`erhai` 实测后台线程跑超大核多耗 25–70%。确认 X 核在静止时是否进入 `rail-pc` 且零后台驻留。 |
| **CPU 调频** | 3 簇实测频率 `E/P/X MHz` 与 `gov` | 静止回落到最低 OPP（~307/384/614 MHz） | `TBD`（见原始 JSON `cpufreq`） | 2026-12-18 RAM 短测 30 s：`1478 / 2362 / 2458 MHz`（`muyu-cpufreq` 试验值，默认 0 固定） | `live=595/787/787 MHz`（`busy=23/3/0%`, `gov=0`） | P5：静止仍停留在中高电压档（704–800 mV 甚至以上，见 [MuyuThermalGuard.h](../drivers/soc/thermal/MuyuThermalGuard.h) VLUT 膝点）会白耗数百 mW。待切换到事件驱动/帧截止时间调频。 |
| **唤醒源** | 每秒唤醒次数（Top kext / IRQ / timer / SIGP / `IDLEW`） | 静止 <50–100 wakes/s | `TBD`（debugfs 未挂载） | 历史邮箱曾 1000 wakes/s；目前仅 `dmesg` 60 s 打印 `t/i/sw` 与 `sigp`，无统一排名 | **`2,929 wakes/s`（总计：`E=2,070, P=772, X=87`；`timer=1,974, ipi=955`）** | **核心根因**！P2：优先排查 E 簇 `1,558 timer/s` 来源（Q1 Wi-Fi PS、Q2 轮询消除、`Activity Monitor`/`sysmond`）。 |
| **DDR / 总线** | DDR 频率下限与 `MC0/SH1/SH0` BCM 投票 | 静止降到最低可维持 120 Hz 扫屏档位 | `hw_min=547 MHz`（`bwmon` & 大部分 `memlat` 投 `547 MHz`；末次汇总 `1555 MHz`） | `muyu-bus-dcvs=0`（默认关）；短测开启后仅见 H/M 档各 6 次（`kr=0`），缺少 Idle 档证据 | `TBD (pending CP1)` | P9：3.2K@120 Hz 扫屏带宽会抬高 DDR 下限。对齐 Android 的 idle DDR freq 与 ICC/BCM 投票，并确认 GPU 空闲 DDR 档位。 |
| **LLCC** | `ISLAND1`（SCID 12）与 GPU/显示切片状态 | 与原厂一致激活并保留所需方式 | `hw_min=300 MHz`（末次 `466.5 MHz`，`bwmon`/`memlat` 均为 `300 MHz`） | `board.toml` 仅配置 `llcc_mode=3`；内核检查 SM8635 13 路 `0x1fff` / bonus `0` | `TBD (pending CP1)` | P10：确认 GPU/显示切片是否实际激活，未激活会增加 DRAM 流量与功耗。 |
| **GPU** | 空闲频率、busy %、IFPC / rail-off | 静止进入 IFPC / 最低档 | **`255 MHz`**（`min/default_pwrlevel=10`）、`busy=0%`、`ifpc=1`、`idle_timer=80 ms`、`force_rail/clk_on=0` | 2026-12-18 mode 9 冷启动曾 GMU 失败；mode 0 GPU off 仍测得 39.2–47.5 °C | `TBD (pending CP1)` | 对比 mode 0（GPU off）与 mode 9（Adreno 开启）的 `load_mW` 差值，定位 GPU 自身静态/空闲开销与 DDR 联动。 |
| **显示** | 刷新率 / 静止降频（VRR） | 静止降至 60 Hz（144 Hz LCD 面板） | `120 Hz`（`mActiveModeId=1`；支持 7 档 `144/120/90/60/50/48/30 Hz`） | 持续跑 `120 Hz`（无静止降刷新率） | `TBD (pending CP1)` | P7：预计降至 60 Hz 省 150–200 mW 并顺带降低 DDR 带宽下限。用 `diff --toggle refresh_rate` 验证。 |
| **显示** | 亮度与 CABC（DCS `0x55`） | 与原厂一致开启 CABC | `bl=451/4095`（auto mode=1） | 未实现 CABC | `TBD (pending CP1)` | P8：LCD 平板开启 CABC 预计省背光功耗 5–15%。需先在 Android 抓出 CABC 节点与级别。 |
| **Wi-Fi / BT** | 802.11 Power Save 与 BT 空闲状态 | 关联空闲时开启 PS（省 100–300 mW） | **`Power save: on`** | 无 power-save 代码（`drivers/soc/wifi`）；BT 仍有轮询 | `TBD (pending CP1)` | P6：用 `diff --toggle wifi,bt` 直接测出 Wi-Fi/BT 开关带来的 mW 与 wake/s 差值。 |
| **用户态** | 后台进程 CPU 时间、`IDLEW/s` 与估算 mW | 静止后台接近 0% | `TBD (pending M1)` | `PerfPowerServices` 等后台服务历史曾空转占核 | `TBD (pending CP1)` | P11：用 `muyu-powertop` 的能量模型与 `IDLEW/s` 排名定位异常守护进程与动态壁纸开销。 |
| **灭屏待机** | L1（灭屏）与 L2（s2idle）功耗 | 接近原厂待机（几十 mW 级） | `TBD (pending M1)` | 无系统睡眠（[S2IDLE-SM8635-PLAN.md](S2IDLE-SM8635-PLAN.md) 仅离线规划） | `TBD (pending CP1)` | P12：长期目标为 L1 灭屏关 DPU/背光/GPU + Wi-Fi PS，L2 启用 PDC/RPMh s2idle，L3 探索 CX 塌缩。 |

## 3. 差分实验记录表（待 CP1 填充）

| 切换项 | 动作 | Baseline `load_mW` | Toggled `load_mW` | `Delta mW` | `Delta wake/s` | `Delta deep_idle %` | 备注 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `wifi` | `off` | `TBD` | `TBD` | `TBD` | `TBD` | `TBD` | 预计省 100–300 mW（开启 802.11 PS 目标区间） |
| `bt` | `off` | `TBD` | `TBD` | `TBD` | `TBD` | `TBD` | 验证 BT 轮询消除收益 |
| `refresh_rate` | `120 -> 60 Hz` | `TBD` | `TBD` | `TBD` | `TBD` | `TBD` | 预计省 150–200 mW |
| `gpu_min_freq` | `min` | `TBD` | `TBD` | `TBD` | `TBD` | `TBD` | 隔离 GPU 空闲 OPP 与联动 DDR 档位 |

## 4. 后续数据回填步骤

1. 在原厂 Android 上运行 [android_baseline.py](../tools/powertop/android_baseline.py)，将 JSON 摘要填入上表 `Android M1` 列。
2. 将 [muyu-cpuidle-raw-residency-sysctl.patch](../kernel/patches/xnu-12377.121.6/local/muyu-cpuidle-raw-residency-sysctl.patch) 合入内核并在 macOS 上运行 `muyu-powertop sample` 与 `muyu-powertop diff`，将结果填入 `macOS CP1` 列与差分表。
3. 根据实际差值对第 2 波优化项（P2/P6/P7/P8/P9/P10/P11）重新排序并记录 A/B 复测结果。

## 5. Wave 2 实机隔离 A/B 功耗扫描（`winZ` CP1，`Balanced` profile，`10.66.255.43`）

### 第一轮（`uptime 4..7 min`，含 `wakes/s` 与 `rail-pc %`）

| 开关项 | `load_mW` | `ΔmW` | `soc °C` | `wakes/s` | `timer/s` | `ipi/s` | `E rail-pc%` | 结论 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `baseline_balanced` | `5318` | `0` | `41.1` | `3464` | `2190` | `1273` | `38.7%` | 基线 |
| `gpu_idle_mode=1` (Q4) | **`5095`** | **`-223`** | `40.6` | `3092` | `2105` | `988` | `54.4%` | **强正收益**（两轮复现） |
| `gpu_idle_ddr_level=1` (Q4) | `5110` | `-208` | `40.6` | `3028` | `2020` | `1008` | `54.7%` | 待第二轮核对（见下表） |
| `cpu_deadline_dvfs=1` (#1) | **`5138`** | **`-180`** | `40.5` | `3260` | `1918` | `1342` | `52.0%` | **强正收益** |
| `edge_three_pset=1` (V1) | **`5145`** | **`-173`** | `40.9` | `4160` | `2400` | `1760` | `42.2%` | **正收益** |
| `cpu_governor=1` (V1) | `5238` | `-80` | `41.0` | `3721` | `2133` | `1588` | `49.8%` | 小幅正收益 |
| `cabc=1` (Q5) | `5247` | `-71` | `40.9` | `3314` | `2191` | `1123` | `53.1%` | 正收益 |
| `wifi_ps=1` (Q1) | `5277` | `-41` | `41.2` | `3822` | `2262` | `1560` | `45.6%` | 小幅正收益（待补测 RTT） |
| `bg_qos_ecore_pin=1` (Q3) | `5423` | **`+105`** | `41.6` | `4730` | `2049` | `2681` | `37.4%` | **退化（IPI 激增，保持关闭）** |
| `combo(Q1+Q5+Q3+V1)` | **`4920`** | **`-398`** | **`40.4`** | **`2991`** | **`1821`** | **`1170`** | **`52.6%`** | **首次跌破 5.0 W** |

### 第二轮（`uptime 7..9 min`，Q4 DDR 档位隔离扫描，后因 Mac `en0` 切换网段中断）

| 开关项 | `load_mW` | `ΔmW` | `soc °C` | 结论 |
| --- | --- | --- | --- | --- |
| `base_0` | `5228` | `0` | `40.2` | 基线 |
| `gpu_idle_ddr_level=1` | `5263` | `+35` | `41.2` | 较高档位单调增耗 |
| `gpu_idle_ddr_level=3` | `5288` | `+60` | `40.0` | 较高档位单调增耗 |
| `gpu_idle_ddr_level=6` | `5326` | `+98` | `40.4` | 较高档位单调增耗 |
| `gpu_idle_mode=1` | **`5121`** | **`-107`** | `40.1` | **再次确认正收益** |
| `gpu_idle_mode=1 + ddr=1` | `5206` | `-22` | `40.2` | 优于默认但逊于 `ddr=0` |
| `gpu_idle_mode=1 + ddr=6` | `5226` | `-2` | `40.4` | 抵消收益 |
