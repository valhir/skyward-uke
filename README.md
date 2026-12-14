<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# xiaomipad7pro-macos

> **接手 Wi-Fi 任务请先读 [WCN7850 操作与交接 README](README-WIFI.md)。** 下方 Phase 0 路线图保留了项目早期规划。Wi-Fi 的实机进度、离线验证和下一步以交接文档及 [驱动流程核查](docs/WIFI-MUYU-FLOW.md) 为准。

在 **小米平板 7 Pro（代号 `muyu`，Qualcomm SM8635 / 骁龙 8s Gen 3，Adreno 735，12 GB + 256 GB UFS 4.0）** 上原生运行 macOS 的研究与移植仓库。

> **当前阶段：Phase 0 调研与基线建立**（目标：**Phase 1 MVP 先跑通进入 macOS 桌面**）。
> 本仓库仅保存研究文档、源码、配置与补丁，**不包含也不分发**任何 Apple 系统文件、原厂固件或本机身份/校准数据。

## 核心文档

- [Phase 0 技术调研报告与 MVP 路线图](docs/RESEARCH-PHASE0.md)：上游生态地图、SM8750 vs SM8635 vs SM7675 硬件对照表、双路线架构评估、安全红线、本机编译环境体检与实机采样清单。
- [移植证据台账](porting.toml)：按子系统记录每个硬件事实的来源、验证状态（`unknown` / `upstream-verified` / `host-verified` / `device-verified`）与下一步动作。

## 核心参考源（双源融合）

| 角色 | 参考仓库 | 取用内容 |
| --- | --- | --- |
| 工程骨架与 macOS 27.3 系统层 | 本地 `/Users/yujiale/onepluspad-2pro-macos` (`erhai`, SM8750) | 五平面分层、`board.toml` 契约、macOS 27.3 XNU 通用补丁、APFS 系统卷零修改叠加、安全安装/回退思路 |
| `muyu` 同机底层硬件事实 | `yehua123-oos/UniXNU-muyu` / `bozibz/UniXNU-muyu-17-build` | SM8635 (`cliffs`) 硬件验证表（UFS `0x177000`、触控 `0xa90000`、GPU MMIO/GMU、TSENS 温控、刷机避坑手册） |
| 同芯片族 macOS 桌面参考 | `iOSNJBrepo/macOS-uke` (`uke`, SM7675) | 已跑通完整 macOS 26.5 Finder 桌面 + Adreno 732 (`gen71100`) Metal + NT36532 触控 |
| 板级 UEFI 基础 | `Project-Silicium/Mu-Silicium` (`muyuPkg` / `PalawanPkg`) | SM8635 `MemoryMapLib`、3200×2136 GOP、`muyu.dsc` / `muyu.fdf` |

## 蓝牙（WCN7850）状态（已收尾 / `device-verified`）

- **驱动与硬件绑定**：[`drivers/soc/bluetooth/`](drivers/soc/bluetooth/)（详见 [蓝牙驱动 README](drivers/soc/bluetooth/README.md)，`com.unixnu.driver.Sm8750Bluetooth`），针对 `muyu` / SM8635 上的 WCN7850（"Hamilton 2.0"），使用 `QUP1 SE2` UART（`0x888000`、`SPI 584` / `INTID 616`、3.2 Mbps）、`TLMM gpio156` (`BT_EN`) / `gpio40..43` / `gpio80` (`SW_CTRL`)、共享 PMU 电源轨，以及 UFS `bluetooth_a` 分区固件（`hmtbtfw20.tlv` + `hmtnv20.bin`，实机回报版本 `BTFW.HAMILTON.2.0.1-00355-PATCHZ-1.87342.4.134535.5`）。
- **核心修复**：
  - 修复 `gpio156` (`BT_EN`) eGPIO bit 12 配置，拉起芯片供电并确认 `SW_CTRL in 1`。
  - [`QbtTty.c`](drivers/soc/bluetooth/QbtTty.c) 使用 `cdevsw_add(-24)` 立即注册 `/dev/cu.BLTH`，并将 [`startTransport()`](drivers/soc/bluetooth/Sm8750Bluetooth.cpp) 延后到 `run()` 在 `sm8750-bt-delay` 之后发布，消除启动早期锁竞态。
  - [`HciH4.h`](drivers/soc/bluetooth/HciH4.h) 与 [`Sm8750Bluetooth.cpp`](drivers/soc/bluetooth/Sm8750Bluetooth.cpp) 实现 Qualcomm In-Band Sleep（IBS：`0xFE`/`0xFD`/`0xFC`）运行时握手与帧间 IBS 字节剥离，保证 `/dev/cu.BLTH` 上 H4 帧同步无误。
