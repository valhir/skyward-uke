<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# MuyuTouch (`muyu` / NT36532E)

小米平板 7 Pro（`muyu`，SM8635 / `cliffs`，CSOT `o81_42_02_0b` 面板）的 Novatek NT36532E 触控内核驱动（Bundle `com.unixnu.driver.MuyuTouch`）。

## 硬件映射（`muyu` 实机核对）

| 子系统 | 硬件定位 / 实机参数 |
| --- | --- |
| GENI SPI 控制器 | `qupv3_0_geni_se@0x00ac0000` / `SE4@0x00a90000`（QUP 窗口 `0x00a00000` 跨度 `1 MiB`，`SE4 +0x90000`，`Wrap +0xc0000`），SPI `0x165` |
| SPI 速率 | ROM 识别 `400 kHz`、固件下载 `4.8 MHz`、THP 轮询 `19.2 MHz`（`TCXO/1`） |
| TLMM 引脚 | 基址 `0x0f100000`（DT `0x0f000000 + 0x100000`），`gpio16..19`（`qup0_se4_l0..3`，`CTL=0x84`）、`gpio26` (`lcd_id`)、`gpio54` (`irq`) |
| GCC 时钟 | 投票寄存器 `0x00100000 + 0x52008`（`0x4c7c0200` / wrap0 `core`/`2x`/`m-ahb`/`s-ahb`/`s4`），`SE4` RCG `0x183c8`（`TCXO/1`） |
| SMMU | `apps-smmu@0x15000000`，Stream ID `0x00a3`（64 KiB DMA 缓冲池），与 `NativeUfs` 共用 `Sm8750AppsSmmu` 锁协调 |
| 触控 IC 与固件 | Novatek `NT36532E`（级联模式，`60×40` 节点矩阵，`32000×21360` 逻辑坐标），固件 `novatek_nt36532_o81_fw_csot.bin`（`245,760 B`） |

## 文件结构

| 文件 | 职责 |
| --- | --- |
| [MuyuTouch.cpp](../../../../../drivers/board/muyu/touch/MuyuTouch.cpp) / [MuyuTouch.json](../../../../../drivers/board/muyu/touch/MuyuTouch.json) | `MuyuTouchHID` / `MuyuTouchScreenHID` IOService 生命周期、显示电源联动、固件下载与主动轮询泵、`IOHIDDevice` 发布 |
| [GeniSpi.c](../../../../../drivers/board/muyu/touch/GeniSpi.c) / [GeniSpi.h](../../../../../drivers/board/muyu/touch/GeniSpi.h) | Qualcomm GENI SE4 SPI FIFO/DMA 传输、AHB 错误寄存器快照（`snap_*`）、可控 `rx_canary` |
| [NvtProtocol.c](../../../../../drivers/board/muyu/touch/NvtProtocol.c) / [NvtProtocol.h](../../../../../drivers/board/muyu/touch/NvtProtocol.h) | NT36532E 芯片识别、245 KB 固件分块烧录状态机（显式 `dl_stage`）、THP 帧读取与校验、模式切换命令 |
| [NvtTouchCore.c](../../../../../drivers/board/muyu/touch/NvtTouchCore.c) / [NvtTouchCore.h](../../../../../drivers/board/muyu/touch/NvtTouchCore.h) | THP `60×40` 电容矩阵基线校准、连通域质心追踪、`dt_us` 动态滤波与端到端防误触（`palm_events` 优先输出） |
| [TouchScreenHid.h](../../../../../drivers/board/muyu/touch/TouchScreenHid.h) / [TouchNative.h](../../../../../drivers/board/muyu/touch/TouchNative.h) | 609 字节 `IOHIDEventDriver` 兼容触控板/屏幕 HID 描述符与 5 指报告路由器 |
| [TouchHelpers.h](../../../../../drivers/board/muyu/touch/TouchHelpers.h) / [TouchBoardMuyu.h](../../../../../drivers/board/muyu/touch/TouchBoardMuyu.h) / [SmmuStream.h](../../../../../drivers/board/muyu/touch/SmmuStream.h) | 公共 GENI CS  helper、横竖屏坐标旋转、`RecoveryPolicy`、`muyu` 板级常量与 SMMU Stream 配置 |
| [.clang-format](../../../../../drivers/board/muyu/touch/.clang-format) / [PROVENANCE.md](PROVENANCE.md) / [NOTICE](../../../../../drivers/board/muyu/touch/NOTICE) / [LICENSE](../../../../../drivers/board/muyu/touch/LICENSE) | 代码风格配置与分文件开源许可边界说明 |
| [tests/](../../../../../drivers/board/muyu/touch/tests/) | 对抗性主机测试集 [muyu-touch-adversarial.cpp](../../../../../drivers/board/muyu/touch/tests/muyu-touch-adversarial.cpp) 与运行脚本 [run-host-tests.sh](../../../../../drivers/board/muyu/touch/tests/run-host-tests.sh) |

