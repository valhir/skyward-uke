<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Muyu (Xiaomi Pad 7 Pro, SM8635) 功耗基线对照表（M3 — 修正版）

> [!CAUTION]
> **旧数据作废声明（2026-12-21 架构审核）：**
> 此前本文件中所有旧功耗数字（macOS `5.09–5.49 W`、Wave 2 A/B 扫描 `5318 → 4920 mW`、以及 Android 混合窗口 `1.47–1.49 W`）均为 **符号错误、亮度未对齐、作废**，**严禁再用于门禁判定或收益归因**：
> - 旧 macOS `MuyuPower` 在 `winZ6` 中误设 `ChargePositive=2`，把真实 `DischargePositive=1` 的 `99/100/100% @ 79.2 °C`（实际 `10,193 mW`）反转算成 `919 mW`；已于 `winZ7`（`9fd1f7c2...`，`main@3c5ae00`）修正并实机验证 `sign=dp`。
> - 旧 Android `1.47–1.49 W` 来自 42 s 亮屏 + 260 s 灭屏的混合窗口，实际纯亮屏 `132.2 nits @ 120 Hz` 稳态功耗为 **`3,165 mW`**。
> - 此前对比未按物理亮度对齐，且排查发现 `board-header.py` 假定 `max_nits=500` 而原厂 Android `dumpsys display` 报告 `mNits=[2.0, 600.0, 800.0]`。

## 1. 测量协议（`sign=dp` 修正口径）

- **极性验证**：`winZ7` 默认 `kDefaultCurrentSign=1`（`DischargePositive`，`>0` 放电 / `<0` 充电），实机 `ioreg` 确认 `sign=dp`。
  - 启动风暴（`99/100/100%`, `soc=80.8 °C`）：`pin=5558 mW`, `i=-1017 mA`, `bat=-4491 mW`, `load=10,049 mW`。
  - 背光阶跃回归（`0.85 → 0.15`）：`7,395 mW (bat=-1836, i=-416mA)` → `3,616 mW (bat=+1944, i=+438mA)`，差值 `-3,779 mW`，极性与压降完全符合电池物理。
- **电源校准**：满电 100% AC（PD `5012 mV / 1200 mA`，`SystemPowerIn ≈ 5560 mW`）下，`SystemLoad = SystemPowerIn - BatteryPower`（`BatteryPower` 正值为充电吸收功率）。
- **亮度曲线**：
  - Android `o81`（`dumpsys display`）：`mBacklight=[0.001709819, 0.49975574, 1.0]` ↔ `mNits=[2.0, 600.0, 800.0]`（`max_brightness=4095`）。
  - macOS `MuyuBacklight`：KTZ8866 11-bit 指数表（`min_code=17`, `max_code=2047`）；表内名义 `max_nits=500`。

## 2. 修正后等尼特稳态功耗对照（120 Hz 静止桌面，2026-12-21）

### Android `o81` 基线（`DischargePositive`，`task-1680`）

| 场景 / 档位 | `bl` / `4095` | 物理亮度 | 稳态整机功耗 | 备注 |
| --- | --- | --- | --- | --- |
| 灭屏 | `0` | `0 nits` | **`528 mW`** | 静止灭屏 |
| 低亮 | `120` | `36.0 nits` | **`3,084 mW`** | 范围 `2912–3315 mW` |
| 基准中亮 | `451` | **`132.2 nits`** | **`3,165 mW`** | 范围 `3092–3186 mW`（复测一致） |
| 高亮 | `1100` | `323.0 nits` | **`4,520 mW`** | 范围 `4503–4553 mW` |

### macOS `winZ7`（`sign=dp`，`9fd1f7c2...`，`soc=40.1–41.6 °C`）

