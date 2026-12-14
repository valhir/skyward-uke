<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Sm8750Bluetooth (`muyu` / WCN7850)

小米平板 7 Pro（`muyu`，SM8635 / `cliffs`）上的 WCN7850（"Hamilton 2.0"）蓝牙内核驱动（Bundle `com.unixnu.driver.Sm8750Bluetooth`）。

## 硬件映射（`muyu` 实机核对）

| 子系统 | 硬件定位 / 实机参数 |
| --- | --- |
| UART 控制器 | `QUP1` wrapper (`0x8c0000`) `SE2` (`0x888000`, `hsuart0`), `SPI 584` / `INTID 616`, 3.2 Mbps (`3200000 bit/s`) |
| TLMM 引脚 | `gpio40..43` (`qup1_se2`), `gpio156` (`BT_EN`, eGPIO bit 12 输出), `gpio80` (`SW_CTRL`), `gpio35` (`WLAN_EN`, 只读检查) |
| GCC 时钟 | `QUP1` 投票 `0x52010` (`core`/`s-ahb`/`m-ahb`/`core2x`/`s2`), `SE2` RCG `0x1e280` |
| 共享电源轨 | RPMh + SPMI (`PianoWcnRails.h`): `ldob7`, `ldob5`, `smpe3`, `smpb3`, `smpb1`, `smpb2`, `ldoe4` |
| UFS 固件分区 | `bluetooth_a` (`LUN 4`), `image/hmtbtfw20.tlv` (266260 B) + `image/hmtnv20.bin` (9492 B), 实机版本 `BTFW.HAMILTON.2.0.1-00355-PATCHZ-1.87342.4.134535.5` |

## 文件结构

- [Sm8750Bluetooth.cpp](Sm8750Bluetooth.cpp) / [Sm8750Bluetooth.json](Sm8750Bluetooth.json)：IOService 生命周期、启动梯级控制、后台收发线程、KernelCollection 打包描述与 `IOBluetoothFamily` 单例门控配置。
- [BtHw.h](BtHw.h) / [BtRpmh.h](BtRpmh.h)：SM8635 QUP1 SE2 / TLMM / GCC / SMMU / PMU 共享电源轨板级常量与 RPMh 访问封装（依赖构建时生成的 `MuyuWifiBoard.h`）。
- [BtBringup.h](BtBringup.h) / [GeniUart.h](GeniUart.h) / [QcaCodec.h](QcaCodec.h)：电源上下电、GENI UART 3.2 Mbps 初始化与 FIFO 收发、QCA rampatch/NVM 下载与本机蓝牙地址写入。
- [BtFirmware.c](BtFirmware.c) / [BtFirmware.h](BtFirmware.h) / [Address.h](Address.h)：从 UFS `bluetooth_a` FAT 分区读取固件及解析 ADT `/arm-io/sm8750-bt` 本机蓝牙地址。
- [HciH4.h](HciH4.h) / [ErhaiBtHciShim.h](ErhaiBtHciShim.h) / [ErhaiBtUartIrq.h](ErhaiBtUartIrq.h)：H4 帧编解码、Qualcomm IBS 状态机与帧间剥离、LE 事件掩码/VSC 适配与串口 RX 中断唤醒门控。
- [QbtTty.c](QbtTty.c) / [Sm8750BtTtyState.h](Sm8750BtTtyState.h) / [qbt_transport.h](qbt_transport.h)：`/dev/cu.BLTH` TTY 设备节点（主设备号 `-24`）及运行时 sysctl（`machdep.sm8750_bt_*`）。
- [tests/](tests/)：主机回归测试集与统一运行脚本 [run_host_tests.py](tests/run_host_tests.py)。

## `muyu` 关键修复

1. **`gpio156` eGPIO bit 12 配置**：正确设置 TLMM 输出使能，上电后 `SW_CTRL in 1` 就绪，完成固件与 NVM 下载。
2. **TTY 主设备号与延迟发布**：[QbtTty.c](QbtTty.c) 使用 `cdevsw_add(-24)` 立即注册 `/dev/cu.BLTH`，[Sm8750Bluetooth.cpp](Sm8750Bluetooth.cpp) 将 `startTransport()` 从 `start()` 推迟至 `run()` 在 `sm8750-bt-delay` 之后发布 `Sm8750BluetoothStack`，避开早期锁竞态。
3. **Qualcomm IBS 运行时握手与剥离**：`hmtnv20.bin` 在运行时仍会发送 `0xFE` (`SLEEP_IND`) / `0xFD` (`WAKE_IND`)；[HciH4.h](HciH4.h) 的 `QcaIbsState` + `h4ObserveStripIbs()` 与 [Sm8750Bluetooth.cpp](Sm8750Bluetooth.cpp) 负责回发 `0xFC` (`WAKE_ACK`)、TX 前 `0xFD` 唤醒等待，并在转发给 `/dev/cu.BLTH` 前剥离帧间 IBS 字节（保留 HCI 载荷内同值字节）。

## 启动参数

- `sm8750-bt=N`：`0` 禁用、`1` 只读勘测、`2` 上电与电源轨、`3` UART 环回、`4` 固件下载自检、`5` 完整发布到 macOS `IOBluetoothFamily`（需完整功能时设为 `5`）。
- `sm8750-bt-delay=S`：进入 `run()` 后等待 `S` 秒再初始化硬件并发布蓝牙栈（实机验证使用 `10`）。
- `sm8750-bt-lemask=0|1`：是否在 HCI LE Set Event Mask 中并入 Data Length Change 与 PHY Update Complete（默认 `1`，也可通过 `sysctl machdep.sm8750_bt_lemask` 动态切换）。

## 测试与构建

运行全套 9 个主机单测（ASan + UBSan）：

```bash
python3 drivers/soc/bluetooth/tests/run_host_tests.py --out ../muyu-build/bt-host-tests
```

离线构建持久化 KernelCollection（含 `Sm8750Bluetooth` 5 个目标文件及 `IOBluetoothFamily` 注入校验）：

```bash
./tools/build collection --persistent-data --output ../muyu-build --inputs ../muyu-inputs
```
