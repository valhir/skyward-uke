<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# SM8635（`muyu`）`s2idle` / `xo.lvl` / BCM 电源与休眠移植规划

> **状态声明**：全离线设计与差距审计文档，**未在 `muyu` 实机验证**。本仓默认保持 `sleep-disabled = 1`（见 [board.toml](../../boards/muyu/board.toml) `[adt.defaults.u32]`），[MuyuSleep.h](../../drivers/common/policy/MuyuSleep.h) 亦强制 `sleepEnabled = false`、`hallRouteVerified = false`、`hallWakeEnabled = false`、`sdamWritesAllowed = false`。本文档不授权开启 `piano-sleep=1`、写入 PMIC `SDAM2` 或刷写任何分区。

本文基于离线只读核查的 `yzddmr6/onepluspad-2pro-macos`（`erhai`，`v0.13.1` / `9cf8c02`）克隆，精确清点其 `s2idle` / `xo.lvl` / BCM / SoCCP / RTC / cpuidle 补丁与关键驱动提交，逐项对照本仓现状，列出 SM8635（`cliffs` / `muyu`）映射与**严禁盲抄**的 SM8750 魔数项，并给出分阶段验证计划与风险矩阵。

---

## 1. 上游 `erhai` 电源/休眠补丁精确盘点

经离线核对上游 `kernel/patches/xnu-12377.121.6/local/` 与本仓同名目录及双方 `series` 文件，精确数量如下：

- **上游 `local/` 目录中全部休眠/电源/PMIC/RPMh/PDC/SoCCP/RTC/cpuidle 相关补丁共 25 笔**（另含 `sm8750/k27/` 基础补丁 `0053`、`0054`、`0056`、`0057`、`0060`、`0061`、`0062`、`0064`、`0069`）。
- **本仓 `muyu` `local/` 已同步其中 18 笔**（其中 `arm64-cap-s2idle-duration-when-erhai-reset-after-is-active.patch` 在本仓名为 `arm64-cap-s2idle-duration-when-piano-reset-after-is-active.patch`）。
- **上游 `local/` 有而本仓缺失的休眠/电源/诊断补丁精确为 8 笔**：其中 **7 笔核心休眠/电源补丁**在上游 `series` 第 `136–142` 行连续排列，另加 **1 笔**休眠卡死核诊断补丁（`bbfaf9e`）；此外上游另有 **4 笔关键驱动层提交**（Wi-Fi PCIe0、BT UART、GPU 时钟、SoCCP remoteproc）。

### 1.1 本仓缺失的 8 笔上游 `local/` 补丁逐项清单

