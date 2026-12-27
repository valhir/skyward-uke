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

- [Sm8750Bluetooth.cpp](../../../../drivers/soc/bluetooth/Sm8750Bluetooth.cpp) / [Sm8750Bluetooth.json](../../../../drivers/soc/bluetooth/Sm8750Bluetooth.json)：IOService 生命周期、启动梯级控制、后台收发线程、KernelCollection 打包描述与 `IOBluetoothFamily` 单例门控配置。
- [BtHw.h](../../../../drivers/soc/bluetooth/BtHw.h) / [BtRpmh.h](../../../../drivers/soc/bluetooth/BtRpmh.h)：SM8635 QUP1 SE2 / TLMM / GCC / SMMU / PMU 共享电源轨板级常量与 RPMh 访问封装（依赖构建时生成的 `MuyuWifiBoard.h`）。
- [BtBringup.h](../../../../drivers/soc/bluetooth/BtBringup.h) / [GeniUart.h](../../../../drivers/soc/bluetooth/GeniUart.h) / [QcaCodec.h](../../../../drivers/soc/bluetooth/QcaCodec.h)：电源上下电、GENI UART 3.2 Mbps 初始化与 FIFO 收发、QCA rampatch/NVM 下载与本机蓝牙地址写入。
- [BtFirmware.c](../../../../drivers/soc/bluetooth/BtFirmware.c) / [BtFirmware.h](../../../../drivers/soc/bluetooth/BtFirmware.h) / [Address.h](../../../../drivers/soc/bluetooth/Address.h)：从 UFS `bluetooth_a` FAT 分区读取固件及解析 ADT `/arm-io/sm8750-bt` 本机蓝牙地址。
- [HciH4.h](../../../../drivers/soc/bluetooth/HciH4.h) / [ErhaiBtHciShim.h](../../../../drivers/soc/bluetooth/ErhaiBtHciShim.h) / [ErhaiBtUartIrq.h](../../../../drivers/soc/bluetooth/ErhaiBtUartIrq.h)：H4 帧编解码、Qualcomm IBS 状态机与帧间剥离、LE 事件掩码/VSC 适配与串口 RX 中断唤醒门控。
- [QbtTty.c](../../../../drivers/soc/bluetooth/QbtTty.c) / [Sm8750BtTtyState.h](../../../../drivers/soc/bluetooth/Sm8750BtTtyState.h) / [qbt_transport.h](../../../../drivers/soc/bluetooth/qbt_transport.h)：`/dev/cu.BLTH` TTY 设备节点（主设备号 `-24`）及运行时 sysctl（`machdep.sm8750_bt_*`）。
- [tests/](../../../../drivers/soc/bluetooth/tests/)：主机回归测试集与统一运行脚本 [run_host_tests.py](../../../../drivers/soc/bluetooth/tests/run_host_tests.py)。

## `muyu` 关键修复

