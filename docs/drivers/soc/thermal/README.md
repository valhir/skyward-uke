# MuyuThermal（SM8635 cliffs）

独立的 IOResources 常驻服务，KC 顺序为 MuyuThermal → MuyuGpu → PianoVideo。温控线程不等待 GPU 注册。启动时先采温，再按温控上限申请 CPU 档位，SMP 就绪或 500 ms 超时后按需补投，在 6 s 和 30 s 记录各簇请求及硬件回读。前 35 s 预热，之后依据 cpuidle 忙碌率（缺失时使用 timer/SGI 增量）、触摸、合成提交和 GOP 换帧调频。

## 硬件边界

| 设备 | 基址 | 用途 |
| --- | --- | --- |
| TSENS0 | 0x0c228000 | 14 路，s1–13 计入 CPU |
| TSENS1 | 0x0c229000 | 16 路，s1–3 计入 CPU，s8–11 计入 GPU，s12 video，s13 DDR，s14–15 camera |
| TSENS2 | 0x0c22a000 | 5 路，s0 为 AOSS，s1–4 为调制解调器，计入 SoC 最高温 |
| EPSS dom0 / dom1 / dom2 | 0x17d91000 / 0x17d92000 / 0x17d93000 | A520 ×3 / A720 ×4 / Prime-X4 ×1 |

每个窗口 4 KiB。TSENS 只读。EPSS 仅在域启用、LUT 有效且请求非零时写 PERF_STATE。禁止映射或写入 0x17d90000。移除了旧的 L3 投票和解除代理后强制写入索引 5 的探测。

所有 BCM 和 ARC 操作经 XNU 的 `piano_rpmh_write_batch(0, ...)` 提交 ACTIVE 票。该函数内部获取并释放与 PianoVideo 共用的 `sm8750_rpmh_drv2_owner`，对应 SM8635 APSS RSC DRV-2 0x17a20000。驱动不自行获取该锁，不直接读写 TCS，也不改 SLEEP/WAKE 缓存。动态角点仅在 cmd-db 解析完整、解除代理成功且所有档位均能匹配时启用。

## 启动参数

| 参数 | 默认值 | 行为 |
| --- | --- | --- |
| `muyu-cpufreq` | 0 | 0 仅在紧急高温时降频，非零按 LUT 百分比请求，最高 100 |
| `muyu-cpufreq-mid` | 65 | 中档，受基础上限约束 |
| `muyu-cpufreq-prime` | 基础值 | Prime 上限，0 沿用基础值 |
| `muyu-cpufreq-idle` | 0 | 0 固定基础请求并接受温控，非零启用按负载调频 |
| `muyu-bus-dcvs` | 0 | 1 从第 6 秒开始对 MC0、SH1、SH0 投票 |
| `muyu-rpmh-unproxy` | 0 | 1 显式解除启动代理并投 MXC/MX/CX，2 另允许随总线档位调整 CX/MX |
| `muyu-thermal-off` | 0 | 1 跳过 TSENS 及热限制，CPU 与总线仍按各自参数工作 |
| `muyu-thermal-shutdown` | 1 | 1 允许 ≥107°C 持续 1s 时执行一次有序停机，0 仅记录临界事件（调试关闭） |
| `muyu-thermal-performance` | 1 | 1 在有效外接电源下选择高性能上限，仍服从温控、低电量和用户设置 |

## 热保护与降频

正常亮屏每 500 ms 采样，灭屏每 1000 ms 采样。GPU ≥85°C 或 SoC ≥100°C、热保护阶段非零、平滑限频带非零、临界通道失读时，采样目标间隔为 15 ms。温度退出快采有 3°C 滞回，还需退出全部降频阶段。周期是线程调度目标，非硬实时保证。SM8635 尚未验证中断路由和阈值寄存器归属，保留只读轮询，不改中断掩码和固件阈值。