| # | 上游补丁文件名（`kernel/patches/xnu-12377.121.6/local/`） | 上游提交 / `series` 行 | 核心机制 | 本仓现状与差距 | SM8635 移植前核查要求 |
| --- | --- | --- | --- | --- | --- |
| 1 | `arm64-withdraw-boot-chain-and-unused-HLOS-BCMs-in-the-sleep-.patch` | `77e8098` / `#136` | 启动前读取 APPS DRV-2 全部 `ACTIVE` TCS（即使 `CMD_ENABLE` 已清零），把非 keepalive BCM 记为“清醒保留、睡眠置 `0`”；将其余 Linux HLOS BCM 预置 `sleep_val = 0`；不再沿用启动链 `SLEEP` TCS 中 BCM/ARC 旧字 | 本仓已有 [arm64-withdraw-non-keepalive-BCMs-on-sleep-and-dump-RPMh-TCS.patch](../../kernel/patches/xnu-12377.121.6/local/arm64-withdraw-non-keepalive-BCMs-on-sleep-and-dump-RPMh-TCS.patch)（仅撤回本内核写过的 BCM），**未撤回**启动链遗留与未使用的 HLOS BCM | 须对照 SM8635（`cliffs`）`cmd-db` 与原厂 `icc`/`bcm-voter` 列表重建 HLOS BCM 清单；**严禁盲抄** SM8750 BCM 集合 |
| 2 | `arm64-feed-the-s2idle-watchdog-from-the-PMIC-RTC-alarm.patch` | `986fe2f` / `#137` | CX 折叠后 CPU vtimer 中断无法唤醒 SoC；改用 PDC 路由的 PMIC RTC alarm 每 `10 s` 唤醒喂 Gunyah 看门狗（上游假设 bark `30 s` / bite `32 s`），并在 SDAM2 `0x6f` bit 5 记录“首轮 idle 已返回” | **缺失**。本仓仅保留 vtimer 喂狗，CX 折叠后若看门狗仍运行将触发无取证复位 | 须核实 `muyu` Gunyah 看门狗 bark/bite 时长、SMC ID、PMK8550 RTC alarm PDC 路由及 SDAM2 可写偏移（**禁止**盲写 `0x6f`） |
| 3 | `arm64-hold-the-SoCCP-s-bus-path-asleep-until-it-parks-in-D3.patch` | `409014f` / `#138` | 上游读取 TCSR `0x1fda000` 判定早期 SoCCP 是否进入 `D3`；进入前在 `SLEEP` 集合保持 `aggre2 -> EBI1`（`SN3`/`SN0`/`SH1`/`SH0`/`MC0`/`ACV` `1200 kB/s`）与启动链总线投票，并提供不入缓存的代理 ARC 投票接口 | **缺失**（仅在 `arm64-observe-s2idle-sleep-blockers-and-reserve-LLCC-ISLAND1.patch` 观察表含 `{ "soccp", 607u, 19u }`） | **高危禁盲抄**：SM8635 是否存在独立 SoCCP、其 D-state TCSR 物理地址、BCM 路径及 SMEM/SMP2P 项均**待 `muyu` 实时 FDT / 原厂固件核实** |
| 4 | `arm64-keep-the-SoCCP-gate-open-once-its-image-has-parked.patch` | `f3f24ba` / `#139` | 首次在 suspend 入口读到 `D3` 后永久锁存“门控已打开”，避免 CX 折叠后寄存器读回 `0x1` 导致后续休眠无法再折叠 CX | **缺失**（依赖 #3） | 与 #3 绑定评估；若 `muyu` 无同类 early SoCCP 或读值语义不同则不得照搬 |
| 5 | `arm64-vote-xo.lvl-on-at-every-wake-as-Linux-s-clk-rpmh-does.patch` | `bfbe208` / `#140` | 在 `cmd-db` 种子初始化时将 `xo.lvl` 设为 `wake_val = 3`、`sleep_val = 0`（对标 Linux `clk-rpmh` `bi_tcxo`），避免首次休眠后清醒态 APPS 端失去 XO 投票 | **缺失**。本仓 [arm64-add-unified-SM8750-RPMh-transport-sleep-cache-and-TCS-.patch](../../kernel/patches/xnu-12377.121.6/local/arm64-add-unified-SM8750-RPMh-transport-sleep-cache-and-TCS-.patch) 已识别 `"xo.lvl"` 名称，但未设 `wake_val` 常量 | 须核实 SM8635 `cmd-db` 中 `xo.lvl` 资源名与原厂 `clk-rpmh` 对应的有效档位值（`3` 是否等同 `RET`/开启） |
| 6 | `arm64-honour-a-driver-s-sleep-cancel-without-a-boot-argument.patch` | `9b3671f` / `#141` | 只要系统处于 `s2idle` 控制下，无条件响应驱动经 `IOPMrootDomain` 发起的休眠取消请求，移除 `sleep-cancel=1` 开关门槛（避免 GPU 等驱动失败后系统仍强行休眠） | **缺失**。本仓 `arm64-make-PMIC-RTC-SDAM-offset-and-s2idle-wake-GPIOs-config.patch` 与 `arm64-harden-s2idle-pon-kbd-wake-and-lid-reopen-cancel.patch` 仍依赖 `piano-sleep-cancel` | **机制通用、低风险**，可作为无硬件地址依赖的独立补丁优先评估移植 |
| 7 | `arm64-keep-a-cpuidle-level-through-pending-wakeups-drop-it-o.patch` | `8727b9f` / `#142` | 仅在 PSCI `CPU_SUSPEND` 返回 `INVALID_PARAMETERS`（`-2`）时禁用该档位；不再因 `DENIED` 或 `<10 us` 快速返回（已有挂起唤醒）而误关整档 cpuidle | **缺失**（且本仓存在 `muyu-sm8635-cpuidle-psci-powerdown.patch` 与 `muyu-wave18..20` 自定义 cpuidle 补丁，需防逻辑冲突） | **机制通用**，须结合本仓 `muyu-sm8635-pm-audit-fixes.patch` 对 `cliffs` 电源域状态（`pc`/`rail-pc`/`l3-off`）的约束逐行合并 |
| 8 | `arm64-print-what-a-CPU-that-stops-taking-interrupts-was-doin.patch` | `bbfaf9e` /（未列于 `136–142`，系辅助诊断） | 当某核心在 1 s 内未 park、未停中断或唤醒超时时，纯内存打印 `stuck` 诊断 verdict（`answers`/`in-idle`/`in-irq`/`in-thread`），并在 guard 复位前留存控制台缓冲 | **缺失** | 可选诊断补丁；注意本仓 `ramoops` 布局为 `1 MiB pstore-console + 3 MiB muyuPkg FD`（见 [muyu.dts](../../boards/muyu/muyu.dts)），转存逻辑不可直接照搬 SM8750 panic 区地址 |

