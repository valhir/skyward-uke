<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 仅限纯 RAM 验证：完整操作指南

> [!WARNING]
> 本流程**只允许临时纯 RAM 引导**（`fastboot boot`），**不是一键装机包**，面向熟悉终端、`Docker` 与 `fastboot` 的测试者。确认设备确为 `muyu`、已授权且已有可用的只读系统卷、可恢复的原系统和匹配的构建输入。缺少任一前置条件立即停止。RAM 模式仍会访问硬件，无法保证无风险。

## 开工前 1 分钟自查表（勾满再动手）

- [ ] 平板确为 Xiaomi Pad 7 Pro（`muyu`，`24091RPADC`），**Bootloader 已解锁**，且备好对应版本官方底包与恢复路径
- [ ] 已了解：纯 RAM 阶段只跑 `fastboot boot`（不刷写/不改受保护原厂分区），但**进桌面需要平板已有有效的 `macos_root` 分区**（仅早期内核调试可不需要）
- [ ] 已拿到**这台机器自己**的实时 FDT（`/sys/firmware/fdt`，8 GB 与 12 GB 不能混用）以及必需的 4 个厂商固件（触控 1 个 + GPU 3 个）
- [ ] 主机为 **macOS**（若用 Linux / Windows，已有另一台 macOS 预先制好的 `root.img`、`scratch-data-nmv2-ram.img`、`apple-gpu-nmv2.trustcache`）
- [ ] 电脑磁盘剩余 **40 GB+**，Docker（`linux/amd64`）内存配额 **16 GB+**，且有合法取得的 `CLTools`、`KDK` 与 Xcode 26.5 的两个 SDK
- [ ] 已能用数据线让平板进入 Fastboot 并被 `fastboot devices` 识别

## 全流程总览

```mermaid
flowchart TD
    S0["阶段 0：平板端准备<br/>确认机型 · 解锁 BL · 备好原厂底包"]
    S1["阶段 1：提取本机硬件输入<br/>实时 FDT -> muyu-memory.json · 厂商固件"]
    S2["阶段 2：主机环境与上游输入<br/>工具/Docker · Apple SDK/KDK/CLTools · IPSW 成员"]
    S3["阶段 3：系统卷与图形种子（需 macOS）<br/>root.img · scratch-data.img · NativeMetal V2"]
    S4["阶段 4：构建与打包 boot.img<br/>repro verify · check-host · build collection/boot"]
    S5["阶段 5：临时纯 RAM 启动<br/>校验 SHA-256 · fastboot boot（严禁 flash）"]
    S6["阶段 6：进系统核验与排障<br/>kern.piano_bootargs · ioreg · vm_stat · dmesg"]

    S0 --> S1 --> S2 --> S3 --> S4 --> S5 --> S6
```

**跨平台分工速览**：

| 阶段 | macOS | Linux（Ubuntu/Debian） | Windows |
| --- | --- | --- | --- |
| 离线校验 / 主机测试 | 支持 | 支持 | WSL2 中运行 |
| 内核 / 驱动集合 / `boot.img` 打包 | 支持 | 支持 | WSL2 中运行 |
| 系统卷制作（`build-muyu-volumes.sh`） | **必须在此完成** | 不支持（复用 macOS 产物） | 不支持（复用 macOS 产物） |
| 原生 Metal（`build native-metal-v2`） | **必须在此完成** | 不支持（复用 macOS 产物） | 不支持（复用 macOS 产物） |
| 临时纯 RAM 启动（`fastboot boot`） | 支持 | 支持 | 原生 PowerShell（推荐） |

---

## 阶段 0：平板端前提与分区安全边界