- **验证结果**：
  - **主机单元测试**：全部 9 个主机单测（`bt_host`、`bt_bringup_host`、`h4_att_mtu_replay`、`h4_decoder_replay`、`hci_shim`、`nvm`、`sleep_resume_host`、`uart_irq`、`firmware_host`）在 ASan + UBSan 下全部通过。
  - **真机日志验收（`bt-stage3-l5-r3`，`sm8750-bt=5 sm8750-bt-delay=10`）**：`/dev/cu.BLTH`、`IOBluetoothFamily`、`IOUserBluetoothSerialDriver` 与 `bluetoothd` 正常初始化并持续接收 BLE 广播，统计 `completions=118`、`LE-reports=1010`、`IBS=526(s=254/w=254/a=18/txW=18/txA=254)`、`resyncs=0`、`oversized=0`、`TX-timeouts=0`。
  - **真机交互实测（`bt-stage3-l5-interactive`，关闭自动重启 `--reset-after 0`）**：系统内蓝牙耳机配对与音频播放正常可用。
- **当前启用参数与后续可选完善**：通过启动参数 `sm8750-bt=5 sm8750-bt-delay=10` 启用（交互体验需关闭 `piano-reset-after`）；后续如需继续收口，可补充验证 HFP/SCO 麦克风通话、Wi‑Fi + 蓝牙同启共存，以及缩短或默认化 `sm8750-bt-delay`。

## 电池与快充管理（PMIC GLINK BATTMGR）状态（已收尾 / `device-verified`）

- **驱动与硬件绑定**：[`drivers/soc/power/`](drivers/soc/power/)（详见 [电源驱动 README](drivers/soc/power/README.md)），在 `PMIC_RTR_ADSP_APPS` GLINK 通道上与 UCSI（`0x800b`）、PAN（`0x800c`）复用了 BATTMGR（`0x800a`），对应 PM7550BA 主充与双路 `smb1393` 电荷泵及 1S2P 双并联 ~8850 mAh 电芯，并向 macOS `powerd`/状态栏发布 `AppleSmartBattery`（`IOPMPowerSource`）。
- **核心能力与修复**：
  - Stage 1 实机对齐 QTI 布局自动探测、1S2P 遥测校验、电流符号自识别，以及 `prop 10/11`（`mi,thermal` 热档位 `0..15`）与 `prop 5`（uA 限流）双模式策略。
  - Stage 2 验证 `muyu-charge-limit`（5% 滞回）、`muyu-charge-ma`（`500..12300 mA`）、`muyu-input-suspend` 运行时写入与 `beginStop()` 停机自动恢复。
  - Stage 3 实现小米 OEM 协议（`0x50`/`0x51`）双电芯认证（`authentic=1`、`slave_authentic=1`）、UCSI 自动 `SET_UOR(DFP)` DR_SWAP、零密钥 10 步 SVID `0x2717` PD VDM 握手与继承 `ICL` 限流解除；代码审查中补齐 VDM 退避、3 次失败兜底清理（`verify_process=0`）、通道重连复位与 64 位有符号 `InstantAmperage`。