### 1.2 上游已同步的 18 笔 `local/` 电源/休眠补丁（本仓已有）

本仓 `kernel/patches/xnu-12377.121.6/series` 已包含以下 18 笔上游同源补丁（外加本仓 `muyu-sm8635-rpmh-drv2-pa.patch`、`muyu-sm8635-cpuidle-psci-powerdown.patch`、`muyu-sm8635-pm-audit-fixes.patch` 及 `muyu-wave18..23`）：

- `arm64-make-PMIC-RTC-SDAM-offset-and-s2idle-wake-GPIOs-config.patch`
- `arm64-cap-s2idle-duration-when-piano-reset-after-is-active.patch`（对应上游 `erhai-reset-after` 同名补丁）
- `arm64-keep-a-time-set-in-the-PMIC-RTC-s-offset-cell.patch`
- `arm64-observe-s2idle-sleep-blockers-and-reserve-LLCC-ISLAND1.patch`
- `arm64-align-LLCC-ISLAND1-views-with-llcc-qcom.patch`
- `arm64-add-unified-SM8750-RPMh-transport-sleep-cache-and-TCS-.patch`
- `arm64-add-unified-PDC-wakeup-for-Hall-GPIO-PMK8550-RTC-and-P.patch`
- `arm64-record-s2idle-elapsed-time-and-poll-count-in-PMIC-SDAM.patch`
- `arm64-wait-for-fresh-IRQ-and-order-cleanup-in-RPMh-active-TC.patch`
- `arm64-withdraw-non-keepalive-BCMs-on-sleep-and-dump-RPMh-TCS.patch`
- `arm64-dump-DISP-RSC-status-and-TCSes-on-sleep-entry.patch`
- `arm64-drain-IPCC-doorbell-in-s2idle-without-waking-and-count.patch`
- `arm64-preserve-mmcx-sleep-vote-and-log-ddr-stats.patch`
- `arm64-harden-s2idle-pon-kbd-wake-and-lid-reopen-cancel.patch`
- `arm64-validate-PMIC-RTC-count-across-carry-retries.patch`
- `arm64-export-serialized-PMIC-SDAM-read-write-helpers.patch`
- `arm64-pack-wake-IRQ-and-collapse-flags-into-SDAM2-0x68.0x6f.patch`
- `arm64-record-how-the-last-session-ended-in-a-PMIC-SDAM-byte.patch`

