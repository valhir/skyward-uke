<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 小米平板 7 Pro (`muyu`) 原生 macOS 升级与演进计划

- **目标设备**：小米平板 7 Pro（`muyu`，Qualcomm SM8635 `cliffs`，Adreno 735，12 GB + 256 GB）
- **目标系统**：macOS 27.3（`26C5035r`，原生 EL1）
- **对照基准**：
  - `UniXNU/UniXNU-sheng`（小米平板 6S Pro / SM8550）：组件化目录契约、CI/台账校验、AWDL/AirDrop、`QcomIris`、`KeyboardCover`、Audio HAL、睡眠静默（`ShengSleep`）
  - `lenzhang/UniXNU-xiaomipad8pro`（小米平板 8 Pro / SM8750，`piano`）：36 模块清晰拆分、`PianoDpu` 完整切片、`PianoThermal`、`PianoSensors`/`PianoAuto`、桌面 UX/OSK、可复现构建与持久化安装/回滚体系

> **安全红线**：
> 1. 绝不重新上锁 Bootloader，绝不刷写低版本底包或触碰 31 个受保护原厂分区；
> 2. 所有内核/驱动/用户态改动先通过主机 ASan/UBSan 门禁，再经纯 RAM `fastboot boot`（`data-persist=0`、`piano-nvram-log=0`、无持久 Data/ESP 挂载）验证；待 P0-4 与实机收官全绿后再讨论 `macos_esp` 持久化更新；
> 3. 绝不直接照搬 SM8550/SM8750 寄存器偏移、OPP 表或安全/硬件身份固件，所有 `cliffs`/SM8635 硬件常量必须以本机 `live-fdt`、厂商模块核对或实机只读探测为准。

---

## 1. 当前已实现驱动与工程基线盘点

当前处于 P0 收口阶段。以 [移植台账](../../porting.toml) 的五级状态为准。25 项中，原厂硬件资料与诊断为 `planned`（2 项），主机环境、音频和 DPU 切片为 `host-verified`（3 项），其余 20 项为 `code-written`。`ram-verified` 与 `installed-verified` 均为 0 项。纯 RAM 验收须符合 [纯 RAM 报告规范](../archive/RAM-REPORTS.md)。

下表按 [内核集合](../../tools/build-support/collection.py) 与用户态组件归类。未单列的模块不推定为已验证。所有未证实的 SM8635 硬件缺口均待对照 muyu 实时 FDT/厂商模块核实。