- 平滑降频从 85°C 起。SoC ≥105°C 或 GPU ≥97°C 进入紧急档，已启用的三簇调频请求 LUT[0]，GPU 上限为 L1。紧急档退出阈值分别为 98°C 和 90°C，后续逐档解除。
- 对 35 路分别计时。仅同一通道连续 ≥107°C 满 1000 ms，且每次均有硬件 VALID、相邻采样间隔 ≤250 ms，才确认临界。跨通道、休眠长间隙、降温和失读都会中断计时。重复但没有 VALID 的读数只用于限频。曾经临界的通道失读时保留最低上限，直到该路重新有效且低于 107°C。
- 默认仅限频并记录。显式启用停机时，通过 XNU `reboot_kernel(RB_HALT, ...)` 走有序关闭流程，单次启动至多调用一次。`muyu-cpufreq=0` 时，SoC 温度达到 105°C 也会向最低档投票，之后不主动升频。此保护与停机开关独立。不要通过加热平板验证停机。
- GPU 上限变化时主动通知 MuyuGpu，唤醒 DCVS，优先级高于 Touch Boost、Frame Floor 和用户设置的最低档。模式 9 的固定频率路径在 GPU 启动完成后由 GPU 自身的桥接线程执行降档与恢复。MuyuThermal 不写 GMU 寄存器。

## 场景策略

以下是 LUT 百分比的初始上限，最终取用户上限、场景上限和热限制的较小值。实机调优仍待验证。

| PowerProfile | A520 / A720 / X4 | 条件 |
| --- | --- | --- |
| performance | 100 / 100 / 100 | AC 且高性能请求 |
| ac | 100 / 85 / 80 | 正常外接电源 |
| battery / unknown | 100 / 70 / 60 | 电池或遥测不可用 |
| low | 48 / 48 / 40 | 低电量、告警或低功耗模式 |
| park | 25 / 20 / 15 | 面板关闭或 Sm8750Policy 假息屏 |

读取 MuyuPowerSource 发布的 AppleSmartBattery。TelemetryValid 有效时按 ExternalConnected、AtWarnLevel、AtCriticalLevel 和 CurrentCapacity 选择策略。电池 ≤15% 进入低电量，升至 >18% 解除。支持可选 LowPowerMode / HighPowerMode。当前电源驱动的 MuyuPowerActiveMode 表示主动充电控制，不能用来证明系统开启了高性能模式。

电池 Temperature 从百分之一摄氏度转为十分之一摄氏度。PMIC 仅接收有明确单位的可选 PmicDieDeciC。当前电源驱动没有该数据源，故 PmicTempValid 为假，缺失温度在内部表示为 -2049，IORegistry 中移除对应属性。没有使用未验证的 SPMI/ADC 访问，也不会用电池或充电器温度代替 PMIC。两个参考值均不参与 SoC 停机判定。

面板状态由 NativeGopDisplay 的 piano-display-power 通知提供，假息屏由 Sm8750Policy 的 muyu-thermal-blank 通知提供。灭屏跳过核心负载扫描，抑制帧和按键升频，已启用的总线切到 Idle，保留本地保护定时器。亮屏、MuyuTouch 触控及 PianoInput 按键可直接唤醒调频线程，触摸保持 600 ms，持续拖动保持 1200 ms。GOP 首帧会唤醒线程，连续帧合并唤醒，交互窗口保持 2 s。模式 0 不依赖 GPU 工作线程。

MuyuGpu 通过 `muyu-thermal-gpu` 交换提交计数、上限、帧截止事件计数及 Park 状态。桥接线程正常每 100 ms 同步，无热限制且灭屏时降至每秒一次。推送和查询通过原子变量协调。线程自耗时来自 thread_get_runtime_self，按同一窗口内 Mach 时间占比从对应核心忙时占比中扣除，避免把 CNTVCT 与 Mach 时基直接相减。跨核迁移时不猜测归属。无 cpuidle 数据时退回事件增量，不把它作为固件钳位的证据。

## 观测和 persistent 构建