| 配置 / `BL` | 硬件 `code` | 名义 nits (`max=500`) | 若 `max=800` 推算 nits | `load_mW` | `pin` | `bat_mW` | `i_mA` | `busy_pct` | 备注 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `DEFAULT` `0.15` | `509` | `4.7` | `7.5` | `3,616` | `5561` | `+1944` | `+438` | `36–55%` | 阶跃测试，后台仍忙 |
| **`DEFAULT` `0.35`** | `1150` | **`32.7`** | `52.3` | **`3,287`** | `5524` | `+2237` | `+503` | `2–3%` | 静止，vs Android `36 nits` 差 **`+203 mW`** |
| **`DEFAULT` `0.50`** | `1627` | **`139.4`** | `223.1` | **`4,522`** | `5566` | `+968` | `+218` | `4–47%` | 轻抖动（`winZ6` 复测 `4596–4721 mW`） |
| `DEFAULT` `0.70` | `1798` | `234.3` | `375.0` | `5,545` | `5560` | `+29` | `+3` | `1–3%` | 静止 |
| `DEFAULT` `0.80` | `1876` | `297.4` | `475.8` | `6,517` | `5560` | `-957` | `-170` | `1–2%` | 静止，vs Android `323 nits` 名义差 `+2.00 W` |
| `DEFAULT` `0.85` | `1919` | `338.6` | `541.8` | `7,395` | `5559` | `-1836` | `-416` | `34–74%` | 阶跃测试，后台忙 |
| **`combo_safe` `0.50`** | `1627` | `139.4` | `223.1` | **`4,446`** | `5563` | `+1117` | `+248` | `2–8%` | `wifi_ps=1, poll=100, deadline+gov=1, doze=1` |
| **`combo_safe + irq_spread` `0.50`** | `1627` | `139.4` | `223.1` | **`4,396`** | `5563` | `+1166` | `+263` | `4–6%` | `wakes=1615.9/s`（`-273/s`），`E=80.8%` |
| `combo_safe + irq_spread + edge3p` `0.50` | `1627` | `139.4` | `223.1` | `4,488` | `5564` | `+1076` | `+243` | `2–8%` | `wakes=1664.2/s`，拖窗 3R `119.997 fps / 0%` 长帧 |
| `combo_all` `0.49` | `1598` | `127.8` | `204.5` | `4,512` | `5559` | `+1047` | `+236` | `2–6%` | 静止 |

> [!IMPORTANT]
> **新发现：背光斜率失配（待 Android 读 KTZ8866 `0x04/0x05` 实证）**
> - 按名义 `max_nits=500` 计算，macOS `139.4 → 234.3 → 297.4 nits` 的功耗斜率为 **`~11.6–15.4 mW/nit`**，是 Android（`36 → 132 → 323 nits`，斜率 **`~7.1 mW/nit`**）的约 **2 倍**。
> - 若按原厂 `o81` `max_nits=800` 重算（`code=1627 → 223 nits`、`1798 → 375 nits`），macOS 斜率恰好变为 **`6.7–7.2 mW/nit`**，与 Android 完全吻合！按 `223 nits` 内插 Android 约 `3,811 mW`，macOS `combo_safe+irq_spread`（`4,396 mW`）真实非背光差距约 **`+0.59 W`**（低亮 `33–52 nits` 处仅 **`+0.20 W`**）。

## 3. 唤醒率与 `l3-off` 现状（`winZ7` @ `0.50` / `soc=40.1–41.1 °C`）

| 配置 | 总唤醒 `/s` | `timer/s` | `ipi/s` | `rail-pc` `E / P / X` | `l3-off` `E / P / X` | 备注 |
| --- | --- | --- | --- | --- | --- | --- |
| `winZ6` 基线（`wifi_ps=0, poll=16, irq_spread=0`） | `3,772.9` | `1,320.9` | `2,452.0` | `65.4 / 60.2 / 88.4%` | `0 / 0 / 0%` | `cpu5` `360 t/s` (`rpc=7.8%`) |
| `winZ6` `wifi_ps=1, poll=100, irq_spread=1` | `1,741.9` | `974.0` | `767.9` | `80.4 / 72.6 / 99%+` | `0 / 0 / 0%` | `cpu5` `412 t/s` (`rpc=0.0%`) |
| `winZ7` `combo_safe` | `1,889.3` | `687.5` | `1,201.9` | `75.5 / 75.1 / 98.7%` | `0 / 0 / 0%` | `cpu5` `307 t/s` (`rpc=20.9%`) |
| **`winZ7` `combo_safe + irq_spread=1`** | **`1,615.9`** | `709.0` | `906.8` | **`80.8 / 72.0 / 98.9%`** | `0 / 0 / 0%` | `cpu5` **`393.5 t/s` (`rpc=0.0%`)**，其余 P 核 `94–98%` |
| `winZ7` `combo_safe + irq_spread + edge3p` | `1,664.2` | `776.2` | `888.1` | `80.4 / 72.2 / 99%+` | `0 / 0 / 0%` | 定时器迁移至 `cpu3` **`413.4 t/s` (`rpc=0.4%`)** |