> [!NOTE]
> 上述补丁虽已入树，但在 `muyu` 上均受 `piano-sleep=1` 默认关闭保护；其中 **SDAM2 偏移（`0x50..0x57` vs `0x68..0x6f`）与部分 `PDC`/`RPMh`/`SMEM` 细节仍需对照 `muyu` 实时 FDT 全面复核**，不得以“补丁在树”视作实机已验证。

### 1.3 上游 4 笔关键驱动层休眠提交对照

| 上游提交 | 子系统与主题 | 本仓对应现状 | 结论与差距 |
| --- | --- | --- | --- |
| `46a19dd` | `wifi: suspend PCIe0 in Linux's order before the radio parks`（MSI off + 芯片软复位 → `PME_Turn_Off`/L2 轮询 → `PERST#` 1 ms → `WLAN_EN` low → rails owner bit → PHY/控制器时钟 → NoC 投票 → 电源域） | [PianoWifi.cpp](../../drivers/soc/wifi/PianoWifi/PianoWifi.cpp) 仅有 `piano-wifi-sleepoff`（`0/1/2`）与 `gStopWhy = "suspend"` 回调；[WifiBringup.h](../../drivers/soc/wifi/PianoWifi/WifiBringup.h) 无 `PME_Turn_Off`/L2 轮询有序关机序列；仓库无 `drivers/soc/wifi/tests/` | **本仓缺失**。须对照 `muyu` PCIe0（`qcom,pcie@1c00000`）与原厂 `pci-msm-drv.ko` 补齐有序下电及主机单测 |
| `0e11b71` | `bluetooth: keep WCN7860 powered and park GENI UART across system sleep`（`SleepMode::kParkUart`、`uartSuspend`/`uartResume`、`Sm8750BtTtyState.h`） | **本仓主体已合入**：[BtBringup.h](../../drivers/soc/bluetooth/BtBringup.h) 已含 `SleepMode`、`uartSuspend()`、`uartResume()`（已标注 `QUP1 SE2`），[Sm8750Bluetooth.cpp](../../drivers/soc/bluetooth/Sm8750Bluetooth.cpp) 已接入，`sleep_resume_host.cpp` 存在 | 存在残留注释（[sleep_resume_host.cpp](../../drivers/soc/bluetooth/tests/sleep_resume_host.cpp) 仍写 `QUP2 SE6`/`SE6`，而 [BtHw.h](../../drivers/soc/bluetooth/BtHw.h) 为 `QUP1 SE2`）；且**尚未在 `muyu` 实机 `s2idle` 验证** |
| `2b03ccd` | `gpu: park the GPU clock sources on XO at power-off, as Linux does`（SM8750 GPUCC GMU/hub RCG 停泊 XO、`always-on` 分支保持使能） | 本仓目标 GPU 为 **Adreno 735（`gen7_11_0`）**，GPUCC 偏移与 SM8750 不同（见 [board.toml](../../boards/muyu/board.toml) `[gpu]`） | 仅可借鉴“下电停泊 XO、保持 AON 分支”的**原理**，寄存器偏移与分支列表必须依据 `muyu` `gpucc` 原厂驱动独立核实 |
| `6ac2852` | `power: start the SoCCP's image so that it parks in D3`（加载 `soccp.mbn`、PAS 51、SMP2P pid 19） | 本仓未实现 SoCCP remoteproc 启动逻辑 | **待 `muyu` 实时 FDT / 原厂固件核实**是否存在独立 SoCCP 映像与启动协议 |

---

## 2. 本仓子系统现状对照

