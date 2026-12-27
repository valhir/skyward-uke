<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
<div align="center">

# xiaomipad7pro-macos

**小米平板 7 Pro（`muyu` / Qualcomm SM8635）原生 macOS 移植**

XNU 内核直接驱动 SM8635 硬件，无虚拟机、无模拟层。默认 **`mixed16k`（16 KiB CPU 页 + 4 KiB 外设 SMMU/DMA）** 构建。

![macOS](https://img.shields.io/badge/macOS-27.3-lightgrey) ![XNU](https://img.shields.io/badge/XNU-12377.121.6-blue) ![PageSize](https://img.shields.io/badge/pages-mixed16k-informational) [![license](https://img.shields.io/badge/license-BSD--2--Clause--Patent-green)](LICENSES/)

[支持状态](#支持状态) · [硬件规格](#硬件与基线) · [快速开始](#快速开始) · [文档](#核心文档) · [目录结构](#目录结构) · [许可证](#许可证)

</div>

> [!WARNING]
> **研究开发阶段，仅限已授权的临时纯 RAM 引导。** 切勿刷写或修改受保护原厂分区，切勿回锁 Bootloader。仓库不含 Apple 系统文件、原厂固件、设备身份或校准数据。

## 支持状态

✅ 已支持　🟡 部分支持 / 待收口　❌ 暂不支持

> 下面汇总当前代码与实机状态；按提交严格记录的 `image_sha256` / `git_sha` / UTC 正式证据等级以文末 [`porting.toml`](porting.toml) 自动表为准。

### 系统与显示

| 状态 | 功能 | 说明 |
| :---: | --- | --- |
| ✅ | **系统与内核** | macOS 27.3 · XNU `12377.121.6`，默认 `mixed16k`（保留 `--page-profile 4k` 作为回退） |
| ✅ | **CPU 与存储** | 八核 SM8635（`E` / `P` / `X4`）与 UFS 4.0（含 iowait CPU 频率拉升与 DDR 带宽投票） |
| ✅ | **GPU 与图形栈** | Adreno 735 硬件加速；`daily-quiet.plist` 默认启用 **TurnipMetal**（`muyu-gpu-turnip=1`），驱动级默认 `0` 回退 **NativeMetal V2**；详见 [GRAPHICS.md](docs/GRAPHICS.md) |
| ✅ | **屏幕刷新率** | CSOT 双 DSI DSC（`3200×2136`），默认 **120 Hz**，支持在「系统设置 → 显示器」切换 **60 Hz / 120 Hz** |
| 🟡 | **硬件光标** | `piano-dpu-cursor` 默认 `1`（已启用单管 DMA0 硬件光标；若异常可传 `piano-dpu-cursor=0` 退回软件光标） |

### 交互与传感器

| 状态 | 功能 | 说明 |
| :---: | --- | --- |
| ✅ | **触控屏** | 原生多点触控，中断驱动（`mode=irq`），坐标随旋转自动调整 |
| ✅ | **自动亮度与自动旋转** | `MuyuSensors`（ALS + 陀螺仪）配合用户态 `muyu-rotate` 实现四向自动旋转 |
| 🟡 | **物理按键与电源策略** | `PianoInput` + `Sm8750Policy` 短按熄屏/长按关机，已注册 5 项系统电源/电池设置 |
| 🟡 | **键盘盖** | `MuyuKeyboard` 源码在仓（默认关闭，待完整实机验收） |
| ❌ | **手写笔** | 小米焦点触控笔尚未带起 |

### 网络、外设与影音

| 状态 | 功能 | 说明 |
| :---: | --- | --- |
| ✅ | **Wi-Fi** | 5 GHz WPA2 / WPA3 / 802.1X，冷启动自动回连；允许在系统 UI 中自由开关（`piano-wifi-boot-on` 原生默认 `0`） |
| ✅ | **蓝牙** | 经典蓝牙与 BLE，默认开启 Wi-Fi 共存限流与 BLE 扫描去重 |
| 🟡 | **AirDrop (`awdl0`)** | 原生 BSD `PianoAirLink` / `awdl0`（默认 `piano-wifi-awdl=1`），免 PIN 配对，已完成双向收发建链 |
| ✅ | **音频** | 扬声器 48 kHz 播放（按安卓曲线与 XML 响度调校）；内置双麦因 GPL `Wcd9395.cpp` 解耦暂返回不可用，待净室重写 |
| ✅ | **视频编解码** | `PianoVideo` 硬件解码（H.264 / HEVC / AV1）与 H.265 编码（补齐 13 个 Table A.8 Level） |
| 🟡 | **USB-C 主机** | DWC3 / xHCI USB 主机支持，角色切换与外设兼容性持续收敛 |
| ❌ | **外接显示器 (DP Alt-Mode)** | `PianoDp` 仅骨架未注册 |
| ❌ | **摄像头** | `MuyuCamera` 仅骨架，后续计划走 CMIOExtension |

### 电源与温控

| 状态 | 功能 | 说明 |
| :---: | --- | --- |
| ✅ | **温控保护** | `MuyuThermal` 默认开启 ≥107 °C 持续 1 s 高温应急关机保护（`muyu-thermal-shutdown=1`） |
| 🟡 | **睡眠与唤醒** | 定时唤醒上限 `piano-sleep-max=86400`；`s2idle` 最深层（`aosd` / `cxsd` / `ddr`）与部分唤醒源仍未收口 |

## 硬件与基线

| 项目 | 规格 |
| --- | --- |
| 设备 | Xiaomi Pad 7 Pro（`muyu`，`24091RPADC`，CN） |
| SoC / GPU | Qualcomm SM8635（`cliffs`） / Adreno 735（`gen7_11_0`） |
| 屏幕 | CSOT `mdss_dsi_o81_42_02_0b_dualdsi_dsc_vid`（双 DSI DSC，120 Hz / 60 Hz） |
| 默认内存预算 | 12 GB 机型：未带种子默认 `vm_compression_limit=163840`（16K 页下 2.5 GiB），带种子默认 `vm_compressor=4`；`data-volatile-mib=3072`、`kern.maxvnodes=98304` |
| 8 GB 机型 | 需用本机实时 FDT 生成 `muyu-memory.json`，并通过 `--boot-arg` 下调内存预算（见 [INSTALL.md](docs/INSTALL.md)） |

## 快速开始

| 平台 | 支持能力 |
| --- | --- |
| **macOS**（推荐） | 完整构建、TurnipMetal / NativeMetal、macOS 卷制作、离线校验与主机测试 |
| **Linux / WSL2** | 离线校验、主机测试、容器内内核/驱动构建与 APFS 补丁 `dry-run` |
| **Windows** | 通过 WSL2 构建，或用原生 `fastboot` 执行临时纯 RAM 启动 |

### 1. 离线校验

```bash
python3 -B tools/pr-check --quick       # 全套快速离线门禁
python3 -B tools/repro.py verify        # 锁文件、补丁、台账与启动参数检查
tools/test-host.sh --all --sanitize     # 全套主机单测
```

### 2. 构建纯 RAM 引导镜像

构建输入（SDK、CLTools、KDK、目标板内存图、原厂 DTB 与厂商输入）须自行合法取得并按 [kernel-build.lock.toml](pins/kernel-build.lock.toml) 核对。

```bash
set -eu
: "${MUYU_INPUTS:?指定独立的可写构建输入目录}"
out=$(mktemp -d "${TMPDIR:-/tmp}/muyu.XXXXXXXX")

tools/check-host.sh --inputs "$MUYU_INPUTS"
tools/build boot --profile bringup --inputs "$MUYU_INPUTS" --output "$out" \
  --data-seed "${MUYU_SEED:?易失 Data 种子路径}" \
  --trust-cache "${MUYU_TRUST:?匹配信任缓存路径}" \
  --boot-arg data-persist=0 --boot-arg piano-nvram-log=0
```

### 3. 临时纯 RAM 启动

确认设备为 `muyu` 且已进入 fastboot 后执行（**禁止** `flash` / `erase` / 改分区 / 切槽位）：

```bash
shasum -a 256 "$out/boot.img"
fastboot -s "${MUYU_SERIAL:?唯一设备序列号}" boot "$out/boot.img"
```

完整构建选项、8 GB 参数覆盖与失败回退见 [BUILDING.md](docs/BUILDING.md)、[INSTALL.md](docs/INSTALL.md) 与 [boot-args.md](docs/boot-args.md)。

## 核心文档

- [文档索引](docs/README.md) · [架构总览](docs/ARCHITECTURE.md) · [图形栈总览](docs/GRAPHICS.md)
- [本机构建](docs/BUILDING.md) · [纯 RAM 验证](docs/INSTALL.md) · [引导链架构](docs/BOOT-CHAIN.md)
- [启动参数与预算](docs/boot-args.md) · [已知问题](docs/known-issues.md)

## 目录结构

| 目录 | 说明 |
| --- | --- |
| `boards/` | `muyu` 板级配置（[board.toml](boards/muyu/board.toml)）与活跃 Profile（`daily-quiet.plist`） |
| `boot/` | DarwinBoot 加载器、ADT 与引导入口 |
| `drivers/` | 原生驱动源码（`board/`、`common/`、`soc/`） |
| `firmware/` | UEFI 引导管理器与固件接口 |
| `kernel/` | XNU `12377.121.6` 补丁序列与配置 |
| `userland/` | TurnipMetal、NativeMetal V2 与用户态服务 |
| `image/` | 镜像布局与 APFS 卷工具 |
| `pins/` | 上游版本、补丁与 SDK 摘要锁文件 |
| `tools/` | 构建入口、静态门禁（`checks/`）与实验分析工具（`lab/`） |
| `tests/` | Python 主机单测套件 |
| `docs/` | 面向用户的核心手册（历史调试记录保留在 Git 历史中） |

## 许可证

- 默认许可证：[`BSD-2-Clause-Patent`](LICENSE)；全部组件许可证正文见 [`LICENSES/`](LICENSES/)，第三方归属见 [`NOTICE`](NOTICE) 与 [`PROVENANCE.md`](PROVENANCE.md)。
- 参考项目：[yehua123-oos/UniXNU-muyu](https://github.com/yehua123-oos/UniXNU-muyu) 以及 SM8750 / SM7675 / Project-Silicium 相关上游。

<details>
<summary>正式移植证据台账（由 <code>porting.toml</code> 自动生成）</summary>

汇总自 [porting.toml](porting.toml)：`host-verified: 3` · `code-written: 20` · `planned: 2` · `ram-verified: 0` · `installed-verified: 0`

<!-- status:start -->
| 子系统 | 证据等级 | 下一步 |
| --- | --- | --- |
| 主机构建环境 | host-verified | 重新核对 SDK、工具链和锁文件 |
| 原厂硬件资料 | planned * | 对照实时 FDT 复核霍尔传感器和 Wi-Fi 引脚 |
| UEFI 与 DarwinBoot | code-written * | 复核内存布局与长启动参数 |
| CPU 与 GIC | code-written * | 检查八核运行与中断分发 |
| 内存管理 | code-written * | 记录桌面负载下的 vm_stat 与 vnode 上限 |
| UFS 存储 | code-written * | 检查只读路径、超时恢复和批次回调 |
| 显示输出 | code-written * | 验证光标、夜览、色彩恢复与长稳 |
| 触控 | code-written * | 验证亮灭屏恢复、DMA 与 IRQ 重装 |
| Adreno 735 与 Metal | code-written * | 验证双环恢复、调频和图形应用 |
| 温度监测 | code-written * | 只读核对传感器和电池温度来源 |
| 温控策略 | code-written * | 用合成采样验证降频和紧急停机计时 |
| 纯 RAM 引导 | code-written * | 复核易失 Data 与临时启动回退 |
| 诊断 | planned * | 复核面板诊断，保持存储写窗关闭 |
| USB 主机 | code-written * | 验证主机和设备角色切换及退出 |
| 蓝牙 | code-written * | 验证断连、重连与 Wi-Fi 共存 |
| 电源和充电 | code-written * | 核对电池布局与限充回滞 |
| 音频 | host-verified | 复测双工播放、录音和停机释放 |
| 物理按键 | code-written * | 对比短按、长按和策略退出 |
| 背光 | code-written * | 验证双灯调光与音频并发 |
| 电源策略 | code-written * | 验证回调撤销和按键唤醒 |
| 视频编解码 | code-written * | 验证并发会话和失败后重开 |
| DPU 模式切换 | host-verified | 核对 DPU 10.x 图层掩码和带宽 |
| Wi-Fi | code-written | 复核 PMF、IGTK 和 WPA3-SAE |
| CPU 空闲态 | code-written | 核对 PSCI 状态、延迟限制和 LLCC |
| MuyuAdspCore | code-written | 验证重试、退出与音频和电源并发 |
<!-- status:end -->

</details>
