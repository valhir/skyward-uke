<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# xiaomipad7pro-macos

小米平板 7 Pro（`muyu` / SM8635）原生 macOS 移植与驱动开发仓库。

> [!WARNING]
> **研究开发阶段，仅限已授权的临时纯 RAM 引导。** 持久化 16 KiB 测试线已达成 **Wave F (`v-z27` / `winZ27-16k`) 与 `winZ28`** 基线（详见 [WAVE-E-RELEASE-REPORT.md](docs/archive/WAVE-E-RELEASE-REPORT.md)），含 `panel=2` 冷睡 `1,495 mW`、`QD=4` 顺序读 `4,084 MB/s`、4K120 HEVC 解码 `167.46 fps`、4K HEVC 编码 `40.10 fps`、`muyu-cpu-governor=1` + 84/89/94 °C 突发温控窗口；历史 120 fps 里程碑见 [120FPS-MILESTONE.md](docs/archive/120FPS-MILESTONE.md)。纯 RAM / `daily` 验收仍待收口（`ram-verified: 0` / `installed-verified: 0`）；切勿刷写或修改受保护原厂分区。仓库不含 Apple 系统文件、原厂固件、身份或校准数据。

## 目标硬件与构建基线

| 项目 | 规格 |
| --- | --- |
| 设备 | Xiaomi Pad 7 Pro（`muyu`，`24091RPADC`，CN） |
| SoC / 代号 | Qualcomm SM8635（Snapdragon 8s Gen 3，`cliffs`） |
| GPU | Adreno 735（`gen7_11_0`，目标 NativeMetal V2） |
| 屏幕 | CSOT `mdss_dsi_o81_42_02_0b_dualdsi_dsc_vid`（双 DSI DSC） |
| 目标系统 | macOS 27.3 · XNU `12377.121.6`（默认 **`mixed16k` / 16K** CPU 页大小，外设 SMMU 保持 4K；可选 `--page-profile 4k`） |
| 引导方式 | UEFI + DarwinBoot 纯 RAM 临时引导（[INSTALL.md](docs/INSTALL.md)） |

### 8 GB 内存机型说明

当前仓库默认按 **12 GB** 版 `muyu`（[board.toml](boards/muyu/board.toml)，`HLOS` 可用约 11.3 GiB）配置启动预算：`data-volatile-mib=3072`、`data-volatile-reserve-mib=512`、`vm_compression_limit=163840`（`mixed16k` 16K 页下 2.5 GiB；若显式切回 `--page-profile 4k` 则为 `655360`）、`kern.maxvnodes=32768`。

针对 **8 GB** 版 `muyu`（离线 FDT 样本经 [muyu-memory.py](tools/muyu-memory.py) 解析，暂无真机验收）：
- **可用内存布局**：DDR 共 2 段 `8.000 GiB`（`0x80000000..0x100000000`、`0x880000000..0xa00000000`），HLOS 授权 17 段共 `7.554 GiB`；扣除保留重叠后可用约 `7.34 GiB`（高地址 `main` `5.930 GiB` + 低地址 `outside` `1440.61 MiB`）。
- **与仓库硬编码对比**：`gunyah_hyp_region`、`video_region`、`splash_region`、`ramoops_region` 与 [muyu.dts](boards/muyu/muyu.dts) 一致或完全覆盖；高地址 3 段不可分配空洞（`0x8afb00000..0x8b0000000`、`0x8b9f00000..0x8ba100000`、`0x8bbf00000..0x8c0000000`）与 12 GB 不完全同位，但已被 [VideoHw.h](drivers/soc/video/PianoVideo/VideoHw.h) 的保守排除区间完整覆盖，不会误把空洞映进 Video SMMU。
- **构建与调参建议**：必须用目标 8 GB 机自己的实时 FDT 生成专属内存图（切勿直接复用 12 GB 的 `muyu-memory.json`）：
  ```bash
  python3 tools/muyu-memory.py --fdt <8gb-live-fdt> --output "$MUYU_INPUTS/muyu-memory.json"
  ```
  构建时传入对应的 `--memory-map` 与 `--dtb`，并通过 `--boot-arg` 收紧纯 RAM 预算（不要改动仓库默认 16K 基线），例如 `data-volatile-mib=1536` 或 `2048`、`data-volatile-reserve-mib=256`、`vm_compression_limit=98304`（16K 页下约 1.5 GiB）或 `65536`（约 1.0 GiB）；功能上建议先关闭视频硬解（`piano-video=0`）或限制为单路 ≤4K，避免 8K 与多会话导致 OOM。不同批次 8 GB 机型的具体保留区差异仍**待对照 muyu 实时 FDT/厂商模块核实**。