| 模块 | 文件位置 | 当前能力 | 与 `s2idle` 的差距 |
| --- | --- | --- | --- |
| 电源策略与离线模型 | [Sm8750Policy.cpp](../../drivers/common/policy/Sm8750Policy.cpp)、[MuyuSleep.h](../../drivers/common/policy/MuyuSleep.h)、[muyu_sleep_host.cpp](../../drivers/common/policy/tests/muyu_sleep_host.cpp) | 默认 `sm8750-policy=2`（兼容别名 `piano-policy`）+ `sm8750-policy-blank=1`（无系统睡眠时短按电源键切背光/触控熄屏）；`MuyuSleep.h` 提供纯主机模拟状态机（仅允许 `power` 唤醒，禁写 SDAM `0x50..0x57`） | 未对接真实 `piano-sleep=1`、无盖板/USB/键盘多唤醒源实证、无真实 MMIO/PSCI/SDAM 回调 |
| 蓝牙（WCN7850 UART） | [BtBringup.h](../../drivers/soc/bluetooth/BtBringup.h)、[BtHw.h](../../drivers/soc/bluetooth/BtHw.h)、[BtRpmh.h](../../drivers/soc/bluetooth/BtRpmh.h)、[Sm8750Bluetooth.cpp](../../drivers/soc/bluetooth/Sm8750Bluetooth.cpp)、[sleep_resume_host.cpp](../../drivers/soc/bluetooth/tests/sleep_resume_host.cpp) | 已实现 `kParkUart`、`uartSuspend()`/`uartResume()`、IBS 状态机、`Sm8750BtTtyState.h` 及 `sleep_resume_host` 主机测试；`BtHw.h` 已改 `QUP1 SE2`（`0x888000` / wrapper `0x8c0000`） | 缺 `muyu` 实机休眠/唤醒回归（尤其 CX 折叠后 `QUP1 SE2` 恢复及 `3.2 Mbps` 吞吐）；`sleep_resume_host.cpp` 注释残留 `QUP2 SE6`；`BtRpmh.h` 共用 DRV-2 锁须与睡眠缓存刷新互斥 |
| Wi-Fi（WCN7850 PCIe0） | [PianoWifi.cpp](../../drivers/soc/wifi/PianoWifi/PianoWifi.cpp)、[WifiBringup.h](../../drivers/soc/wifi/PianoWifi/WifiBringup.h) | 已接电源树，支持 `piano-wifi-sleepoff=0/1/2`（level 8 默认 `2` 休眠断电重起） | 缺少上游 `46a19dd` 的 PCIe0 有序下电（`PME_Turn_Off`/L2、`PERST#` 1 ms 时序、NoC 与时钟退出顺序）及 `pcie_sleep_host` 单测；另有开机自动关联不稳定问题（见 [known-issues.md](../known-issues.md)） |
| 板级契约与 DTS | [board.toml](../../boards/muyu/board.toml)、[muyu.dts](../../boards/muyu/muyu.dts)、[sm8635.dtsi](../../boards/muyu/sm8635.dtsi) | 已核实 `spmi@0x0c400000`、`ramoops@0xa7000000`（1+3 MiB）、`splash_region@0xe3940000`、`pmk8550@0/sdam@7100` 子节点 `restart@48`/`wr_thermal-flag@58`/`alarm-log@76`、`wlan_en`/`sw_ctrl=80` 等 | `sleep-disabled = 1`；`[sleep]` 注释预留 `0x50..0x57` 仍待核实归属；霍尔 GPIO（`97` vs `99`）冲突待核实；缺少 `cliffs` RPMh/BCM/PDC/SoCCP/WDT 字段 |
| 内核 PM 基线 | [muyu-sm8635-rpmh-drv2-pa.patch](../../kernel/patches/xnu-12377.121.6/local/muyu-sm8635-rpmh-drv2-pa.patch)、[muyu-sm8635-pm-audit-fixes.patch](../../kernel/patches/xnu-12377.121.6/local/muyu-sm8635-pm-audit-fixes.patch) | 已修正 `apps_rsc drv-2` 至 `0x17A20000`、`LLCC v50`（`0x25800000`、`SCID 12` `0x1fffu`、4 banks、`3328 KiB`）、`piano-sleep=1` 显式 opt-in 门禁、`pc/rail-pc/l3-off` 延迟预算 | 仍标注 `GPIO80` 为 `WLAN SW_CTRL`、`PIANO_PDC_HALL_GPIO` 待实机 FDT 复核；`park/suspend` 对含 `POWER_DOWN` 位状态做了保守截断；缺失上述 8 笔上游 `local/` 补丁 |