1. **`gpio156` eGPIO bit 12 配置**：正确设置 TLMM 输出使能，上电后 `SW_CTRL in 1` 就绪，完成固件与 NVM 下载。
2. **TTY 主设备号与延迟发布**：[QbtTty.c](../../../../drivers/soc/bluetooth/QbtTty.c) 使用 `cdevsw_add(-24)` 立即注册 `/dev/cu.BLTH`，[Sm8750Bluetooth.cpp](../../../../drivers/soc/bluetooth/Sm8750Bluetooth.cpp) 将 `startTransport()` 从 `start()` 推迟至 `run()` 在 `sm8750-bt-delay` 之后发布 `Sm8750BluetoothStack`，避开早期锁竞态。
3. **WCN7850 Tag 27 SIBS 位禁用与运行期唤醒/诊断加固**：[QcaCodec.h](../../../../drivers/soc/bluetooth/QcaCodec.h) 的 `patchNvm()` 按 WCN7850 新 NVM 格式在 `kTagDeepSleep` (Tag 27) `data[1]` bit 0 同步清除 SIBS 使能位（`sibs 01 -> 00`），避免控制器在 `sm8750-bt-ibs=0` 下仍发送 `0xFE` (`SLEEP_IND`) 并拉高 CTS 阻塞 TX；[Sm8750Bluetooth.cpp](../../../../drivers/soc/bluetooth/Sm8750Bluetooth.cpp) 同时保留 [HciH4.h](../../../../drivers/soc/bluetooth/HciH4.h) `QcaIbsState` + `h4ObserveStripIbs()` 握手防御，强化 `wakePeerForTx()` 先轮询 RX 再判定休眠状态，并在 `H4 TX failed` 时输出寄存器 `kGeniIos`/`GENI_STATUS`/FIFO 与 `rxHead` 状态（以及 `SCO=tx/rx`、`0x10`/`0x0f`/`0xff` 错误事件）。
4. **蓝牙耳机 HFP/eSCO 宽带麦克风修复（`0x0428`/`0x0429` -> `0x043d`/`0x043e` 片上 mSBC ↔ Linear PCM over HCI）**：[ErhaiBtHciShim.h](../../../../drivers/soc/bluetooth/ErhaiBtHciShim.h) 将 macOS 发出的传统 `Setup/Accept_Synchronous_Connection`（`0x0428`/`0x0429`）翻译为 `Enhanced_Setup/Accept_Synchronous_Connection`（`0x043d`/`0x043e`）以强制走 UART HCI 数据路径（`Input/Output_Data_Path = 0x00`）替代默认音频 offload；针对 macOS `voice=0x0063`（主机 16-bit 2 补码 Linear PCM + 空中 WBS/mSBC）默认开启 WCN7850 片上硬件 `mSBC (0x05)` ↔ `Linear PCM (0x04, 32000 B/s)` 转换（同时保留 `forceHciScoPath` 的 Linear PCM 格式字段），并将控制器返回的 `Command Status` 精确还原为 `0x0428`/`0x0429`。
5. **审查与 Code Style 收尾**：在 [ErhaiBtHciShim.h](../../../../drivers/soc/bluetooth/ErhaiBtHciShim.h) 中新增 `Command Status` 1 字节前瞻匹配（防止并发返回 `0x203d`/`0x203e` 被误改写，并已在 [tests/hci_shim.cpp](../../../../drivers/soc/bluetooth/tests/hci_shim.cpp) 加入跨包拆包单测）、收紧 `hwMsbcOverHci` 的 `voice` 位域掩码并保留 `inMsbPos` 与 `txBw`/`rxBw` 防溢出；在 [Sm8750Bluetooth.cpp](../../../../drivers/soc/bluetooth/Sm8750Bluetooth.cpp) 中修正休眠唤醒 `uartResume` 路径在 `sm8750-bt-ibs=0` 下误置 `fIbs.peerAsleep=true` 的隐患并归一化 `sm8750-bt-sco-mode`；全部 9 项主机单测与持久化 KC（`9b3f2399...`，0 警告）均已验证通过。

## 启动参数（默认开启：`sm8750-bt=5`）

- `sm8750-bt=N`（默认 `5`）：`0` 禁用、`1` 只读勘测、`2` 上电与电源轨、`3` UART 环回、`4` 固件下载自检、`5` 完整发布到 macOS `IOBluetoothFamily`（需关闭时显式传 `sm8750-bt=0`）。
- `sm8750-bt-delay=S`：进入 `run()` 后等待 `S` 秒再初始化硬件并发布蓝牙栈；未显式传参且 `level >= 2` 时，当 Wi-Fi 启用（`piano-wifi >= 2`，默认开启）默认等待 `5` 秒，否则 `2` 秒（`level < 2` 为 `0` 秒）。
- `sm8750-bt-ibs=0|1`（默认 `0`）：是否开启 Qualcomm SIBS 休眠握手；默认关闭并在 Tag 27 清零 SIBS 位以避免 H4 TX 阻塞。
- `sm8750-bt-lemask=0|1`：是否在 HCI LE Set Event Mask 中并入 Data Length Change 与 PHY Update Complete（默认 `1`，也可通过 `sysctl machdep.sm8750_bt_lemask` 动态切换）。
- `sm8750-bt-sco-mode=1|0`：对 `voice=0x0063` 是否启用片上硬件 `mSBC (0x05)` ↔ `16-bit Linear PCM (0x04)` over HCI 转换（默认 `1`；设为 `0` 退回透明透传 `0x03`）。
- `sm8750-bt-synth-le-ready=0|1`（默认 `1`）：是否启用 LE ready 合成辅助。
- `sm8750-bt-sleep-off=0|1`（默认 `1`）：系统休眠时强制完整下电并在唤醒后重新初始化（需保留供电时显式传 `sm8750-bt-sleep-off=0`）。

## 测试与构建

运行全套 9 个主机单测（ASan + UBSan）：

```bash
python3 drivers/soc/bluetooth/tests/run_host_tests.py --out ../muyu-build/bt-host-tests
```

离线构建持久化 KernelCollection（含 `Sm8750Bluetooth` 5 个目标文件及 `IOBluetoothFamily` 注入校验）：

```bash
./tools/build collection --persistent-data --output ../muyu-build --inputs ../muyu-inputs
```
