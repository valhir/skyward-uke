<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 下一轮 12 GB 集成候选构建与校验清单（NEXT-BUILD-CHECKLIST）

> **状态声明**：本文基于 **2026-12-20** 对本机环境与工作区的只读探查生成。**未执行真实构建、未启动容器守护进程、未执行任何 `adb`/`fastboot`/`ssh` 或设备刷写操作。** 文中命令均为待执行模板；未完成实机验证的功能一律不得表述为“已实机通过”。

---

## 1. 本机构建环境就绪矩阵

### 1.1 主机工具链与容器运行时

| 组件 | 路径 / 探测结果 | 版本 / 状态 | 结论与备注 |
| --- | --- | --- | --- |
| `docker` | `/opt/homebrew/bin/docker` | `29.7.2` | CLI 已安装；daemon **离线**（`~/.colima/muyu-build/docker.sock` 不存在） |
| `colima` | `/opt/homebrew/bin/colima` | `0.10.3` | profile `muyu-build`（aarch64 / 12 CPU / 20 GiB RAM / 60 GiB Disk / docker）**Stopped**；另有 `ohos-kbuild`（Stopped） |
| `podman` | 未安装 | — | 不需要（项目使用 Colima + Docker） |
| Docker 构建镜像 | `gunyahvm-macos-kit-build:97028a05676ac1f6` | **未核查** | 因 `muyu-build` 未启动，本次未查询 `docker images`；启动前不可假设缓存已就绪 |
| Apple `clang` | `/usr/bin/clang` | `21.0.0` (`arm64-apple-darwin25.6.0`) | 可用 |
| Homebrew LLVM | `/opt/homebrew/opt/llvm/bin/{clang,llvm-objcopy}` | 已存在 | `llvm-objcopy` 就位（`tools/build-native-metal-v2.py` 必需）；`PATH` 中未见 `llvm-config` |
| Xcode / macOS SDK | `/Applications/Xcode.app/Contents/Developer` | `MacOSX.sdk` `26.5` | 可用 |
| `python3` | `/opt/homebrew/bin/python3` | `3.15.2` | 可用；但默认环境与 `~/muyu-inputs/.venv` **均缺少 `mako` / `yaml` / `packaging`**（`tools/build` 构建 `native-metal-v2` 时会自动建 `output/.venv` 并安装，或离线预装） |
| `rustc` / `cargo` | `/opt/homebrew/opt/rustup/bin/{rustc,cargo}` | `1.98.0` (`stable-aarch64-apple-darwin`) | 已装 `rust-src` 与 `aarch64-apple-darwin` 等 target；NativeMetal V2 通过 `RUSTC_BOOTSTRAP=1 cargo -Z build-std=std,panic_unwind --target arm64e-apple-darwin` 构建 |
| `cmake` / `ninja` / `meson` | `/opt/homebrew/bin/` | `4.4.3` / `1.13.2` / `1.12.1` | 可用 |
| GNU `bison` | `/opt/homebrew/opt/bison/bin/bison` | `3.8.2` | 可用（系统 `/usr/bin/bison` 为 `2.3`，`build-native-metal-v2.py` 显式优先 Homebrew 路径） |
| `dtc` / `fdtget` | `/opt/homebrew/bin/` | `DTC 1.8.1` | 可用 |
| `mkfs.fat` / `mkfs.vfat` | 未安装 | — | `/opt/homebrew/opt/dosfstools/sbin/mkfs.fat` 缺失；**不阻塞 ESP 打包**，因 [tools/esp-image](../tools/esp-image) 实际使用 `mtools`（`mformat`/`mmd`/`mcopy`） |
| `mtools` / `mcopy` | `/opt/homebrew/bin/` | 已安装 | 可用（已只读验证 `mdir`/`mcopy`） |
| `git` | `/usr/bin/git` | `2.50.1` (Apple Git-155) | 可用 |
| 磁盘余量 | `~`（`/System/Volumes/Data`） | `95 GiB` 可用（已用 90%） | 偏紧；启动新输出目录前避免再复制多份 13 GiB DMG 或多份 1 GiB ESP 镜像 |

### 1.2 外部输入与源码树核查