---

## 3. SM8635（`cliffs` / `muyu`）映射清单与禁盲抄项

### 3.1 已有板级/FDT 锚点与待核实项对照

| 资源 | 上游 SM8750（`erhai`）参考值 | 本仓 `muyu`（SM8635）当前值 / 状态 | 结论 |
| --- | --- | --- | --- |
| `apps_rsc drv-2` 基址 | `0x16520000`（`apps_rsc@16500000`） | `0x17A20000`（`apps_rsc@17a00000`，`tcs-offset = 0xd00`） | **已核实差异**（见 [muyu-sm8635-rpmh-drv2-pa.patch](../../kernel/patches/xnu-12377.121.6/local/muyu-sm8635-rpmh-drv2-pa.patch)）；TCS 槽数/布局/`NCPT` **仍待 `muyu` 实时 FDT / 原厂固件核实** |
| `aop_cmd_db_mem` | `0x81C60000` | `0x81C60000`（沿用） | **待 `muyu` 实时 FDT / 原厂固件核实**（确认 `reserved-memory` 地址、大小与校验） |
| `RPMH_STATS` | `0x0C3F0000`（records `0x48`） | `0x0C3F0000`（沿用） | **待 `muyu` 实时 FDT / 原厂固件核实** |
| `xo.lvl` VRM/ARC 地址与激活档位 | `cmd-db` 查找 `"xo.lvl"`，`SM8750_RPMH_XO_ON = 3u` | 名称已列入扫描表，但**未设 `wake_val`** | **严禁盲抄**——地址、编码与开启档位均**待 `muyu` 实时 FDT / 原厂固件核实** |
| HLOS BCM 撤回清单 | SM8750 `bcm-voter` / `sm8750.c` 列表 | 未同步上游 #1 补丁 | **严禁盲抄**——须对照 `cliffs` `cmd-db` 与原厂互连驱动核实 keepalive / non-keepalive BCM |
| SoCCP D-state & remoteproc | TCSR `0x1fda000`、`soccp.mbn`、PAS `51`、SMP2P pid `19`、`aggre2->EBI1` `1200 kB/s` | 未实现 | **严禁盲抄**——是否存在独立 SoCCP、TCSR 地址、PAS ID、总线投票路径均**待 `muyu` 实时 FDT / 原厂固件核实** |
| PDC 基址与唤醒 IRQ | SM8750 `pdc` / Hall GPIO `80` / KBD GPIO `95` | [MuyuSleep.h](../../drivers/common/policy/MuyuSleep.h) 暂填 `pdc = 0x0b220000`、`pdcSpiConfig = 0x174000f0`、`lidGpio = 99`、`tableGpio = 100`；[board.toml](../../boards/muyu/board.toml) 实测 `GPIO80` 为 `WLAN SW_CTRL`（另注 Hall `97` 为继承值） | **严禁盲抄**——PDC 基址、SPI 配置、Hall/键盘/RTC/PON IRQ 号均**待 `muyu` 实时 FDT / 原厂固件核实** |
| IPCC 门铃 | `ipcc = 0x406000`、`ipccSpi = 229` | 暂沿用（[MuyuSleep.h](../../drivers/common/policy/MuyuSleep.h)） | **待 `muyu` 实时 FDT / 原厂固件核实** |
| LLCC `ISLAND1`（`SCID 12`） | v6：`0x26800000` / `0x26C00000` / `0x24800000`，`res = 0x7fffffff` | v50：`0x25800000` / `0x25034000`，`res = 0x1fffu`，`4` banks，`3328 KiB` | **已按 v50 修正**（见 [muyu-sm8635-pm-audit-fixes.patch](../../kernel/patches/xnu-12377.121.6/local/muyu-sm8635-pm-audit-fixes.patch)）；真实唤醒/CX 折叠效果仍待实机验证 |
| PMIC `SDAM2` 偏移 | `pmk8550@0/sdam@7100`：`0x68..0x6f`、`0x6f bit 5` | 实时 FDT 已见 `restart@48`、`wr_thermal-flag@58`、`alarm-log@76`；`[sleep]` 注释预留 `0x50..0x57`；`[usb.host]` 预留 `0x62..0x65` | 哪些字节真正归属 HLOS 可写、是否与原厂 NV 单元冲突均**待 `muyu` 实时 FDT / 原厂固件核实** |
| Gunyah PSCI & 看门狗 | `CPU_SUSPEND`、bark `30 s` / bite `32 s`、PING SMC `0x86000007` | [MuyuSleep.h](../../drivers/common/policy/MuyuSleep.h) 暂列 `pc = 0x40000003`、`rail-pc = 0x40000004`、`l3-off = 0x41000044` | `psci` 完整状态表（含域级参数、`POWER_DOWN` 位与 CX 折叠阈值）、Gunyah WDT SMC ID 与 bark/bite 时长均**待 `muyu` 实时 FDT / 原厂固件核实** |
| GPUCC / DISPCC 休眠停泊 | SM8750 GPUCC（Adreno 830）与 DISP RSC | `muyu` 为 Adreno 735（`gpucc@0x03d90000`）+ CSOT O81 双 DSI | **严禁盲抄**——两处 RCG/GDSC/AON 列表须对照 `muyu` `gpucc`/`dispcc` 原厂驱动核实 |