| 层次 | 模块 / 子系统 | 本地位置 | 当前台账等级 | 历史临时启动观察（不计入当前验收） | 关键已知短板与待验证项 |
| --- | --- | --- | --- | --- | --- |
| 基础平台 | `ARMPlatformStandIn` | [drivers/common/platform/](../../drivers/common/platform/) | — | — | 核心源已收归本仓，见 [来源记录](../../drivers/common/platform/ORIGIN.toml) |
| 存储与内存 | `NativeUfs` / `NativeRamBlock` | [drivers/soc/ufs/](../../drivers/soc/ufs/) / [ramblock/](../../drivers/common/ramblock/) | `code-written` | 旧版存储与内存记录 | 已切至 `NATIVE_UFS_SM8635=1`；`vm_compression_limit=655360`（2.5 GiB @ 4K）+ `kern.maxvnodes=32768` 已落地并通过 `boot_args_test.py`，待实机 `vm_stat` 验证 |
| 密码与占位网 | `SoftwareAES` / `PianoNullEthernet` | [crypto/](../../drivers/common/crypto/) / [network/](../../drivers/common/network/) | — | — | 核对缺失身份时的占位地址分类 |
| 显示与 DPU | `NativeGopDisplay` / `PianoDpu` | [drivers/soc/display/](../../drivers/soc/display/) | 显示 `code-written`，切片 `host-verified` | B1b 显示记录 | `piano-dpu=2`、`ubwc=2`、`cursor=1` 默认开启（`NativeGopDisplay` 默认 `dpuLevel=2`，`tools/build` seeded 默认附 `flip=4`）；`DpuSlices`（刷新率/PCC 夜览/面板轻休眠）已在源码实现但默认关闭。当前 `DpuSlices.h` 通过 `activeMixers()` 从 DPU 10.x `CTL_LAYER*` 推导活跃 mixer，`DpuPanel.h` 复用同一逻辑。`kDsiResetClocks`、`kDsiDmaCtrl1` 与 `kDsiShadow` 待对照 muyu 实时 FDT/厂商模块核实，确认后再开启 |
| 触控/背光/按键 | `MuyuTouch` / `MuyuBacklight` / `PianoInput` / `PianoPolicy` | [drivers/board/muyu/](../../drivers/board/muyu/) / [policy/](../../drivers/common/policy/) | `code-written` | 旧版输入与背光记录 | `PianoPolicy` 仅实现背光+触控“假息屏”，尚未接真系统睡眠；背光仍沿用 `ErhaiBacklight` 类名 |
| 温控与 CPUFreq | `MuyuThermal` | [drivers/soc/thermal/](../../drivers/soc/thermal/) | `code-written` | 2026-12-18 模式 0/9 短测 | 已拆出独立 kext（`muyu-thermal-off=0` 默认采温）；`muyu-cpufreq` / `muyu-bus-dcvs` / `muyu-rpmh-unproxy` / `muyu-thermal-shutdown` 默认仍为 `0`，待同条件 `thermal-0`/`thermal-9`、Park 与 AC 往返验证 |
| GPU 与 Metal | `MuyuGpu` + `NativeMetal V2` | [drivers/soc/gpu/](../../drivers/soc/gpu/) / [userland/native-metal-v2/](../../userland/native-metal-v2/) | `code-written` | Wave 53 与 `0001`–`0007` 默认配置 240 s 冒烟（UBWC4 3,163/3,163） | 已移除旧 `m2v + Turnip` 栈；`desktop.img` WebGL2/WebGPU/VS Code 矩阵与 15 分钟长稳待测 |
| 视频硬解 | `PianoVideo` | [drivers/soc/video/PianoVideo/](../../drivers/soc/video/PianoVideo/) | `code-written` | L1–L6、4K60、VT-RAM。L1 及 4K60/VT 记录含 `data-persist=2`，不符合纯 RAM 的 `data-persist=0` 要求 | `piano-video=6` / `vt=1` 默认开启；多会话 V3 调度、AV1 Main10 `P010`、VP9 Profile 0/2（`piano-video-vp9=0` 默认关）与 IOSurface 零泄漏仅有主机侧记录，待 `video-vt-live` / `video-vt-vp9` 实机验证 |
| ADSP 核心 | `MuyuAdspCore` | [drivers/soc/adsp/](../../drivers/soc/adsp/) | `code-written` | — | 已从原 USB/音频/电源拆分出独立 ADSP/GLINK/固件加载 kext，待 `split-nousb` 等实机联合回归 |
| USB Host | `PianoUsbHost` / `PianoXhciHost` / `PianoUsbHostStackA2` | [drivers/soc/usb/host/](../../drivers/soc/usb/host/) | `code-written` | 拆分前 USB Host 记录 | `piano-usbhost=6` 默认开启；Stage 2 已拆出 `MuyuAdspCore` 与 `MuyuPower`，拆分后待实机回归 |
| USB Gadget | `PianoDwc3` | [drivers/soc/usb/host/PianoDwc3/](../../drivers/soc/usb/host/PianoDwc3/) | USB 主机 `code-written`，设备模式未单列 | CDC ACM 480 Mbit/s、64 次回显 | `piano-usb=0` 默认关闭，`piano-usb-handoff=1` 角色切换仅有主机侧记录；CDC-NCM 未实机验证 |
| 内建音频 | `MuyuAudioOutput` + `MuyuAudioBackend` | [drivers/board/muyu/audio/](../../drivers/board/muyu/audio/) | `host-verified` | 拆分前音频记录 | `muyu-audio=192` 默认开启；待 `split-nousb.img`（`piano-usbhost=0`）实机复测双麦/扬声器；AW88261 IV 保护与 ACF `6/10` 未做 |
| 电池与充电 | `MuyuPower` (`MuyuPowerSource` / `BatteryBattmgr`) | [drivers/soc/power/](../../drivers/soc/power/) | `code-written` | 拆分前供电记录 | `muyu-power=2` 默认开启；待 `split-nousb.img` 验证独立供电与重启恢复；`muyu-charge-limit=80` 滞回待测 |
| Wi-Fi | `PianoWifi` / `PianoWifiEthernet` | [drivers/soc/wifi/](../../drivers/soc/wifi/) | `code-written` | Boot 86g WPA2 观察 | `piano-wifi=8` / `en0=1` / `iovaEnabled` (level ≥ 5) 默认开启；Boot 87 PMF/IGTK 加固与 Boot 88 WPA3-SAE 仅完成离线准备，待 `wifi-boot87-88.img` 实机验证；无 `awdl0` 与睡眠静默 |
| 蓝牙 | `Sm8750Bluetooth` | [drivers/soc/bluetooth/](../../drivers/soc/bluetooth/) | `code-written` | 旧版蓝牙记录 | `sm8750-bt=5` 默认开启；沿用 `Sm8750` 命名；睡眠重连与 Wi-Fi 共存待完善 |
| 缺失子系统 | 真睡眠、键盘套、OSK、传感器、DP、摄像头 | — | — | — | [boards/muyu/board.toml](../../boards/muyu/board.toml) 仍为 `sleep-disabled = 1`；[PianoDp](../../drivers/soc/display/PianoDp/DpFake.h) 仅占位头 |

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