- **已排除**：`MuyuTouch`（已降至 `<0.8 Hz`）、`bluetoothd` 进程（`killall -STOP` 后仍 `443.6 t/s`）、`en0` 开关（关 Wi-Fi 后仍 `434.3 t/s`）、`PianoUsbNet`（1000 ms 休眠）。
- **`l3-off = 0%` 双重阻塞**：
  1. `muyu-sm8635-cpuidle-psci-powerdown.patch` 默认置 `piano_llcc_early = 0`；虽然 `muyu-sm8635-pm-audit-fixes.patch` 已对齐 SM8635 v50 偏移（与 `MuyuGpuLlcc.h` 一致），但未传 `piano-llcc-early=1` 导致 `machdep.piano_cpuidle` 始终报告 `LLCC island not reserved` 并硬降级到 level 2。待进 Android 用 `toybox devmem 0x25821060 4` 只读核实后决定开启。
  2. **`ktrace` + `powermetrics` + `spindump` 实证根因**（`winZ7`，`vbl_source=stopped`、`vbl_fires=5153→5153`、`frames-flipped=2025→2025`）：
     - `WindowServer` `tid=0x40c`（`com.apple.coreanimation.display.primary`）与 `tid=0x410`（`com.apple.coreanimation.cursor.primary`）各以精确 **`8.33 ms`（120 Hz）** 相位差 **`4.17 ms`（180° 交错）** 自唤醒，合计 **`239.9 wakes/s`**；
     - 对应内核 `TMR_TimerCallIntr` `0xfffffff00bad651c`（`arg=0xfffffff00c8b1500`）在单颗 P 核上触发 **`236.6/s`（`cpu3=459`, `cpu2=52` / `2.16s`）**；叠加 `thread call high #3`（`tid=0x519`，`~149/s`）与 `PianoDwc3 + 13196`（`tid=0x182`，`~86/s`），以及 `cpu4` 附近合计 `~389–413 TIMER/s`，将该核 `rail-pc` 钉死在 `0%`；
     - `MuyuTouch` 空闲已降至 **`119 次/60s`（2.0/s）**，`PianoInput` **`593 次/60s`（9.9/s）**，`bluetoothd` 进程与 `en0` 开关均已排除。

## 4. 历史旧数据（符号错误、亮度未对齐、作废 — 仅留档追溯）

- ~~旧 Android M1 混合窗口：`1.47–1.49 W`（作废：含 ~260 s 灭屏）~~
- ~~旧 macOS `winW` / `winZ`：`5.09–5.49 W`（作废：符号与亮度口径未校准）~~
- ~~旧 Wave 2 A/B 扫描 `5318 → 4920 mW`（作废：亮度未对齐且 `sign` 未显式锁定）~~
- ~~旧 `winZ6` `919 mW @ 79.2 °C`（作废：`sign=cp` 极性反转错误）~~

## 5. `winZ8` 纯电池（`ac=0`、无 USB）+ `o81` `max_nits=800` 实测（2026-12-21）

| 条件（`sign=dp`, `soc=38.4–40.8 °C`, Wi-Fi `10.23.60.43`） | 亮度 / `code` | 稳态功耗 | `wakes/s` (`cpuidle_raw`) | `ALL_TASKS` | `rail-pc E / P / X` |
| --- | --- | --- | --- | --- | --- |
| Android `o81`（120 Hz） | `132.2 nits` (`bl=451`) | **`3,165 mW`** | — | — | `53 / 86 / 99%` (`cluster`) |
| Android `o81`（灭屏） | `0 nits` | **`528 mW`** | — | — | — |
| `winZ8` 亮屏 `DEFAULT` | `125.0 nits` (`code=1436`) | **`4,249 mW`** (`4309/4271/4166`) | `1,879.5/s` | — | `79.9 / 71.4 / 99.2%` |
| **`winZ8` 亮屏 `COMBO+IRQ+BT`** | `125.0 nits` (`code=1436`) | **`3,920 mW`** (`3868/4034/3857`, **`-329 mW`**) | **`1,689.6/s`** | — | **`86.9 / 72.8 / 99%+`** |
| `winZ8` 息屏 `park` `DEFAULT` | `0 nits` | `2,789 mW` (`2769/2808`) | `706.7/s` | `252.8/s` | `90.3 / 93.2 / 98.2%` |
| **`winZ8` 息屏 `park` `COMBO+IRQ+BT`** | `0 nits` | **`2,462 mW`** (`2453/2471`, **`-327 mW`**) | **`426.6/s`** | **`125.1/s`** | **`93.8 / 95.8 / 98.9%`** |

- **`BT COEX + LE DEDUP`**（`sm8750_bt_coex_clamp=1`, `sm8750_bt_le_dedup=1`）：`LE-reports` **`29.0/s → 7.0/s`（`-76%`）**，`bluetoothd` CPU **`25.6 → 5.55 ms/s`（`-78%`）**，`Deadlines(<2ms)` **`32.75 → 0.00`**，`COEX=2/0/1`。
- **`gap @ ~125–132 nits`**：**`+0.76 W`**（较校准前 `+1.36 W` 大幅收窄）；息屏仍差 `+1.93 W`，主要剩余来自无 `l3-off`/CX 塌缩（`piano_llcc_early=0`）。