```bash
sysctl -n machdep.muyu_thermal
ioreg -r -c MuyuThermal -l
tools/build collection --persistent-data --output "$HOME/muyu-build/thermal-check" --inputs "$HOME/muyu-inputs"
```

sysctl 为只读、定长检查的字符串快照。读取只复制缓存，不触发 MMIO。各域顺序为 A520 / A720 / X4，温度字段为有符号十分之一摄氏度，频率单位 MHz。IORegistry 的 Cpu0/1/2LiveMHz、RequestMHz 和 ClampEpisodes 分别对应 live_MHz、request_MHz 和 clamp_episodes。亮屏约 250 ms 刷新频率，灭屏约 1 s，状态变化时提前刷新。SampleTimeMs 是最近一次 TSENS 采样的单调时间。

仅在 CpuBusyValid 为真（busy_valid=1）时计数。钳位观测使用 PERF_STATE 对应的 LUT 频率与 DOMAIN_STATE 实测值。仅当簇平均忙时 ≥50%、请求不变、实测低于请求的 80% 至少 100 ms 时计一次，回到 ≥85% 后可重新计数。负载消失、请求改变、无效频率或长间隙使连续窗口失效。该指标是疑似 LMh/DCVSH 事件数，无法仅凭这些寄存器区分固件限频、其他电源限制或瞬态。

## 日用默认值评估

2026-12-18 暂保留四项默认 0。[收官清单](../../../archive/RAM-CLOSEOUT.md) 使用显式试验值。每次仅提升一项并复测冷启动和回退，继续使用 bootArg 解析显式 0。

- CPU 最先评估 80/70/72/15（基础、中档、Prime、空闲）。单改基础值会留下 idle=0 的固定请求。先补 GOP、Park 唤醒、AC 往返和长稳下的请求、回读、钳位及能耗对照。
- 总线候选 1。现有 H/M 成功样本有限，需见 Idle 和恢复，并排除视频并发时 DRV-2 超时。
- unproxy 单独对照 0、1、2。解除代理与动态调轨分开验收，先确认冷启动可重复、GMU 失败不随配置复现，再考虑 1。仅 kr=0 不足以默认开启 2。
- shutdown 保持 0。需验证失读、瞬态误触发、持续阈值与单次停机路径，使用合成样本和受控模拟，禁止加热。关闭常规调频用 `muyu-cpufreq=0 muyu-bus-dcvs=0 muyu-rpmh-unproxy=0 muyu-thermal-shutdown=0`，保留 TSENS。

## 门禁和纯 RAM 对照

在仓库根目录执行。以下示例使用本机现有的 Metal V2 数据种子和配套信任缓存。需要设备已有匹配的只读系统卷。使用普通 KC、易失 Data 和 fastboot 临时启动，不刷写分区，不使用持久 Data 或 ESP。

```bash
set -eu
drivers/soc/gpu/macos/tests/run-host-tests.sh
drivers/soc/thermal/tests/run-host-tests.sh
out="$HOME/muyu-build/thermal-check"
inputs="$HOME/muyu-inputs"
metal="$HOME/muyu-build/native-metal-v2"
tools/build collection --output "$out" --inputs "$inputs"
for mode in 0 9; do
  tools/build boot --output "$out" --inputs "$inputs" --reset-after 300 \
    --data-seed "$metal/scratch-data-nmv2-ram.img" \
    --trust-cache "$metal/apple-gpu-nmv2.trustcache" \
    --boot-arg data-persist=0 --boot-arg "sheng-gpu-power=$mode" \
    --boot-arg sheng-gpu-dcvs=1 \
    --boot-arg muyu-cpufreq=80 --boot-arg muyu-cpufreq-mid=70 \
    --boot-arg muyu-cpufreq-prime=72 --boot-arg muyu-cpufreq-idle=15 \
    --boot-arg muyu-thermal-off=0 --boot-arg muyu-bus-dcvs=1 \
    --boot-arg muyu-rpmh-unproxy=2
  cp "$out/boot.img" "$out/thermal-$mode.img"
done
```