**目标**：补齐已有代码的实机验证和测试覆盖，为后续重构建立安全护栏。

#### A1. 工作区清理（已完成）
- 旧双跳图形栈（`userland/metal`、`userland/turnip`）已清理。`main` 在提交 `c267790` 后复核时工作区干净（原 14 组历史清单已退役删除）。

#### A2. 纯 RAM 联合收官验证（见 [RAM-CLOSEOUT.md](../archive/RAM-CLOSEOUT.md)）
1. **NativeMetal V2 + `MuyuThermal`**：
   - 以历史 240 s 冒烟为对照，按 [RAM-CLOSEOUT.md](../archive/RAM-CLOSEOUT.md) 补齐 `thermal-0` / `thermal-9` 对照、**Chrome / Safari WebGPU/WebGL2、VS Code（Electron）、着色器缓存二次启动**及 15 分钟连续长稳回归。
2. **Wi-Fi Boot 87 & Boot 88（WPA3-SAE）**：
   - 按 [wifi/README.md](../wifi/README.md) 与 [RAM-CLOSEOUT.md](../archive/RAM-CLOSEOUT.md) 完成 Boot 87 加固镜像在 WPA2 下的稳态复测，以及 Boot 88 在 WPA3-only AP 下的 SAE Group 19 / PMF 入网实机验证。
3. **Video 硬解（`PianoVideo`）与拆分模块复测**：
   - 旧视频测试镜像使用了持久化配置，不能用于纯 RAM 验收。需在目标 muyu 上以当前版本复测多会话调度、AV1 Main10 `P010` 4K60、VP9 Profile 0/2（`piano-video-vp9=1`）以及 `MuyuAdspCore`/`MuyuPower`/`MuyuAudioBackend`/`PianoDwc3` 拆分后的联合/角色切换行为。

**VIDEO_CC 偏移冲突**（按 MVS0、MVS0C 顺序）：[board.toml](../../boards/muyu/board.toml) 的 `videocc_mvs0_shift`、`videocc_mvs0c_shift` 为 `0x8128`、`0x812c`，[VideoHw.h](../../drivers/soc/video/PianoVideo/VideoHw.h) 的 `kCcMvs0Shift`、`kCcMvs0cShift` 为 `0x8144`、`0x8148`。[VideoSurvey.h](../../drivers/soc/video/PianoVideo/VideoSurvey.h) 按驱动常量读取，[PianoVideo.cpp](../../drivers/soc/video/PianoVideo/PianoVideo.cpp) 将读取结果写入日志。未发现构建脚本从这两个板级字段生成常量，也未找到能独立确认偏移的测试或台账记录。两组值均保留，待对照 muyu 实时 FDT/厂商模块核实。

- [ ] 从实时 FDT 核对 VIDEO_CC 节点的 `compatible`、基址和映射范围。
- [ ] 对照同版本厂商时钟模块，逐项确认两个 SHIFT 时钟的名称、相对偏移及位定义，记录模块版本和出处。
- [ ] 将核实结果与板级字段、驱动常量和读取路径逐项比对，再决定是否修正。

#### A3. 统一主机测试、隐私扫描与 CI 门禁（已落地）
- **[tools/test-host.sh](../../tools/test-host.sh)**（调用 [tools/host-tests.py](../../tools/host-tests.py)）：已支持 `--list` / `--all` / `--run FILTER...`，统一发现并运行 `NativeGopDisplay/tests`、`PianoDpu/tests`、`NativeUfs/tests`、`PianoWifi/tests`、`NativeRamBlock/tests`、`common/smmu/tests`、`common/log/tests`、`common/platform/tests`、`MuyuGpu`、`MuyuThermal`、`PianoVideo`、`PianoDwc3` 等全套主机测试。
- **隐私与合规扫描（[tools/privacy-scan.py](../../tools/privacy-scan.py)）**：已接入全树扫描、`--staged` 与 `--diff` 基线校验。
- **`porting.toml` 校验与 GitHub Actions（[.github/workflows/checks.yml](../../.github/workflows/checks.yml)）**：已启用 [tools/checks/check-porting.py](../../tools/checks/check-porting.py) 与 macOS runner `tools/test-host.sh --all`。

