<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 小米平板 7 Pro (`muyu`) 原生 macOS 升级与演进计划

- **目标设备**：小米平板 7 Pro（`muyu`，Qualcomm SM8635 `cliffs`，Adreno 735，12 GB + 256 GB）
- **目标系统**：macOS 27.3（`26C5035r`，原生 EL1）
- **对照基准**：
  - `UniXNU/UniXNU-sheng`（小米平板 6S Pro / SM8550）：组件化目录契约、CI/台账校验、AWDL/AirDrop、`QcomIris`、`KeyboardCover`、Audio HAL、睡眠静默（`ShengSleep`）
  - `lenzhang/UniXNU-xiaomipad8pro`（小米平板 8 Pro / SM8750，`piano`）：36 模块清晰拆分、`PianoDpu` 完整切片、`PianoThermal`、`PianoSensors`/`PianoAuto`、桌面 UX/OSK、可复现构建与持久化安装/回滚体系

> **安全红线（延续自 [Phase 0 调研报告](RESEARCH-PHASE0.md#4-小米平板-7-pro-muyu-硬性安全红线前人实机血泪教训)）**：
> 1. 绝不重新上锁 Bootloader，绝不刷写低版本底包或触碰 31 个受保护原厂分区；
> 2. 所有内核/驱动/用户态改动先通过主机 ASan/UBSan 门禁，再经 `fastboot boot` + `data-persist=2 data-store-flatten=0` 易失性 RAM 启动验证，通过后再讨论 `macos_esp` 持久化更新；
> 3. 绝不直接照搬 SM8550/SM8750 寄存器偏移、OPP 表或安全/硬件身份固件，所有 `cliffs`/SM8635 硬件常量必须以本机 `live-fdt`、厂商模块核对或实机只读探测为准。

---

## 1. 当前已实现驱动与工程基线盘点

按 [collection.py](../tools/build-support/collection.py) 当前编入内核集合的 20 个驱动模块及用户态图形栈统计，当前工程处于**“核心单点能力强（Wi-Fi/BT/音频/快充/触控/NativeMetal V2），但模块耦合重、日用系统拼图与工程化闭环不足”**的阶段：

| 层次 | 模块 / 子系统 | 本地位置 | 当前状态 | 关键已知短板 |
| --- | --- | --- | --- | --- |
| 基础平台 | `ARMPlatformStandIn` | [drivers/common/platform/](../drivers/common/platform/) + 外部 `native` | `device-verified` | 核心源直接抽取自外部 `UniXNU-xiaomipad8pro` 旧提交 `2438556c` |
| 存储 | `NativeUfs` / `NativeRamBlock` | [drivers/soc/ufs/](../drivers/soc/ufs/) / [ramblock/](../drivers/common/ramblock/) | `device-verified` | 编译宏仍沿用 `NATIVE_UFS_SM8750=1`；`tests/` 未接入统一运行器 |
| 密码与占位网 | `SoftwareAES` / `PianoNullEthernet` | [crypto/](../drivers/common/crypto/) / [network/](../drivers/common/network/) | `device-verified` | 基础稳定 |
| 显示与 DPU | `NativeGopDisplay` / `PianoDpu` | [drivers/soc/display/](../drivers/soc/display/) | `device-verified` | 链接 [MuyuDpuSlicesStub.cpp](../drivers/soc/display/PianoDpu/MuyuDpuSlicesStub.cpp)，刷新率切换/夜览 PCC/面板休眠均为 stub；实机曾见 `hw-cursor=0`、`ubwc=0` |
| 触控/背光/按键 | `MuyuTouch` / `MuyuBacklight` / `PianoInput` / `PianoPolicy` | [drivers/board/muyu/](../drivers/board/muyu/) / [policy/](../drivers/common/policy/) | `device-verified` | `PianoPolicy` 仅实现背光+触控“假息屏”，尚未接真系统睡眠；背光仍使用 `ErhaiBacklight` 名称 |
| GPU 与 Metal | `MuyuGpu` + `NativeMetal V2` / `Turnip` | [drivers/soc/gpu/](../drivers/soc/gpu/) / [userland/native-metal-v2/](../userland/native-metal-v2/) | `device-verified` (至 Wave 52) | **Wave 53（`0042` 补丁）待 RAM 实机验证**；`MuyuThermalGuard` 与 CPU EPSS 耦合在 `MuyuGpu.cpp` 内；缺少应用兼容矩阵 |
| 视频硬解 | `PianoVideo` | [drivers/soc/video/PianoVideo/](../drivers/soc/video/PianoVideo/) | `host-verified` | Iris 3.0 2-pipe 已移植并过主机测试，**尚未执行 `piano-video=1..6` 真机验证** |
| USB Host | `PianoUsbHost` / `PianoXhciHost` / `PianoUsbHostStackA2` | [drivers/soc/usb/host/](../drivers/soc/usb/host/) | `device-verified` | **严重耦合**：将 ADSP GLINK、AudioReach/SoundWire、BatteryBattmgr 全编进 `PianoUsbHost` 单一 kext |
| USB Gadget | `PianoDwc3` | [drivers/soc/usb/host/PianoDwc3/](../drivers/soc/usb/host/PianoDwc3/) | 仅头文件 | 尚未拆出独立设备模式（NCM/调试串口/动态 handoff）kext |
| 内建音频 | `MuyuAudioOutput`（+ `PianoUsbHost` 后端） | [drivers/board/muyu/audio/](../drivers/board/muyu/audio/) | `device-verified` | 后端寄生在 `PianoUsbHost`；AW88261 IV 保护与 ACF `6/10` 未做；无麦克风降噪或用户态 HAL 插件 |
| 电池与充电 | `MuyuPowerSource` / `BatteryBattmgr` | [drivers/soc/power/](../drivers/soc/power/) | `device-verified` | 寄生在 `PianoUsbHost` 内编译；`muyu-charge-limit=80` 滞回与桌面电源模式联动待验证 |
| Wi-Fi | `PianoWifi` / `PianoWifiEthernet` | [drivers/soc/wifi/](../drivers/soc/wifi/) | `device-verified` (Boot 86g) | **Boot 87 加固与 Boot 88 WPA3-SAE 待实机验证**；无 `awdl0`（AirDrop）、无 checksum offload、无系统睡眠静默 |
| 蓝牙 | `Sm8750Bluetooth` | [drivers/soc/bluetooth/](../drivers/soc/bluetooth/) | `device-verified` | 沿用 `Sm8750` 命名；睡眠后新设备配对/重连与 Wi-Fi 射频共存待完善 |
| 缺失子系统 | 真睡眠、独立温控/CPUFreq、键盘套、OSK、传感器、DP、摄像头 | — | `未实现` | [boards/muyu/board.toml](../boards/muyu/board.toml) 仍为 `sleep-disabled = 1`；[PianoDp](../drivers/soc/display/PianoDp/DpFake.h) 仅占位头 |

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

#### A1. 工作区清理与状态对齐
- 审查并分类提交当前 `git status` 中的 161 项未提交/未追踪改动（区分驱动修改、`tools/wifi/` 与根目录兼容符号链接、文档更新）。
- 同步更新 [README.md](../README.md) 与 [porting.toml](../porting.toml) 中各子系统的最新状态与交付物路径，消除“文档进度与代码实际不一致”的现象。

#### A2. 三项“已离线完成”能力的真机阶梯验证（纯 RAM 启动）
1. **NativeMetal V2 Wave 53**：
   - 使用 `/Users/yujiale/muyu-build/native-metal-v2/boot-native-metal-v2-ram.img`（`muyu-gpu-metal=2`）实机验证 Wave 53 `NMV2Heap` 布局缓存与叶锁优化，对比 Wave 52 遥测基线。
   - 参照 `UniXNU-xiaomipad8pro` 的应用检查清单，补充 **Chrome / Safari WebGPU、VS Code（Electron）、着色器缓存二次启动、常规 Metal 3D** 回归结果。
2. **Wi-Fi Boot 87 & Boot 88（WPA3-SAE）**：
   - 按 [README-WIFI.md](../README-WIFI.md) 完成 Boot 87 加固镜像在 WPA2 下的稳态复测，以及 Boot 88 在 WPA3-only AP 下的 SAE Group 19 / PMF 入网实机验证。
3. **Video 硬解（`PianoVideo`）**：
   - 执行 [porting.toml](../porting.toml) 中待办的 `piano-video=1..6 piano-video-vt=1` 阶梯 RAM 验证（只读调查 -> 192 MHz 上下电 -> PAS 9 固件 `vpu30_2v.mbn` -> SMMU/HFI -> H.264/HEVC 单帧与 4K 解码），重点观测 12 GB RAM 机型下的 VPU 页锁定内存开销。

#### A3. 统一主机测试、隐私扫描与 CI 门禁（对标 `UniXNU-xiaomipad8pro` & `UniXNU-sheng`）
- **升级 [tools/test-host.sh](../tools/test-host.sh)**：
  - 保留 `--list` 兼容，新增 `--run` / `--all` / `--shard k/N` 参数，一键执行全部运行器。
  - 将已有源码但尚未接入统一运行器的测试目录纳入执行矩阵：`NativeGopDisplay/tests`、`PianoDpu/tests`、`NativeUfs/tests`、`PianoWifi/tests`、`NativeRamBlock/tests`、`Sm8750SmmuLock`（`common/smmu/tests`）、`common/log/tests`、`common/platform/tests`、`MuyuGpu`（`drivers/soc/gpu/macos/tests/run-host-tests.sh`）、`PianoVideo`（`drivers/soc/video/PianoVideo/tests/run-host-tests.sh`）。
- **新增隐私与合规扫描工具（`tools/ci/privacy-scan.py`）**：
  - 参考 `UniXNU-xiaomipad8pro` `scripts/ci/privacy-scan.py`，自动拦截意外提交的设备序列号、ECID/CHIP_ID、真实 MAC/BSSID、本机用户名路径（如硬编码 `/Users/...`）、私有 dump 日志或固件二进制。
- **新增 `porting.toml` 结构与锁文件校验 + GitHub Actions（`.github/workflows/checks.yml`）**：
  - 自动校验 `porting.toml` 语法与状态字段、验证 `pins/*.lock.toml` 可拉取性、跑隐私扫描及 macOS runner 主机单测。

**Phase A 验收标准**：`git status` 干净；Wave 53 / Wi-Fi Boot 88 / `PianoVideo` 均有实机 NVRAM 日志与 `porting.toml` 记录；`tools/test-host.sh --all` 与 CI checks 全绿。

---

### Phase B：驱动解耦与历史包袱清理（优先级：P1）

**目标**：消除早期的 `PianoUsbHost` 大杂烩耦合、移除对外部旧提交 `2438556c` 的隐式构建依赖，并理顺 SM8635（`cliffs`）专属命名与内核补丁。

#### B1. 拆解 `PianoUsbHost` 三合一单体结构
- **现状问题**：[drivers.py](../tools/build-support/drivers.py#L585-L612) 把 `MuyuAdspGlink`、`AudioReach/SoundWire/Wcd9395`、`BatteryBattmgr/MuyuPowerSource` 全编进 `PianoUsbHost`。
- **重构目标**：
  1. 将 `QcomSmem` / `QcomSmp2p` / `QcomQmp` / `QcomRpmh` / `QcomGlink` / `QcomMdt` / `Sm8750Scm` 与 ADSP 服务发现（`MuyuAdspGlink`）下沉为公共 SoC 通信基座（例如 `MuyuAdspCore` kext 或公共静态库），对齐 `UniXNU-sheng` 的 `QcomGlink` + `ShengAdsp` 边界。
  2. 将扬声器 + 双麦克风硬件控制（`reach/` + `capture/`）从 `PianoUsbHost` 迁入独立后端/统一驱动 `MuyuAudio`（与前端 `MuyuAudioOutput` 合并或清晰分层），消除对 `muyu-audio` 启动参数与 `PianoUsbHost` 的耦合。
  3. 将 `BatteryBattmgr` + `MuyuPowerSource` 独立编译为 `MuyuPower` kext，通过稳定的平台服务或 GLINK 客户端接口与 ADSP PMIC 通道通信。
  4. `PianoUsbHost` 仅保留 Type-C 角色管理、UCSI 客户端、QMP/eUSB2 PHY 与 DWC3/xHCI 切换。

#### B2. 拆分独立温控与 CPUFreq 子系统（`MuyuThermal`）
- **现状问题**：[MuyuThermalGuard.h](../drivers/soc/gpu/macos/MuyuThermalGuard.h) 与 CPU EPSS 调频逻辑直接写在 `MuyuGpu.cpp` 内，缺少独立的 `PianoThermal` kext。
- **重构目标**（对标 `piano` `PianoThermal` 与 `sheng` `ThermalProbe` / `CpuFreqProbe`）：
  1. 新建 `drivers/soc/thermal/`（发布 `MuyuThermal`），独立负责三组 `tsens-v2`（`0x0c228000` / `0x0c229000` / `0x0c22a000`）、PMIC ADC / NTC 温度采样、三簇 CPU EPSS（A520 / A720 / X4）与 L3 EPSS 调频、触控/渲染帧升频联动，以及 LMh 限频统计。
  2. `MuyuGpu` 仅通过 `IOService::callPlatformFunction` 或共享原子状态接收 GPU 温控限频挡位，自身不再越权管理 CPU EPSS。

#### B3. 解除对外部 `UniXNU-xiaomipad8pro` 旧提交的构建期隐式依赖
- **现状问题**：[pins/kernel.lock.toml](../pins/kernel.lock.toml) 锁定 `UniXNU-xiaomipad8pro@2438556c`，[drivers.py](../tools/build-support/drivers.py) 构建时直接从 `/build/driver-inputs/native` 抓取 glue、stand-in、公共头与 KC 链接脚本。
- **重构目标**：
  1. 将 `NativeKextGlue.cpp`、`ARMPlatformStandIn`、`FatVolume`、`CmdDb.h`、`SpmiObserver.h`、KC 构建/ABI 工具脚本收归本仓（如 `drivers/common/` 与 `tools/k27/`，保留完整 `ORIGIN.toml`/`UPSTREAM` 溯源与许可），或明确拆为独立版本化 feed（类似 `sheng` 的 `feeds.toml`），确保本仓在无特定历史 commit 布局依赖时可自洽编译。
  2. 统一内部命名与构建宏：把 `NATIVE_UFS_SM8750=1` 替换为 `NATIVE_UFS_SM8635=1`（或通用 `cliffs` 开关）；逐步把 `ErhaiBacklight`、`Sm8750Bluetooth`、`Sm8750SmmuLock` 等遗留名称规范化（注意保留必要的兼容属性或过渡别名）。
  3. 审计 [kernel/patches/xnu-12377.121.6/series](../kernel/patches/xnu-12377.121.6/series)：剥离并归档仅针对 `SM8750` (`erhai`) 的 `s2idle/RPMh/LLCC-ISLAND1` 补丁，使 XNU 补丁树清晰分为“通用 k27/4K 补丁”与“SM8635 (`cliffs`) 平台补丁”。

**Phase B 验收标准**：`PianoUsbHost`、`MuyuAudio`、`MuyuPower`、`MuyuThermal` 四个 kext 独立解耦编译并各自通过主机单测与实机冒烟；关闭 `PianoUsbHost` 不影响音频与充电，关闭 `MuyuGpu` 不影响温控与 CPU 调频；构建不依赖外部旧分支 `package/` 源码拼接。

---

### Phase C：补齐核心日用系统能力（优先级：P1 → P2）

**目标**：对标 `UniXNU-sheng` 与 `UniXNU-xiaomipad8pro` 的日常可用标准，补足显示高刷/护眼、真睡眠唤醒、AirDrop/AWDL 与音频保护。

#### C1. 完整实现 `PianoDpu` 切片（替换 `MuyuDpuSlicesStub.cpp`）
- **参考**：`UniXNU-xiaomipad8pro` `package/PianoDpu/DpuSlices.cpp` 及 [DpuSlices.h](../drivers/soc/display/PianoDpu/DpuSlices.h)。
- **实施要点**：
  1. 以本机 CSOT O81 面板实测参数替换头文件里残留的 SM8750 `2310` 行等常量（确认 `muyu` 120/144/60 Hz 的准确 `TOTAL` / `VFP` / `HFP` / DPU TOP 中断号）。
  2. 实现 `DpuRefresh`（120 Hz 日用 / 60 Hz 静态空闲降刷 / 可选 144 Hz 挡位）与 `DpuPcc` / `DpuNightShift`（夜览色温矩阵）。
  3. 实现 `DpuPanel`（DSI 命令通道 LP/HS 切换、面板轻度睡眠与唤醒恢复），消除 `CMD_MODE_EN` 竞争导致黑屏的问题。
  4. 排查并打通 WindowServer 向 `PianoDpu` 递交硬件光标（`hw-cursor`）与 UBWC4 零拷贝扫出（解决 [GPU-NATIVEMETAL-V2.md](../docs/GPU-NATIVEMETAL-V2.md) 记录的 `0 hw-cursor` / `0 ubwc` 问题）。

#### C2. 实现 SM8635 (`cliffs`) 系统级真睡眠与唤醒（`s2idle` / `MuyuSleep`）
- **参考**：`UniXNU-sheng` `ShengSleep.cpp` + `ShengDisplayStandby.cpp`，以及 `UniXNU-xiaomipad8pro` `PianoSleep` / `local/arm64-*-s2idle-*` 经验。
- **实施要点**：
  1. 从 `muyu` 原厂 `live-fdt.dts` 梳理 SM8635 PDC 映射、RPMh TCS（`drv-2 @0x17a20000`）与 AOD/AOSS 睡眠投票机制。
  2. 实现 `MuyuSleep` 唤醒仲裁（电源键 PMK8550 PON、合盖/霍尔 GPIO、RTC 定时，参考 `sheng` 保存/恢复 TLMM `INTR_CFG` 并屏蔽非唤醒中断）。
  3. 为 `PianoWifi`、`Sm8750Bluetooth`、`MuyuTouch`、`MuyuAudio`、`NativeUfs`、`PianoUsbHost` 统一接入 `kIOMessageSystemWillSleep` / `DidWake`（包括 Wi-Fi <50 ms 同步 quiesce，修复 BT 唤醒后异常）。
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
   - **USB Gadget/调试（`PianoDwc3`）**：将 [drivers/soc/usb/host/PianoDwc3/](../drivers/soc/usb/host/PianoDwc3/) 补全为独立 kext，实现与 `PianoUsbHost` 的动态角色切换（Device NCM 网卡/日志口 ↔ Host OTG）。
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
