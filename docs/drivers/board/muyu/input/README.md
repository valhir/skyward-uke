<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# PianoInput（小米平板 7 Pro / `muyu` 物理按键驱动）

针对小米平板 7 Pro（`muyu`、SM8635 `cliffs`）的原生 macOS 27.3 内核态物理按键驱动（`com.unixnu.driver.PianoInput`）。

## 硬件映射（来自 `boards/muyu/board.toml`）

- **SPMI PMIC Arbiter v7**（`spmi@c400000`）：`core = 0x0c400000`、`config = 0x0c42d000`、`observer = 0x0c440000`（EE 0 只读观察者通道，通过 `ARMPlatformStandIn` 导出的 `sm8750_spmi_words` 全局锁与其他驱动串行互斥，**不写任何 PMIC 寄存器**）。
- **电源键（KPDPWR）**：PMK8550 PON `PPID 0x013`、`INT_RT_STS (0x10)` bit 7 (`0x80`)，高有效。
- **音量减（RESIN）**：PMK8550 PON `PPID 0x013`、`INT_RT_STS (0x10)` bit 6 (`0x40`)，高有效。
- **音量加**：PMXR2230@1 GPIO6 `PPID 0x18d`、`INT_RT_STS (0x10)` bit 0 (`0x01`)，低有效。

板级头文件 `MuyuInputBoard.h` 由 [board-header.py](../../../../../drivers/board/muyu/input/board-header.py) 在构建期从 [boards/muyu/board.toml](../../../../../boards/muyu/board.toml) 自动生成。

## HID 设计

- 发布纯 **Consumer Control (`0x0C / 0x01`)** `IOHIDDevice`（VID `0x1af4`、PID `0x5042`、`Built-In = true`），由内核自带 `IOHIDEventDriver` 匹配。
- 1 字节无 Report ID 报告，不包含 Keyboard Collection（避免触发 Keyboard Setup Assistant）：
  - bit 0：`Power (0x30)`（无主动 `Sm8750Policy` 时直通 macOS；启用时 600 ms 短/长按分界，且自动抑制与音量键同时按下的短按误触）
  - bit 1：`Volume Increment (0xE9)`
  - bit 2：`Volume Decrement (0xEA)`
  - bits 3..7：常量填充

## 启动参数（Boot-Args）

默认启用（`piano-input=1`）；如需关闭或开启详细调试日志可通过 boot-arg 覆盖：

- `piano-input=0`：禁用（`probe()` 返回 `nullptr`）
- `piano-input=1`（默认）：发布 `Muyu Buttons` HID 设备并启动自适应轮询（活跃及释放后 1 s 内 10 ms，空闲 25 ms，逐键独立 20 ms 消抖）
- `piano-input=2`：同上，并记录每次防抖按键边沿、原始 `PON [10]` / `GPIO6 [10]` 寄存器及 `handleReport` 返回码
- `piano-input-mask=N`：上报掩码（bit 0 = Power，bit 1 = Vol+，bit 2 = Vol-，默认 `7`）
- `piano-input-idle=MS`：空闲轮询周期（默认 `100` ms，上限 `200` ms，`<= 10` 关闭自适应退避）
- `piano-input-dark=MS`：监听 `NativeGopDisplay` 的 `piano-display-power`，灭屏时拉伸空闲轮询周期（默认 `0`，上限 `200` ms）
- `piano-wake-log=S`：休眠唤醒/轮询统计日志周期（秒，默认 `60`，`0` 关闭）

## 验证状态（`device-verified`）

- **主机单元测试**：运行 [`tests/run-host-tests.sh`](../../../../../drivers/board/muyu/input/tests/run-host-tests.sh)（strict C++20 `-Werror` + ASan/UBSan），覆盖 `board-header.py` 正反向校验、SPMI Arbiter v7 Mock、多线程 `Sm8750SpmiLock` 竞争计数、`decodeKeys`、`Debounce`、`PollPlan` / `darkPeriod`、`PowerKey` 及 HID 描述符解析，全数通过：
  ```bash
  bash drivers/board/muyu/input/tests/run-host-tests.sh
  ```
- **实机验证（2026-12-14，`<target-unit>` 纯 RAM 启动 `piano-input=2`）**：
  - 使用 `../muyu-build/input-stage1/boot-persistent.img`（SHA-256 `0ff02e54...`，`data-store-flatten=0`，`NativeRamBlock` 零写入 UFS 持久化盘）采集 `macos_nvram` DBGC 日志 `input-stage1-xnu.log`（161,788 B，0 panic）。
  - 探测并绑定 `SPMI arbiter version 70010000`（896 peripherals）、`PMK8550 PON`（APID `476` EE 0）与 `PMXR2230 GPIO6`（APID `503` EE 0），挂载 `Muyu Buttons`（`0x1af4:0x5042`）并绑定 `IOHIDEventDriver`（1 user client）。
  - 60 s 统计 `3080` 次 SPMI 事务（`err=0, timeout=0, waited=0`, max hold `28 us`），轮询 `1529` 次（93 次 10 ms 活跃 / 1436 次 40 ms 空闲），零读错、零上报错误。
  - 共完成 40 笔 HID report（全部 `handleReport 0`）：桌面实测**音量+**（`GPIO6 [10] 00 -> 01`）、**音量-**（`PON [10] 50 -> 10`）音量 HUD 正常，**长按电源键 ~1.5–2 s**（`PON [10] 90 -> 10`）正常弹出关机/重启对话框；短按电源键硬件边沿已如实上报 `0x30` down/up，当前受 `boards/muyu/board.toml` `sleep-disabled = 1` 及尚未接入 `PianoBacklight` / `Sm8750Policy` 影响而未触发灭屏/睡眠（待后续接入 `PianoBacklight` 后联动）。