**Phase A 验收标准**：`git status` 干净；[RAM-CLOSEOUT.md](../archive/RAM-CLOSEOUT.md) 矩阵、Wi-Fi Boot 88、`PianoVideo` 多会话/VP9 与驱动拆分回归均有实机证据与 `porting.toml` 记录；`tools/test-host.sh --all` 与 CI checks 全绿。

---

### Phase B：驱动解耦与历史包袱清理（优先级：P1）

**目标**：消除早期的 `PianoUsbHost` 大杂烩耦合、移除对外部旧提交 `2438556c` 的隐式构建依赖，并理顺 SM8635（`cliffs`）专属命名与内核补丁。

#### B1. 拆解 `PianoUsbHost` 三合一单体结构（代码拆解已完成，待 `split-nousb` 实机对照）
- **Stage 2 & 3（音频 `host-verified`，ADSP、USB Host 和电源 `code-written`，待纯 RAM 实机对照）**：[MuyuAdspCore](../../drivers/soc/adsp/) 统一管理 ADSP、GLINK 与固件加载；[MuyuPower](../../drivers/soc/power/) 独立发布电池并处理 BATTMGR、UCSI 和 PAN；[MuyuAudioBackend](../../drivers/board/muyu/audio/backend/) 与 [MuyuAudioOutput](../../drivers/board/muyu/audio/output/) 已从 USB 与 ADSP 核心拆出为独立音频前后端 kext；`PianoUsbHost` 聚焦 USB Host 与 Type-C（另有独立设备模式 kext `PianoDwc3`）。
- **待验证**：通过 `split-nousb.img`（`piano-usbhost=0 muyu-power=2 muyu-audio=192`）对比 `piano-usbhost=6` 与 `piano-usbhost=0` 下 `MuyuPower` 的电池/充电/UCSI、`MuyuAudioBackend` + `MuyuAudioOutput` 的扬声器/双麦全双工以及重启恢复行为（既有设备验证记录来自拆分前）。

#### B2. 拆分独立温控与 CPUFreq 子系统（`MuyuThermal`，已完成拆解，待长稳评估）
- **现状**：[MuyuThermalGuard.h](../../drivers/soc/thermal/MuyuThermalGuard.h) 已迁入独立 kext [`MuyuThermal`](../drivers/soc/thermal/README.md)（[drivers/soc/thermal/](../../drivers/soc/thermal/)），负责三组 `tsens-v2`（`0x0c228000` / `0x0c229000` / `0x0c22a000`）、三簇 CPU EPSS（A520 / A720 / X4）与总线投票统计，并通过 `muyu-thermal-gpu` 与 `MuyuGpu` 解耦协作；当前 `muyu-cpufreq` / `muyu-bus-dcvs` / `muyu-rpmh-unproxy` 默认仍为 `0`，待 [RAM-CLOSEOUT.md](../archive/RAM-CLOSEOUT.md) `thermal-0` vs `thermal-9` 对照与 Park/AC 往返评估后逐项转正。

#### B3. 解除对外部 `UniXNU-xiaomipad8pro` 旧提交的构建期隐式依赖
- **已完成部分**：平台源码和 `CmdDb.h` 已收归 [drivers/common/](../../drivers/common/)；[tools/k27/](../../tools/k27/) 与 [tools/k273/](../../tools/k273/) 保存胶水、描述符、ADT 生成器、ABI 工具与 KC 补丁（按 `k27-kc`、`k273-kc` 顺序应用于 [固定版本 builder](../../pins/kernel-build.lock.toml) 的临时副本，不再依赖 `native` 或 `caihong` 分支）；`NativeUfs` 已将构建宏切换为 `NATIVE_UFS_SM8635=1`（[drivers.py](../../tools/build-support/drivers.py)）。
- **后续目标**：
  1. 逐步把 `ErhaiBacklight`、`Sm8750Bluetooth`、`Sm8750SmmuLock` 等遗留名称规范化（注意保留必要的兼容属性或过渡别名）。
  2. 审计 [kernel/patches/xnu-12377.121.6/series](../../kernel/patches/xnu-12377.121.6/series)：剥离并归档仅针对 `SM8750` (`erhai`) 的 `s2idle/RPMh/LLCC-ISLAND1` 补丁，使 XNU 补丁树清晰分为“通用 k27/4K 补丁”与“SM8635 (`cliffs`) 平台补丁”。

