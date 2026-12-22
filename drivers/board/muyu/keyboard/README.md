# MuyuKeyboard (`nanosic,803` / WN8030 Pogo Keyboard + Hall)

Opt-in (`muyu-keyboard=1`, default `0`) native IOKit driver for the Xiaomi Pad 7 Pro (`muyu`, SM8635 / cliffs) magnetic pogo keyboard cover and folio Hall sensors.

## DTB Ground Truth (`muyu-live-fdt.dtb`)

| Item | Value |
|---|---|
| I2C bus | `qupv3_se3_i2c: i2c@a8c000` (`0x00a8c000`, size `0x4000`, SPI `0x164`, 1 MHz, GCC clk `0x47`) |
| I2C pins | SDA `gpio12` (`qup0_se3_l0`), SCL `gpio13` (`qup0_se3_l1`) |
| Nanosic client | `nanosic@4c` (`compatible = "nanosic,803"`, addr `0x4c`) |
| Control GPIOs | `irq_pin = gpio116` (flags `0x2001`), `reset_pin = gpio127`, `status_pin = gpio128`, `sleep_pin = gpio98` (pull-down) |
| Power rails | `vdd = pmxr2230_l22` (`ldob22`, 3.3 V), `dvdd = pmxr2230_l23` (`ldob23`, 1.8 V) |
| Hall sensors | `lid_hall = gpio99` (active-low, `SW_LID`, `mi_hall_lid`), `table_hall = gpio100` (active-low, `SW_TABLET_MODE`, `mi_hall_table`) |
| Touchpad range | X `0..3199`, Y `0..2135` (from `touchpad,edge-area-*`) |

## Fail-Safe Behavior

- Default `muyu-keyboard=0`: completely inert (no MMIO mapping, no worker thread, no polling wakeups, no logs).
- `muyu-keyboard=1`: performs a bounded probe of `nanosic@4c`; if no physical keyboard is connected, emits one log line and parks cleanly with zero polling wakeups and zero error spam.
- Read-only telemetry: `sysctl -n kern.muyu_keyboard_diag` (never touches hardware or blocks).