---

## 4. 分阶段验证计划（离线 → 只读核实 → 纯 RAM → 桌面）

1. **阶段 S0｜离线净化与零地址依赖补丁准备（无设备风险）**
   - 优先评估移植纯策略补丁 **#6**（无条件响应驱动 sleep-cancel）与 **#7**（cpuidle 仅 `INVALID_PARAMETERS` 禁用档位，并与 `muyu-sm8635-pm-audit-fixes.patch` 对齐）。
   - 清理 [sleep_resume_host.cpp](../../drivers/soc/bluetooth/tests/sleep_resume_host.cpp) 中残留的 `QUP2 SE6`/`SE6` 注释。
   - 补齐主机侧单元测试覆盖：`xo.lvl` 唤醒值策略、BCM 撤回表边界、PCIe0 有序下电模拟状态机（对标上游 `pcie_sleep_host.cpp`）。
2. **阶段 S1｜`muyu` 实时 FDT 与原厂模块只读核实（解锁全部“待核实”项）**
   - 离线解析已合法提取的 `muyu` 实时 FDT 与原厂模块（`rpmh`、`cmd-db`、`pdc`、`clk-rpmh`、`bcm-voter`、`qcom_soccp`/`pas`、`pci-msm-drv`、`gpucc`、`dispcc`、`gunyah-wdt`、`pmk8550_rtc`/`sdam`），形成带证据引用的 SM8635 常量表，并确认 `SDAM2` 无写入冲突后才允许解除 [MuyuSleep.h](../../drivers/common/policy/MuyuSleep.h) 的 `sdamWritesAllowed = false`。
