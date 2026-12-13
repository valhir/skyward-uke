<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Phase 0 技术调研报告：小米平板 7 Pro (`muyu`) 原生 macOS 移植

- **调研日期**：2026-12-10
- **目标设备**：小米平板 7 Pro（`muyu`，Qualcomm SM8635 "cliffs"，Adreno 735，12 GB RAM + 256 GB UFS 4.0，Bootloader 已解锁）
- **当前目标**：**Phase 1 MVP —— 先安全、可复现地跑通进入 macOS 桌面**

---

## 1. 上游生态与可复用资产地图（已核实在线状态）

在从 `/Users/yujiale/onepluspad-2pro-macos`（SM8750 `erhai`）出发之前，我们核查了所有相关的公开上游仓库，发现 **SM8635 / `muyu` 与其姊妹机小米平板 7（`uke`, SM7675）已有极高价值的真机验证资产**：

| 仓库 | 目标与芯片 | 最新进展（核实于 2026-12-10） | 对本项目的核心价值 |
| --- | --- | --- | --- |
| 本地 `onepluspad-2pro-macos` | OnePlus Pad 2 Pro (`erhai`, **SM8750**) | v0.7.3，macOS **27.3** (`26C5035r`) 全硬件日用 | 最高质量的工程骨架：macOS 27.3 XNU 通用补丁、Mac 原生 APFS 卷组装、`board.toml` 契约、只读项目叠加、信任缓存扫描、安全安装器 |
| [`yehua123-oos/UniXNU-muyu`](https://github.com/yehua123-oos/UniXNU-muyu)（CI 镜像 `bozibz/UniXNU-muyu-17-build`） | **Xiaomi Pad 7 Pro (`muyu`, SM8635)** | 更新至 2026-11-29；iPadOS 17.7.11 已进桌面（CPU 帧缓冲 + 触控 + 按键），27 线到 launchd；**已实测验证 UFS、Touch、TSENS、GPU GMU/HFI 及 cliffs 寄存器映射** | **最核心的 `muyu` 真机事实库**：完整记录了 cliffs 与 SM8650 不兼容的寄存器表、`FAILURES.md` 血泪避坑表、刷机禁令 |
| [`iOSNJBrepo/macOS-uke`](https://github.com/iOSNJBrepo/macOS-uke) | **Xiaomi Pad 7 (`uke`, SM7675 `cliffs`)** | 更新至 2026-11-08；**已跑通完整 macOS 26.5 (`25F71`) Finder 桌面**，8 核全开、Adreno 732 Metal 硬件加速、Novatek NT36532 触控、持久化着色器缓存 | **最接近的 macOS 桌面样板**：`uke` 与 `muyu` 同属 `cliffs` 芯片族，触控硬件 100% 一致，GPU 共用 `chip_id 0x43030b00` 与逐字节相同的 `gen71100` SQE/GMU 固件 |
| [`Project-Silicium/Mu-Silicium`](https://github.com/Project-Silicium/Mu-Silicium) | 多机型 UEFI（含 `Platforms/Xiaomi/muyuPkg`） | `muyuPkg` 已存在，基于 `PalawanPkg`（`SOC_TYPE=0` 为 SM8635，`1` 为 SM7675）；Display / UFS / 按键 / USB Device 可用 | 提供 `muyu` 专属 `MemoryMapLib.c`、`muyu.dsc`（3200×2136×32 GOP）和 `muyu.fdf` |
| [`Allenwdk/NativeAdreno`](https://github.com/Allenwdk/NativeAdreno) & [`UniXNU-sm7675-common`](https://github.com/Allenwdk/UniXNU-sm7675-common) | `cliffs` GPU (`gen7_11_0`) 与 SoC 公共层 | 分支 `uke/clean-20261202` 更新至 2026-12-02 | Phase 2 攻克 Adreno 735 Metal 的直接上游（`0x43030b00` profile 已内置） |
| [`LineageOS/android_kernel_xiaomi_sm8635`](https://github.com/LineageOS/android_kernel_xiaomi_sm8635) & `MiCode/Xiaomi_Kernel_OpenSource` (`muyu-v-oss`) | SM8635 Android GKI 6.1 厂商内核 | 活跃更新（2026-12-03） | 缺少主线 Linux 时，作为 `gcc-cliffs.c`、`gpucc-cliffs.c`、`pinctrl-cliffs.c` 的第一方硬件权威参考 |

---

## 2. 关键硬件对照表：`erhai` (SM8750) vs `muyu` (SM8635) vs `uke` (SM7675)

下面每一项 `muyu` 与 `uke` 数值均已从上述仓库源码核实，**但涉及本机内存图、GPT 分区几何、面板型号和 `zap`/触控固件的部分，仍须在 Phase 0 从你的真机亲自校验**。

| 子系统 | `erhai` (OnePlus Pad 2 Pro / SM8750) | `muyu` (Xiaomi Pad 7 Pro / SM8635) | `uke` (Xiaomi Pad 7 / SM7675) | MVP 适配要点 |
| --- | --- | --- | --- | --- |
| **CPU 拓扑 & MPIDR** | Oryon 2+6，Aff2 分簇 (`0x000..0x500`, `0x10000..0x10100`) | 1×X4 + 4×A720 + 3×A520，**Aff1 编号 `0x000..0x700`** | 同 `cliffs` 8 核，Aff1 `0x000..0x700` | `erhai` 补丁 `0054` 掩码涵盖 Aff0–2，兼容 Aff1；注意 AppleARMCPU 要求所有核 `compatible` 字符串一致，E/P 通过 `unixnu,cluster-type` 表达 |
| **Timer 时基** | `19.2 MHz` | `19.2 MHz` | `19.2 MHz` | 一致 |
| **GICv3 中断控制器** | Dist `0x16000000`，Redist `0x16080000` (stride `0x40000`) | **Dist `0x17100000`，Redist `0x17180000`** (stride `0x40000`，位于 `0x17000000` APSS 窗口) | 同 `muyu` | **绝对不能照抄 `erhai` 的 `0x16000000`** |
| **UEFI FD & 显存** | FD `0xA7000000` (`0x2A8000`)；FB `0xFC800000` | **FD `0xA7100000` (`0x300000`)；Display_Reserved `0xE3940000` (`0x2B00000`)**；Demura `0xD3A00000` | 同 `PalawanPkg` | `muyu.dsc` 已定义 **3200×2136×32bpp**；仍须对照本机 live DTB `splash_region` 核对实际 FB 地址 |
| **UFS 控制器 & GCC** | HC `0x01d84000`，GCC `0x00100000`，UFS 块 **`0x77000`**，PHY **`0x9e000`**，SMMU `0x15000000` | HC `0x01d84000`，GCC `0x00100000`，**UFS 块 `0x177000`，PHY `0x19e000`**，SMMU `0x15000000` | 与 `muyu` **完全一致** | `NativeUfs` 只需换 `GccUfs.h` 为 `cliffs` 偏移，开启 `native-ufs-smmu-takeover=1` |
| **触控（Novatek SPI）** | NT36536，SPI4 GPIO 48–51 | **NT36532E，QUPv3_0 `0xac0000` / SE4 `0xa90000`** (GIC SPI `0x165`)，GCC vote `0x52008`，RCG `0x183c8` (19.2MHz)，**TLMM `0x0f100000`** (DT `0x0f000000 + 0x100000`)，SPI **GPIO 16–19**，IRQ **GPIO 54** (TLMM SPI 208) | 与 `muyu` **100% 硬件一致** | 可直接复用 `macOS-uke/touch/`（`UkeTouchPointer` + `NativeNovatekTouch`）；需按本机面板（天马 `tm` 或华星 `csot`）提取对应固件；注意 `TLMM_BASE` 必须加 `+0x100000`，否则写错地址会直接复位 |
| **GPU（Phase 2）** | Adreno 830 (A8xx) | **Adreno 735** (`chip_id 0x43030b00`, `gen7_11_0`, GMU `0x070b0000`)，GPU `0x3d00000` / GMU `0x3d68000` / GPUCC `0x3d90000` / SMMU `0x3da0000` (SID `0/2/5`)，**11 档 OPP (255–1100 MHz)** | Adreno 732（**同 `chip_id 0x43030b00`**，同 MMIO，**`gen71100_sqe.fw` 和 `gen71100_gmu.bin` 与 `muyu` 逐字节相同**；但 OPP 为 9 档最高 950 MHz，ZAP 不同） | **千万不能照抄 SM8650/SM8550 偏移**（`cliffs` 寄存器不同，且 DT 节点名残留 SM8650 地址，必须按 `reg` 与 `gpucc-cliffs.c` 取值）；OPP 与 `gen71100_zap.mbn` 必须用 `muyu` 自己的 |
| **温控 TSENS** | SM8750 TSENS + SCMI CPUFreq | 3 组 `tsens-v2`：`0x0c228000` (14 路，中/大核)、`0x0c229000` (16 路，小核/GPU/DDR)、`0x0c22a000` (5 路，modem)；紧急阈值 GPU 95°C / CPU 110°C / 复位 115°C | 同 `cliffs` | `UniXNU-muyu` 已在真机证实三组 TSENS 固件开机即启用且直接可读（十分之一摄氏度） |

---

## 3. 两条实现路线对比：怎么最快、最稳进入 macOS 桌面？

你的目标非常明确——**“先能进桌面再说”**，并且后续可能希望参照 `onepluspad-2pro-macos` 做成干净可控的独立项目。当前有两条具体技术路线可选：

### 路线 A（推荐作最终长期主线）：`onepluspad-2pro-macos` 极简骨架（macOS 27.3）+ `muyu` 硬件层
- **核心思路**：复用 `onepluspad-2pro-macos` 已经跑通的 **macOS 27.3 (`26C5035r`) XNU 通用补丁 + Apple Silicon 原生 APFS 卷组装 + 信任缓存生成 + 跳过 Setup Assistant**，将 `collection.py` 里原本的 32 个驱动裁剪为 **MVP 最小 7 模块**：
  1. `ARMPlatformStandIn`
  2. `NativeUfs`（替换为 `cliffs` `0x177000` 寄存器头）
  3. `NativeRamBlock`（RAM Data 种子）
  4. `NativeGopDisplay`（UEFI 3200×2136 GOP 帧缓冲）
  5. `PianoNullEthernet`（避免网络框架阻塞启动）
  6. `SoftwareAES`
  7. `MuyuTouch`（移植 `macOS-uke` 的 Novatek NT36532E 指针驱动）
- **配合的底层**：
  - XNU 补丁移除 `local/` 中约 12 个 SM8750 专属补丁（RPMh/PDC/PMK8550 SDAM/s2idle/LLCC-ISLAND1），保留所有通用 4K EL1 与 macOS 27.3 ABI 补丁。
  - UEFI 采用 `Mu-Silicium` `muyuPkg`（或 `iOSNJBrepo/uefi-uke` 改 `SOC_TYPE=0` + `muyu` `MemoryMapLib`）接入 `DarwinBoot`。
- **优点**：
  - 工程结构极度干净、单仓可复现、起点就是 **macOS 27.3**；
  - 你的 Mac 已经自带与 `onepluspad-2pro-macos` **SHA-256 完全匹配的 `iPhoneOS26.5.sdk`**；
  - 后续接多系统、独立分区、`BOOT.BIN` 只读叠加和外设驱动无需推倒重来。
- **风险点**：
  - 需要自己打通 **`muyu` UEFI ↔ `onepluspad-2pro-macos` 的 `DarwinBoot` / 内存交接**（`erhai` 依赖 `erhai-memory.py` 动态内存表与高地址窗口），且须确认 macOS 27.3 的 WindowServer 在纯 GOP 软渲下不会因缺少 Metal 插件而卡在登录前（若卡住，需提前接入 Adreno 735 或用 `macOS-DroidVM` 软渲配置）。

### 路线 B（最快验证真机进桌面的实验捷径）：先基于 `iOSNJBrepo/macOS-uke`（macOS 26.5）改配成 `muyu`
- **核心思路**：`macOS-uke` 已经在同族硬件小米平板 7（`uke`, SM7675）上**端到端跑通了完整的 macOS 26.5 (`25F71`) Finder 桌面 + Adreno 732 Metal 加速 + Novatek 触控**。把它改配给 `muyu` 的变动量出奇地小：
  - UEFI：`SOC_TYPE=0` + `muyu` `MemoryMapLib` / `SecParti.cfg` + `muyu` 原厂 `vendor_boot` DTB；
  - 存储与触控：UFS (`0x177000`) 与触控 (`0xa90000` / GPIO 16–19 / IRQ 54) **几乎零改动**，只需按本机 256 GB GPT 更新 LBA 偏移与本机面板触控固件；
  - GPU：Phase 1 可先纯 GOP 启动验证，Phase 2 替换 `muyu` 的 `gen71100_zap.mbn` + 11 档 OPP 表即可对接已经跑通的 `Adreno740` + `AdrenoMetal`（同时避开 `UniXNU-muyu` 自己在 iPadOS 27 上卡住的 GX rail/dyld 坑，因为 `macOS-uke` / `Allenwdk/UniXNU-uke` 已经跑通 `cliffs` 的 GPU 供电与提交！）。
- **优点**：
  - **最快看到真实 macOS Finder 桌面**，且连带把 Phase 2 的 Adreno 735 Metal 加速路径一并验证，直接给路线 A 提供 100% 实测过的 `muyu` UEFI/ADT/GPU/触控参考基线；
  - 你的 Mac 已经有 `MacOSX26.5.sdk`！
- **缺点**：
  - 上游是 6 个拼装仓库 + `worktree.diff`，直接覆盖 `userdata`（会清除 Android 数据，需先备份且回原厂要重新格式化 `userdata`）；macOS 版本是 26.5 而非 27.3。

### 推荐策略
- **如果你想以最快速度在真机点亮 macOS 桌面并验证所有 `muyu` 底层参数**：先走 **路线 B 跑通实机 MVP**（甚至在不动 `userdata` 之前先用 `fastboot boot` 验证 UEFI + 内核早期启动），拿到 100% 实测通过的 `muyu` UEFI/DTB/内存表/UFS/触控/GPU 基线后，再沉淀到 **路线 A（类 `onepluspad-2pro-macos` 结构的 macOS 27.3 干净单仓）**。
- **如果你希望一开始就不碰 `macOS-uke` 的多仓拼盘，直接按 `onepluspad-2pro-macos` 的架构从头搭 macOS 27.3**：可以直接走 **路线 A**，以 `UniXNU-muyu` + `macOS-uke` 仅作只读硬件参数对照。

---

## 4. 小米平板 7 Pro (`muyu`) 硬性安全红线（前人实机血泪教训）

以下规则摘自 `yehua123-oos/UniXNU-muyu` (`AGENTS.md` / `STATE.md` / `FAILURES.md`) 与 `iOSNJBrepo/macOS-uke` (`INSTALL.md`)，每一条背后都有真实卡死或救砖事故：

1. **绝不重新上锁 Bootloader**（严禁 `fastboot flashing lock`），在刷入非原厂 `boot`/`vendor_boot` 时锁 BL 会直接硬砖。
2. **绝不刷写低版本原厂 ROM 的底层固件**（防回滚 Anti-Rollback 触发不可逆变砖）；先完整备份当前版本原厂 `boot_a`/`boot_b`、`vendor_boot_a`/`vendor_boot_b`、`init_boot_a`/`init_boot_b`、`recovery_a`/`recovery_b`、`dtbo_a`、`uefi_a` 及 GPT 分区表。
3. **禁止 `fastboot getvar all | head` 或 `| grep -m1`**：SIGPIPE 会导致 `muyu` 设备端 fastboot 服务直接挂死，拔插 USB 无效，只能长按电源强制重启。必须先重定向 `fastboot getvar all > fb.txt 2>&1` 再过滤。
4. **禁止执行 `fastboot oem help`**：会直接卡死 `muyu` 的 ABL。
5. **打包 `vendor_boot` 镜像不可小于 48 MiB**：`muyu` 上缩小 vendor ramdisk 曾导致设备失联，安全镜像大小约 61.8 MiB；且刷写时 **`boot_a` 与 `vendor_boot_a` 需成对匹配**。
6. **大镜像写入 `userdata` 必须预转为 Android sparse 镜像**（`img2simg`）：`muyu` ABL 对 fastboot 自动 re-sparse 存在 bug（可能只发送 0 KB 导致没写入）。
7. **不要直接手敲 `fastboot reboot` 切槽，先做预检并记录台账**：后续应封装统一的带校验刷机脚本。
8. **实验期间务必使用墙充（≥5V/2A）而非电脑 USB 500 mA**：否则低电量时会陷入“充电图标↔尝试启动”死循环。
9. **无温控保护前禁止长时间高负载挂机**：MVP 早期没有 DVFS 和温控策略（且可能关闭 watchdog），实测轻载稳定在 ~59°C，但 GPU/满核负载下可能冲向 95–115°C 硬件紧急保护，务必短时测试、尽快接入只读 TSENS 监控。
10. **调试日志通道现实**：`muyu` 上 XNU 侧的 USB CDC ACM（卡在 DWC3 `DEPCFG` / UTMI PHY suspend）与 DDR `ramoops` 跨重启（ABL 会清零）均已被前人实测证实不可靠；最有效的观测手段是 **面板高密度日志输出 + recovery 读取 UFS 固定日志窗口（如 `macoslog` FAT）**。

---

## 5. 本机编译环境体检（2026-12-10 实测）

当前开发主机环境非常强悍，已满足绝大多数条件：

| 检查项 | 当前实测状态 | 要求与待补动作 |
| --- | --- | --- |
| **主机平台** | Apple Silicon (`arm64`)，**18 核 CPU，64 GiB RAM**，macOS 26.7.3 | 完全满足（非常充裕） |
| **可用磁盘空间** | `/System/Volumes/Data` 剩余 **187 GiB** | 满足（`BUILD.md` 建议留 75–120 GiB 仓外空间） |
| **Xcode & SDK** | 已装 `/Applications/Xcode.app`，内含 **`iPhoneOS26.5.sdk`（SHA-256 `6d01ffc0…` 与 `onepluspad-2pro-macos` 锁文件 100% 匹配！）** 和 `MacOSX26.5.sdk` | 路线 A 另需下载 `MacOSX26.1.sdk`（来自 Xcode 26.1）及 `Kernel_Debug_Kit_26.5.2_build_25F84.dmg`；路线 B 需 KDK `25F71` 与 IPSW `25F71` |
| **Docker** | 已安装并运行（当前配置 12 CPU / **~11.65 GiB RAM**） | 路线 A 建议把 Docker Desktop 内存上限从 12 GiB 调高到 **≥16 GiB**（`BUILD.md` 要求 ≥14 GiB） |
| **CLI 工具** | 已有 `python3` (3.15.2)、`git`、`fastboot`、`adb`、`dtc`、`clang`、`brew` | 缺 Python **`cryptography`** 包和 Homebrew **`mtools`**（若走路线 B 另需 `python@3.12`、`llvm`、`lld`、`cmake`、`ninja`、`meson`、`uv`、`ipsw`） |

---

## 6. Phase 0 实机采样与备份清单（零破坏、只读）

在写第一行板级代码或刷写任何测试镜像之前，需要从你这台 12+256 的小米平板 7 Pro 收集以下 **本机第一方数据**（建议存放在仓外目录，例如 `~/muyu-private-dump/`，**切勿提交到 Git**）：

1. **当前原厂系统完整版本信息**
   - 设置 → 关于平板里的 HyperOS 完整版本号（如 `OS2.0.xxx.0.VOYCNXM` / 全球版 `VOYMIXM`），用于下载对应的官方 Fastboot 线刷包（作为原厂 `boot`/`vendor_boot`/`init_boot` 备份与救砖兜底）。
2. **只读 Fastboot 变量快照**（注意严禁接 `| head`）
   ```sh
   mkdir -p ~/muyu-private-dump
   fastboot getvar all > ~/muyu-private-dump/fastboot-getvar.txt 2>&1
   ```
   用于确认：当前活动槽位（`current-slot`）、`userdata` 准确容量、`unlocked: yes`、`product: muyu`。
3. **本机关键硬件信息（通过 Android `adb shell`，若有 root/临时 recovery 更佳）**
   - **面板型号（天马 vs 华星）**：决定 Novatek 触控固件文件名（`novatek_nt36532_o82_fw_tm.bin` vs `csot`）：
     ```sh
     adb shell "getprop ro.build.fingerprint; getprop ro.product.device; cat /proc/cmdline" > ~/muyu-private-dump/android-props.txt
     ```
     在 `/proc/cmdline` 里查找 `msm_drm.dsi_display0=` 即可直接看出面板厂商型号（如 `o82_36_02_0a` 天马或华星）。
   - **Live 设备树（`/sys/firmware/fdt`）与 GPT 分区表（`sgdisk -p /dev/block/sda`）与原厂分区备份**（需要临时引导一次支持 `muyu` 的 OrangeFox / TWRP 或 root 权限）：
     - 备份原厂 `boot_a`、`vendor_boot_a`、`init_boot_a`、`recovery_a`、`dtbo_a`、`uefi_a`（含 `SecParti.cfg`）；
     - 导出 `/sys/firmware/fdt`（提取本机 12 GB 内存的真实 `/ddr-regions`、`memory` 和 `/reserved-memory`）；
     - 导出 `sgdisk -p /dev/block/sda`（拿到 256 GB UFS 4.0 的真实总扇区数、`userdata` 起始/结束 LBA 与全部受保护分区清单）；
     - 从 `/vendor/firmware` 和 `/odm/firmware`（或同版官方线刷包）提取：
       - `gen71100_gmu.bin`、`gen71100_sqe.fw`、`gen71100_zap.mbn`
       - 对应面板的 `novatek_nt36532_*.bin` 触控固件
       - 对应的 `dtb`（从 `vendor_boot` 解包得到）。