### 1. 设备与运存确认
- 目标设备须为 Xiaomi Pad 7 Pro（`muyu`，`24091RPADC`，SM8635）。
- 仓库默认按 **12 GB** 运存标定；**8 GB** 版可以做纯 RAM 验证，但必须使用自身实时 FDT 并通过 `--boot-arg` 收紧内存预算（详见 [README.md](../README.md#硬件与基线)）。
- 准备好与平板当前版本一致的**小米官方线刷底包**和恢复方法，确保异常时能退回原系统。
- **解锁 Bootloader（BL）**：必须已解锁 BL；**禁止回锁 BL**，也不要执行 `flash`、`erase`、切槽位或修改受保护原厂分区。

### 2. 分区说明与保护边界（含纯 RAM 启动文件位置）

> [!CAUTION]
> **纯 RAM 验证阶段不写入 `macos_data`、`macos_nvram` 或 `macos_esp`，且禁止修改 1..31 号原厂受保护分区。** 不要切换槽位或回锁 Bootloader。

**纯 RAM 临时启动（`fastboot boot`）时，各类系统与固件实际从哪里读取**：

| 组件 | 运行时读取位置 | 是否需要在平板上提前建分区 |
| --- | --- | --- |
| **macOS 只读系统卷**（`root.img`） | `NativeUfs`（`native-ufs-root=1`）在 UFS LUN 0 主 GPT 中按名称 **`macos_root`** 只读挂载（[Muyu.h](../drivers/soc/ufs/Muyu.h)、[RootLayout.h](../drivers/soc/ufs/RootLayout.h)） | **需要预先存在**（须为 GPT `Apple APFS` 类型且名为 `macos_root`、首块带有效 root manifest，并与 [board.toml](../boards/muyu/board.toml) 的 `root_match_volume_uuid` / `owner-systemos-uuid` 匹配；见 [write_root.py](../image/write_root.py)） |
| **易失 `/Data` 种子**（`scratch-data-nmv2-ram.img`）与**信任缓存**（`apple-gpu-nmv2.trustcache`） | 构建期直接打包进 **`boot.img`**，开机放在内存里（`data-persist=0`） | 不需要（不碰 `macos_data`） |
| **触控 / GPU / 音频校准 / 视频固件**（含 `vpu30_2v.mbn`） | 纯 RAM 构建时由 [drivers.py](../tools/build-support/drivers.py) 直接编入内核集合（`vpu30_2v.mbn` 以 `NGPUADD2` 压缩内嵌于 KC 只读段），随 `boot.img` 一起下发 | 不需要（无 `macos_esp` 依赖） |
| **Wi-Fi 固件**（`amss20.bin` 等） | 运行时由 `NativeUfs` 从平板**原厂自带的 `modem_a`**（回退 `modem_b`）只读读取 | 不需要（原厂自带） |
| **NVRAM 日志 / 引导 ESP** | 纯 RAM 模式禁用（`piano-nvram-log=0`、`fastboot boot` 不走 UEFI ESP） | 不需要（不挂 `macos_esp`、不写 `macos_nvram`） |

- **仓库记录的 256 GB 参考布局**（来自 [boards/muyu/board.toml](../boards/muyu/board.toml) `[installer]` 段，仅作只读规划参考，不代表已授权在未验证情况下写入）：
  - 目标盘：`UFS 4.0 LUN0`（`/dev/sda`，`4096 B` 扇区，`61,949,952` 扇区，`last_usable_lba = 61,949,946`）。
  - **受保护原厂分区（1..31）**：从 `switch`（LBA `6..7`）一直到 `super`（LBA `208,896..2,961,407`）共 31 个原厂分区（含 `bk01`–`bk07`、`keystore`、`frp`、`devinfo`、`vbmeta_system_a/b`、`metadata`、`oops`、`rescue`、`super` 等）**全部严格只读受保护**，严禁写入；`_b` 槽与校准分区同样禁止写入。
  - **完整双系统规划边界**（`userdata_first_lba = 2,961,408` 之后的自由空间，按 `8 MiB` 对齐）：缩容后的 Android `userdata`（参考 `android_gib = 16`），以及最多 4 个 macOS 分区——`macos_esp`（引导，纯 RAM 不用）、`macos_nvram`（`macos_nvram_mib = 8`）、`macos_root`（`macos_root_gib = 48`，只读系统卷）、`macos_data`（可写数据卷，纯 RAM 不用）；可选 `linux_rootfs` 仅三系统场景使用。`board.toml` 未写死 `macos_esp` 与 `macos_data` 的大小。
- **重要前置说明**：本文仅涵盖纯 RAM 临时启动流程，**不包含**创建或写入 `macos_root` 的授权或操作指令。若设备尚未预置有效的 `macos_root`，按本文执行 `fastboot boot` 只能进入早期内核调试，无法挂载桌面（会报 `no valid root manifest in macos_root`）。
- **离线安全契约校验**（只检查本地合成 mock JSON，不探测磁盘也不执行写入）：
  ```bash
  python3 -B tools/checks/check-persist-plan.py --self-test
  ```
- 不同容量（如 128 GB / 512 GB）或批次的分区表、容量、槽位与校准分区身份均**待对照 muyu 实时 FDT/厂商模块核实**。

---

## 阶段 1：提取本机实时 FDT 与厂商固件

所有外部输入和构建产物均须放在仓库**外部目录**（例如 `$HOME/muyu-inputs` 与 `$HOME/muyu-build`），严禁提交进 Git。

```bash
export MUYU_INPUTS="$HOME/muyu-inputs"
export MUYU_BUILD="$HOME/muyu-build"
mkdir -p "$MUYU_INPUTS/vendor" "$MUYU_INPUTS/git" "$MUYU_INPUTS/apple" "$MUYU_BUILD"
```

### 1. 获取实时 FDT 并生成 `muyu-memory.json`
- 在目标机合法导出的 Linux 实时设备树（`/sys/firmware/fdt`）保存为 `$MUYU_INPUTS/muyu-stock-dtb.dtb`。
  - **权限前提**：普通未 root 的 Android/HyperOS 通常无法直接读取 `/sys/firmware/fdt`，须在已授权的工程/调试环境中取得（本仓库不提供获取 root 或绕过权限的方法）。
  - **不同运存容量（如 8 GB 与 12 GB）、不同批次或不同系统版本的内存布局不能混用。**
- 用仓库工具校验 FDT 并提取 DDR / HLOS 授权区间：
  ```bash
  python3 tools/muyu-memory.py --fdt "$MUYU_INPUTS/muyu-stock-dtb.dtb" \
    --output "$MUYU_INPUTS/muyu-memory.json"
  ```
  成功时会输出 `$MUYU_INPUTS/muyu-memory.json` 路径；若报 `Invalid flattened device tree` 或 `Missing or inconsistent DDR banks`，说明 FDT 不完整或不是目标机实时 `/sys/firmware/fdt`。

### 2. 提取厂商固件（放入 `$MUYU_INPUTS/vendor/`）
从该机对应版本的官方底包中提取下列文件（仅作为只读外部构建输入，切勿入库）：

| 文件名 | 必需性 | 对应子系统 |
| --- | --- | --- |
| `novatek_nt36532_o81_fw_csot.bin` | **必需** | 触控（NT36532E / CSOT O81） |
| `gen71100_gmu.bin` | **必需** | GPU GMU（Adreno 735） |
| `gen71100_sqe.fw` | **必需** | GPU SQE（Adreno 735） |
| `gen71100_zap.mbn` | **必需** | GPU ZAP（Adreno 735） |
| `aw882xx_acf.bin` | 可选 | 四扬声器功放校准（AW88261） |
| `vpu30_2v.mbn` | 可选（放入即强校验） | 视频硬解（Iris 3.0）；若文件存在，[drivers.py](../tools/build-support/drivers.py) 会强制校验大小 `2331336` B 与 SHA-256 `900bd7ff545789b8a0c4cac214a842dfa16071f51bcdc286c12a1d520a7540e9`，不匹配会直接中止 `collection` 构建 |

- Wi-Fi 固件由驱动在运行时从平板自身的 `modem_a` 分区只读获取，无需放入 `$MUYU_INPUTS/vendor/`。
- 不同批次机型的保留区、霍尔引脚、MAC 身份来源与厂商模块差异仍**待对照 muyu 实时 FDT/厂商模块核实**。

---

## 阶段 2：主机环境与上游输入准备

### 1. 安装基础依赖

**macOS（推荐主机，可执行全部步骤）**：
- 先安装 Xcode 命令行工具（`xcode-select --install`），再用 Homebrew 与 `rustup` 一次装齐基础工具与 `native-metal-v2` 编译依赖：
  ```bash
  brew install python@3.11 git meson ninja bison llvm android-platform-tools
  # 若尚未安装 rustup，先从 rustup.rs 安装，再添加 nightly 与 rust-src：
  rustup toolchain install nightly --component rust-src
  ```
- 安装并启动支持 `linux/amd64` 的 Docker（如 Colima 或 Docker Desktop）。容器构建默认使用 `--memory 16g`，请预留充足内存和磁盘空间（建议至少预留 40 GB+ 空间用于 IPSW 成员、系统卷与编译缓存），确认 `docker info` 返回正常。

**Linux（Ubuntu / Debian）**：
```bash
sudo apt-get update
sudo apt-get install -y bash python3 python3-venv git patch docker.io android-sdk-platform-tools
sudo usermod -aG docker "$USER"   # 重新登录后生效；确保 docker info 可用
python3 --version                 # check-host.sh 要求 Python 3.11+（老版 Ubuntu LTS 需另装 3.11+）
```
- Linux 下运行 `fastboot` 若报 `no permissions`，须配置 Android USB `udev` 规则并重新插拔设备。

**Windows**：
- 启用 WSL2 并安装 Ubuntu；安装 **Docker Desktop**，在设置中开启对应 Ubuntu 发行版的 **WSL 集成**（确认 WSL 内 `docker info` 可用）。
- **重要**：把仓库、`MUYU_INPUTS` 和 `MUYU_BUILD` 放在 **WSL2 的 Linux 文件系统**（如 `~/muyu-inputs`、`~/muyu-build`），**不要放在 `/mnt/c` 下**，否则构建极慢且易遇权限问题。
- 下载解压 Google `platform-tools`（含 `fastboot.exe`）并加入 Windows `PATH`（WSL2 默认不直通 USB，刷启动镜像时推荐直接在 Windows PowerShell 跑 `fastboot.exe`）。

### 2. 准备锁定的 Apple 构建输入与源码仓
按 [kernel-build.lock.toml](../pins/kernel-build.lock.toml) 与 [native-metal-v2.lock.toml](../pins/native-metal-v2.lock.toml) 准备到 `$MUYU_INPUTS`（以下文件与提交摘要均受 `tools/check-host.sh` 与 `tools/build` 校验）：

- `CLTools-052-59890.pkg`
- `Kernel_Debug_Kit_26.5.2_build_25F84.dmg`
- `iPhoneOS26.5.sdk/` 与 `MacOSX26.5.sdk/`（从 Xcode 26.5 取得并完整拷贝）
- （仅 macOS 编译 `native-metal-v2` 需要）将以下两个上游仓库克隆到 `$MUYU_INPUTS/git/`：
  ```bash
  git clone https://github.com/UniXNU/NativeMetal.git "$MUYU_INPUTS/git/NativeMetal"
  git clone https://gitlab.freedesktop.org/mesa/mesa.git "$MUYU_INPUTS/git/mesa-nativemetal"
  ```
  构建脚本会自动检出锁文件中的固定提交（`NativeMetal` `7b8620cbd28a257d87d67d1ce3298dd4ad7f8911` 与 `mesa` `85fda3b36405bcaea8bffc64aa4f2651dc90770d`）并按顺序应用 23 个 NativeMetal 补丁与 9 个 Mesa `ir3` 补丁。

### 3. 拉取并校验 Apple IPSW 成员（含 `cryptography` 与首次联网说明）
[fetch-inputs.py](../tools/fetch-inputs.py) 解密 `.aea` 镜像依赖 Python `cryptography` 包（[apple_aea.py](../tools/apple_aea.py)），且 `tools/build` 会优先调用 `$MUYU_INPUTS/.venv/bin/python3`。按 [apple.lock.toml](../pins/apple.lock.toml) 拉取构建所需 IPSW 成员（约 13 GB，支持断点续传与 CRC-32 / SHA-256 校验，已存在且匹配的文件自动跳过）：

```bash
python3 -m venv "$MUYU_INPUTS/.venv"
"$MUYU_INPUTS/.venv/bin/pip" install --upgrade cryptography
"$MUYU_INPUTS/.venv/bin/python3" -B tools/fetch-inputs.py fetch --cache "$MUYU_INPUTS/apple"
"$MUYU_INPUTS/.venv/bin/python3" -B tools/fetch-inputs.py verify --cache "$MUYU_INPUTS/apple"
```

- **首次构建联网与离线缓存**：除上述仓库外，`tools/build` 首次运行还会自动拉取 `builder`、`lzfse`、`uefi`、`UniXNU` 以及 `dtc`/`libfdt` `.deb`（见 [kernel-build.lock.toml](../pins/kernel-build.lock.toml)）；完全离线环境须预先将这些输入缓存在 `$MUYU_INPUTS/git/` 与 `$MUYU_INPUTS/` 下。

### 4. 最终 `$MUYU_INPUTS` 目录核对
```text
$MUYU_INPUTS/
  CLTools-052-59890.pkg
  Kernel_Debug_Kit_26.5.2_build_25F84.dmg
  iPhoneOS26.5.sdk/
  MacOSX26.5.sdk/
  muyu-memory.json
  muyu-stock-dtb.dtb
  muyu-desktop-recipe.toml          # 制作系统卷时使用的 recipe（默认路径，可用 MUYU_RECIPE 覆盖）
  apple/                            # fetch-inputs.py 下载与校验的 IPSW 成员
  git/
    NativeMetal/                    # 仅 native-metal-v2 需要
    mesa-nativemetal/               # 仅 native-metal-v2 需要
  vendor/
    novatek_nt36532_o81_fw_csot.bin
    gen71100_gmu.bin
    gen71100_sqe.fw
    gen71100_zap.mbn
    aw882xx_acf.bin                 # 可选
    vpu30_2v.mbn                    # 可选
```

### 5. 运行构建前自检
```bash
python3 -B tools/repro.py verify                  # 校验锁文件、补丁系列、页假设与台账
tools/check-host.sh --inputs "$MUYU_INPUTS"       # 校验工具链、Docker、输入摘要与必需固件存在性
```
两项全部输出通过后再进入下一阶段。

---

## 阶段 3：制作只读系统卷与 NativeMetal V2 种子（仅 macOS）

> [!NOTE]
> Linux 与 Windows/WSL2 **不能**运行本阶段。在 macOS 制作完 `root.img`、`scratch-data-nmv2-ram.img` 与 `apple-gpu-nmv2.trustcache` 后，请记录它们的 SHA-256，拷贝到 Linux/WSL2 后用 `sha256sum` 复核一致再使用。

### 1. 制作 `root.img`、`scratch-data.img` 与基础 `apple.trustcache`
[build-muyu-volumes.sh](../tools/build-muyu-volumes.sh) 会调用 `sudo` 执行 macOS 原生 `newfs_apfs` / `mount_apfs` 来组装镜像，并**固定传入** `--recipe "$MUYU_INPUTS/muyu-desktop-recipe.toml"`（该文件不在仓库内；若文件缺失，脚本会直接报错）。可用 `MUYU_RECIPE` 指向自定义路径，或在不需要 recipe 时直接调用 [volumes.py](../tools/build-support/volumes.py) 且不传 `--recipe`。

最小 recipe 字段参考 [image/build_volumes.py](../image/build_volumes.py)（含凭据的 recipe 切勿入库）：
```toml
[settings]
user = "demo"
password = "<自行设置>"
auto_login = true
skip_setup = true
language = "zh-Hans"
locale = "zh_CN"
# 可选：accessibility_keyboard = false, disable_fskitd = false
# 可选文件覆盖：[[file]]，字段为 volume ("Data"|"SystemOS"|"Project")、source、path、可选 uid/gid/mode
```

```bash
tools/build-muyu-volumes.sh
ls -lh "$MUYU_BUILD/volumes/root.img" \
       "$MUYU_BUILD/volumes/scratch-data.img" \
       "$MUYU_BUILD/volumes/apple.trustcache"
```

### 2. 编译 `NativeAdrenoMetalV2.bundle`
```bash
tools/build native-metal-v2 --inputs "$MUYU_INPUTS" --output "$MUYU_BUILD/native-metal-v2"
```
产物位于 `$MUYU_BUILD/native-metal-v2/graphics/NativeAdrenoMetalV2.bundle`。

### 3. 注入易失 Data 种子与信任缓存
使用 [stage-metal-seed.py](../tools/stage-metal-seed.py)（无需 `sudo`）将 GPU Bundle 注入易失 Data 种子，并把其 CDHash 写入匹配的信任缓存：

```bash
python3 -B tools/stage-metal-seed.py \
  --seed "$MUYU_BUILD/volumes/scratch-data.img" \
  --trust "$MUYU_BUILD/volumes/apple.trustcache" \
  --bundle "$MUYU_BUILD/native-metal-v2/graphics/NativeAdrenoMetalV2.bundle" \
  --publish-marker NativeAdrenoMetalV2.publish \
  --out-seed "$MUYU_BUILD/native-metal-v2/scratch-data-nmv2-ram.img" \
  --out-trust "$MUYU_BUILD/native-metal-v2/apple-gpu-nmv2.trustcache"
```

- **必传 `--publish-marker NativeAdrenoMetalV2.publish`**：遗漏该标记会导致 `NativeAdrenoMetalV2` 初始化返回 `nil`，进而触发 `WindowServer` 反复崩溃。
- 如需测试 Wi-Fi，可追加 `--extra-bin SRC:DEST` 将已签名的 `piano-wifi-supplicant` 一并打入种子并自动登记 CDHash 到信任缓存。
- **严禁复用**旧版使用过 `data-persist=2` 的视频测试种子。

---

## 阶段 4：构建集合并打包 `boot.img`（macOS / Linux / WSL2）

在同一 Bash 会话中设置好已核对的变量（新开终端须重新 `export`）。可选环境变量：`MUYU_BUILD_JOBS` 控制并行度，`MUYU_COMPILE_CACHE_ROOT` 将容器编译缓存改存到独立目录（默认放在 `--inputs` 下）。

```bash
set -eu
export MUYU_INPUTS="$HOME/muyu-inputs"
export MUYU_SEED="$HOME/muyu-build/native-metal-v2/scratch-data-nmv2-ram.img"
export MUYU_TRUST="$HOME/muyu-build/native-metal-v2/apple-gpu-nmv2.trustcache"
out=$(mktemp -d "${TMPDIR:-/tmp}/muyu.XXXXXXXX")

# 1. 编译原生驱动与内核集合
tools/build collection --output "$out" --inputs "$MUYU_INPUTS"

# 2. 打包纯 RAM 引导镜像（始终强制 data-persist=0 和 piano-nvram-log=0）
tools/build boot --profile bringup --inputs "$MUYU_INPUTS" --output "$out" \
  --memory-map "$MUYU_INPUTS/muyu-memory.json" \
  --dtb "$MUYU_INPUTS/muyu-stock-dtb.dtb" \
  --reset-after 900 \
  --data-seed "$MUYU_SEED" \
  --trust-cache "$MUYU_TRUST" \
  --boot-arg data-persist=0 --boot-arg piano-nvram-log=0

# 3. 留存审计元数据与镜像摘要
git rev-parse HEAD
git status --short
shasum -a 256 "$out/boot.img"   # Linux 可用 sha256sum "$out/boot.img"
date -u '+%Y-%m-%dT%H:%M:%SZ'
echo "BOOT_IMG=$out/boot.img"
```

### 按机型与场景调整 `--boot-arg`
> [!NOTE]
> 本文阶段 3 演示的是回退/对照栈 **`NativeMetal V2`**（`NativeAdrenoMetalV2.bundle`）的纯 RAM 打包流程。日常 `daily-quiet.plist` 配置默认使用 **`TurnipMetal`**（`muyu-gpu-turnip=1`，由 `userland/metal/build-macos.py` 构建）；底层驱动级开关 `muyu-gpu-turnip` 仍默认 `0`（回退 `NativeAdrenoMetalV2`）。

- **默认基线（12 GB，`bringup`）**：带种子时默认附带 `vm_compressor=4 vm_compressor_validation=0`（未带种子时才附带 `vm_compression_limit=163840`）、`data-volatile-mib=3072`、`data-volatile-reserve-mib=512`、`piano-dpu=2 piano-dpu-flip=4 piano-wifi-iova=1`（`piano-dpu-ubwc=2` 与 `piano-dpu-cursor=1` 由驱动默认生效）。
- **8 GB 运存机型**：不要修改仓库默认 16K 基线，在 `tools/build boot` 命令行追加以下覆写以降低 OOM 风险（完整说明见 [README.md](../README.md#硬件与基线)）：
  ```bash
  --boot-arg data-volatile-mib=1536 --boot-arg data-volatile-reserve-mib=256 \
  --boot-arg vm_compression_limit=98304 --boot-arg piano-video=0 \
  --boot-arg 'k27-deny-exec2=WallpaperAerials*,WallpaperVideo*,WallpaperSonoma*,WallpaperSequoia*,WallpaperDynamic*'
  ```
- **不要开启的项目**：首次验证不要加 `--profile daily`（会移除 `-v` 和自动复位）、不要加 `piano-sleep=1`（板级默认 `sleep-disabled = 1`，仍有已知自醒与灰屏问题）、不要加 `--persistent-data` 或 `--esp`。
- 参数长度预算见 [boot-args.md](boot-args.md)（可先用 `tools/checks/check-boot-args.py` 或 `tools/build boot --dry-run` 离线校验）。

---

## 阶段 5：执行一次临时纯 RAM 启动

先将平板手动关机，按住**音量减 + 电源键**进入 **Bootloader / Fastboot 模式**，通过数据线直连主机。执行 `fastboot devices` 后，确认只有唯一目标设备且确为你的 `muyu`（输出第一列即为 `MUYU_SERIAL`）：

**macOS / Linux**：
```bash
fastboot devices
fastboot -s "${MUYU_SERIAL:?唯一设备序列号}" boot "$out/boot.img"
```

**Windows（PowerShell）**：
先在 WSL2 把镜像复制到 Windows 目录（如 `cp "$out/boot.img" /mnt/c/Users/<用户名>/Desktop/boot.img`），再在 PowerShell 执行：
```powershell
$env:MUYU_SERIAL = "你的设备序列号"
$img = "$HOME\Desktop\boot.img"
Get-FileHash $img -Algorithm SHA256
fastboot devices
fastboot -s $env:MUYU_SERIAL boot $img
```

> [!CAUTION]
> **仅允许执行一次 `fastboot boot`。** 严禁执行 `fastboot flash`、`erase`、`set_active` 或任何修改分区的命令。启动失败时立即停止，按原厂流程恢复或重启回原系统，禁止循环重试。

---

## 阶段 6：开机后核验与常见报错排查

### 1. 进系统后第一时间核对
当启动参数超过 895 字节触发 `CommandLine` 拆分时，`kern.bootargs` 只会显示截断后的前段，**必须用 `kern.piano_bootargs` 核对完整合并参数**：

```bash
sysctl -n kern.piano_bootargs
sysctl -n kern.maxvnodes
ioreg -r -c AGXAccelerator -l | grep -E 'MetalPluginName|IOGLBundleName'
vm_stat
sudo dmesg | grep -Ei 'Muyu|GOP|GMU|HFI|Piano|WS-Metal|SMMU|fault|timeout|panic'
```

记录本次验证的：UTC 时间、`git rev-parse HEAD`、工作树状态、`boot.img` 的 SHA-256、完整启动参数与脱敏观测结果（切勿公开序列号、MAC、口令或原始密钥）。

### 2. 常见报错速查表

| 现象 / 报错 | 常见原因 | 处理方式 |
| --- | --- | --- |
| `Input digest mismatch: ...` | `CLTools`、`KDK` 或 SDK 的 `SDKSettings.json` 与锁文件不一致 | 对照 [kernel-build.lock.toml](../pins/kernel-build.lock.toml) 重新取得对应版本文件 |
| `FileNotFoundError: ... muyu-desktop-recipe.toml` | `build-muyu-volumes.sh` 固定传入 `--recipe`，但该文件不在仓库内且尚未创建 | 按阶段 3 最小模板创建 `$MUYU_INPUTS/muyu-desktop-recipe.toml`，或直接调用 `volumes.py` 不传 `--recipe` |
| `Unexpected video firmware pin` | `$MUYU_INPUTS/vendor/vpu30_2v.mbn` 大小或 SHA-256 与锁值不符 | 换成匹配的 `vpu30_2v.mbn`（`2331336` B），或先移出该可选文件 |
| `ModuleNotFoundError: No module named 'cryptography'` | 运行 `fetch-inputs.py` 的 Python 环境未安装 `cryptography` | 按阶段 2 建立 `$MUYU_INPUTS/.venv` 并安装 `cryptography` |
| `cargo -Z` 报错 / 找不到 `bison` 或 `llvm-objcopy` | macOS 编译 `native-metal-v2` 缺 nightly Rust（`rust-src`）、`meson`/`ninja` 或 Homebrew `bison`/`llvm` | 安装 nightly Rust + `rust-src`、`meson`、`ninja`、`bison`、`llvm` 后重跑 |
| `Missing muyu-memory.json` / `muyu-stock-dtb.dtb` | 尚未从目标机实时 FDT 生成内存图 | 回到阶段 1，用 `tools/muyu-memory.py` 生成并显式传 `--memory-map` / `--dtb` |
| `Missing vendor firmware: ...` | `$MUYU_INPUTS/vendor/` 缺必需的 4 个固件之一 | 检查阶段 1 表格中的 `novatek_nt36532_o81_fw_csot.bin`、`gen71100_gmu.bin`、`gen71100_sqe.fw`、`gen71100_zap.mbn` |
| `no valid root manifest in macos_root` | 平板 UFS LUN 0 缺少有效的 `macos_root` 分区，或首块 manifest/UUID 不匹配 | 核对阶段 0 的 `macos_root` 前置条件（GPT `Apple APFS` 类型、命名、manifest 与 `board.toml` UUID） |
| `docker info` 失败或容器 OOM | Docker 未启动、未开启 WSL 集成或分配内存小于 16 GB | 启动 Docker Desktop / Colima，调高内存配额；Windows 确认 WSL 集成已开启 |
| `WindowServer` 反复崩溃 / `AMFI: Denying core dump` | 注入种子时漏了 `--publish-marker NativeAdrenoMetalV2.publish`，或 GPU 未成功发布 | 重新运行 `stage-metal-seed.py` 并确认包含 `--publish-marker`；核对信任缓存与种子匹配 |
| `fastboot devices` 看不到设备或报 `no permissions` | USB 线仅充电、未进入 Bootloader、Linux 缺 `udev` 规则、Windows 缺驱动或误在 WSL2 跑 `fastboot` | 换数据线并确认进入 Bootloader；Linux 配置 `udev` 规则；Windows 用原生 `fastboot.exe` 并装 Android Bootloader Interface / WinUSB 驱动 |
| `kern.bootargs` 缺少后面的参数 | 触发了 895 字节 `CommandLine` 拆分 | 正常现象，改用 `sysctl -n kern.piano_bootargs` 查看完整合并参数 |
| 8 GB 机型进桌面卡顿或重启 | 默认 3 GiB 易失盘 + 2.5 GiB 压缩池预算过紧 | 按阶段 4 的 8 GB 覆写参数收紧 `data-volatile-mib`、`data-volatile-reserve-mib`、`vm_compression_limit` 并先关 `piano-video` |
| `HFI P6` 失败、传感失读、异常升温或总线错误 | 硬件交互或温控/总线异常 | **立即停止并退回原系统**，不要循环重试，也不要加热测试停机 |

更多构建与参数细节见 [BUILDING.md](BUILDING.md) 与 [boot-args.md](boot-args.md)。

### 3. 从旧 `/Library/GPUBundles` 布局升级到方案 A（`/System/Library/Extensions`）

持久化 `macos_data` 卷若遗留旧版 `/Library/GPUBundles/NativeAdrenoMetalV2.bundle`，会抢先遮蔽方案 A 在 `/System/Library/Extensions/` 挂载的新 bundle（导致 `WebKit.GPU` 被沙盒拒绝 `file-map-executable` 或仍加载旧驱动）。升级至方案 A 镜像并确认 `/System/Library/Extensions/NativeAdrenoMetalV2.bundle` 已就绪后，运行：

```sh
sudo sh tools/migrations/retire-legacy-gpubundles.sh --data-root / --sys-root /
```

脚本具备幂等与安全保护：仅当 `/System/Library/Extensions/NativeAdrenoMetalV2.bundle` 存在时才执行，拒绝符号链接，并将旧 bundle 与 `.publish` 可逆移至 `/Library/GPUBundles/.legacy-gpubundles-<UTC>/` 同时输出日志；无旧副本时直接返回 `OK`。
