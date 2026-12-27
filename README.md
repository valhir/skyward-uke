<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# xiaomipad7pro-macos

小米平板 7 Pro（`muyu` / Qualcomm SM8635）原生 macOS 移植与驱动开发仓库。

> [!WARNING]
> **研究开发阶段，仅限已授权的临时纯 RAM 引导。** 切勿刷写或修改受保护原厂分区，切勿回锁 Bootloader。仓库不含 Apple 系统文件、原厂固件、设备身份或校准数据。

## 目标硬件与构建基线

| 项目 | 规格 |
| --- | --- |
| 设备 | Xiaomi Pad 7 Pro（`muyu`，`24091RPADC`，CN） |
| SoC / 代号 | Qualcomm SM8635（Snapdragon 8s Gen 3，`cliffs`） |
| GPU | Adreno 735（`gen7_11_0`，默认 TurnipMetal） |
| 屏幕 | CSOT `mdss_dsi_o81_42_02_0b_dualdsi_dsc_vid`（双 DSI DSC，120 Hz / 60 Hz） |
| 目标系统 | macOS 27.3 · XNU `12377.121.6`（默认 **`mixed16k` / 16K** CPU 页大小，外设 SMMU 保持 4K；可选 `--page-profile 4k`） |
| 引导方式 | UEFI + DarwinBoot 纯 RAM 临时引导（[INSTALL.md](docs/INSTALL.md)） |

### 内存机型预算说明

仓库默认按 **12 GB** 版 `muyu`（[board.toml](boards/muyu/board.toml)）配置：`data-volatile-mib=3072`、`data-volatile-reserve-mib=512`、`vm_compression_limit=163840`（16K 页下 2.5 GiB）、`kern.maxvnodes=32768`。

**8 GB** 版 `muyu` 请使用目标机自己的实时 FDT 生成内存图，并通过 `--boot-arg` 收紧预算（不改动仓库默认基线）：

```bash
python3 tools/muyu-memory.py --fdt <8gb-live-fdt> --output "$MUYU_INPUTS/muyu-memory.json"
```

建议附加 `data-volatile-mib=1536`、`data-volatile-reserve-mib=256`、`vm_compression_limit=98304`（16K 页下约 1.5 GiB）或 `65536`（约 1.0 GiB）、`piano-video=0`。不同批次 8 GB 机型的保留区差异仍**待对照 muyu 实时 FDT/厂商模块核实**。

## 快速开始

### 1. 离线校验与主机测试

| 平台 | 支持能力 |
| --- | --- |
| **macOS**（推荐） | 完整构建、TurnipMetal/NativeMetal、macOS 卷制作、离线校验与主机测试 |
| **Linux / WSL2** | 离线校验、主机测试、容器内内核/驱动构建与 APFS 补丁 `dry-run` |
| **Windows** | 通过 WSL2 构建，或用原生 `fastboot` 执行临时纯 RAM 启动 |

```bash
python3 -B tools/repro.py verify            # 锁文件、补丁、台账与启动参数检查
python3 -B tools/pr-check --quick           # 全套快速离线门禁
python3 -B tools/checks/check-pins.py       # 校验锁文件摘要
python3 -B tools/checks/check-doc-links.py  # 校验本地文档链接
python3 -B tools/gen-status.py --check      # 校验进度表与 porting.toml 一致

tools/test-host.sh --list                   # 查看全部主机测试
tools/test-host.sh --all --sanitize         # 运行全套主机测试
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

更多构建选项与参数见 [BUILDING.md](docs/BUILDING.md) 与 [boot-args.md](docs/boot-args.md)。

### 3. 临时纯 RAM 启动（仅限已授权设备）

确认设备为 `muyu` 且已进入 Bootloader 模式、已备好原厂恢复路径后执行一次临时启动（**禁止** `flash` / `erase` / 改分区 / 切槽位）：

```bash
# macOS / Linux / WSL2
shasum -a 256 "$out/boot.img"
fastboot -s "${MUYU_SERIAL:?唯一设备序列号}" boot "$out/boot.img"
```

```powershell
# Windows PowerShell
Get-FileHash .\boot.img -Algorithm SHA256
fastboot -s $env:MUYU_SERIAL boot .\boot.img
```

失败时立即停止并按原厂流程恢复，完整步骤见 [INSTALL.md](docs/INSTALL.md)。

## 子系统状态

汇总自 [porting.toml](porting.toml)：`host-verified: 3` · `code-written: 20` · `planned: 2` · `ram-verified: 0` · `installed-verified: 0`

等级含义：`planned`（待核实/待实现）→ `code-written`（已有代码）→ `host-verified`（主机测试通过）→ `ram-verified`（临时纯 RAM 验收）→ `installed-verified`（持久安装验收）。标 `*` 表示旧观察或上游记录缺少本机完整证据。SM8635 未证实硬件缺口仍待对照 muyu 实时 FDT/厂商模块核实。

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

## 核心文档

- [文档索引](docs/README.md) · [架构总览](docs/ARCHITECTURE.md) · [图形栈总览](docs/GRAPHICS.md)
- [本机构建](docs/BUILDING.md) · [纯 RAM 验证](docs/INSTALL.md) · [引导链架构](docs/BOOT-CHAIN.md)
- [启动参数与预算](docs/boot-args.md) · [已知问题](docs/known-issues.md)

## 目录结构

| 目录 | 说明 |
| --- | --- |
| `boards/` | `muyu` 板级配置（[board.toml](boards/muyu/board.toml)）与活跃 Profile |
| `boot/` | DarwinBoot 加载器、ADT 与引导入口 |
| `drivers/` | 原生驱动源码（`board/`、`common/`、`soc/`） |
| `firmware/` | UEFI 引导管理器与固件接口 |
| `kernel/` | XNU `12377.121.6` 补丁序列与配置 |
| `userland/` | TurnipMetal、NativeMetal V2 与用户态服务 |
| `image/` | 镜像布局与 APFS 卷工具 |
| `pins/` | 上游版本、补丁与 SDK 摘要锁文件 |
| `tools/` | 构建入口、静态门禁（`checks/`）与辅助工具 |
| `tests/` | Python 主机单测套件 |
| `docs/` | 核心手册（历史文档保留在 Git 历史中） |

## 许可证与合规

- [LICENSE](LICENSE) · [LICENSES/](LICENSES/) · [NOTICE](NOTICE) · [PROVENANCE.md](PROVENANCE.md)
- 参考项目：[yehua123-oos/UniXNU-muyu](https://github.com/yehua123-oos/UniXNU-muyu) 以及 SM8750 / SM7675 / Project-Silicium 相关上游（详见 [NOTICE](NOTICE)）。