| 输入项 | 路径 | 核查结果 |
| --- | --- | --- |
| `MacOSX26.5.sdk` | `~/muyu-inputs/MacOSX26.5.sdk` | 就位；`SDKSettings.json` SHA-256 `f8d005f09381389167f9e0aeaa169bc9e7dff162ef22ca2fd8e98df7ff1acafe` **匹配** [kernel-build.lock.toml](../pins/kernel-build.lock.toml)；`PrivateFrameworks/IOGPU.framework/IOGPU.tbd` 存在（软链） |
| `iPhoneOS26.5.sdk` | `~/muyu-inputs/iPhoneOS26.5.sdk` | 就位；`SDKSettings.json` SHA-256 `6d01ffc01efe09ccb1bbaf5e90a96a34b07bfe049ee77e7352303984193f83f0` **匹配** [kernel-build.lock.toml](../pins/kernel-build.lock.toml) |
| KDK / CLTools | `~/muyu-inputs/` | `Kernel_Debug_Kit_26.5.2_build_25F84.dmg`（`1.1 GiB`）、`CLTools-052-59890.pkg`（`539 MiB`）就位 |
| Apple 固件/镜像成员 | `~/muyu-inputs/apple/{26A434,26C5035r}/` | `26A434/kernelcache.release.vma2`（22M）、`26C5035r/kernelcache.release.mac17j`（31M）、`141-22106-021.dmg`（52M）、`141-22145-021.dmg`（2.7G）、`141-22233-021.dmg`（13G）及对应 `.aea`/`.trustcache`/`.sha256` 均就位 |
| Vendor 固件 | `~/muyu-inputs/vendor/` | `novatek_nt36532_o81_fw_csot.bin`（240K）、`gen71100_gmu.bin`（79K）、`gen71100_sqe.fw`（66K）、`gen71100_zap.mbn`（12K）、`vpu30_2v.mbn`（2.2M）、`aw882xx_acf.bin`（5.2K）全部就位 |
| `xnu` 源码树 | `~/muyu-inputs/git/xnu` | detached `HEAD` = `ac9718f`（匹配 [kernel.lock.toml](../pins/kernel.lock.toml) `ac9718fb...`） |
| `mesa-nativemetal` | `~/muyu-inputs/git/mesa-nativemetal` | detached `HEAD` = `85fda3b`（匹配 [native-metal-v2.lock.toml](../pins/native-metal-v2.lock.toml) `85fda3b3...`；仅未跟踪 `.DS_Store`） |
| `NativeMetal` | `~/muyu-inputs/git/NativeMetal` | 分支 `main` = `aaaa1f9`；已核实锁文件所需提交 `9ab2d5afa41a32601cbdb9a6d870a22409c403e9` 在仓库对象库内存在 |
| `UniXNU` | `~/muyu-inputs/git/UniXNU` | 浅克隆（grafted）`HEAD` = `4765758`（匹配 [firmware.lock.toml](../pins/firmware.lock.toml)）；**不包含提交 `6ee8c56`** |
| `uefi` / `builder` | `~/muyu-inputs/git/{uefi,builder}` | `66421cb`（匹配 [firmware.lock.toml](../pins/firmware.lock.toml)） / `854aac2` |
| 历史卷与种子 | `~/muyu-build/volumes/`、`~/muyu-build/persist-esp-12g/`、`~/muyu-build/native-metal-v2/` | `root.img`（实占 22G / 逻辑 29G）、`systemos.img`（实占 8.3G / 逻辑 16G）、`data.img`（实占 46M / 逻辑 116G）、`scratch-data.img`（41M）、`scratch-data-nmv2-115g.img`（56M）、`apple-gpu-nmv2-115g.trustcache`（441K）、`scratch-data-nmv2-ram.img`（55M）、`apple-gpu-nmv2.trustcache`（441K） |

### 1.3 内存映射与 DTB 关键文件对比（**高危防误用提示**）

| 文件路径 | 大小 | SHA-256 前缀 | `/ddr-regions` | 银行数 / 总容量 / Granted / Reserved | 判定 |
| --- | --- | --- | --- | --- | --- |
| `~/muyu-inputs/muyu-stock-dtb.dtb` | `980729` B | `e4bd2d85658204cd` | **True**（`region0`, `region1`） | `mem_nodes=1` | **8 GB 版**（2026-12-19 16:23 覆盖，**12 GB 构建禁用**） |
| `~/muyu-inputs/muyu-memory.json` | `1221` B | `ab72b29400b8d307` | — | `2` banks / `8.00 GiB` / `17` granted (`7.55 GiB`) / `5` rsv (`223.0 MiB`) | **与 `muyu-memory-8g.json` 完全一致（12 GB 构建禁用）** |
| `~/muyu-logs/20261219T024422Z/inputs/muyu-stock-dtb.dtb` | `467970` B | `754785b2757a5767` | **False**（`0` keys） | `mem_nodes=1` | 无 `/ddr-regions`；与 `persist-esp-12g/boot-inputs/muyu-abl.dtb`、`native-metal-v2/boot-inputs/muyu-abl.dtb` 字节一致 |
| `~/muyu-logs/20261219T024422Z/inputs/muyu-memory.json` | `1321` B | `03d269bd0aca1740` | — | `3` banks / `12.00 GiB` / `17` granted (`11.52 GiB`) / `6` rsv (`224.0 MiB`) | **12 GB 内存映射**（与 8 GB 完全不同） |

---

## 2. 第 2 波（及未来 3-B）构建清单纳入核查

核查范围：[tools/build-support/drivers.py](../tools/build-support/drivers.py)、[tools/build-support/collection.py](../tools/build-support/collection.py)、[tools/build](../tools/build)、[tools/build-native-metal-v2.py](../tools/build-native-metal-v2.py)、[tools/build-muyu-volumes.sh](../tools/build-muyu-volumes.sh)、[pins/native-metal-v2.lock.toml](../pins/native-metal-v2.lock.toml)。