1. 在 fastboot 模式执行 `fastboot boot "$out/thermal-0.img"`。完成采集、重启并回到 fastboot 后再执行 `fastboot boot "$out/thermal-9.img"`。保持相同环境温度、供电和负载顺序。
2. 两轮都确认 `sysctl kern.bootargs` 的模式及 `data-persist=0`。保存启动日志中 MuyuThermal、MuyuCpuFreq、MuyuRpmh、MuyuBusDcvs 和 MuyuGpu 行。用 `ioreg -r -c MuyuThermal -l` 每 2 s 采一次。检查 TsensMapMask 和 EpssMapMask 均为 7、SampleTimeMs 递增、ValidSensors 满读为 35、SensorFallback 为假。SocMaxDeciC 是有符号 32 位的十分之一摄氏度。Cpu0/1/2TargetPct 为策略请求，实际 MHz 以 EPSS 日志为准。
3. 预热结束后静置 15 s、滚动 15 s、静置 15 s，再施加相同的短时 CPU 负载。模式 0 应有 GPU off 日志，FrameEvents 与 CompositorSubmits 为零，GOP、触摸和 CPU 负载仍能改变请求。模式 9 应有 Adreno 启动日志，合成时计数增长且 FrameFloor 生效。停止交互后检查保持窗口退出及 BusTier 的 H/M/I 变化，BusVoteResult 应为 0。核对解除代理 kr=0 和 dyn-rails 日志，出现超时或 TCS 错误即停止测试。
4. 对比 ThermalStage、SmoothBand、gpuCapLevel 与温度曲线。正常低温允许档位一直为 0。用主机合成样本验证高温、滞回和失读保护，无需使实机过热。若有已验证的 PianoVideo 并发负载，重复两轮并检查 DRV-2 超时、视频异常及 GPU 卡死。
5. 重复 AC 插拔与正常低电量场景，检查 PowerProfile、OnAC、PowerValid、BatteryPercent、温度、请求和回读。亮屏、真实灭屏与短按假息屏分别观察 60 s。检查 Park 时无帧升频、温度仍刷新，唤醒后有交互响应。将能耗、拖动丢帧和钳位次数与相同亮度、负载、供电的旧版对照。已有短测见下节，完整现场对照仍待采集。

## 2026-12-18 易失 RAM 实测

设备 <target-unit>，诊断 KC 仅允许指定 NVRAM 日志窗口写入。下表对应 300 秒复位配置，采集提前结束。摘要为 1 MiB 原始 DBGC 的 SHA-256 前八位。没有同轮 sysctl 或 IORegistry 快照。

| GPU 模式 | DBGC | 6 条温控快照的温度范围 | 30 s A520 / A720 / X4 实测 MHz | 已记录的总线投票 |
|---|---|---|---|---|
| 0 | 6b7b16ab | 39.2–47.5 °C | 1478 / 2362 / 2458 | H、M 各 6 次，全部 kr=0 |
| 9 | 1057a86e | 45.6–48.7 °C | 1478 / 2362 / 2458 | H、M 各 6 次，全部 kr=0 |

两轮均见 tsens0/1/2=ok、三域 EPSS 读回、valid=35、fallback=0、stage=0、band=0 和 500 ms 周期。映射证据对应两个掩码均为 7，属性值待现场读取。模式 0 有 GPU off 及 A520 从 1594 到 1478 MHz 的读回。电池与 AC 分别出现 65/70/60 和 65/80/72 的目标百分比。两轮 unproxy 均 kr=0。BusVoteResult 使用同一批命令的返回码，常规成功日志仅打印前 12 次，失败另记。日志可能拼行，按标记匹配。

X4 在 30 s 请求 2304 MHz、读回 2458 MHz。单点偏差不能判定固件钳位。缺少亮灭屏配对、Park、ClampEpisodes 及高温负载证据，保留当前阈值。模式 9 的 GMU 冷启动失败，不能用于判断正常渲染下的热余量。
