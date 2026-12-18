<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 小米平板 7 Pro (`muyu`) 原生 macOS 升级与演进计划

- **目标设备**：小米平板 7 Pro（`muyu`，Qualcomm SM8635 `cliffs`，Adreno 735，12 GB + 256 GB）
- **目标系统**：macOS 27.3（`26C5035r`，原生 EL1）
- **对照基准**：
  - `UniXNU/UniXNU-sheng`（小米平板 6S Pro / SM8550）：组件化目录契约、CI/台账校验、AWDL/AirDrop、`QcomIris`、`KeyboardCover`、Audio HAL、睡眠静默（`ShengSleep`）
  - `lenzhang/UniXNU-xiaomipad8pro`（小米平板 8 Pro / SM8750，`piano`）：36 模块清晰拆分、`PianoDpu` 完整切片、`PianoThermal`、`PianoSensors`/`PianoAuto`、桌面 UX/OSK、可复现构建与持久化安装/回滚体系

> **安全红线（延续自 [Phase 0 调研报告](archive/RESEARCH-PHASE0.md#4-小米平板-7-pro-muyu-硬性安全红线前人实机血泪教训)）**：
> 1. 绝不重新上锁 Bootloader，绝不刷写低版本底包或触碰 31 个受保护原厂分区；
> 2. 所有内核/驱动/用户态改动先通过主机 ASan/UBSan 门禁，再经 `fastboot boot` + `data-persist=2 data-store-flatten=0` 易失性 RAM 启动验证，通过后再讨论 `macos_esp` 持久化更新；
> 3. 绝不直接照搬 SM8550/SM8750 寄存器偏移、OPP 表或安全/硬件身份固件，所有 `cliffs`/SM8635 硬件常量必须以本机 `live-fdt`、厂商模块核对或实机只读探测为准。

---

## 1. 当前已实现驱动与工程基线盘点

按 [collection.py](../tools/build-support/collection.py) 当前编入内核集合 `MODULES` 的 25 个驱动模块及用户态图形栈统计，当前工程已完成核心能力与主要驱动解耦，正处于**“单点实机与主机回归齐全，待完成纯 RAM 联合收官验收与日用系统拼图补齐”**的阶段：

| 层次 | 模块 / 子系统 | 本地位置 | 当前状态 | 关键已知短板 |
| --- | --- | --- | --- | --- |
| 基础平台 | `ARMPlatformStandIn` | [drivers/common/platform/](../drivers/common/platform/) | `device-verified` | 核心源已收归本仓，见 [来源记录](../drivers/common/platform/ORIGIN.toml) |
| 存储 | `NativeUfs` / `NativeRamBlock` | [drivers/soc/ufs/](../drivers/soc/ufs/) / [ramblock/](../drivers/common/ramblock/) | `device-verified` | 已切至 `NATIVE_UFS_SM8635=1` 且 `tests/` 已接入 `tools/test-host.sh` |
| 密码与占位网 | `SoftwareAES` / `PianoNullEthernet` | [crypto/](../drivers/common/crypto/) / [network/](../drivers/common/network/) | `device-verified` | 基础稳定 |
| 显示与 DPU | `NativeGopDisplay` / `PianoDpu` | [drivers/soc/display/](../drivers/soc/display/) | `device-verified` | `piano-dpu=2`、`piano-dpu-ubwc=2`、`piano-dpu-cursor=1` 默认开启（`NativeGopDisplay` 翻转仍需 `piano-dpu-flip=4`）；刷新率切换、夜览 PCC 与面板休眠待补强 |
| 触控/背光/按键 | `MuyuTouch` / `MuyuBacklight` / `PianoInput` / `PianoPolicy` | [drivers/board/muyu/](../drivers/board/muyu/) / [policy/](../drivers/common/policy/) | `device-verified` | `PianoPolicy` 仅实现背光+触控“假息屏”，尚未接真系统睡眠；背光仍使用 `ErhaiBacklight` 类名 |
| 温控与 CPUFreq | `MuyuThermal` | [drivers/soc/thermal/](../drivers/soc/thermal/) | `device-verified` | 已从 GPU 拆出独立 kext（`muyu-thermal-off=0` 默认采温）；2026-12-18 模式 0/9 短测通过，但 `muyu-cpufreq` / `muyu-bus-dcvs` / `muyu-rpmh-unproxy` / `muyu-thermal-shutdown` 默认仍为 `0`，待 [RAM-CLOSEOUT.md](RAM-CLOSEOUT.md) 完整闭环 |
| GPU 与 Metal | `MuyuGpu` + `NativeMetal V2` | [drivers/soc/gpu/](../drivers/soc/gpu/) / [userland/native-metal-v2/](../userland/native-metal-v2/) | `device-verified` | 已移除旧 `m2v + Turnip` 栈并完成 Wave 53 及 `0001`–`0007` 默认转正 240 s RAM 冒烟（`3,163/3,163` UBWC4）；桌面 WebGL/WebGPU/VS Code 应用矩阵与 15 分钟长稳待测 |
| 视频硬解 | `PianoVideo` | [drivers/soc/video/PianoVideo/](../drivers/soc/video/PianoVideo/) | `device-verified` | L1–L6/V6 及 4K60/VT-RAM 已实机验证，`piano-video=6` / `piano-video-vt=1` 默认开启；多会话 V3 调度、AV1 Main10 `P010`、VP9 Profile 0/2（`piano-video-vp9=0` 默认关）与 IOSurface 零泄漏为 `host-verified`，待 `vt-live`/`vt-vp9` 实机验证 |
| ADSP 核心 | `MuyuAdspCore` | [drivers/soc/adsp/](../drivers/soc/adsp/) | `host-verified` | 已从原 USB/音频/电源拆分出独立 ADSP/GLINK/固件加载 kext，拆分后待实机联合回归 |
| USB Host | `PianoUsbHost` / `PianoXhciHost` / `PianoUsbHostStackA2` | [drivers/soc/usb/host/](../drivers/soc/usb/host/) | `device-verified` | `piano-usbhost=6` 默认开启；Stage 2 已拆出 `MuyuAdspCore` 和 `MuyuPower`，拆分后待实机回归 |
| USB Gadget | `PianoDwc3` | [drivers/soc/usb/host/PianoDwc3/](../drivers/soc/usb/host/PianoDwc3/) | `device-verified` (ACM) | 已独立编译编入 KC 且 CDC ACM 480 Mbit/s 64 次回显已实机验证；`piano-usb=0` 默认关闭，`piano-usb-handoff=1` 角色切换仅 `host-verified`；CDC-NCM 回调未启用 |
| 内建音频 | `MuyuAudioOutput` + `MuyuAudioBackend` | [drivers/board/muyu/audio/](../drivers/board/muyu/audio/) | `host-verified` | 拆分前扬声器与双麦全双工已 `device-verified`；Stage 3 拆分后已完成主机比对，待关闭 USB Host 复测；AW88261 IV 保护与 ACF `6/10` 未做 |
| 电池与充电 | `MuyuPower` (`MuyuPowerSource` / `BatteryBattmgr`) | [drivers/soc/power/](../drivers/soc/power/) | `device-verified` | `muyu-power=2` 默认开启；拆分前 Stage 1–3 已实机验证，`MuyuPower` 独立拆分与 UCSI 只读刷新为 `host-verified` 待复测；`muyu-charge-limit=80` 滞回待测 |
| Wi-Fi | `PianoWifi` / `PianoWifiEthernet` | [drivers/soc/wifi/](../drivers/soc/wifi/) | `device-verified` (Boot 86g) | `piano-wifi=8` / `piano-wifi-en0=1` 已默认开启；**Boot 87 加固与 Boot 88 WPA3-SAE 为 `host-verified` 待实机验证**；无 `awdl0`、checksum offload 与系统睡眠静默 |
| 蓝牙 | `Sm8750Bluetooth` | [drivers/soc/bluetooth/](../drivers/soc/bluetooth/) | `device-verified` | `sm8750-bt=5` 已默认开启；沿用 `Sm8750` 命名；睡眠后配对重连与 Wi-Fi 共存待完善 |
| 缺失子系统 | 真睡眠、键盘套、OSK、传感器、DP、摄像头 | — | `未实现` | [boards/muyu/board.toml](../boards/muyu/board.toml) 仍为 `sleep-disabled = 1`；[PianoDp](../drivers/soc/display/PianoDp/DpFake.h) 仅占位头 |

---

## 2. 总体升级路线（Phase A ~ Phase D）

```mermaid
flowchart LR
    PA["Phase A: 收口与工程门禁<br/>(工作区清理 / 3项待实机验证 / 统一CI测试)"] --> PB["Phase B: 架构解耦与去包袱<br/>(拆UsbHost/Audio/Power / 独立Thermal / 去外部旧锁)"]
    PB --> PC["Phase C: 日用关键能力补齐<br/>(DpuSlices / s2idle真睡眠 / AWDL / 音频保护)"]
    PC --> PD["Phase D: 平板完整生态与发布<br/>(键盘套 / OSK / 传感器 / DP / 持久化安装器)"]
```

---

## 3. 分阶段详细任务与验收标准

### Phase A：已有成果收口与工程门禁（优先级：P0）

**目标**：先把仓库里“已写完代码但未提交/未实机验证/未接入测试”的资产全部闭环，为后续大重构建立安全护栏。

#### A1. 工作区清理与分支收口（已完成）
- 已清理旧双跳图形栈（`userland/metal`、`userland/turnip`）并收敛为单一 `main` 分支，同步持续维护 [README.md](../README.md) 与 [porting.toml](../porting.toml)。

#### A2. 纯 RAM 联合收官验证（见 [RAM-CLOSEOUT.md](RAM-CLOSEOUT.md)）
1. **NativeMetal V2 + `MuyuThermal`**：
   - Wave 53 与 `0001`–`0007` 默认转正 240 s 冒烟已实机通过；现按 [RAM-CLOSEOUT.md](RAM-CLOSEOUT.md) 补齐 `thermal-0` / `thermal-9` 对照、**Chrome / Safari WebGPU/WebGL2、VS Code（Electron）、着色器缓存二次启动**及 15 分钟连续长稳回归。
2. **Wi-Fi Boot 87 & Boot 88（WPA3-SAE）**：
   - 按 [wifi/README.md](wifi/README.md) 与 [RAM-CLOSEOUT.md](RAM-CLOSEOUT.md) 完成 Boot 87 加固镜像在 WPA2 下的稳态复测，以及 Boot 88 在 WPA3-only AP 下的 SAE Group 19 / PMF 入网实机验证。
3. **Video 硬解（`PianoVideo`）与拆分模块复测**：
   - L1–L6/V6 及 4K60/VT-RAM 已实机验证；现需在 `117cdd7a` 实机复测多会话调度、AV1 Main10 `P010` 4K60、VP9 Profile 0/2（`piano-video-vp9=1`）以及 `MuyuAdspCore`/`MuyuPower`/`MuyuAudioBackend`/`PianoDwc3` 拆分后的联合/角色切换行为。

#### A3. 统一主机测试、隐私扫描与 CI 门禁（已落地）
- **[tools/test-host.sh](../tools/test-host.sh)**（调用 [tools/host-tests.py](../tools/host-tests.py)）：已支持 `--list` / `--all` / `--run FILTER...`，统一发现并运行 `NativeGopDisplay/tests`、`PianoDpu/tests`、`NativeUfs/tests`、`PianoWifi/tests`、`NativeRamBlock/tests`、`common/smmu/tests`、`common/log/tests`、`common/platform/tests`、`MuyuGpu`、`MuyuThermal`、`PianoVideo`、`PianoDwc3` 等全套主机测试。
- **隐私与合规扫描（[tools/privacy-scan.py](../tools/privacy-scan.py)）**：已接入全树扫描、`--staged` 与 `--diff` 基线校验。
- **`porting.toml` 校验与 GitHub Actions（[.github/workflows/checks.yml](../.github/workflows/checks.yml)）**：已启用 [tools/check-porting.py](../tools/check-porting.py) 与 macOS runner `tools/test-host.sh --all`。

**Phase A 验收标准**：`git status` 干净；[RAM-CLOSEOUT.md](RAM-CLOSEOUT.md) 矩阵、Wi-Fi Boot 88、`PianoVideo` 多会话/VP9 与驱动拆分回归均有实机证据与 `porting.toml` 记录；`tools/test-host.sh --all` 与 CI checks 全绿。

---

### Phase B：驱动解耦与历史包袱清理（优先级：P1）

**目标**：消除早期的 `PianoUsbHost` 大杂烩耦合、移除对外部旧提交 `2438556c` 的隐式构建依赖，并理顺 SM8635（`cliffs`）专属命名与内核补丁。

#### B1. 拆解 `PianoUsbHost` 三合一单体结构
- **Stage 2 & 3（已完成代码拆解，待实机对照）**：[MuyuAdspCore](../drivers/soc/adsp/) 统一管理 ADSP、GLINK 与固件加载；[MuyuPower](../drivers/soc/power/) 独立发布电池并处理 BATTMGR、UCSI 和 PAN；[MuyuAudioBackend](../drivers/board/muyu/audio/backend/) 与 [MuyuAudioOutput](../drivers/board/muyu/audio/output/) 已从 USB 与 ADSP 核心拆出为独立音频前后端 kext；`PianoUsbHost` 聚焦 USB Host 与 Type-C（另有独立设备模式 kext `PianoDwc3`）。
- **待验证**：对比 `piano-usbhost=6` 与 `piano-usbhost=0` 下 `MuyuPower` 的电池/充电/UCSI、`MuyuAudioBackend` + `MuyuAudioOutput` 的扬声器/双麦全双工以及重启恢复行为（既有设备验证记录来自拆分前）。

#### B2. 拆分独立温控与 CPUFreq 子系统（`MuyuThermal`，已完成拆解，待长稳评估）
- **现状**：[MuyuThermalGuard.h](../drivers/soc/thermal/MuyuThermalGuard.h) 已迁入独立 kext [`MuyuThermal`](../drivers/soc/thermal/README.md)（[drivers/soc/thermal/](../drivers/soc/thermal/)），负责三组 `tsens-v2`（`0x0c228000` / `0x0c229000` / `0x0c22a000`）、三簇 CPU EPSS（A520 / A720 / X4）与总线投票统计，并通过 `muyu-thermal-gpu` 与 `MuyuGpu` 解耦协作；当前 `muyu-cpufreq` / `muyu-bus-dcvs` / `muyu-rpmh-unproxy` 默认仍为 `0`，待 [RAM-CLOSEOUT.md](RAM-CLOSEOUT.md) 评估后转正。

#### B3. 解除对外部 `UniXNU-xiaomipad8pro` 旧提交的构建期隐式依赖
- **已完成部分**：平台源码和 `CmdDb.h` 已收归 [drivers/common/](../drivers/common/)；[tools/k27/](../tools/k27/) 与 [tools/k273/](../tools/k273/) 保存胶水、描述符、ADT 生成器、ABI 工具与 KC 补丁（按 `k27-kc`、`k273-kc` 顺序应用于 [固定版本 builder](../pins/kernel-build.lock.toml) 的临时副本，不再依赖 `native` 或 `caihong` 分支）；`NativeUfs` 已将构建宏切换为 `NATIVE_UFS_SM8635=1`（[drivers.py](../tools/build-support/drivers.py)）。
- **后续目标**：
  1. 逐步把 `ErhaiBacklight`、`Sm8750Bluetooth`、`Sm8750SmmuLock` 等遗留名称规范化（注意保留必要的兼容属性或过渡别名）。
  2. 审计 [kernel/patches/xnu-12377.121.6/series](../kernel/patches/xnu-12377.121.6/series)：剥离并归档仅针对 `SM8750` (`erhai`) 的 `s2idle/RPMh/LLCC-ISLAND1` 补丁，使 XNU 补丁树清晰分为“通用 k27/4K 补丁”与“SM8635 (`cliffs`) 平台补丁”。

**Phase B 验收标准**：`MuyuAdspCore`、`PianoUsbHost`、`MuyuAudioBackend`、`MuyuAudioOutput`、`MuyuPower`、`MuyuThermal` 各 kext 独立解耦编译并各自通过主机单测与实机冒烟；关闭 `PianoUsbHost` 不影响音频与充电，关闭 `MuyuGpu` 不影响温控与 CPU 调频；构建不依赖外部旧分支 `package/` 源码拼接。

---

### Phase C：补齐核心日用系统能力（优先级：P1 → P2）

**目标**：对标 `UniXNU-sheng` 与 `UniXNU-xiaomipad8pro` 的日常可用标准，补足显示高刷/护眼、真睡眠唤醒、AirDrop/AWDL 与音频保护。

#### C1. 完整完善 `PianoDpu` 切片与显示高级特性
- **参考**：`UniXNU-xiaomipad8pro` `package/PianoDpu/DpuSlices.cpp` 及 [DpuSlices.h](../drivers/soc/display/PianoDpu/DpuSlices.h)。
- **实施要点**：
  1. 以本机 CSOT O81 面板实测参数替换头文件里残留的 SM8750 `2310` 行等常量（确认 `muyu` 120/144/60 Hz 的准确 `TOTAL` / `VFP` / `HFP` / DPU TOP 中断号）。
  2. 实现 `DpuRefresh`（120 Hz 日用 / 60 Hz 静态空闲降刷 / 可选 144 Hz 挡位）与 `DpuPcc` / `DpuNightShift`（夜览色温矩阵）。
  3. 实现 `DpuPanel`（DSI 命令通道 LP/HS 切换、面板轻度睡眠与唤醒恢复），消除 `CMD_MODE_EN` 竞争导致黑屏的问题。
  4. 硬件光标（`hw-cursor=1`）与 UBWC4 零拷贝扫出（`piano-dpu-ubwc=2`）已在 `NativeGopDisplay` + `PianoDpu` 链路默认打通并实机验证（见 [GPU-NATIVEMETAL-V2.md](../docs/GPU-NATIVEMETAL-V2.md)），后续需纳入日常回归保持零拷贝稳定。

#### C2. 实现 SM8635 (`cliffs`) 系统级真睡眠与唤醒（`s2idle` / `MuyuSleep`）
- **参考**：`UniXNU-sheng` `ShengSleep.cpp` + `ShengDisplayStandby.cpp`，以及 `UniXNU-xiaomipad8pro` `PianoSleep` / `local/arm64-*-s2idle-*` 经验。
- **实施要点**：
  1. 从 `muyu` 原厂 `live-fdt.dts` 梳理 SM8635 PDC 映射、RPMh TCS（`drv-2 @0x17a20000`）与 AOD/AOSS 睡眠投票机制。
  2. 实现 `MuyuSleep` 唤醒仲裁（电源键 PMK8550 PON、合盖/霍尔 GPIO、RTC 定时，参考 `sheng` 保存/恢复 TLMM `INTR_CFG` 并屏蔽非唤醒中断）。
  3. 为 `PianoWifi`、`Sm8750Bluetooth`、`MuyuTouch`、`MuyuAudioBackend` / `MuyuAudioOutput`、`NativeUfs`、`PianoUsbHost` 统一接入 `kIOMessageSystemWillSleep` / `DidWake`（包括 Wi-Fi <50 ms 同步 quiesce，修复 BT 唤醒后异常）。
  4. 打通 [PianoPolicy.cpp](../drivers/common/policy/PianoPolicy.cpp) 与 `piano-sleep=1` 的联动，在 [board.toml](../boards/muyu/board.toml) 实测通过后开启系统睡眠。

#### C3. 无线、音频与电源日用收尾
- **Wi-Fi（参考 `sheng` `WifiAwdl` + `ShengEthernet`）**：
  - 在 `PianoWifiEthernet` / `PianoWifi` 中加入软件 AWDL 接口（`awdl0`）支持 AirDrop/隔空投送，启用 TCP/UDP/IPv4/IPv6 checksum offload，并联动 `Sm8750Bluetooth` 射频共存信道通知。
- **音频（参考 `sheng` `hal/ShengAudioPlugIn.c` 与 `piano` `AudioSpkProt.c` / `PianoMicNS`）**：
  - 补齐 AW88261 IV 电流电压监控保护与原厂 ACF 配置 `6/10` 解析，防止高音量失真或烧毁扬声器。
  - 评估引入用户态 `MicNS` 降噪或 `AudioServerPlugIn` 方案以改善录音/通话音质。
- **电源（参考 `piano` `PianoPower`）**：
  - 完成 `muyu-charge-limit=80` 滞回策略桌面实测，验证连接 PD 充电头重新协商（DR_SWAP / 9 V VDM）的稳定性与拔插恢复。

**Phase C 验收标准**：`120 Hz` 日常 + 夜览可用；`pmset sleepnow` / 短按电源键可进入真睡眠且可稳定唤醒（无 2 秒自唤醒、唤醒后 Wi-Fi/触控/显示/音频全部正常）；AWDL 可发现近场 Apple 设备；扬声器保护激活。

---

### Phase D：平板完整生态与可复现安装发布体系（优先级：P2）

**目标**：让小米平板 7 Pro 从“极客实验平台”演进为功能完整、结构清晰、第三方开发者可安全复现安装的开源工程。

#### D1. 缺失平板外设与桌面交互体验
1. **官方键盘保护套与触控板（`MuyuKeyboard`）**：
   - 基于已在 `muyu` 设备树探测到的 `IICKeyboard (XM_O81_V209-0729)`，参考 `UniXNU-sheng`（`KeyboardCover` + `QcomDevAuth` WN8030 认证）与 `UniXNU-xiaomipad8pro`（`PianoKeyboard`），实现键盘/触控板 HID 驱动与合盖检测联动休眠。
2. **无键盘桌面 UX 与屏幕软键盘（OSK）**：
   - 参考 `UniXNU-xiaomipad8pro` `tooling/userland/`，引入锁屏与桌面自动弹出的屏幕软键盘（连接蓝牙/保护套键盘自动隐藏）、`piano-boot-quiet` 静默开机、精简启动后台项（BTM 审计）与触控缩放/手势优化。
3. **传感器、自动旋转与自动亮度（`MuyuSensors` + `MuyuAuto`）**：
   - 参考 `piano` 的 `PianoSensors`（读 `persist` 校准 + ADSP SSC）与 `PianoAuto`，实现重力传感器横竖屏自动旋转与环境光自动亮度调节。
4. **扩展硬件按需支持**：
   - **USB Gadget/调试（`PianoDwc3`）**：[drivers/soc/usb/host/PianoDwc3/](../drivers/soc/usb/host/PianoDwc3/) 已拆出独立 kext 并实机验证 CDC ACM 480 Mbit/s 通信，后续补齐 CDC-NCM 网卡回调并在实机验证与 `PianoUsbHost` 的动态角色切换（Device ↔ Host OTG）。
   - **外接显示（`PianoDp`）**：替换占位头 [DpFake.h](../drivers/soc/display/PianoDp/DpFake.h)，参考 `piano` `PianoDp` 补齐 QMP ComboPHY DP 模式、AUX/EDID 读取与链路训练。
   - **摄像头（`PianoCamera`）**：参考 `piano` `PianoCamera`，实现前摄 1080p30 硬件管线以支持 Photo Booth / 会议视频。

#### D2. 可复现构建与安全安装/多系统工具链
- **标准化构建流水线（参考 `piano` `tooling/repro/` & `sheng` `scripts/package.sh`）**：
  - 将 [tools/build](../tools/build) 与 [tools/build-muyu-volumes.sh](../tools/build-muyu-volumes.sh) 整合为清晰的四步 CLI：`check-host`（环境体检）-> `fetch-inputs`（按锁校验）-> `build`（内核 + 驱动 + `NativeMetal V2` + 卷）-> `verify`（离线镜像/签名/段重叠全检）。
- **持久化安装器、引导菜单与系统切换（参考 `piano` `tooling/persist/`、`tooling/bootmenu/`、`userland/piano-startup-disk/`）**：
  - 建立带只读预检（核对本机 GPT 31 个受保护分区、槽位、容量、SHA-256 备份回读）的安全安装与 `macos_esp` 增量升级工具。
  - 提供无键盘触控/音量键可选的启动选择器（macOS / Android 双系统切换与安全回滚条目）以及 macOS 内的“启动磁盘”图形界面 App。

**Phase D 验收标准**：支持无键盘完整平板交互（OSK + 自动旋转 + 键盘保护套）；第三方具备 Mac 主机与对应官方包即可按文档通过校验脚本完整复现构建与安全安装/回滚。

---

## 4. 风险与约束备忘

1. **固件与隐私边界**：任何情况下不向仓库提交原厂提取固件（`vpu30_2v.mbn`、`gen71100_*`、`aw882xx_acf.bin`、`novatek_*.bin`）、本机 `/sys/firmware/fdt` 转储或身份数据；Phase A3 的 `privacy-scan.py` 应作为强制前置检查。
2. **12 GB 内存预算约束**：`muyu` 为 12 GB RAM（HLOS 可用约 11.3 GiB 且高地址存在 3 段不可分配空洞），比 `piano` 的 16/24 GB 更紧，移植 `PianoVideo`（4K 会话需 150~440 MiB）与启用 `MuyuDpu` 缓冲池时需严格控制 `kern.maxvnodes`（可借鉴 `sheng` `board.toml` 设为 `32768`）与内核分配上限。
3. **测试隔离原则**：Phase B 的驱动拆分须保证**每次只拆分一个子系统**，先通过主机 ASan/UBSan 回归，再以 `data-persist=2 data-store-flatten=0` 单次 RAM 启动比对硬件寄存器读写与功能行为，确认零退化后再合入持久镜像。