- **验证结果**：
  - **主机测试与静态检查**：[`drivers/soc/power/tests/run-host-tests.sh`](drivers/soc/power/tests/run-host-tests.sh)（4 套）与 [`drivers/soc/usb/host/tests/run-host-tests.sh`](drivers/soc/usb/host/tests/run-host-tests.sh)（11 套 + xHCI ABI 自检）在 ASan + UBSan 下全部通过，严格 `-Werror` 与 `.clang-format` 规范检查无警告。
  - **实机验证（`117cdd7a` 纯 RAM 启动）**：Stage 1/2/3 均 0 panic、`err=0/to=0`；解锁小米 2:1 电荷泵直充后实测 `vbus=8.813 V`、`imax=6100 mA`、`icl=6100 mA`，电池端净充峰值 `ibat=9540 mA`（`51%` SoC 下稳态 `8.663 V / 6685 mA`），15/15 笔 GLINK SET 全部 `res=0`。
- **启用参数**：默认启用 `muyu-power=2`（主动充电策略 + 小米协议快充解锁 + `AppleSmartBattery` 发布）；可通过 `muyu-power=1` 退回只读遥测，或 `muyu-power=0` 完全关闭。

## 触控（Novatek NT36532E / MuyuTouch）状态（已收尾 / `device-verified`）

- **驱动与硬件绑定**：[`drivers/board/muyu/touch/`](drivers/board/muyu/touch/)（详见 [触控驱动 README](drivers/board/muyu/touch/README.md)，`com.unixnu.driver.MuyuTouch`），针对 `muyu` / SM8635 CSOT `o81_42_02_0b` 面板，绑定 `qupv3_0_geni_se@0x00ac0000` / `SE4@0x00a90000` GENI SPI（19.2 MHz 轮询 / 4.8 MHz 下载）、`TLMM 0x0f100000`（`gpio16..19`、`gpio26`、`gpio54`）、`GCC 0x52008` / `RCG 0x183c8`、`apps-smmu 0x15000000`（Stream ID `0x00a3`）及 `novatek_nt36532_o81_fw_csot.bin`（60×40 矩阵）。
- **核心能力与代码收尾**：
  - 发布字节级一致的 609 字节 `IOHIDEventDriver` 兼容触控板 HID 描述符并自动绑定主屏 `NativeGopDisplay` 的 `IOMFBUUID`（`displayUUID`），配合 `piano-perf-input` 触发触控升频。
  - 实现 `piano-display-power` 亮灭屏联动与无死锁休眠唤醒恢复（拆分 `displayLock` / `powerLock`）、`RecoveryPolicy` 故障退避、GENI AHB 错误快照、THP 动态 `dt_us`（60/120/240 Hz）滤波与 `palm_events` 优先防误触取消。
  - 统一 `.clang-format` 规范并移除 [`tools/build-support/drivers.py`](tools/build-support/drivers.py) `touch_driver()` 中的全部 `-Wno-*` 编译抑制选项，补齐 [PROVENANCE.md](drivers/board/muyu/touch/PROVENANCE.md) 与 [触控驱动 README](drivers/board/muyu/touch/README.md)。
- **验证与启用**：[`drivers/board/muyu/touch/tests/run-host-tests.sh`](drivers/board/muyu/touch/tests/run-host-tests.sh) 在严格 C11 `-Werror` 及 C++20 ASan + UBSan 下全部通过；macOS 27.3 实机通过 `117cdd7a` `macos_nvram` DBGC 日志核验（`v=11`、`pid=598f`、`pumping at 19200 kHz`，稳态 `frames=426000 downs=139 ups=139 sent=8477 err=0`）。默认启用（`muyu-touch=1`），支持 `muyu-touch-rot=0..3` 旋转配置。

## USB Host（DWC3 xHCI + ADSP PMIC GLINK / UCSI）状态（已收尾 / `device-verified`）

