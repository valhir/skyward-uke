<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Project Overlay 只读项目映像方案与迁移设计

> **状态声明**：本文档与配套主机工具 [project_overlay.py](../../tools/project_overlay.py)、单测 [test_project_overlay.py](../../tests/tools/test_project_overlay.py) 属于**全离线设计与主机侧原型，原型未上机验证**。本阶段不修改 [apfs_macos.py](../../image/apfs_macos.py)、现有 `115g` seed 默认路径、内核补丁或启动脚本，不升级 `porting.toml` 验证等级。

## 1. 问题背景：为何必须解除 `SHNGSEED2` 锁死

当前 `muyu` 的 `NativeAdrenoMetalV2.bundle` 与 `NativeAdrenoMetalV2.publish` 仍由 [stage-metal-seed.py](../../tools/stage-metal-seed.py) 直接写入 `scratch-data.img`（APFS Data 种子盘）。当持久卷 `macos_data`（`data-persist=2`）启用时，[SeedDisk.h](../../drivers/common/ramblock/SeedDisk.h#L74-L97) 对逻辑容量大于 `2 GiB` 的 Data seed 计算 `SHNGSEED2` 指纹（`seedIdentity`）。每次升级图形插件（例如 `PR #84` / `0008`）或用户态工具只要改写 `scratch-data.img`，`seedIdentity` 就会变化，导致已有持久化 `macos_data` 拒绝匹配并回退易失模式（或被迫清盘 `data-store-replace=1`）。

本方案的目标是复用本仓已经引入的内核 `project-image=1` 机制与只读项目映像协议，将 `NativeAdrenoMetalV2.bundle`（及未来用户态服务与工具）迁出 Data seed，使 `BOOT.BIN` 内携带 `data_seed + project_image + trustcache`，日常升级**只刷 `macos_esp`**，保持 `SHNGSEED2` `seedIdentity` 不变，完整保留现有 `macos_data`。

---

## 2. 只读审计结论

### 2.1 内核补丁与挂载契约（已启用）

本仓 [series](../../kernel/patches/xnu-12377.121.6/series#L100) **已启用**补丁：

- 补丁文件：[exec-mount-the-boot-bundle-s-project-image-over-its-own-dire.patch](../../kernel/patches/xnu-12377.121.6/local/exec-mount-the-boot-bundle-s-project-image-over-its-own-dire.patch)
- 分类登记：[CLASSIFICATION.toml](../../kernel/patches/xnu-12377.121.6/CLASSIFICATION.toml#L566-L570)（`generic_k27`）

补丁精确契约如下：

| 项目 | 源码依据 | 行为 |
| --- | --- | --- |
| 开关 boot-arg | 补丁第 `115` 行 | 仅当 `project-image=1` 时激活；缺省不执行 |
| 卷 UUID | 补丁第 `39` 行 | `NATIVE_PROJECT_VOLUME_UUID = "5E1D2B7C-93A4-4F06-8C2E-6B0F4D9A71C3"`，经 `native_verified_block_volume_device()` 定位 |
| APFS 内部挂载点 | 补丁第 `40`、`112-136` 行 | `/System/Volumes/Data/private/var/db/project-image`（`MNT_RDONLY \| MNT_DONTBROWSE`，anonymous owner `99`） |
| 挂载清单文件 | 补丁第 `41`、`145-156` 行 | `/.project-mounts`，最多读取 `4095` 字节（`NATIVE_PROJECT_LIST_BYTES = 4096`，`resid == 0` 返回 `EFBIG`，避免半套挂载） |
| 单行路径校验 | 补丁第 `65-69` 行 | `1..200` 字节；禁止前导 `/`、尾随 `/`、`..`、`//` |
| `System/...` 视图 | 补丁第 `70-77` 行 | 叠在 `/<relative>` 上，flags 为 `MNT_RDONLY \| MNT_UNION`（联合只读视图，保留系统密封条目） |
| 非 `System/` 视图 | 补丁第 `73-86` 行 | 先在 Data 卷补建父目录与目标目录，再以 `MNT_RDONLY` 做**整目录替换 `bindfs`**，隐藏旧版 Data 卷中残留副本 |
| 执行时机与容错 | 补丁第 `37-38`、`182-194` 行 | 在 `native_gpu_addon_prepare()` 之后、`launchd` 启动前运行；失败**不 panic**，仅记录 `native_project_stage`（`0..5`）、`native_project_status`、`native_project_views`、`native_project_refused` 并打印 `project image: ...` |

> **关键约束**：非 `System/` 的 `bindfs` 替换视图会把整个目标目录设为只读（拒绝创建文件），因此绝不能将 `usr/local/bin`、`Applications`、`Library/LaunchDaemons`、`Library/LaunchAgents`、`Library/Displays`、`private/etc`、`private/var` 等共用可写目录列入 `/.project-mounts`。

### 2.2 块驱动与 `SHNGSEED2` 解耦审计

| 模块 | 文件与行号 | 审计结论 |
| --- | --- | --- |
| 引导加载器 | [DarwinBoot.c](../../boot/darwin/DarwinBoot/DarwinBoot.c#L311-L319) | 仅将 `PackedRAMDisk` 的 `(phys, len)` 整体传入 ADT，不感知内部包含多少段 `DBRDISK1` |
| 分段解析 | [ProjectDisk.h](../../drivers/common/ramblock/ProjectDisk.h#L10-L22) | `ramPackedSpan()` 计算首段 `DBRDISK1` 字节长度 `span`，支持其后紧接第二段 `DBRDISK1` |
| 只读项目盘 | [NativeRamBlock.cpp](../../drivers/common/ramblock/NativeRamBlock.cpp#L1012-L1081) | `NativeProjectDisk` 直接从启动内存按需读取只读块设备（512 B 扇区），无额外全量拷贝 |
| 提前发布 | [NativeRamBlock.cpp](../../drivers/common/ramblock/NativeRamBlock.cpp#L1097) | `publishProject()` 在等待 `NativeUfs` 持久 store 就绪**之前**注册，不依赖 Data 持久卷 |
| `seedIdentity` 范围 | [NativeRamBlock.cpp](../../drivers/common/ramblock/NativeRamBlock.cpp#L1137-L1188) | 先执行 `bytes = span` 剥离 `projectImage`，仅对首段 Data seed 计算 `SHNGSEED2`；增删或更新 `projectImage` **不会改变 `seedIdentity`** |
| `SHNGSEED2` 定义 | [SeedDisk.h](../../drivers/common/ramblock/SeedDisk.h#L74-L97) | 逻辑容量 `<= 2 GiB` 计算全量 SHA-256；`> 2 GiB` 计算 `"SHNGSEED2" \|\| le64(bytes) \|\| (le64(idx) \|\| page[4096])*` |

### 2.3 本仓库构建链与 `trustcache` 耦合现状

| 组件 | 文件与行号 | 现状与缺口 |
| --- | --- | --- |
| APFS 打包辅助 | [apfs_macos.py](../../image/apfs_macos.py#L445-L449)、[L504-L509](../../image/apfs_macos.py#L504-L509)、[L540-L544](../../image/apfs_macos.py#L540-L544) | **已有** `stage_project()` 与 `_verify_project_root()`；第 `51`、`59-65`、`607-624` 行的 `Library/Apple` 评估辅助默认关闭，不改 `seedIdentity` |
| 卷组装 | [build_volumes.py](../../image/build_volumes.py#L31-L33)、[L47-L74](../../image/build_volumes.py#L47-L74)、[L180-L206](../../image/build_volumes.py#L180-L206)、[L259-L260](../../image/build_volumes.py#L259-L260) | **已有** `Project` 卷 UUID、`project_mounts()`（限 `4000` B）与 Linux/macOS 打包路径 |
| `DBRDISK1` 打包 | [packed_ramdisk.py](../../image/packed_ramdisk.py#L8-L10)、[L38-L54](../../image/packed_ramdisk.py#L38-L54)、[L75-L85](../../image/packed_ramdisk.py#L75-L85) | **已有** `split()`、`seed_identity()`；单镜像 `MAX_INPUT = 256 MiB`、`PAGE = 4096`、`MAX_EXTENTS = 65536` |
| 卷构建调度 | [volumes.py](../../tools/build-support/volumes.py#L66-L70)、[L257-L263](../../tools/build-support/volumes.py#L257-L263) | **已有** 按 `settings.get('project_mounts')` 产出 `project.img` + `scratch-project.img` |
| 信任门禁 | [trust_gate.py](../../image/trust_gate.py#L66-L73)、[L156-L254](../../image/trust_gate.py#L156-L254)、[L257-L299](../../image/trust_gate.py#L257-L299)、[L302-L315](../../image/trust_gate.py#L302-L315)、[L342-L373](../../image/trust_gate.py#L342-L373) | **已有** `--project-image` 扫描、`parts[2] == seed + project` 校验、v2 trustcache 构建；**残留**：第 `309` 行 `uuid.uuid5` 命名空间仍为 `'onepluspad-2pro-macos:'`（参见 [PRODUCTIZATION-PLAN.md](PRODUCTIZATION-PLAN.md#L123)） |
| 现行 Metal 写入器 | [stage-metal-seed.py](../../tools/stage-metal-seed.py#L21)、[L53](../../tools/stage-metal-seed.py#L53)、[L133-L200](../../tools/stage-metal-seed.py#L133-L200) | **锁死根因**：直接解包并改写 `scratch-data.img` 内的 `Library/GPUBundles`，必定改变 `SHNGSEED2`；且第 `53` 行命名空间为 `'xiaomipad7pro-macos-metal:'` |
| Boot 打包入口 | [boot-build-kc.py](../../tools/boot/boot-build-kc.py#L186-L209)、[build](../../tools/build#L514-L581)、[L653-L717](../../tools/build#L653-L717) | **接线缺口**：尚未接受 `--project-image`、尚未拼接 `fields[2] += project_image`、尚未自动附加 `project-image=1`、尚未调用 `trust_gate.gate()`；非 ESP `boot.img` 仍受 `240 MiB` 上限约束 |
| NativeMetal V2 标志 | [0001-feat-a735-port-Adreno-735-0x43030b00-FD735-support-o.patch](../../userland/native-metal-v2/patches/0001-feat-a735-port-Adreno-735-0x43030b00-FD735-support-o.patch#L533-L544) | `nm_check_publish_marker()` 取 `.bundle` 同父目录检查 `NativeAdrenoMetalV2.publish`（回退 `NativeAdrenoMetal.publish`），**不硬编码** `Library/GPUBundles` |
| NativeMetal V2 缓存 | [0007-feat-muyu-harden-sandbox-shader-cache-fallback-trim-.patch](../../userland/native-metal-v2/patches/0007-feat-muyu-harden-sandbox-shader-cache-fallback-trim-.patch#L645-L666) | `kSysMslDir = "/Library/GPUBundles/NativeAdrenoMetal.cache/msl-v2"` 仅在 `nm_v2_msl_legacy_cache_dirs()` 中以 `R_OK \| X_OK` 作只读旧缓存回退，但只读化 `Library/GPUBundles` 前仍需确认无其他写入方 |

### 2.4 对照上游 `erhai` (`onepluspad-2pro-macos`) 的 `PROJECT_MOUNTS` 机制

只读审查参考仓 `onepluspad-2pro-macos` 中的相关实现（以仓库内相对路径标注，不写入本机路径）：

| 机制 | `erhai` 参考实现位置 | `muyu` 对照与差异 |
| --- | --- | --- |
| `PROJECT_MOUNTS` 列表 | `tools/build-support/desktop.py:26-37` | 含 `Library/Application Support/onepluspad-2pro-macos`、4 个 `Library/Firmware/*`、`System/Library/Extensions`、`System/Library/Launch{Agents,Daemons}`、`System/Library/Video/Plug-Ins`、`opt/erhai`；Metal 插件放在 `System/Library/Extensions` |
| `RELOCATED` 与软链脚本 | `tools/build-support/desktop.py:40-93`、`image/project-links.sh:1-58` | 共享目录（`usr/local/bin/`、`Applications/`、`Library/Displays/` 等）留在 Data 保持可写，文件重定位进 `/opt/erhai` 或 `System/Library/Launch*`，并在开机同步软链与 `disabled-jobs`；`muyu` 对应应使用 `/opt/muyu` 与 `org.muyu.project-links`，且**不引入** `erhai-persist.sh`（参见 [wifi-services/README.md](../userland/wifi-services/README.md#L69-L77)，`muyu` 已有 `piano-rtc=1` 与 `macos_nvram`） |
| 全量 APFS `trustcache` | `tools/build-support/desktop.py:247-343` | 对最终 `root` + `data_seed` + `project_image` APFS 字节运行 `trust_gate.scan()` 与 `make_trust()`，输出 `graphics.trustcache` |
| Bundle 拼接与门禁 | `tools/boot/boot-build-kc.py:203-204,215-216,227-228,262-266,283-288`、`tools/build:1220-1232,1719,1766-1767,1870-1880,1917-1918` | 要求 `--project-image` 必须配合 `--data-seed`，自动追加 `project-image=1`，执行 `fields[2] += project_image` 并校验 `<= 256 MiB`，打包后立即调用 `trust_gate.gate()` 终验 |
| 签名页粒度 | `muyu` 当前保持 `4096`（见 [build-native-metal-v2.py](../../tools/build-native-metal-v2.py#L323-L328) 与 [MIXED-PAGES-AUDIT.md](../archive/MIXED-PAGES-AUDIT.md)） | SM8635 已实测 `MuyuTGran16=1`，但策略为先冲 120 fps、后迁 16 KiB（Stage M0→M5）；因此原型必须同时支持 `--pagesize 4096\|16384` 并默认/严检错配 |

---

## 3. 主机原型设计（`tools/project_overlay.py`）

[project_overlay.py](../../tools/project_overlay.py) 是仅依赖 Python 标准库的离线原型，不在默认情况下调用 `sudo`、`hdiutil attach`、`mount_apfs` 或 `codesign`，保证无特权主机可完整复现测试：

### 3.1 关键能力

1. **Manifest 收集与约束校验（JSON / TOML）**：
   - 收集 `entries`（普通文件 `source` 或 `symlink`、`mode`、`uid`、`gid`）、`mounts`、`required_markers`（例如 `Library/GPUBundles/NativeAdrenoMetalV2.publish`）。
   - fail-closed 拒绝：路径穿越 `..`、前导/尾随 `/`、`//`、`.` 段、控制字符/反斜杠、相对符号链接逃逸卷根、宿主源路径为符号链接、重复目标路径、文件/目录前缀冲突、重复或嵌套挂载点、空挂载点、越出挂载点的文件、与可写共用目录重叠、缺失或非普通文件的 `required_markers`、`> 200` B 单行挂载路径或 `> 4000` B `.project-mounts`。
2. **Mach-O / Fat Mach-O 解析与签名完整性校验**：
   - 覆盖 32/64 位大小端 thin Mach-O 与 fat Mach-O（含 Java class `0xCAFEBABE` 区分与 fat 切片越界/重叠检查）。
   - 严格解析 `LC_CODE_SIGNATURE` → `CS_SuperBlob`（`0xFADE0CC0`）→ `CS_CodeDirectory`（`0xFADE0C02`）：校验 `version >= 0x20000`、`hashType` 与 `hashSize` 匹配、`codeLimit <= sig_off`、标识符与哈希槽越界、`nCodeSlots` 与 `codeLimit` / `pagesize` 对齐，并按 XNU 优先级 `sha384(4) > sha256(2) > sha256-trunc(3) > sha1(1)` 读取前 20 字节 CDHash。
   - 沿用 [trust_gate.py](../../image/trust_gate.py#L279-L299) 的窄排除名单（`MH_GPU_EXECUTE` GPU 着色器与已有签名 ARM64 切片时的未选中 x86 FAT 切片），其余任一未签名 Mach-O 切片直接 fail-closed 报错。
   - 提供可插拔 `SignerCallback` 与 `make_subprocess_signer()` 外部签名桩接口（仅在临时副本上执行，不修改原始输入文件；默认不启用）。
3. **页粒度强校验（`--pagesize 4096|16384`）**：
   - `CodeDirectory.pageSize`（移位值 `12` = 4096，`14` = 16384）必须与目标 `--pagesize` 严格一致；CLI 与 manifest 声明不一致或传入非法值（如 `8192`）立即失败退出。
4. **全量 Mach-O `trustcache` 覆盖校验与 v2 构造**：
   - 解析格式与 [trust_gate.py](../../image/trust_gate.py#L257-L276) 完全兼容，可叠加 `--base-trustcache` 并使用 `xiaomipad7pro-macos-project-overlay:` 命名空间生成确定性 v2 模块。
   - 构建期与 `--verify` 均强制校验全部可签名切片的 `(cdhash, hash_type)` 100% 覆盖；漏登记任一切片即 fail-closed。
5. **确定性封装与校验模式**：
   - `--dry-run`：完成全部校验并输出包含 `archive_sha256`、`manifest_sha256`、`trustcache_sha256` 的 JSON 摘要，不写任何文件（且禁止与 `--out-*` 同时指定）。
   - `--verify`：复核归档内 `.project-mounts`、每项内容/权限/属主/符号链接、零未登记额外成员、全部 `required_markers`、`manifest_sha256`、`archive_sha256`、归档内 Mach-O 页粒度与可选 `--trustcache` 覆盖率。
   - 默认后端为纯 Python 确定性 USTAR 归档（`mtime=0`、`root:wheel`、字节序排序，前缀含 `.project-mounts`）；`--probe-tools` 只读探测宿主 `hdiutil`/`newfs_apfs`/`mount_apfs`/`fsck_apfs`/`codesign`/`mkapfs`/`apfsck`。

### 3.2 真实 APFS/HFS+ 只读映像对接前置条件

指定 `--backend apfs` 时原型会明确报错并拒绝在无特权路径伪造镜像。对接真实可启动镜像须完成：

1. 在 macOS 宿主经 [apfs_macos.py](../../image/apfs_macos.py#L540-L544) `stage_project()`（需 `sudo` 与 `newfs_apfs`/`mount_apfs`/`fsck_apfs`）或在 Linux 宿主经 [build_volumes.py](../../image/build_volumes.py#L180-L206) `project()`（`mkapfs`/`apfsck`）生成卷 UUID 为 `5E1D2B7C-93A4-4F06-8C2E-6B0F4D9A71C3`、根目录含 `/.project-mounts` 的只读 APFS 镜像。
2. 经 [packed_ramdisk.py](../../image/packed_ramdisk.py#L121-L170) `pack()` 压缩为 `DBRDISK1` 格式的 `scratch-project.img`。
3. 对最终 `root.img + data_seed + scratch-project.img` 执行 [trust_gate.py](../../image/trust_gate.py#L156-L366) 全卷扫描与终验，确认 `parts[2] == seed + project`（合并总长 `<= 256 MiB`）且 `parts[3]` 覆盖全部切片。
4. 通过内核 `project-image=1` 与 `NativeRamBlock` `NativeProjectDisk` 完成上机验证。

---

## 4. 平滑迁移步骤（解除 `SHNGSEED2` 锁死）

> **前提**：每一步须经独立 PR 与主机/纯 RAM 验证后方可推进；**在全部验收完成前，严禁改动现有持久化 `macos_data` 或执行 `data-store-replace=1`**。

### Step 0：冻结现有 Data seed 基线
1. 记录当前线上持久化 `macos_data` 匹配的 `scratch-data` 文件摘要及其 `SHNGSEED2` `seedIdentity`（使用 `packed_ramdisk.inspect()`）。
2. 在 `macos_esp` 保留已确认可启动的 `BOOT.PREV.BIN` 作为硬回滚点。
3. 保持 [apfs_macos.py](../../image/apfs_macos.py) 与现有 `115g` seed 默认路径不变。

### Step 1：补齐构建链 `--project-image` 接线（独立后续 PR）
1. 在 [boot-build-kc.py](../../tools/boot/boot-build-kc.py) 中对齐上游设计：新增 `--project-image`、`--root-image`、`--trust-inventory` 参数；要求 `--project-image` 搭配 `--data-seed`；自动追加 `project-image=1`；执行 `fields[2] += project_image` 并强制总长 `<= 256 MiB`；打包后调用 `trust_gate.gate()`。
2. 在 [build](../../tools/build) 中透传 `--project-image`，并新增 `muyu` 专用 recipe 生成逻辑（类似 `desktop.py`，使用 `/opt/muyu`、`xiaomipad7pro-macos` 命名空间，不搬用 `erhai-persist.sh`）。
3. 统一 [trust_gate.py](../../image/trust_gate.py#L309) 与 [stage-metal-seed.py](../../tools/stage-metal-seed.py#L53) 的命名空间字符串为 `xiaomipad7pro-macos:`（新旧 `BOOT.BIN` 各自内嵌对应 `trustcache`，不影响 `seedIdentity`）。

### Step 2：迁出 `NativeAdrenoMetalV2.bundle` 与 `.publish` 标志
首先选定目标挂载策略（须先以**纯 RAM 临时启动**确认）：

| 选项 | 目标路径与挂载模式 | 优点 | 待核实风险 |
| --- | --- | --- | --- |
| 选型 A（对标 `erhai`） | `System/Library/Extensions`（`MNT_RDONLY \| MNT_UNION`） | 保持 `/Library/GPUBundles` 可写，与上游布局一致；不触发任何潜在写入 `EROFS` | 须实机验证 WindowServer / `MuyuGpu` 是否从 `/System/Library/Extensions` 发现 `NativeAdrenoMetalV2.bundle`，并核实与旧 Data 卷 `Library/GPUBundles` 副本的加载优先级 |
| 选型 B（兼容现状） | `Library/GPUBundles`（`MNT_RDONLY` 整目录替换 `bindfs`） | 路径与现行 [stage-metal-seed.py](../../tools/stage-metal-seed.py#L21) 完全一致；天然遮蔽旧 `macos_data` 中的旧副本 | 须确认没有任何系统组件或运行时路径尝试写入 `/Library/GPUBundles/`（目前已核实 `0007` 的 `kSysMslDir` 仅为只读回退） |

无论选 A 或 B，打包清单必须把 `NativeAdrenoMetalV2.publish` 列入 `required_markers`（与 `.bundle` 同父目录），通过 [project_overlay.py](../../tools/project_overlay.py) 与 `trust_gate.py` 双重校验，并在纯 RAM 启动日志确认 `project image: ..., stage 5, ..., 0 refused, status 0`。

### Step 3：迁出未来用户态服务与工具
1. **Wi-Fi 服务**：注意 [userland/wifi-services/README.md](../userland/wifi-services/README.md#L4) 明确当前仍为离线草案且 CoreWLAN 后端未实现。后续实机具备条件并定型后，可将可执行文件放入 `opt/muyu/libexec/`、plist 放入 `System/Library/LaunchDaemons/`（`MNT_UNION`）；凭据 Profile `/private/var/db/piano-wifi/profile` **必须继续留在可写 Data 卷**，绝不打入项目映像。
2. **命令行与诊断工具**：`userland/gop-shot`、`userland/frametrace-analyze` 等放入 `opt/muyu/bin/`，由开机软链脚本（对标 `image/project-links.sh`）在 `/usr/local/bin/` 维护只读指向 `/opt/muyu/bin/...` 的符号链接，并清理失效悬空链。

### Step 4：无损升级 `PR #84` / `0008` 与日常迭代
1. 固定 Step 0 的 `scratch-data` seed 不变。
2. 仅重新构建新的 `scratch-project.img`、对应 v2 `trustcache` 与 `EFI/DARWIN/BOOT.BIN`。
3. 遵循原子更新顺序（参见 [PRODUCTIZATION-PLAN.md](PRODUCTIZATION-PLAN.md#L109)）：写入 `BOOT.NEW.BIN` → `fsync` → 保留旧版为 `BOOT.PREV.BIN` → 原子重命名为 `BOOT.BIN`。
4. **验证结果**：`SHNGSEED2` `seedIdentity` 保持完全一致，现有持久化 `macos_data` 正常恢复（不回退易失），新版本 Metal bundle 与工具立即生效。

### Step 5：清理旧 `macos_data` 残留副本（可选）
- 若采用选型 B（`Library/GPUBundles` `bindfs` 替换），旧副本已被挂载遮蔽，无需急于删除，便于快速回退。
- 若采用选型 A（`System/Library/Extensions` `MNT_UNION`），在确认新路径稳定且 `BOOT.PREV.BIN` 不再依赖旧副本后，方可另行规划清理旧 `Library/GPUBundles/NativeAdrenoMetalV2.bundle`。

---

## 5. 回滚策略

1. **ESP 双槽原子回滚**：每次更新 `BOOT.BIN` 前保留 `BOOT.PREV.BIN`（内含上一版配套的 `KC + ADT + data_seed + project_image + trustcache`）；新镜像失败时经引导菜单切回 `BOOT.PREV.BIN`。
2. **参数级回滚**：因 `data_seed` 字节始终未动，去除 `project-image=1` 即可退回“仅挂载原 `macos_data`（及其原内容）”的行为。
3. **禁止破坏性回退**：迁移验证阶段严禁向默认启动参数加入 `data-store-replace=1`，避免抹除已有持久化数据。

---

## 6. 风险矩阵与待实机验证项

| 风险 / 待验证项 | 影响 | 缓解与验证要求 |
| --- | --- | --- |
| `seed + project` 超出 `256 MiB` 上限 | 构建/启动拒绝 | 维持 `Library/Apple` 默认软链；仅将项目自有组件放入 `project_image`；非 ESP 纯 RAM `boot.img` 同时受 `240 MiB` 上限限制 |
| 启动内存常驻开销 | 占用 12 GB 内存预算 | `NativeProjectDisk` 直接读启动内存无拷贝，但 `scratch-project.img` 仍驻留内存；上线前实测 `NativeRamBlock: project image:` 日志与可用内存 |
| `/Library/GPUBundles` 只读化触发 `EROFS` | 缓存/插件异常 | 实机验证前对比选型 A 与 B；核查所有读写 `/Library/GPUBundles` 的代码路径 |
| WindowServer 从 `/System/Library/Extensions` 发现 Metal bundle | 图形加载失败 | 纯 RAM 单变量验证 `MuyuGpu` + `MetalPluginName` 发现链路及 `nm_check_publish_marker()` |
| `bindfs` 目录下的 `AMFI` / `cs_native4k` / `Sandbox` 行为 | 插件拒绝加载 | 实机检查 `trustcache` 命中与 `AMFI` 日志，确认 `bindfs` vnode 不干扰签名校验 |
| 16 KiB `TGran16` 切换（Stage M0→M5） | 签名页粒度错配导致加载失败 | 切换内核页模式时须将 `project_overlay.py` 与 `build-native-metal-v2.py` 同步切至 `--pagesize 16384` 重签并重算 `trustcache` |
| `native_project_stage` 异常诊断 | 静默回退至旧 Data 副本 | 内核不 panic，上线前须确认串口/日志采集 `project image: ..., stage 5, ..., 0 refused, status 0` 并接入未来 `boot-healthy` 健康检查 |
| 主机原型未接真实 APFS 与 `DBRDISK1` | 本阶段仅为离线设计验证 | **原型未上机验证**；后续须经真实 `stage_project()` / `trust_gate.gate()` 与纯 RAM 上机验收 |

---

## 7. 合成单元测试执行记录

```sh
python3 -B -m unittest -v tests/tools/test_project_overlay.py
```

测试覆盖合法 thin/fat Mach-O（含 GPU ISA 着色器与未选中 x86 FAT 切片排除、超 100 字节 USTAR 长路径与 `image/trust_gate.py:trusted()` 交叉解析）、漏登记 Mach-O 拒绝（构建期与 `--verify`）、缺少或软链化 `.publish` marker 拒绝、`4096`/`16384` 页粒度错配与非法页粒度拒绝、路径穿越 `..` 与符号链接逃逸拒绝、重复目标与前缀冲突拒绝、共享目录/嵌套/越界挂载拒绝、未签名与畸形 Mach-O/SuperBlob/Fat 表拒绝、确定性摘要字节一致、额外未登记归档成员与清单篡改检测、`signer` 回调桩、`--dry-run`、`--backend apfs` 前置提示及 `--probe-tools`。全部为纯合成主机测试，不构成实机证据。