3. **阶段 S2｜纯 RAM 临时启动单步探针（`data-persist=0`、`piano-nvram-log=0`、带安全 `piano-reset-after`）**
   - **严禁写入 `boot_a` 或持久卷**。依次验证：
     - S2a：只读观察 `cmd-db` / `RPMH_STATS` / `ACTIVE` TCS / `LLCC ISLAND1` / `SoCCP`（若存在）与 `SMEM sleep_stats`；
     - S2b：带 `piano-sleep-max=10` 短时定时 `s2idle`（仅电源键与 RTC alarm 唤醒，不启用 Hall/键盘）；确认 RTC alarm 喂狗正常、无看门狗咬死；
     - S2c：接入 #1（BCM 撤回）与 #5（`xo.lvl`），核对 `RPMH_STATS` / `DDR_STATS` 计数是否真实增长且唤醒后 XO/显示/UFS 正常。
4. **阶段 S3｜外设协同休眠/唤醒回归（仍限纯 RAM）**
   - 依次回归：蓝牙 `kParkUart`（含 CX 折叠后 `QUP1 SE2` 与 `3.2 Mbps` 恢复）、Wi-Fi `PCIe0` 有序下电与重连、Adreno 735 `gpucc` XO 停泊/恢复、CSOT O81 双 DSI / KTZ8866 背光 / NT36532E 触控、Iris `vpu30_2v` 与 ADSP/音频，并测试连续 `>= 20` 次休眠/唤醒循环。
5. **阶段 S4｜Hall / 键盘唤醒源与产品化开关评估**
   - 仅在阶段 S3 稳定且 Hall GPIO 与 PDC IRQ 经实时 FDT 100% 确认后，才逐项放开唤醒掩码；保持 `sleep-disabled` 默认策略直到 `daily` 与纯 RAM 验收均完成。

---

## 5. 主要风险与缓解措施

| 风险 | 严重度 | 缓解措施 |
| --- | --- | --- |
| 盲抄 SM8750 `SoCCP` `0x1fda000` / `xo.lvl` / `BCM` / `PDC` 魔数导致总线挂死或静默重启 | **高** | 在 S1 核实前禁止硬编码并保持 `sleep-disabled = 1`；所有未核实常量显式保留“待核实”门禁 |
| CX 折叠后 CPU vtimer 停止触发 Gunyah 看门狗咬死复位（无控制台取证） | **高** | 进入真实 CX 折叠测试前必须完成 S1 RTC alarm PDC 路由核实与 #2 补丁移植；测试期保留 `piano-reset-after` 与 `ramoops` 检查 |
| SM8635 `SDAM2` 误写覆盖原厂 `restart@48` / `wr_thermal-flag@58` / `alarm-log@76` 或未登记 NV cell | **高** | 保持 [MuyuSleep.h](../../drivers/common/policy/MuyuSleep.h) `sdamWritesAllowed = false`，严格遵循 [PRODUCTIZATION-PLAN.md](../plans/PRODUCTIZATION-PLAN.md) 的值+反码对与回读校验契约 |
| 遗漏启动链 `ACTIVE` TCS 中的 BCM 导致“子系统计数在动但 CX/DDR 永不折叠” | **中** | S2a 先打印启动链 TCS 快照；S2c 按 `cliffs` `cmd-db` 逐项撤回并对照 `DDR_STATS` |
| `Wi-Fi` PCIe0 未有序执行 `PME_Turn_Off`/L2 即拉低 `WLAN_EN` 导致 DMA/总线悬挂或唤醒后链路失效 | **中** | 先行补齐对标 `46a19dd` 的有序下电序列与主机单测，并在 S3 与 BT 共享 rails 并发回归 |
| 与 `muyu` 既有 `muyu-wave18..23` cpuidle 补丁及 `16 KiB` 混合页迁移（Stage M0→M5）叠加冲突 | **中** | 坚持单变量验证，先合入纯策略补丁 #6/#7 并通过主机测试；在 `4 KiB` 基线上跑通 S2/S3 后再评估 `16 KiB` 组合 |