- **驱动与硬件绑定**：[`drivers/soc/usb/host/`](drivers/soc/usb/host/)（详见 [USB Host README](drivers/soc/usb/host/README.md)，`PianoUsbHost` + 3 槽位 `AppleUSBXHCI` 子类 `PianoXhciHost` + `PianoUsbHostStackA2`），绑定 SM8635 DWC3 `usb@a600000`（`GIC SPI 133`、`apps-smmu 0x15000000` SID `0x40`）、QMP USB3/DP combo PHY（`0x88e8000`）、PM7550BA `eusb2-repeater@fd00`（APID 546）及 UFS `modem_a` ADSP 固件（`PMIC_RTR_ADSP_APPS` GLINK + UCSI `v1.10` / PAN）。
- **核心修复与架构收敛**：
  - 实现 `MUYU_USBHOST_STANDALONE=1` 下 `smmuSetup(2)` 独占接管 SID `0x40`（`slot 3 / bank 69 / ASID 69`，36 位 Write-Back 恒等页表），并补齐 Host/Device 预停机门禁（`quiesceDwc3ForSmmu`）、失败路径安全释放、非 `0x40` 流参数化及 fault 日志去重。
  - 实机验证 PM7550BA `SCHG_TYPE_C@2b00` 由 ADSP `pmic_glink` 独占（保持 `piano-usbhost-drp=0`），通过独立 ADSP + GLINK UCSI/PAN 自动协商 `Type-C 1.5 A` 对外供 VBUS 并同步切换 `QMP DP_COM_TYPEC_CTRL` 正反面通路。
  - 修复 `AppleUSBXHCI` 普通传输使用 `ir1`（`ioInterrupt`）而原 nub 仅暴露 `ir0`（`SPI 133`）导致的枚举/读写超时问题，扩展 `PianoUsbHostNub` 支持 `source 0/1/2`（`ir1`/`ir2` 经独立持久映射 `rtRegion` 轮询投递，含空口 20 ms 降频、新插 500 ms 热窗与 64 次连发退避）及确定性关机顺序。
- **验证与启用**：[`drivers/soc/usb/host/tests/run-host-tests.sh`](drivers/soc/usb/host/tests/run-host-tests.sh)（11 项 ASan/UBSan 主机单测 + `xhci-abi.py self-test`）与持久 KC 编译（427 slots ABI 检查）全过；`117cdd7a` macOS 27.3 Stage 6 实机 4 轮连续热插拔验证通过（SanDisk 3.2Gen1 USB 3.0 U 盘正反面挂载 `disk6s1` 读写、Rapoo USB 2.0 鼠标 DriverKit HID 零崩溃、SMMU Bank 69 `0 faults`、`ir1` 完成 9029+ 次）。日常仅需 `piano-usbhost=6`（默认自动启用 `adsp=2`；可选 `piano-usbhost-delay=15`、`piano-usbhost-diag=1`）；后续可选补充 Type-C 扩展坞多设备与 USB 等时音频（`ir2`）实测。

## 扬声器（4× AW88261 / AudioReach Core Audio）状态（已收尾 / `device-verified`）

