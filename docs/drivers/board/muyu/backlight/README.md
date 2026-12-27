<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# MuyuBacklight（小米平板 7 Pro / `muyu` 双路 KTZ8866 背光驱动）

针对小米平板 7 Pro（`muyu`、SM8635 `cliffs`）的原生 macOS 27.3 双路 KTZ8866 背光驱动（`com.unixnu.driver.MuyuBacklight`，发布 `IOClass "ErhaiBacklight"` 对接 `NativeGopDisplay` 与 `Sm8750Policy`）。

## 硬件映射（来自 `boards/muyu/board.toml` `[display.backlight]`）

- **主路 KTZ8866**：`i2c-2@0x11`（`qup0_se0`，TLMM `GPIO 52/53`，与 `wcd939x_i2c@0e` 共享总线）
- **副路 KTZ8866**：`i2c-7@0x11`（`qup1_se4`，TLMM `GPIO 176/177`）
- **突发式 GPIO 复用**：每次 I²C 事务突发时临时切换为开漏软件 I²C，结束后立即恢复原 CTL/IO，不长期占用引脚。
- **寄存器安全契约**：严格对齐原厂 `msm_drm.ko` (`ktz_update_status`)，仅写 `0x04`/`0x05`（11-bit 亮度 `0..2047`）与 `0x08`（开灯 `0x7f` / 熄屏清 `BL_EN` `0x3f`），**绝不修改** `0x01`/`0x02`/`0x03`/`0x09`（LCD 偏压）/`0x11`/`0x15`。
- **亮度标定（`o81` 样条对齐）**：
  - KTZ8866 硬件寄存器 `0x04`/`0x05` 为 **11-bit 指数码**（`17..2047`，`codes_per_octave = 228`，`default_code = 1400` 不变，对应约 `2.0..800.0 nits`）。
  - Android `panel0-backlight` 为 **12-bit 线性码**（`0..4095`，`max_brightness = 4095`）；`dumpsys display` 实测 `o81` 样条为 `mBacklight = [0.001709819, 0.49975574, 1.0]` ↔ `mNits = [2.0, 600.0, 800.0]`（`2046 = 600 nits` 转折点，`4095 = 800 nits` HBM 峰值）。
  - 仅将 `max_nits` 由 `500.0` 校准为 `800.0`，保留硬件 11-bit 指数契约与开机默认码 `1400`。

## 启动参数（Boot-Args）

现已默认启用（`erhai-backlight=2`）：

- `erhai-backlight=0`：禁用（`probe()` 返回 `nullptr`，`NativeGopDisplay` 亦停止亮度下发）
- `erhai-backlight=1`：只读探测两路 KTZ8866（读取 `0x01..0x0f` 并打印日志/IORegistry，零硬件写入）
- `erhai-backlight=2`（默认）：启用主动背光控制（同步激活 `NativeGopDisplay` 亮度滑块、系统睡眠熄灯及 `Sm8750Policy` 熄屏联动）

## 主机单元测试

```bash
bash drivers/board/muyu/backlight/tests/run-host-tests.sh
```