**Phase B 验收标准**：`MuyuAdspCore`、`PianoUsbHost`、`MuyuAudioBackend`、`MuyuAudioOutput`、`MuyuPower`、`MuyuThermal` 各 kext 独立解耦编译并各自通过主机单测与实机冒烟；关闭 `PianoUsbHost` 不影响音频与充电，关闭 `MuyuGpu` 不影响温控与 CPU 调频；构建不依赖外部旧分支 `package/` 源码拼接。

---

### Phase C：补齐核心日用系统能力（优先级：P1 → P2）

**目标**：对标 `UniXNU-sheng` 与 `UniXNU-xiaomipad8pro` 的日常可用标准，补足显示高刷/护眼、真睡眠唤醒、AirDrop/AWDL 与音频保护。

#### C1. 核平并验证 `PianoDpu` 切片与显示高级特性（源码已落地但默认关闭）
- **现状**：[DpuSlices.cpp](../../drivers/soc/display/PianoDpu/DpuSlices.cpp)、[DpuRefresh.h](../../drivers/soc/display/PianoDpu/DpuRefresh.h)、[DpuPcc.h](../../drivers/soc/display/PianoDpu/DpuPcc.h)、[DpuPanel.h](../../drivers/soc/display/PianoDpu/DpuPanel.h)、[DpuModes.h](../../drivers/soc/display/PianoDpu/DpuModes.h)、[DpuModeSwitch.h](../../drivers/soc/display/PianoDpu/DpuModeSwitch.h) 与 [DpuNightShift.h](../../drivers/soc/display/PianoDpu/DpuNightShift.h) **已在源码中实现并接入主机测试，但所有写切片默认保持关闭**（`piano-dpu-refresh`、`native-gop-display-night-shift`、`piano-dpu-pcc`、`piano-dpu-panel` 均未默认开启）。
- **静态核查已知缺口（转正前必修）**：
  1. **DPU 10.x 活跃 mixer 读取**：`DpuSlices.h` 的 `activeMixers()` 和 `DpuPanel.h` 的 `resetPanelCtl()` 已基于 DPU 10.x `CTL_LAYER*` 推导活跃 LM/DSPP 掩码。该逻辑仍只有主机证据，真实寄存器语义待对照 muyu 实时 FDT/厂商模块核实。
  2. **SM8635 DSI 复位与影子寄存器核对**：`kDsiResetClocks`、`kDsiDmaCtrl1 (0x390)`、`kDsiShadow` 与 `kIntEnables` 待对照 muyu 实时 FDT/厂商模块核实。`DpuSlices.cpp` 的 `voteModeBandwidth()` 已包含门控与预算检查，但尚未取得 SM8635 真机长稳帧时基证据。`piano-dpu-refresh-db=1|2` 的影子寄存器顺序需在纯 RAM 实机先跑 `piano-dpu-refresh=plan` 再单变量验证。
  3. **硬件光标与 UBWC4 零拷贝**：`piano-dpu-cursor=1` 与 `piano-dpu-ubwc=2` 在 `NativeGopDisplay` + `PianoDpu` 链路有 240 s 历史冒烟记录（见 [GPU-NATIVEMETAL-V2.md](GPU-NATIVEMETAL-V2.md)），后续需纳入 15 分钟桌面长稳回归。