- **驱动与硬件绑定**：[`drivers/board/muyu/audio/`](drivers/board/muyu/audio/)（详见 [扬声器驱动 README](drivers/board/muyu/audio/README.md)，传输由 `PianoUsbHost` 内 `adsp_apps` GLINK 承载，前端 kext 为 [`MuyuAudioOutput`](drivers/board/muyu/audio/output/MuyuAudioOutput.cpp)），针对 `muyu` / SM8635 四路 `AW88261`（芯片 ID `0x2113`，软件模拟开漏 I²C `GPIO44/45` 地址 `0x34..0x37`，复位 `GPIO30/149/123/124`）、`LPI6..9` pinmux、`apps-smmu` SID `0x1001/0x1081/0x1061` 及 `LPAIF_VA` 48 kHz 4-slot 32-bit TDM 链路，向 macOS Core Audio 发布内建扬声器 `IOAudio2Device`（`UID "Speaker"`）。
- **核心能力与修复**：
  - 按 `slottest2`（`muyu-audio=62`）横屏四路实机单槽听音结果修正 TDM 槽位路由（`slot 0/2` 对应左下 `0x35`/左上 `0x34` 为左声道，`slot 1/3` 对应右上 `0x36`/右下 `0x37` 为右声道），并支持 `muyu-audio-atten` 硬件限幅与 `muyu-audio-swap-lr` 左右对调。
  - 按 HyperOS 曲线把主音量校准为 `-42..0 dB`，补齐 `element 1/2`（`UCID 3/4`）独立左右声道平衡控制与 96 帧（2 ms）逐采样平滑音量/静音插值。
  - 完善瞬时 I²C 故障/中流重开图恢复与 HAL 时钟重锚、`PianoPowerContract` 休眠/唤醒握手、500 ms 优雅停流及全部并发锁与 Code Style（`.clang-format`）收尾。
- **验证与启用**：[`drivers/board/muyu/audio/tests/run-host-tests.sh`](drivers/board/muyu/audio/tests/run-host-tests.sh)（严格 C11 `-Werror` + `muyu-audio-acf.py` + ASan/UBSan）与 XNU 27.3 持久 KC（0 条音频警告）全过；`117cdd7a` 实机通过 `silent2`、`tone1`、`coreaudio1/2`、`interactive1`（21,534 周期零丢帧）、`slottest2`（`sent=1110 done=1110 error=0`）及 `interactive2` 验证。通过 `muyu-audio=64` 启用；后续可选在最新 KC 上复测桌面左右平衡滑块与休眠唤醒，及按需扩展原厂 ACF `6/10` 与 IV 保护。

## 物理按键（SPMI / PianoInput）状态（已收尾 / `device-verified`）

- **驱动与硬件绑定**：[`drivers/board/muyu/input/`](drivers/board/muyu/input/)（详见 [物理按键驱动 README](drivers/board/muyu/input/README.md)，`com.unixnu.driver.PianoInput`），通过只读 SPMI PMIC Arbiter v7 观察者通道（`0x0c400000` / `0x0c42d000` / `0x0c440000`）与全局 [`PianoSpmi.h`](drivers/soc/gpu/include/PianoSpmi.h) 总线锁读取 PMK8550 PON（`PPID 0x013`：`KPDPWR` bit 7 = 电源键，`RESIN` bit 6 = 音量-）及 PMXR2230 GPIO6（`PPID 0x18d`：bit 0 低有效 = 音量+），发布纯 3 键 Consumer Control `IOHIDDevice`（`Power 0x30`、`Volume Increment 0xE9`、`Volume Decrement 0xEA`，`0x1af4:0x5042`）由内核 `IOHIDEventDriver` 匹配。
- **核心能力**：板级头文件由 [`board-header.py`](drivers/board/muyu/input/board-header.py) 从 [`boards/muyu/board.toml`](boards/muyu/board.toml) 自动生成；实现 32 ms 消抖与初态防误触、自适应轮询（活跃 10 ms / 空闲 40 ms，支持 `piano-input-dark` 暗屏拉伸）、[`PianoPowerContract.h`](drivers/soc/gpu/include/PianoPowerContract.h) 休眠停采与 `PianoPolicy` 1.5 s 短/长按预留钩子。
- **验证与启用**：[`drivers/board/muyu/input/tests/run-host-tests.sh`](drivers/board/muyu/input/tests/run-host-tests.sh)（strict C++20 `-Werror` + ASan/UBSan）与 XNU 27.3 持久 KC（`PianoHIDDevice vs IOHIDDevice: 0 problem slots`）全过；`117cdd7a` 纯 RAM 启动 `macos_nvram` DBGC 实测（`3080` 次 SPMI 事务 `err=0/timeout=0`、40 笔 report 全部 `handleReport 0`）确认音量+、音量- 与长按电源键 ~1.5–2 s 关机/重启弹窗均正常；短按电源键已接入 `MuyuBacklight` + `PianoPolicy` + `MuyuTouchBlank` 实现息屏/唤醒切换。现已默认启用（`piano-input=1`；可通过 `piano-input=0` 关闭或 `piano-input=2` 打印按键边沿）。