## 构建与启动（macOS / Linux / Windows）

### 平台支持范围

| 平台 | 支持能力 | 关键依赖 |
| --- | --- | --- |
| **macOS**（推荐） | 完整构建、原生 Metal、macOS 卷制作、离线校验与主机测试 | Bash、Python 3.11+、Git、`patch`、Docker（`linux/amd64`，如 Colima）、Xcode SDK/KDK |
| **Linux** | 离线校验、主机测试、容器内构建与 APFS 补丁 `dry-run`（不含原生 Metal 与 macOS 卷制作） | Bash、Python 3.11+、Git、`patch`、Docker（`linux/amd64`） |
| **Windows** | 通过 **WSL2** 执行 Linux 同等流程，或用原生 `fastboot` 临时启动 | WSL2（Ubuntu）+ Docker Desktop（开启 WSL 集成）或 platform-tools（`fastboot`） |

构建输入（SDK、CLTools、KDK、目标板内存图、原厂 DTB 与厂商输入）须自行合法取得并按 [kernel-build.lock.toml](pins/kernel-build.lock.toml) 核对。

### 1. 离线校验与主机测试（全平台，Windows 在 WSL2 中运行）

```bash
python3 -B tools/repro.py verify          # 锁文件、补丁、台账与启动参数检查
python3 -B tools/checks/check-pins.py            # 校验锁文件摘要
python3 -B tools/checks/check-doc-links.py       # 校验本地文档链接
python3 -B tools/gen-status.py --check    # 校验进度表与 porting.toml 一致

tools/test-host.sh --list                 # 查看全部主机测试
tools/test-host.sh --run audio            # 按子串筛选运行
tools/test-host.sh --all --sanitize       # 运行全套主机测试
```

### 2. 构建纯 RAM 引导镜像（macOS / Linux / WSL2）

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

只编译 `Sm8750Policy` 对象可运行 `tools/build t1 --inputs "$MUYU_INPUTS" --output "$out"`。细节见 [BUILDING.md](docs/BUILDING.md)、[boot-args.md](docs/boot-args.md) 与 [tools/README.md](docs/tools/README.md)。

### 3. 临时纯 RAM 启动（仅限已授权设备）

确认设备确为 `muyu` 且已进入 Bootloader 模式、已备好原厂恢复路径后执行一次临时启动（**禁止** `flash` / `erase` / 改分区 / 切槽位）：

```bash
# macOS / Linux / WSL2
shasum -a 256 "$out/boot.img"   # Linux 可用 sha256sum "$out/boot.img"
fastboot -s "${MUYU_SERIAL:?唯一设备序列号}" boot "$out/boot.img"
```

```powershell
# Windows (PowerShell, 需已安装 platform-tools)
Get-FileHash .\boot.img -Algorithm SHA256
fastboot -s $env:MUYU_SERIAL boot .\boot.img
```

失败时立即停止并按原厂流程恢复，完整检查项见 [INSTALL.md](docs/INSTALL.md) 与 [RAM-CLOSEOUT.md](docs/archive/RAM-CLOSEOUT.md)。

## 当前进度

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

### 实机联合验证记录（2026-12-19，12 GB 持久化环境）

> 以下为 `muyu`（12 GB + 256 GB）在持久化测试配置（`data-persist=2`、`macos_esp` + `EFI/UniXNU/unixnu.toml`）下的实机观测；不替代 [RAM-CLOSEOUT.md](docs/archive/RAM-CLOSEOUT.md) 要求的纯 RAM（`data-persist=0`、`piano-nvram-log=0`）验收，`porting.toml` 等级暂不升级。