#### C2. 实现 SM8635 (`cliffs`) 系统级真睡眠与唤醒（`s2idle` / `MuyuSleep`）
- **参考**：`UniXNU-sheng` `ShengSleep.cpp` + `ShengDisplayStandby.cpp`，以及 `UniXNU-xiaomipad8pro` `PianoSleep` / `local/arm64-*-s2idle-*` 经验。
- **实施要点**：
  1. 从 `muyu` 原厂 `live-fdt.dts` 梳理 SM8635 PDC 映射、RPMh TCS（`drv-2 @0x17a20000`）与 AOD/AOSS 睡眠投票机制。
  2. 实现 `MuyuSleep` 唤醒仲裁（电源键 PMK8550 PON、合盖/霍尔 GPIO、RTC 定时，参考 `sheng` 保存/恢复 TLMM `INTR_CFG` 并屏蔽非唤醒中断）。
  3. 为 `PianoWifi`、`Sm8750Bluetooth`、`MuyuTouch`、`MuyuAudioBackend` / `MuyuAudioOutput`、`NativeUfs`、`PianoUsbHost` 统一接入 `kIOMessageSystemWillSleep` / `DidWake`（包括 Wi-Fi <50 ms 同步 quiesce，修复 BT 唤醒后异常）。
  4. 打通 [Sm8750Policy.cpp](../../drivers/common/policy/Sm8750Policy.cpp) 与 `sm8750-sleep=1`（兼容别名 `piano-sleep=1`）的联动，在 [board.toml](../../boards/muyu/board.toml) 实测通过后开启系统睡眠。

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
   - **USB Gadget/调试（`PianoDwc3`）**：[drivers/soc/usb/host/PianoDwc3/](../../drivers/soc/usb/host/PianoDwc3/) 已拆出独立 kext，CDC ACM 480 Mbit/s 为历史观察，后续补齐 CDC-NCM 网卡回调并在实机验证与 `PianoUsbHost` 的动态角色切换（Device ↔ Host OTG）。
   - **外接显示（`PianoDp`）**：替换占位头 [DpFake.h](../../drivers/soc/display/PianoDp/DpFake.h)，参考 `piano` `PianoDp` 补齐 QMP ComboPHY DP 模式、AUX/EDID 读取与链路训练。
   - **摄像头（`PianoCamera`）**：参考 `piano` `PianoCamera`，实现前摄 1080p30 硬件管线以支持 Photo Booth / 会议视频。

#### D2. 可复现构建与安全安装/多系统工具链
- **标准化构建流水线（参考 `piano` `tooling/repro/` & `sheng` `scripts/package.sh`）**：
  - 将 [tools/build](../../tools/build) 与 [tools/build-muyu-volumes.sh](../../tools/build-muyu-volumes.sh) 整合为清晰的四步 CLI：`check-host`（环境体检）-> `fetch-inputs`（按锁校验）-> `build`（内核 + 驱动 + `NativeMetal V2` + 卷）-> `verify`（离线镜像/签名/段重叠全检）。
- **持久化安装器、引导菜单与系统切换（参考 `piano` `tooling/persist/`、`tooling/bootmenu/`、`userland/piano-startup-disk/`）**：
  - 建立带只读预检（核对本机 GPT 31 个受保护分区、槽位、容量、SHA-256 备份回读）的安全安装与 `macos_esp` 增量升级工具。
  - 提供无键盘触控/音量键可选的启动选择器（macOS / Android 双系统切换与安全回滚条目）以及 macOS 内的“启动磁盘”图形界面 App。

**Phase D 验收标准**：支持无键盘完整平板交互（OSK + 自动旋转 + 键盘保护套）；第三方具备 Mac 主机与对应官方包即可按文档通过校验脚本完整复现构建与安全安装/回滚。

---

## 4. 风险与约束备忘

1. **固件与隐私边界**：任何情况下不向仓库提交原厂提取固件（`vpu30_2v.mbn`、`gen71100_*`、`aw882xx_acf.bin`、`novatek_*.bin`）、本机 `/sys/firmware/fdt` 转储或身份数据；Phase A3 的 `privacy-scan.py` 应作为强制前置检查。
2. **12 GB 内存预算约束**：`muyu` 为 12 GB RAM（HLOS 可用约 11.3 GiB 且高地址存在 3 段不可分配空洞），比 `piano` 的 16/24 GB 更紧；P0-2 已将 [tools/build](../../tools/build) 与 [tools/boot/boot-build-kc.py](../../tools/boot/boot-build-kc.py) 的默认 `vm_compression_limit` 从 `1572864`（6 GiB @ 4 KiB 页）收紧为 `655360`（2.5 GiB @ 4 KiB 页，对齐 `UniXNU-sheng` 163840@16K 基线），并在 [boards/muyu/board.toml](../../boards/muyu/board.toml) `[adt.defaults.u32]` 接入 `"kern.maxvnodes" = 32768`（已通过 [boot_args_test.py](../../boot/darwin/tests/boot_args_test.py) 主机验证，待纯 RAM 实机 `vm_stat` 复核）。
3. **测试隔离原则**：Phase B 的驱动拆分须保证**每次只拆分一个子系统**，先通过主机 ASan/UBSan 回归，再以纯 RAM `fastboot boot`（`data-persist=0 piano-nvram-log=0`）比对硬件寄存器读写与功能行为，确认零退化后再讨论持久化镜像。