## 双路背光与电源策略（KTZ8866 / MuyuBacklight + PianoPolicy）状态（已收尾 / `device-verified`）

- **驱动与硬件绑定**：[`drivers/board/muyu/backlight/`](drivers/board/muyu/backlight/)（`com.unixnu.driver.MuyuBacklight`，`IOClass "ErhaiBacklight"`）绑定双路 KTZ8866 `@0x11`（`i2c-2` TLMM `GPIO 52/53` 与 `i2c-7` TLMM `GPIO 176/177`），突发式开漏软件 I²C 仅操作亮度/使能寄存器 `{0x04, 0x05, 0x08}`（`0..2047`、`min_code=17`、`default_code=1400`、`2.0..500.0` nits），严守原厂 `msm_drm.ko` 安全契约。[`drivers/common/policy/`](drivers/common/policy/)（`com.unixnu.driver.PianoPolicy`）独立调度短按电源键（`< 1.5 s`）切换 `ErhaiBacklightBlank` 与 [`MuyuTouch.cpp`](drivers/board/muyu/touch/MuyuTouch.cpp) `MuyuTouchBlank`，长按（`>= 1.5 s`）透传系统关机对话框。
- **验证与启用**：[`backlight/tests/run-host-tests.sh`](drivers/board/muyu/backlight/tests/run-host-tests.sh) 与 [`policy/tests/run-host-tests.sh`](drivers/common/policy/tests/run-host-tests.sh) 全过；`117cdd7a` 实机通过 Stage 1（只读读回双路 `id=21 cfg1=53 cfg2=cd bl_en=7f code=1390 on=1`）与 Stage 2（`NativeGopDisplay` 亮度滑块 `128+` 次更新 `rc=0`、3 轮短按息屏/亮屏与 `MuyuTouchBlank` 切换、`0` panic）。现已默认启用（`erhai-backlight=2`、`piano-policy=2`，均可通过 `=0` 关闭；后续随帧休眠/真系统休眠适配切换至原生休眠锁屏）。

## 阶段里程碑

1. **Phase 0（当前）**：完成生态与硬件差量调研、配齐主机环境、**在不动任何分区的前提下**采集本机完整备份与硬件快照（live DTB、GPT、面板型号、原厂固件）。
2. **Phase 1（MVP 进桌面）**：确定路线（macOS 27.3 极简 7 模块骨架 vs macOS 26.5 `uke` 改配）→ 打通 UEFI + XNU EL1 8 核 + `NativeUfs` + GOP 显示 + Novatek 触控 → 实机进入 Finder 桌面。
3. **Phase 2（图形加速与温控安全）**：基于 `Allenwdk/NativeAdreno` (`0x43030b00` / `gen71100`) + `macOS-uke` 适配 Adreno 735 Metal 加速，并落地 TSENS 温度监控与基础降频保护。
4. **Phase 3（外设与持久化）**：**USB Host（已收尾，USB 3.0 U 盘正反面挂载与 USB 2.0 鼠标实测可用）**、USB 网络、WCN7850 **BT（已基本收尾，配对与音频实测可用）**/Wi‑Fi、**电池/充电（已收尾，支持小米协议快充与 `AppleSmartBattery`）**、**扬声器（已收尾，4× AW88261 Core Audio 立体声与平衡/淡入淡出可用）**、小米键盘盖、独立分区与多系统启动菜单。