- **已通过项**：
  - **存储与内存（`NativeUfs` / `NativeRamBlock`）**：扩容后 `/System/Volumes/Data` 达 `116 GiB`（可用 `113 GiB`，`--data-mib 118528` 稀疏打包约 `56 MiB`），`data-persist=2` 重启后 `state 2 (resumed)` 正常，`kern.maxvnodes=32768`。
  - **ESP 双系统菜单与 FAT32**：`macos_esp` 使用 **`-c 2`（8 KiB 簇，`free clusters > 65525`）** 解决 `-c 1` 在 `EnhancedFatDxe` 阶段卡住问题；`EFI/UniXNU/unixnu.toml`（`timeout = 5`）配合 `ErhaiBootBridge.c` 在无 Stage 0 时保留原生 `macOS` / `Android` 选项。
  - **PMIC RTC 实时时钟（`piano-rtc=1`）**：实测 `pmk8550@0/rtc@6100`（`PPID 0x061`）配合 `piano-rtc-offset` 后，开机时间精确同步至真实北京时间。
  - **视频硬解（`PianoVideo`）**：修复 [PianoVideo.cpp](drivers/soc/video/PianoVideo/PianoVideo.cpp#L725) 在 `piano-video=6 && sharedCore` 下 `dmaAlloc()` 仅分配 4 页导致 Stage 41 `-17` 的问题（`walk 768/768 ok`），并在 `macos_esp` 放置 `EFI/UniXNU/firmware/PianoVideo/vpu30_2v.mbn` 后，4K 解码会话通过（`ETB 252 / EBD 252 / decoded 251 / result 0 / fault-bits 00000000`）。
  - **GPU / Safari WebGL2**：`NativeAdrenoMetalV2` + `AppleMetalOpenGLRenderer` + `NativeSandboxGrant=Yes` 正常；Safari 打开 WebGL2 Aquarium 场景进程存活、无 GPU hang/reset。
  - **温控与电源（`MuyuThermal` / `MuyuPower`）**：`TsensMapMask=7`、`EpssMapMask=7`、`ValidSensors=35`、`SensorFallback=No`、`TelemetryValid=Yes`、动态 CPUFreq 正常升频（`SoC 44–46°C`，`clamp_episodes=0/0/0`）。
  - **音频 / Wi-Fi / 蓝牙 / 触控 / 长稳**：`Speaker` 与 `Mic` 均 48 kHz 2ch 正常枚举且 `afplay` 播放成功；Wi-Fi（含 `piano-wifi-apple80211=1`）累计收包 `125 MB`、`0%` 丢包、`REO mismatch 0`；蓝牙 `TX-timeouts=0`；触控 `mode=irq`（60 s `7200` 次中断 `misses 0`）；连续运行 `19+ 分钟` 零重启、空闲 GPU 正常 `gx-off`。
- **仍待收尾项**：
  - **USB 鼠标拖动窗口卡顿**：已用 `piano-dpu-cursor=0` 消除硬件光标移动花屏；实机 `machdep.native_gop_flip_lossless=0`、`piano_dpu_clean_threads=1`、`native_gop_display_copy_threads=4` 待调优并排查 `hw-cursor` 根因。
  - **Wi-Fi 开机自动关联**：已知网络密码可跨重启，但开机自动关联不稳定；日志出现 `apfs_keybag_init: failed to initialize volume keybag, err = 2`（因果关系尚未证实，待排查启动时序与关联链路）。
  - **Safari 历史闪退复现**：扩容至 `115.75 GiB` 后旧 `ENOSPC` 已消除，本轮 WebGL2 场景未复现，待针对具体触发站点抓取退出原因。
  - **开机默认双系统（Stage 0）**：当前 `boot_a` 仍为原厂 Android，未刷写 `boot_a`；需在完整备份并验证 Stage 0 链式引导 Android 与回滚后再讨论。

### 窗口 A/B 实测更新（2026-12-20，12 GB 持久化环境）

> 仍属持久化测试配置（`data-persist=2`）实机观测，不替代纯 RAM 验收；`porting.toml` 等级不升级。

- **显示与 GPU 基线**：`cursor=0, ubwc=2, copy=6, clean=2, flip-lossless=1` 下 100% 零拷贝 UBWC flip（`0` copied），拖窗 `78.2–86.3 fps`（6 s `FrameTrace` 双环 `avg 79.8 fps`、`479` 帧、`0` 回绕）；GPU 稳锁 `950 MHz`、`avg_busy 29.6%`、`gpu_render p50 0.98 ms`、`dpu_work p50 1.20 ms`、`tcap/pcap/ecap=0`；`s400 = CB_FSR FORMAT AArch64`（非 fault）；5 个假警报已排除，真实 `241` 丢失 VSync 主因为 `late_arrival_before_flpreq` `173`（`71.8%`）与 `dpu_work_clean` `63`（`26.1%`）。详见 [known-issues.md](docs/known-issues.md)。
- **16 KiB 页表支持与策略**：实测 `MuyuTGran4=0`、`MuyuTGran64=0`、`MuyuTGran16=1`，SM8635 Gunyah EL1 原生支持 16 KiB 页表；已定位 3 处新 16K 硬阻断，采用“先冲 120 fps、后迁 16 KiB（Stage M0→M5）”策略（Stage M0 修复及离线 PR #84 均尚未实机验证）。详见 [MIXED-PAGES-AUDIT.md](docs/archive/MIXED-PAGES-AUDIT.md)。
- **双真机 FDT 与动态内存前置项**：8 GB / 12 GB 实机 FDT 均确认 `ramoops_region` `0xa7000000`（`1+3 MiB`）、`splash_region` `0xe3940000`（`43 MiB`）、`pmk8550@0/sdam@7100` 原厂子节点 `restart@48` / `wr_thermal-flag@58` / `alarm-log@76`、高空洞按 SKU 位移、12 GB 顶部 `1 MiB` `0xafff00000..0xb00000000` 保守保留；动态内存接入前置项含 `DARWIN_ADT_EXTRA_BYTES`（`256 -> 4096`）与 `finalize_outside()`。详见 [MUYU-DYNAMIC-MEMORY.md](docs/plans/MUYU-DYNAMIC-MEMORY.md)。
- **`ctkahp` 与 Wi-Fi 观察**：`~/Desktop/persist-check.txt` 跨重启存活，`/chosen/unique-chip-id` 跨重启稳定且非零（`len=8`）；`apfs_keybag_init err=2` 仍见 `2–6` 次（`ctkahp`，因果尚未证实）；`AppleKeyStore` 实连含 `ctkd` 无 `dasd`/`ProactiveSupport`/`LockScreen.appex`；窗口 B 开机 Wi-Fi 未自动关联（手动后 `airportd runs=1, apple-set20`）；`NativeMetal V2 0008` 暂未重种入平板。脱敏只读取证命令见 [known-issues.md](docs/known-issues.md)。

### Wave F (`v-z27` / `winZ27-16k`) 与 `winZ28` 实测更新（2026-12-22，12 GB 持久化 16K 环境）

> 仍属持久化测试配置（`data-persist=2`）实机观测，不替代纯 RAM 验收；`porting.toml` 等级不升级。完整数据见 [WAVE-E-RELEASE-REPORT.md](docs/archive/WAVE-E-RELEASE-REPORT.md)。

- **UFS 4.0（256 MiB `F_NOCACHE`，`verify_errors=0`）**：`QD=1` `1,002.22 W / 961.08 R MB/s`；`QD=4` **`4,084.37 MB/s R`** / `1,458.51 W`；`QD=8` **`1,713.32 MB/s W`** / `3,634.83 R`。
- **CPU 三丛集满频与 `winZ28` 调度器**：`E 2,016` / `P 2,803` / `X4 3,014 request (2,918 live) MHz`（`cap_eff=100`）；`winZ28` 启用 `muyu-cpu-governor=1` 并引入 Performance `84/89/94 °C` 突发温控窗口（硬限值不变），并修复 `gGovSwitchLock` 递归加锁。
- **视频编解码**：4K HEVC 自适应 `pipe=2` 编码 **`40.10 fps`**（`0` drops / `0` errors）；4K120 HEVC 8-bit 解码 **`167.46 fps`**（`p50=5.97 ms`, `zc=300/0`）；4K AV1 `178/180`（`p50=4.32 ms`, `zc=178/0`）。
- **深睡与显示**：`panel=2` `2×45 s` `s2idle` `park` 低至 **`1,495 mW`**（`ac=1`），`WindowServer` PID `167` **`13/13`** 存活（`0` 新 `.ips`），GPU `cxcol=2/2`，`rail-pc=28 l3-off=32`。
- **启动参数精简（`winZ29`）**：新增 `boards/muyu/profiles/winZ29-16k-daily.plist` 与 `winZ29-16k-safe.plist`，严格控制在 XNU `BOOT_LINE_LENGTH`（`<= 1,023 B`）内，并由 `tools/checks/check-bootargs-len.py` 接入 `tools/pr-check` 门禁。

## 目录结构

| 目录 | 说明 |
| --- | --- |
| `boards/` | `muyu` 板级配置（[board.toml](boards/muyu/board.toml)）与启动参数 |
| `boot/` | DarwinBoot 加载器与引导入口 |
| `drivers/` | 原生驱动源码、离线模型与主机测试（[索引](docs/drivers/README.md)） |
| `firmware/` | 固件接口与引导阶段适配 |
| `kernel/` | XNU `12377.121.6` 补丁系列与分类清单 |
| `userland/` | 用户态组件与 NativeMetal V2 补丁 |
| `image/` | 镜像布局与 APFS 卷工具补丁 |
| `pins/` | 上游版本、补丁与 SDK 摘要锁文件 |
| `tools/` | 离线门禁、复现检查与主机测试入口（[索引](docs/tools/README.md)） |
| `docs/` | 构建、引导、排查与重构文档（[索引](docs/README.md)） |

## 关键文档与驱动

- **入门与发布**：[架构](docs/ARCHITECTURE.md) · [构建](docs/BUILDING.md) · [纯 RAM 验证](docs/INSTALL.md) · [引导链](docs/BOOT-CHAIN.md) · [启动参数](docs/boot-args.md) · [已知问题](docs/known-issues.md) · [变更记录](CHANGELOG.md)
- **专项记录**：[图形栈](docs/GRAPHICS.md) · [NativeMetal V2](docs/plans/GPU-NATIVEMETAL-V2.md) · [Wi-Fi 交接](docs/wifi/README.md) · [Wi-Fi 流程](docs/archive/wifi/WIFI-MUYU-FLOW.md) · [Wi-Fi 历史](docs/wifi/wifi-history.toml) · [规划索引](docs/README.md#规划与专项文档docsplans)
- **驱动**：[Wi-Fi](docs/drivers/soc/wifi/PianoWifi/README.md) · [蓝牙](docs/drivers/soc/bluetooth/README.md) · [显示/DPU](docs/drivers/soc/display/README.md) · [视频](docs/drivers/soc/video/PianoVideo/README.md) · [音频](docs/drivers/board/muyu/audio/README.md) · [触控](docs/drivers/board/muyu/touch/README.md) · [按键](docs/drivers/board/muyu/input/README.md) · [背光](docs/drivers/board/muyu/backlight/README.md) · [USB](docs/drivers/soc/usb/host/README.md) · [UFS](docs/drivers/soc/ufs/README.md) · [ADSP](docs/drivers/soc/adsp/README.md) · [电源/电池](docs/drivers/soc/power/README.md) · [温控](docs/drivers/soc/thermal/README.md) · [电源策略](docs/drivers/common/policy/README.md)

## 参考与合规

- 参考项目：[yehua123-oos/UniXNU-muyu](https://github.com/yehua123-oos/UniXNU-muyu)（独立项目，镜像与验证结论需分别核对），以及 SM8750 / SM7675 / Project-Silicium 相关上游（详见 [NOTICE](NOTICE)）。
- 仓库治理：[LICENSE](LICENSE) · [LICENSES](LICENSES/) · [NOTICE](NOTICE) · [CONTRIBUTING.md](CONTRIBUTING.md) · [SECURITY.md](SECURITY.md)