## 核心实现与代码加固

1. **原生 `IOHIDEventDriver` 集成与多显示联动**：[TouchScreenHid.h](../../../../../drivers/board/muyu/touch/TouchScreenHid.h) 保持字节级一致的 609 字节 HID 描述符，自动绑定非 `piano-dp-fake` 主屏 `NativeGopDisplay` 的 `IOMFBUUID` 为 `displayUUID`（`dispInt=1 builtIn=1 coll=1 usage=0xd/0x4`），并在触控按下时节流上报 `piano-perf-input` 辅助 GPU DCVS 升频。
2. **显示休眠唤醒联动与无死锁设计**：监听 `NativeGopDisplay` 的 `piano-display-power` 属性变化与 `MuyuTouchBlank` 息屏调用；面板熄屏时通过 `powerLock` 挂起轮询线程且仅清空追踪槽位（保留已校准基线避免亮屏盲等 72 帧），亮屏唤醒后自动触发总线/芯片状态重检与含首帧前退避在内的 `RecoveryPolicy` 恢复；拆分 `displayLock` 与 `powerLock` 彻底消除 `adoptDisplay()` 与 `displayInterestHandler()` 之间的 AB-BA 死锁，开机阶段支持最多 5 次退避重试 `bringUp()`。
3. **THP 算法防误触与动态采样**：[NvtTouchCore.c](../../../../../drivers/board/muyu/touch/NvtTouchCore.c) 实现按真实帧间隔 `dt_us`（覆盖 60/120/240 Hz）自适应滤波、手掌接触即刻发射 `palm_events` 按路单独取消变掌触点（不锁死其他手指正常触控，并确保取消事件优先输出）、`delta[]`/`label[]` 驻留 `struct nvt_touch_core` 以保障 XNU 内核栈安全。
4. **严格编译零告警与并发防护**：[tools/build-support/drivers.py](../../../../../tools/build-support/drivers.py) 移除 `touch_driver()` 中所有 `-Wno-*` 抑制选项；`GccVoteGuard` 协调共享 GCC vote 寄存器，`MuyuTouchHID::workerEntry` 使用 `retain()`/`release()` 保障线程生命周期安全，所有 `copyProperty()` 返回对象按 `OSSafeReleaseNULL` 配对释放。

## 启动参数与遥测属性

- `muyu-touch=0|1`（默认 `1`）：设为 `0` 禁用触控驱动发布与硬件访问。
- `muyu-touch-irq=0|1`（默认 `0`）：默认使用 `2 ms / 6 ms` 自适应轮询；设为 `1` 可选启用 GPIO 54 边沿中断唤醒（最多等待 `50 ms`，带 `MissGuard` 自动回退）。
- `muyu-touch-delay=S`（默认 `1`）：工作线程在 `openBus()` 前等待 `S` 秒。
- `muyu-touch-rot=0..3`（默认 `0`）：输入坐标旋转模式（`0=0°`、`1=90°`、`2=180°`、`3=270°`）。
- `muyu-touch-dl-hz=HZ`（默认 `4800000`）：覆盖固件下载阶段 SPI 时钟频率。
- `muyu-touch-doze=0|1`（默认 `0`）：是否在初始化后配置 Doze 延迟。
- **IORegistry 运行状态属性**：`MuyuTouchStatus`、`MuyuTouchEventService`、`MuyuTouchClock`、`MuyuTouchPins`、`MuyuTouchSmmu`、`MuyuTouchLoopback`、`MuyuTouchChipId`、`MuyuTouchFw`、`MuyuTouchLive`。

## 测试与构建

运行主机 C11 严格编译检查及 ASan + UBSan 对抗性测试套件：

```bash
drivers/board/muyu/touch/tests/run-host-tests.sh
```

离线构建包含 `MuyuTouch` 的持久化 macOS 27.3 KernelCollection（需提前在 `../muyu-inputs/vendor/` 备妥 `novatek_nt36532_o81_fw_csot.bin`）：

```bash
python3 tools/build collection --persistent-data --output ../muyu-build --inputs ../muyu-inputs
```

## 实机验证记录（`<target-unit>`，macOS 27.3）

- **固件加载与匹配**：`clockOn ok=1`、`pins 00000084 x4`、`smmu ok slot=5 bank=69/71 dma=0x8a78b2000`、`loopback rc=0 match=1`、`id rc=0 0e0004326503 casc=1 lcd_id=1`、`download(4800 kHz) rc=0 try=1`、`fw rc=0 v=11 type=01 nodes=60x40 panel=32000x21360 pid=598f`。
- **交互稳态运行（`macos_nvram` DBGC 实测）**：`MuyuTouch: pumping at 19200 kHz (rot=0)`、持续无错运行至 `frames=426000 downs=139 ups=139 sent=8477 err=0`，桌面单指/多指触控响应正常。