| 文件 / 目录 | 构建纳入状态 | 精确证据与遗漏/风险说明 |
| --- | --- | --- |
| [drivers/soc/frametrace/FrameTrace.h](../drivers/soc/frametrace/FrameTrace.h) | ✅ 已纳入 | `drivers.py:39` `stage_common_headers()` 拷贝至 `INCLUDE/FrameTrace.h`；`tools/build:415` `mvp_drivers_version()` 哈希整个 `drivers/soc/frametrace` |
| [drivers/soc/gpu/MuyuGpuFrameTrace.h](../drivers/soc/gpu/MuyuGpuFrameTrace.h) | ✅ 间接纳入 | 由 `MuyuGpu.cpp:18`、`GpuPowerProbe.cpp:76` 以 `"../MuyuGpuFrameTrace.h"`，`NativeAdrenoPublish.cpp:33`、`NativeAdrenoSubmit.cpp:6` 以 `"../../MuyuGpuFrameTrace.h"` 引用；`tools/build:416` 哈希整个 `drivers/soc/gpu`。无需加进 `stage_common_headers()`，除非其他目录需要直接 `#include "MuyuGpuFrameTrace.h"` |
| `drivers/soc/gpu/{macos/MuyuGpu.cpp,drivers/Adreno740/*,package/GpuPowerProbe.cpp}` | ✅ 已纳入 | `drivers.py:382-385` 以 `NativeAdreno*.cpp` glob（排除 `NativeAdrenoFirmwareDefaults.cpp`）加 `GpuPowerProbe.cpp` 与 `MuyuGpu.cpp` 编译；`collection.py:20` 链接 `MuyuGpu`。**提示**：未来若在 `Adreno740/` 新增非 `NativeAdreno*.cpp` 命名的 `.cpp`，不会被该 glob 选中 |
| [drivers/soc/display/NativeGopDisplay/NativeGopDisplay.cpp](../drivers/soc/display/NativeGopDisplay/NativeGopDisplay.cpp) | ✅ 已纳入 | `drivers.py:249-250` 编译并包含 `INCLUDE`（含 `FrameTrace.h`）；`collection.py:19` 链接；`tools/build:415` 哈希 `drivers/soc/display` |
| [drivers/soc/display/PianoDpu/](../drivers/soc/display/PianoDpu/)（含 `DpuCursor.h`） | ✅ 已纳入且默认值统一为 `0` | `drivers.py:239` 显式编译 `PianoDpu.cpp`、`DpuFlip.cpp`、`DpuSlices.cpp`；`collection.py:18` 链接。`DpuCursor.h` 为纯头文件，被上述文件 `#include` 时自动纳入编译及缓存哈希（`tools/build:415` `rglob('*')`）；若未来新增 `.cpp` 须手动加入 `drivers.py:239`。`DpuFlip.cpp:1070`、`tools/build:505`、[boards/muyu/board.toml](../boards/muyu/board.toml#L154)（`dpu_hw_cursor = 0`）与 `NativeGopDisplay.cpp:1274`（`hwCursor = 0`）已统一为 `0` |
| [drivers/common/platform/KeyStoreStandIn.cpp](../drivers/common/platform/KeyStoreStandIn.cpp) | ⚠️ **源码已纳入，但 `XNU_TARGET_OS_OSX` 实为隐式传入** | `drivers.py:198` 编入 `ARMPlatformStandIn`、`collection.py:18` 链接、`tools/build:415` 哈希 `drivers/common`。**关键发现**：虽然 `platform_standin()` 未显式传 `defines`，但 `_compile_objects()` 复用 `IOPlatformExpert.cpo.json` 参数；实查 `~/muyu-build/persist-esp-12g/.../IOPlatformExpert.cpo.json`（源头为 `kernel.py:216` `XNU_DEPLOYMENT_TARGET_FLAGS='-miphoneos-version-min=26.0 -DXNU_TARGET_OS_OSX'`），**`-D XNU_TARGET_OS_OSX` 确实会被隐式传入包括 `KeyStoreStandIn.cpp` 在内的所有原生驱动编译命令**。经只读检查，`KeyStoreStandIn.cpp` 本身未直接使用 `TARGET_OS_OSX` 或 `XNU_TARGET_OS_OSX` 宏；若需严格取消该宏，应在 `drivers.py` `platform_standin()` 传 `defines=('U:XNU_TARGET_OS_OSX',)`（须先回归 XNU 头文件兼容性） |
| [drivers/soc/wifi/PianoWifi/PianoWifi.cpp](../drivers/soc/wifi/PianoWifi/PianoWifi.cpp) | ✅ 已纳入 | `drivers.py:501`、`collection.py:21`、`tools/build:416`。`psTurn()` 的 `if (!want) gPs.step = 0;` 卫生修复已写入（STA PS 默认值仍保持 `0`）；4 KiB IOMMU/DMA 粒度常量与 `static_assert` 已加固 |
| [userland/native-metal-v2/patches/0008-air-loop-iv-sr-dominance-fix.patch](../userland/native-metal-v2/patches/0008-air-loop-iv-sr-dominance-fix.patch) | ✅ 已入锁（`check-pins.py` 通过） | [series](../userland/native-metal-v2/patches/series) 第 8 行与 [pins/native-metal-v2.lock.toml](../pins/native-metal-v2.lock.toml) `[nativemetal].patches` / `[local_sha256]` 已同步（`0008` 与新 `series` 摘要校验通过） |
| [userland/frametrace-analyze/](../userland/frametrace-analyze/) | ❌ 不在默认构建（符合预期） | `drivers.py`、`collection.py`、`tools/build`、`image/`、`pins/` 均无引用，不在 `BOOT.BIN` 内。[Makefile](../userland/frametrace-analyze/Makefile) 默认编译宿主 `build/muyu-trace`；若需在目标板运行，须单独按第 9 节交叉编译为 `arm64e-apple-macos14.0` 并执行 4 KiB 页签名，且需另行部署（不会自动进镜像） |
| [userland/wifi-services/](../userland/wifi-services/) | ✅ 未意外接线 | 全仓 `image/`、`tools/`、`pins/`、`boards/` 零引用；[README.md](../userland/wifi-services/README.md) 明确 `piano-wifi-join` 尚无 Objective-C/CoreWLAN 可执行体，未接入 `image/` 与 `trustcache` |

> **工作区其它并行变更备注**：`git status` 显示 [tools/esp-image](../tools/esp-image) 已改 `-c 2` 并加 FAT32 几何校验；另存在 `drivers/soc/video/PianoVideo/PianoVideo.cpp`、`firmware/boot-manager/ErhaiBootBridge.c`、`tools/muyu_memory_dynamic.py`、`docs/MUYU-DYNAMIC-MEMORY.md`、`tools/cursor-scan.sh` 改动。打包集成候选前务必先确认每项改动是否属于本轮冻结范围。

---

## 3. `20261219T024422Z/inputs/muyu-stock-dtb.dtb` 与 `tools/build` 消费链 + 最后连平板补采清单

### 3.1 为什么上次 12 GB 构建在 DTB 缺 `/ddr-regions` 的情况下仍能成功？

经逐行读取 [tools/build](../tools/build)、[tools/muyu-memory.py](../tools/muyu-memory.py)、[tools/boot-stage-darwin.py](../tools/boot-stage-darwin.py)、[tools/boot-build-kc.py](../tools/boot-build-kc.py)、[tools/boot-hook.py](../tools/boot-hook.py) 与 [tools/fw-prepare-diagnostic.py](../tools/fw-prepare-diagnostic.py)：

1. **`/ddr-regions` 仅在离线提取阶段消费**：只有 [tools/muyu-memory.py](../tools/muyu-memory.py#L83) `extract()` 读取 `dt['/ddr-regions']`（`region0`, `region1`, ...）并结合 `device_type = "memory"` 与 `/reserved-memory/` 输出 `muyu-memory.json`。
2. **`tools/build` 不再从 `--dtb` 解析 `/ddr-regions`**：
   - `firmware` 目标（`boot-stage-darwin.py:77`）调用 `muyu-memory.py:load(args.memory_map)`，**只读 `muyu-memory.json`** 中的 `banks` / `granted` / `reserved` 生成 UEFI `MemoryMapLib.c` 与 `ErhaiMemory.h`。
   - `boot` 目标（`boot-build-kc.py:140,185`）同样**只读 `muyu-memory.json`** 渲染 `piano.dts` 并 patch ADT `/chosen` 的 `dram-base` / `dram-size` / `darwinboot-dram-banks` / `darwinboot-memory-*`。
   - `boot` 目标中的 `--dtb` 仅经 `boot-build-kc.py:24-29` → `boot-hook.py:574` `ensure_splash_dtb()` 检查或补入 `/reserved-memory/splash_region`，随即原样塞入 Android v2 `boot.img` 的 DTB 段。它**从不读取 `/ddr-regions`**。
3. **真实根因**：`20261219T024422Z` 的 12 GB 构建之所以成功，是因为它同时使用了预先生成的 12 GB `muyu-memory.json`（3 banks / 12.00 GiB / `sha256_prefix=03d269bd0aca1740`）；而 `20261219T024422Z/inputs/muyu-stock-dtb.dtb`（467,970 B，`has_ddr_regions=False`）本身无法用于 `tools/muyu-memory.py` 重新推导 12 GB 内存映射。且目前 `~/muyu-inputs/` 下的默认 `muyu-memory.json` 与 `muyu-stock-dtb.dtb` **已被 8 GB 设备文件覆盖**，若不显式传参将直接误编成 8 GB 镜像！

### 3.2 最后一次连平板时必须补采的 12 GB 实时输入与防覆盖隔离

建议新建独立只读归档目录，严禁写回 `~/muyu-inputs/`：

```text
~/muyu-inputs-12g/
  muyu-live-fdt.dtb          # 实机 Linux 下采集的 /sys/firmware/fdt（预期含 /ddr-regions）
  muyu-stock-abl.dtb         # 如需对比 stock ABL DTB，独立命名存放
  muyu-memory-12g.json       # 由 muyu-live-fdt.dtb 经 tools/muyu-memory.py 现场生成并核验
  SHA256SUMS                 # 上述文件完整 SHA-256 与字节数记录（不入 Git）
```

连平板补采核验要点（**仅作清单，本次未执行任何设备操作**）：

1. 在 12 GB 目标机处于 Linux/可读取 `/sys/firmware/fdt` 状态时，完整导出实时 FDT 到 `~/muyu-inputs-12g/muyu-live-fdt.dtb`，记录字节数与完整 SHA-256（禁止把序列号、MAC、真实 DTB 原文写入 Git 文档）。
2. 在主机只读校验该 FDT：
   - 魔数 `0xd00dfeed`、`totalsize` 与文件大小一致；
   - `/ddr-regions` 存在且 `region0`..`regionN` **非空**（预期 12 GB 为 3 个 bank；以实机为准）；
   - `device_type = "memory"` 与 `/reserved-memory/` 节点完整且含 `#address-cells = <2>`、`#size-cells = <2>`。
3. 运行 `python3 tools/muyu-memory.py --fdt ~/muyu-inputs-12g/muyu-live-fdt.dtb --output ~/muyu-inputs-12g/muyu-memory-12g.json`，并核对其 `banks` 总容量为 `12.00 GiB`、与历史 12 GB 基线 `~/muyu-logs/20261219T024422Z/inputs/muyu-memory.json`（`sha256_prefix=03d269bd0aca1740`）的 bank/granted/reserved 区间逐项比对（差异须人工解释）。
4. 若历史 `467970` B DTB 是为了匹配 ABL 校验/驱动树，额外记录 `~/muyu-inputs-12g/muyu-stock-abl.dtb` 与实机 `fdt` 的字节数与 SHA-256 对照，决定 `--dtb` 传入哪一份；**切勿把 8 GB `~/muyu-inputs/muyu-stock-dtb.dtb` 混入 12 GB 构建**。
5. （可选对照）将 `~/muyu-logs/20261219T024422Z/inputs/muyu-memory.json` 复制为只读备份并 `chmod 444`，与新采 `muyu-memory-12g.json` 并列留存。

---

## 4. 主机侧 `image/apfs_macos.py` 实体化 `/Library/Apple` 可行性评估（面向 4-C）

### 4.1 现状梳理

读取 [image/apfs_macos.py](../image/apfs_macos.py)、[image/system-macos.toml](../image/system-macos.toml)、[image/data-template.sh](../image/data-template.sh)、[image/packed_ramdisk.py](../image/packed_ramdisk.py) 与 [tools/build-support/volumes.py](../tools/build-support/volumes.py)：

- [system-macos.toml](../image/system-macos.toml#L29-L30)：`data_root = "System/Library/DroidVMData"`，`data_copy = ["Library/Apple", "Library/Application Support/Apple", "Library/Documentation", "Library/WebServer"]`。
- `apfs_macos.py:356-359`：`_stage_system_root()` 将 `data_copy` 拷入 `SystemOS` 的 `/System/Library/DroidVMData/...`，采用 `_copy_tar()`（`tar -p --no-mac-metadata --xattrs --no-fflags`）+ `_restore_flags()` 按 `flags_mask = 0x00188081`（`SF_RESTRICTED | SF_NOUNLINK | UF_HIDDEN | UF_DATAVAULT | UF_NODUMP`）逐项还原并校验 APFS flags。
- `apfs_macos.py:382-392`：`_stage_data_root()` 拷入 `DATA_TEMPLATE_PATHS` 时通过 `excludes=SYSTEM['data_copy']` 排除上述 4 个目录，随后创建指向 `/System/Library/DroidVMData/<rel>` 的软链。Linux 路径 `data-template.sh:13-25` 行为完全一致。
- 注意 `apfs_macos.py:425` 的 `chown -R 501:20` 仅作用于 `Users/<seed_user>`，不触碰 `Library/Apple`。

### 4.2 与 `UniXNU` `6ee8c56`（内核态 VFS 实体化）对比

> 本地 `~/muyu-inputs/git/UniXNU` 为 `4765758` 浅克隆，**不含 `6ee8c56`**，以下仅基于任务背景所述的内核态方案特征与本仓库现有实现做工程对比，未逐行 diff `6ee8c56`。

| 维度 | 主机侧 `apfs_macos.py` 种子卷实体化 | 内核态 VFS 拷贝（`6ee8c56` 类方案） |
| --- | --- | --- |
| 代码复杂度与可审计性 | **低**：复用现有 `_copy_tar()` + `_restore_flags()`，改几十行 Python 即可 | **高**：约 570 行内核态 VFS 代码，增广攻击面与启动路径故障面 |
| xattr / `SF_RESTRICTED` / uid/gid/mode / symlink | **强**：`sudo` 下 `tar --xattrs` 保留 `com.apple.rootless` 等 xattr 与 uid/gid/mode/symlink，`_restore_flags()` 逐项 `chflags` 并回读校验（已在 `SystemOS` 链路验证可用）。注意 `--no-mac-metadata` 会忽略 AppleDouble/ResourceFork，且 APFS 压缩文件会解压落盘导致体积膨胀 | 需在早期 XNU VFS 下手动复制所有属性与保护位，易遗漏或遇到权限限制 |
| `DBRDISK1`（`scratch-data.img`）与打包上限 | **硬风险**：[packed_ramdisk.py](../image/packed_ramdisk.py#L9-L20) 强制 `MAX_INPUT = 256 MiB`、`MAX_EXTENTS = 65536`；当前 `scratch-data.img` 已 `41 MiB`、`scratch-data-nmv2-115g.img` `56 MiB`、`scratch-data-metal-wifi.img` `123 MiB`。若 `Library/Apple` 解压后体积较大（本次未 `sudo` 挂载 DMG 测量），**极易突破 256 MiB 上限**（及纯 RAM `boot.img` `240 MiB` 上限） | 不占用 `scratch-data.img` / `DBRDISK1` / `boot.img` 体积 |
| `data-persist=0`（纯 RAM）影响 | **不利**：种子变大直接挤占易失内存盘与 `boot.img` 空间，且 `SystemOS` 仍保留 `/System/Library/DroidVMData/Library/Apple` 形成双份冗余 | 仅在目标 Data 卷消耗内存，但仍会挤压 `data-volatile-mib` |
| `data-persist=2`（持久 `macos_data`）影响 | **破坏现有种子哈希**：改变 `data.img` 内容会改变 `SHNGSEED2` (`seedIdentity`)，导致已有 `macos_data` 打印 `the store belongs to seed <old>: kept` 并回退易失模式，除非传 `data-store-replace=1`（清盘） | 可在不更换 `scratch-data` seed 的前提下，仅在目标持久卷按需实体化 |
| 双平台维护 | 需同步决定 Linux `data-template.sh` 是否跟进；且 `volumes.py:data_cache_key()` 会因改动 `apfs_macos.py` 使现有 `data.img` 缓存失效 | 仅改动 XNU，Linux/macOS 主机打包脚本无需分叉 |

### 4.3 给第 4 波 **4-C** 的明确建议

**建议：暂缓默认开启主机侧实体化，仅在确有需求时做显式可选开关（如 `--materialize-library-apple` / recipe 布尔项，默认关闭）。**

理由与前置动作：
1. 在确认 `Library/Apple` 必须从 symlink 变为实目录的真实根因（哪个守护进程/安装器拒跟 symlink）之前，不应动摇 `data-persist=2` 已有种子哈希与 `DBRDISK1` 256 MiB 安全裕度。
2. 先用一次性只读挂载测量 macOS 27.3（`26C5035r`）`141-22233-021.dmg` 中 `Library/Apple` **解压后**的实际总字节数、inode 数与 `SF_RESTRICTED` / `com.apple.rootless` 占比。
3. 若测量后 `scratch-data.img + 解压后 Library/Apple` 远低于 `256 MiB` 且未触发 `65536` extent 上限，再在 `apfs_macos.py`（及 `data-template.sh`）以可选开关实现主机侧实体化，并明确标注它仅适用于新建/重种 `macos_data` 或独立纯 RAM 验证镜像。若超限，则优先考虑精简子目录或仅对持久卷走受控内核/安装期步骤。

---

## 5. 集成候选 `BOOT.BIN` 构建前置检查与功能范围

### 5.1 前置门禁（构建前逐项打勾）

- [ ] **启动容器引擎**：`colima start --profile muyu-build` 并确认 `docker info` 可通、`docker image inspect gunyahvm-macos-kit-build:97028a05676ac1f6` 结果与预期一致。
- [x] **`0008` 补丁已入锁**：[pins/native-metal-v2.lock.toml](../pins/native-metal-v2.lock.toml) 已同步 `0008` 与新 `series` 摘要；构建时仍需准备含 `mako`/`pyyaml`/`packaging` 的 Python 环境（或允许 `tools/build` 在输出目录建 `.venv`）。
- [ ] **核对 `KeyStoreStandIn.cpp` 的 `XNU_TARGET_OS_OSX`**：确认本轮是否接受从 `IOPlatformExpert.cpo.json` 继承 `-D XNU_TARGET_OS_OSX`；如必须剔除，先在 `drivers.py` 中处理并跑通编译。
- [x] **`PianoWifi.cpp` 卫生修复已落盘**：`psTurn()` `!want` 重置 `gPs.step = 0` 已合入 `PianoWifi.cpp`（STA PS 默认仍为 `0`）。
- [x] **`PianoDpu` 默认 `cursor=0` 已跨文件统一**：`DpuFlip.cpp:1070`、`tools/build:505`、`boards/muyu/board.toml:154`、`NativeGopDisplay.cpp:1274` 均已改为 `0`（构建命令仍可按需显式传 `--boot-arg piano-dpu-cursor=0` 留证）。
- [ ] **显式锁定 12 GB 输入路径**：使用 `--memory-map ~/muyu-inputs-12g/muyu-memory-12g.json`（核实 `3` banks / `12.00 GiB`）与核实的 `--dtb`（**绝不能省略这两个参数而回落到已被 8 GB 覆盖的 `~/muyu-inputs/` 默认文件**）。
- [ ] **使用独立外部输出目录**：例如 `~/muyu-build/integ-12g-<UTC>`，避免污染 `~/muyu-build/persist-esp-12g/` 与 `~/muyu-build/native-metal-v2/`；确认磁盘剩余空间足够（当前 `95 GiB`）。
- [ ] **补齐 Wi-Fi 持久化 boot-args 基线**：按 [docs/boot-args.md](boot-args.md) 保留完整 16 项板级 Wi-Fi 参数与 `piano-wifi-iova=1`，切勿误删。

### 5.2 本轮候选拟包含的功能变更

| 子系统 | 变更内容 | 当前就绪度 |
| --- | --- | --- |
| FrameTrace GPU 环 | `FrameTrace.h` + `MuyuGpuFrameTrace.h` + `MuyuGpu.cpp` / `NativeAdrenoPublish.cpp` / `NativeAdrenoSubmit.cpp` / `GpuPowerProbe.cpp` + `NativeGopDisplay.cpp`（默认关闭，768 KiB = 32768 槽） | 源码已入工作区且被 `drivers.py` 纳入 |
| KeyStore 窄移植 | `KeyStoreStandIn.cpp`（`AKSHandle.systemKeychain (-6)` 只读状态/配置路径、DER 序列化增强） | 源码已入工作区且被 `drivers.py` 纳入（注：`XNU_TARGET_OS_OSX` 隐式传入问题见第 2 节） |
| PianoDpu | `DpuCursor.h` / `DpuFlip.cpp` / `DpuFlip.h` / `PianoDpuFlipClient.h`（`piano-dpu-cursor` 与诊断/实验开关全部默认 `0`，全量 `revert()` 读回与 `cursor-off` 非致命拒绝码） | 源码已入工作区且被 `drivers.py` 纳入（主机测试通过，待内核交叉编译与实机验证） |
| NativeMetal V2 `0008` | `0008-air-loop-iv-sr-dominance-fix.patch`（`loop_iv_strength_reduce` SSA 支配修复） | 锁文件已同步；需在容器构建新 bundle 并重新打包进 seed |
| PianoWifi 卫生修复 | `psTurn()` `!want` 归零 `gPs.step`（见 [userland/wifi-services/README.md](../userland/wifi-services/README.md#L45-L55)） | 源码已入工作区（STA PS 默认 `0`） |
| ESP 工具 | `tools/esp-image` `-c 2` + FAT32 几何校验与回读 SHA-256 | 工作区已改 |

---

## 6. 构建命令模板（**仅模板，本次未执行**）

先运行 `--dry-run` 检查合并后的 `boot-args` 字节预算（< 4095 B）与 Head 预算（< 896 B）：

```bash
OUT="$HOME/muyu-build/integ-12g-$(date -u +%Y%m%dT%H%M%SZ)"
IN12="$HOME/muyu-inputs-12g"
MEM12="$IN12/muyu-memory-12g.json"   # 核实 3 banks / 12.00 GiB
DTB12="$IN12/muyu-stock-abl.dtb"     # 核实与实机对应的 12 GB DTB（勿用 ~/muyu-inputs 默认 8 GB 文件）
SEED="$HOME/muyu-build/persist-esp-12g/scratch-data-nmv2-115g.img"       # 若重编 NMV2 0008，替换为新 seed
TRUST="$HOME/muyu-build/persist-esp-12g/apple-gpu-nmv2-115g.trustcache"  # 同步使用对应 trustcache

# 0) 预演 boot-args（不产盘）
python3 tools/build boot --esp --persistent-data --dry-run \
  --output "$OUT" --inputs "$HOME/muyu-inputs" \
  --memory-map "$MEM12" --dtb "$DTB12" \
  --data-seed "$SEED" --trust-cache "$TRUST" \
  --boot-arg piano-dpu-cursor=0 \
  --boot-arg piano-dpu-cursor-diagnostics=0 \
  --boot-arg piano-dpu-smmu=3 --boot-arg piano-dpu-clean-skip=1 \
  --boot-arg piano-dpu-clean-threads=2 --boot-arg native-gop-display-flip-lossless=1 \
  --boot-arg piano-wifi=8 --boot-arg piano-wifi-country=CN --boot-arg piano-wifi-cal=1 \
  --boot-arg piano-wifi-qmi-stock=1 --boot-arg piano-wifi-wmiinit-ext=16 \
  --boot-arg piano-wifi-l6pre=9892799 --boot-arg piano-wifi-l6rxsel=2 \
  --boot-arg piano-wifi-rxhash=2 --boot-arg piano-wifi-rxhash-postvdev=1 \
  --boot-arg piano-wifi-l7=7999 --boot-arg piano-wifi-defer=3 \
  --boot-arg piano-wifi-apple80211=1 --boot-arg piano-wifi-sheng=511 \
  --boot-arg piano-wifi-native-boot=1 --boot-arg piano-wifi-phy=3 \
  --boot-arg piano-wifi-boot-on=1

# 1) 真实构建（需先 colima start --profile muyu-build 并完成第 5.1 节门禁）
#    注：按需求决定 --reset-after（如 0 或安全超时）与 --boot-arg data-store-flatten=1
python3 tools/build boot --esp --persistent-data --reset-after 0 \
  --output "$OUT" --inputs "$HOME/muyu-inputs" \
  --memory-map "$MEM12" --dtb "$DTB12" \
  --data-seed "$SEED" --trust-cache "$TRUST" \
  --boot-arg piano-dpu-cursor=0 \
  --boot-arg piano-dpu-cursor-diagnostics=0 \
  --boot-arg piano-dpu-smmu=3 --boot-arg piano-dpu-clean-skip=1 \
  --boot-arg piano-dpu-clean-threads=2 --boot-arg native-gop-display-flip-lossless=1 \
  --boot-arg piano-wifi=8 --boot-arg piano-wifi-country=CN --boot-arg piano-wifi-cal=1 \
  --boot-arg piano-wifi-qmi-stock=1 --boot-arg piano-wifi-wmiinit-ext=16 \
  --boot-arg piano-wifi-l6pre=9892799 --boot-arg piano-wifi-l6rxsel=2 \
  --boot-arg piano-wifi-rxhash=2 --boot-arg piano-wifi-rxhash-postvdev=1 \
  --boot-arg piano-wifi-l7=7999 --boot-arg piano-wifi-defer=3 \
  --boot-arg piano-wifi-apple80211=1 --boot-arg piano-wifi-sheng=511 \
  --boot-arg piano-wifi-native-boot=1 --boot-arg piano-wifi-phy=3 \
  --boot-arg piano-wifi-boot-on=1

# 2) 生成 4 KiB 扇区 FAT32 (-c 2) ESP 镜像（几何须与目标机 sda33 实测 GPT 一致）
python3 tools/esp-image "$OUT/BOOT.BIN" "$OUT/esp-integ-12g.img" \
  --blocks 262144 --first-lba 18690048
```

> 若本次需先验证纯净改动、零写持久盘，应优先打纯 RAM 镜像（`--boot-arg data-persist=0 --boot-arg piano-nvram-log=0`）并参照 [docs/RAM-CLOSEOUT.md](RAM-CLOSEOUT.md) 验证通过后再生成持久 ESP 候选。

---

## 7. 构建后离线产物校验门禁

| 校验项 | 预期阈值 / 门禁 | 校验命令模板 |
| --- | --- | --- |
| `BOOT.BIN` 体积 | 约 `160–180 MiB`（须明显小于 `1 GiB` ESP 可用簇空间；若内嵌纯 RAM `boot.img` 则总包须 `< 240 MiB`） | `ls -lh "$OUT/BOOT.BIN" "$OUT/kernelcollection-persistent.bin"` |
| `kernelcollection` 链接报告 | `collection-persistent.log` 中所有 vtable 检查为 `0 problem slots`；`readback` 报 `all requested bundles present`；无段重叠 | `grep -E "problem slots|all requested bundles|Bluetooth stack" "$OUT/collection-persistent.log"` |
| 关键符号核验 | `gMuyuGpuTrace` / `erhai_trace_gpu`、`AppleKeyStore`、`PianoDpu`、`PianoWifi` 已编入且符号表存在 | `nm -g "$OUT/native-kexts/MuyuGpu/MuyuGpu.o" 2>/dev/null` 或在 `kernelcollection-persistent.natives.json` / `nm` 中核对 |
| `boot-args` 核验 | 确认含 `piano-dpu-cursor=0`、`piano-wifi-iova=1` 及完整 Wi-Fi 参数；确认 `Head < 896 B`、`合并 < 4095 B` | `python3 tools/check-boot-args.py --boot-args="<合并串>"` |
| `trustcache` 校验 | 与本次 seed 中的 NativeMetal V2 / 用户态二进制匹配（若重编 `0008` 必须重新生成 trustcache） | `ls -lh "$TRUST" && shasum -a 256 "$TRUST"` |
| FAT32 `-c 2` 几何与回读 | `bytes_per_sector=4096`、`sectors_per_cluster=2`、`data_clusters=130928`（`>= 65525`）、镜像字节数 `= 262144 * 4096 = 1073741824`，`::/EFI/DARWIN/BOOT.BIN` SHA-256 与 `$OUT/BOOT.BIN` 逐字节一致 | `tools/esp-image` 内建校验 + `mdir -i "$OUT/esp-integ-12g.img" ::/EFI/DARWIN` + `mcopy -i "$OUT/esp-integ-12g.img" ::/EFI/DARWIN/BOOT.BIN - \| shasum -a 256` |
| 完整 SHA-256 清单 | 归档 `BOOT.BIN`、`esp-integ-12g.img`、`kernelcollection-persistent.bin`、`muyu-esp.fd`、输入 `muyu-memory-12g.json` 与 `dtb` 的 SHA-256 | `(cd "$OUT" && shasum -a 256 BOOT.BIN esp-integ-12g.img kernelcollection-persistent.bin muyu-esp.fd > SHA256SUMS)` |

---

## 8. 刷写边界与回滚记录（**仅限授权实机窗口**）

### 8.1 严格分区写入红线

- **唯一允许写入的目标分区**：**`sda33`（GPT 分区名 `macos_esp`）**，写入前须在目标机再次核对分区表 `PARTLABEL=macos_esp`、起始 LBA（基线镜像记录 `18690048`）与长度（基线 `262144` 个 4 KiB 块 = `1 GiB`）。
- **严禁触碰的分区**：`boot_a`、第 `1..31` 号分区、全部 `*_b` 槽位分区、`userdata`、`macos_root`、`macos_data`。

### 8.2 已核实的回滚基线镜像

| 项目 | 实测值（主机只读核查） |
| --- | --- |
| 文件路径 | `~/muyu-build/persist-esp-12g/esp-c2-cursor-baseline-no-reset.img` |
| 文件大小 | `1073741824` B（`1.0 GiB`） |
| 完整镜像 SHA-256 | `db5d74f5dd2cf0a9626f1c5bdd707aab49985f4906b5cf56469d09411f78bc71` |
| FAT32 几何 | `bps=4096`、`spc=2`、`rsv=32`、`fats=2`、`fatz=128`、`tot=262144`、`hid=18690048`、`clusters=130928` |
| 内含 `::/EFI/DARWIN/BOOT.BIN` | `171530604` B；SHA-256 `a1c3f737952fd0a327a900b58687ae34e37d63aa3d63d64f94fef9acc1fcf754` |

### 8.3 刷写与回滚验证命令模板（**仅模板，切勿未经授权执行**）

```bash
# 刷写前在主机核对镜像 SHA-256
shasum -a 256 -c "$OUT/SHA256SUMS"

# 仅在确认 fastboot/恢复环境识别 macos_esp == sda33 后，二选一（禁止动其他分区）：
# 写入候选 ESP（占位符 <ESP_IMAGE>）：
#   fastboot flash macos_esp "$OUT/esp-integ-12g.img"
#
# 若出现退化，立即回滚到已核实基线：
#   shasum -a 256 "$HOME/muyu-build/persist-esp-12g/esp-c2-cursor-baseline-no-reset.img"
#   # 确认输出 == db5d74f5dd2cf0a9626f1c5bdd707aab49985f4906b5cf56469d09411f78bc71
#   fastboot flash macos_esp "$HOME/muyu-build/persist-esp-12g/esp-c2-cursor-baseline-no-reset.img"
```

---

## 9. 独立交叉编译模板：`userland/frametrace-analyze`（`muyu-trace`）

`muyu-trace.c` 仅依赖标准 C11 与 `__APPLE__` 下的 `<sys/sysctl.h>`，不在默认 `BOOT.BIN` 内。后续需要上板采集/分析 FrameTrace 环时，可在主机按以下模板独立交叉编译（**本次未执行**）：

```bash
SDK="$HOME/muyu-inputs/MacOSX26.5.sdk"
xcrun clang -std=c11 -Wall -Wextra -Werror -O2 \
  -target arm64e-apple-macos14.0 -isysroot "$SDK" -mmacosx-version-min=14.0 \
  userland/frametrace-analyze/muyu-trace.c \
  -o "$OUT/muyu-trace-arm64e"
codesign --force --sign - --pagesize 4096 "$OUT/muyu-trace-arm64e"
file "$OUT/muyu-trace-arm64e"
codesign -d --verbose=4 "$OUT/muyu-trace-arm64e" 2>&1 | grep "Page size=4096"
```

如要放入 seed 并通过 AMFI，还需把该二进制 cdhash 纳入对应 trustcache（或按既有远程调试方式验证签名策略）。
