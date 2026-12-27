<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 小米平板 7 Pro（`muyu`）产品化闭环规范

> 状态：设计规范（仅离线规划，**未在实机验证**）。当前仓库仍严格处于纯 RAM 临时启动阶段，见 [PERSIST-SAFETY-CONTRACT.md](PERSIST-SAFETY-CONTRACT.md)。本文档不授权分区写入、`boot_a` 刷写、切槽或任何设备维护操作。

本文对标上游 `yzddmr6/onepluspad-2pro-macos` 的产品化工程闭环，结合本仓库当前源码现状，定义三大模块的设计契约与后续波次（如第 4 波 **4-B** 纯 C 主机测试状态机）的实施边界：

1. `Stage 0` + AVB 尾部 + PMIC `SDAM2` 启动守卫 + `BOOT.PREV.BIN` + `boot-healthy`；
2. 只读 Project Overlay 映像与构建期全量 Mach-O trustcache 校验；
3. `26C5035r` → `26C62` 的 [desktop-kc-keep.txt](../../kernel/config/desktop-kc-keep.txt) 差异及升级前置条件。

---

## 1. `Stage 0` + AVB 尾部 + PMIC `SDAM2` 启动守卫 + `BOOT.PREV.BIN` + `boot-healthy`

### 1.1 红线与本仓现状

- **红线边界**：`muyu` 的 `boot_a` 当前仍为原厂 Android 启动分区；任何尝试刷写 `boot_a`、改写 GPT 或写入 PMIC `SDAM2` 的动作，在完成实机证据审查和离线安全设计前一律禁止。
- **严禁盲抄 SM8750 魔数**：仓库现存的 [handoff.h](../../boot/stage0/handoff.h)、[BootHandoff.h](../../firmware/boot-manager/BootHandoff.h)、[ErhaiBootBridge.c](../../firmware/boot-manager/ErhaiBootBridge.c) 与 [ErhaiSdam.h](../../firmware/boot-manager/ErhaiSdam.h) 源自 SM8750（`erhai`）基线。SM8635（`cliffs` / `muyu`）的 PMIC `SDAM2` PPID、可写偏移范围、原厂保留单元、DRAM 邮箱物理地址、`cont_splash` 窗口、按键位掩码及 Gunyah 看门狗 SMC 编号均**必须**对照 `muyu` 原厂实时 FDT / 厂商模块核实后方可填入 [board.toml](../../boards/muyu/board.toml)。
- **代码缺口盘点**：
  - `boot/stage0/` 目前仅有 [handoff.h](../../boot/stage0/handoff.h)，尚缺上游对应的 `stage0.c`、`stage0_fdt.h` 与构建 `Makefile`。
  - [board.toml](../../boards/muyu/board.toml) 已记录 `[spmi]`（`0x0c400000` / `0x0c42d000` / `0x0c440000` / `0x0c500000`），但 `[boot.uefi]` 中的 `sdam_ppid = 0x071`、`sdam_restart_offset = 0x48` 仍明确标注“待对照 muyu 实时 FDT/厂商模块核实”，且缺失 `[boot.stage0]` 配置节（`sdam_ppid`、`sdam_offset`、`sdam_stage_offset`、`mailbox_base`、`splash_base`、`splash_size`、`charger_args`、`recovery_args`）。
  - [board.toml](../../boards/muyu/board.toml) 的 `[sleep]` 注释预留了 `0x50..0x57`，`[usb.host]` 预留了 `trace_sdam_offset = 0x62`（`0x62..0x65`）；未来选定 8 字节 `sdam_offset` 与 2 字节 `sdam_stage_offset` 时必须避开 [boot-hook.py](../../tools/boot/boot-hook.py) 中 `SDAM_RESERVED` 以及 `muyu` 全部原厂 NV cell（尤其注意 `0x40..0x47` 紧邻 `0x48` 重启原因字节）。
  - [boot-hook.py](../../tools/boot/boot-hook.py) 已实现 `parse_avb_footer()`（解析并校验 `AVBf`、`AVB0`、描述符表与 SHA-256/SHA-512 载荷摘要）及 `unhook_kernel()`，但其引用的 `tools/build-support/avbtool.py` 当前**不在**仓库 `tools/build-support/` 目录中，封包端工具链尚未补齐。
  - [test_boot_manager.c](../../firmware/boot-manager/tests/test_boot_manager.c) 已覆盖既有 `BootHandoff.h` 策略的部分主机测试，但尚未串联 `AVBf`/`AVB0` 校验负例与完整 `boot-healthy` 清零闭环的统一纯 C 状态机。

### 1.2 既有 `Stage 0` 与 `SDAM2` 协议基线

本仓 [handoff.h](../../boot/stage0/handoff.h) 已冻结以下跨阶段数据布局（若后续 SM8635 核实无冲突则沿用，否则须递增 `STAGE0_RECORD_VERSION`）：

| 对象 | 关键常量 / 布局 | 校验与原子性 |
| --- | --- | --- |
| `Stage 0` 参数块 | `struct stage0_meta`（272 字节，magic `"STAGE0-META-V1\0\0"`） | 构建期由 [boot-hook.py](../../tools/boot/boot-hook.py) 从板级配置回填；模板态全零 |
| 同次启动 DRAM 邮箱 | `mailbox_base + 0x40`，`struct stage0_record`（64 字节，`magic = 0x4F48304547415453ULL`） | IEEE 802.3 CRC-32（多项式 `0xEDB88320`）覆盖字节 `0..59`；**先清 magic、写主体、最后写 magic**；消费方校验通过后立即清零 magic |
| `SDAM2` 跨复位区 | 连续 8 字节（`+0..+1` request，`+2..+3` launcher，`+4..+5` `(boot_bin<<4)\|macos`，`+6..+7` linux） | **值 + 按位反码对**（`val ^ inv == 0xFF`）；写非零值先写反码字节，清零先写值字节 `0x00`，每次写入后必须读回核对 |
| `SDAM2` 阶段标记 | 连续 2 字节（`+0` current，`+1` previous），取值为 `0xB1`~`0xB4` | 仅识别自有阶段字节；遇到非零外部字节拒绝覆盖 |
| 尝试计数阈值 | `STAGE0_MAX_ATTEMPTS = 2`，`STAGE0_ATTEMPT_CAP = 15`（饱和递增） | 避免计数器回绕导致无限重启 |

### 1.3 面向第 4 波 **4-B** 的纯 C 主机状态机契约

为使 **4-B** 可在不依赖硬件、SPMI MMIO 或真实 `boot_a` 分区的前提下实现并全量测试启动守卫逻辑，契约限定为**独立 C11 freestanding 头文件 + 内存 mock 后端**：

```c
/* 供 4-B 实现的契约草案（不依赖 EDK II / XNU / POSIX 头文件） */
#define MUYU_GUARD_MAGIC          0x4452474D5559554DU /* "MUYUMGRD" LE（示例，落地时须与 handoff.h 区分） */
#define MUYU_GUARD_VERSION        1u
#define MUYU_GUARD_MAX_ATTEMPTS   STAGE0_MAX_ATTEMPTS /* 2: BOOT.BIN 默认连续失败上限 */
#define MUYU_GUARD_MAX_PREV_TOTAL (2u * STAGE0_MAX_ATTEMPTS) /* 4: 含 BOOT.PREV.BIN 的总上限 */

struct muyu_guard_snapshot {
    stage0_u64 magic;        /* 0:  MUYU_GUARD_MAGIC */
    stage0_u32 version;      /* 8:  MUYU_GUARD_VERSION */
    stage0_u32 flags;        /* 12: bit0=has_prev, bit1=clear_err, bit2=force_menu, bit3=healthy_seen */
    stage0_u8  launcher;     /* 16: 0..15 */
    stage0_u8  boot_bin;     /* 17: 0..15 */
    stage0_u8  macos;        /* 18: 0..15 */
    stage0_u8  linux_os;     /* 19: 0..15 */
    stage0_u8  active_slot;  /* 20: 0=BOOT.BIN, 1=BOOT.PREV.BIN */
    stage0_u8  reserved[7];  /* 21: 必须全为 0 */
    stage0_u32 crc32;        /* 28: IEEE 802.3 CRC-32 over bytes 0..27 */
}; /* 32 字节，静态断言 sizeof == 32 */

enum muyu_guard_event {
    MUYU_EV_STAGE0_ENTER = 0,
    MUYU_EV_UEFI_LAUNCH_PRIMARY,
    MUYU_EV_DARWIN_PRE_EXIT_OK,   /* 即将 ExitBootServices，递增对应计数 */
    MUYU_EV_DARWIN_PRIMARY_FAIL,  /* ExitBootServices 前加载 BOOT.BIN 失败 */
    MUYU_EV_DARWIN_PREV_FAIL,     /* ExitBootServices 前加载 BOOT.PREV.BIN 失败 */
    MUYU_EV_BOOT_HEALTHY,         /* 桌面就绪：清零尝试计数 */
    MUYU_EV_USER_REQUEST_ANDROID, /* 写入一次性 Android 请求并清 launcher */
    MUYU_EV_SDAM_IO_ERROR         /* 读/写/回读失败 */
};

enum muyu_guard_action {
    MUYU_ACT_NONE = 0,
    MUYU_ACT_BOOT_PRIMARY,        /* 加载 \EFI\DARWIN\BOOT.BIN */
    MUYU_ACT_BOOT_PREV,           /* 回退加载 \EFI\DARWIN\BOOT.PREV.BIN */
    MUYU_ACT_PAUSE_MENU,          /* 停止自动启动，停在启动菜单并提示 */
    MUYU_ACT_COLD_RESET,          /* 首轮失败冷复位 */
    MUYU_ACT_TERMINAL,            /* 依据 VBUS 决定 Fastboot 或关机 */
    MUYU_ACT_HANDOFF_ANDROID      /* 经 Stage 0 交回原厂 Android 内核 */
};
```

状态转移不变量（**4-B** 单测必须逐条断言）：

1. **主镜像尝试与 `BOOT.PREV.BIN` 回退**：
   - `boot_bin < 2`：选 `MUYU_ACT_BOOT_PRIMARY`；在 `ExitBootServices` 前记录 `launcher = 0`、`boot_bin = sat_inc(boot_bin)`、`macos = sat_inc(macos)`。
   - 若 `BOOT.BIN` 加载期失败（尚未进入 XNU）且 `has_prev == 1`：将 `boot_bin` 锁存至至少 `2`，切到 `MUYU_ACT_BOOT_PREV` 并递增 `macos`。
   - `boot_bin >= 2` 且 `has_prev == 1` 且 `macos < 4`：直接选 `MUYU_ACT_BOOT_PREV`（给予旧镜像最多 2 次独立机会）。
   - 无 `BOOT.PREV.BIN` 时，只要 `max(boot_bin, macos) >= 2` 即进入 `MUYU_ACT_PAUSE_MENU`；有 `BOOT.PREV.BIN` 时，`macos >= 4` 进入 `MUYU_ACT_PAUSE_MENU`。
2. **Launcher 保护**：复用 [BootHandoff.h](../../firmware/boot-manager/BootHandoff.h) 的 `boot_launcher_plan_for()` 与 `boot_launcher_timeout_outcome()`——第 1 次失败冷复位，第 2 次连续失败进入终端态（无 VBUS 或读取失败 → Fastboot；确认未插电 → 关机以防亏电）。
3. **`boot-healthy` 清零契约**（对标上游 `org.erhai.boot-healthy`）：
   - 桌面进入 `LoginWindow` / `Aqua` 会话后由 LaunchDaemon 触发（`muyu` 命名建议 `org.muyu.boot-healthy`）。
   - 仅清零尝试计数（`launcher`、`boot_bin`、`macos`、`linux_os` → `0,0`），**不**干扰并发写入的一次性启动请求或外厂阶段标记。
   - 清零时同样执行“先写 `0x00` 值字节、再写 `0x00` 反码字节、回读核对”流程；若回读不一致则返回非零，严禁假报健康。
4. **快照完整性校验**：`muyu_guard_snapshot` 校验须依次检查 `magic`、`version`、`reserved[0..6] == 0`、`flags` 未知位清零、各计数 `<= 15` 与 IEEE 802.3 CRC-32；任一失败视作无效记录并退回菜单安全态。
5. **AVB 尾部完整性校验契约**（供 4-B 复刻纯 C 校验器并与 [boot-hook.py](../../tools/boot/boot-hook.py) 对拍）：
   - 固定 64 字节尾部位于分区镜像末尾，`footer[0..3] == "AVBf"`（大端解析 `version_major`、`version_minor`、`orig_size`、`vbmeta_offset`、`vbmeta_size`）。
   - 边界检查：`0 < orig_size <= vbmeta_offset`，`256 <= vbmeta_size`，`vbmeta_offset + vbmeta_size <= image_size - 64`。
   - `vbmeta` 头前 4 字节为 `"AVB0"`；`256 + auth_size + aux_size <= vbmeta_size`；`desc_off`、`desc_size` 为 8 字节对齐且不越出 `aux_size`。
   - 描述符表内必须存在恰好一个 `AvbHashDescriptor`（tag `2`）：`img_len == orig_size`，算法限定 `sha256` 或 `sha512`，盐值 + `data[0..orig_size)` 摘要与描述符摘要采用常量时间比较；分区名必须严格等于 `"boot"`（防止将其他分区镜像误封入 `boot_a`）。
   - **必测负例矩阵**：截断至 `< 64` 字节、`AVBf` magic 篡改、`AVB0` 缺失、`vbmeta_offset + vbmeta_size` 越界、描述符未按 8 字节对齐、重复 `AvbHashDescriptor`、1 比特载荷翻转、分区名不为 `"boot"`、未配对 `SDAM2` 字节、清零撕裂态、CRC-32 篡改、未知 `flags` 位、计数器饱和值 `15`。

### 1.4 升级与试启动闭环（未来获批后）

参考上游 `onepluspad-2pro-macos` 架构约束：

- ESP 文件写入必须遵循“写 `.NEW` → sync → 原子改名备份旧版为 `.PREV` → 原子改名 `.NEW` 为正式文件”，保留可回退的 `BOOT.PREV.BIN` 与 `UniXNU.prev.efi`。
- 未来若变更 `boot_a`，须先经 `fastboot boot` 试启动新镜像，并仅在桌面触发 `boot-healthy` 将 `SDAM2` 计数清零后才允许写入 `boot_a` 且整分区读回核对 SHA-256；`boot_a` **绝不允许擦空**。

---

## 2. 只读 Project Overlay 映像与构建期全量 Mach-O trustcache 校验

### 2.1 目标与本仓差距

目标是将本项目用户态组件、外设固件、LaunchAgent/Daemon、图形/视频插件与命令行工具封装为**只读 Project Overlay 映像**，随 `EFI/DARWIN/BOOT.BIN` 整体发布；日常升级仅更新 `macos_esp`（`BOOT.BIN` + `.PREV`），**不改动** `macos_root` / `macos_data`（以及用户数据）。

本仓库现状对照：

- [trust_gate.py](../../image/trust_gate.py) 已具备 `--project-image` 扫描、`parts[2] == seed + project` 载荷绑定、`root_matches()` 跨平台（含 macOS VirtioFS SHA-256）一致性检查、`signable_records()` 排除表和版本 2 trustcache 构建能力。
- **待修复残留**：[trust_gate.py](../../image/trust_gate.py) 第 309 行 `uuid.uuid5` 命名空间字符串仍为 `'onepluspad-2pro-macos:'`，后续产品化应迁移至 `'xiaomipad7pro-macos:'`（须同步重签对应信任缓存，不在本文档阶段改动代码）。
- [build-muyu-volumes.sh](../../tools/build-muyu-volumes.sh) 目前仅组装 `root.img + scratch-data.img + apple.trustcache`，尚未接入 Project Overlay 打包、`project-links.sh` 重定位或 `org.muyu.boot-healthy.plist`。

### 2.2 Overlay 目录布局与哈希锁

对标上游 `tools/build-support/desktop.py` 的 `PROJECT_MOUNTS` 与 `RELOCATED`，为 `muyu` 拟定命名空间隔离后的布局：

| 只读挂载点（Project Overlay 独占） | 作用 | 说明 |
| --- | --- | --- |
| `opt/muyu` | `bin/`、`libexec/`、`Applications/`、`share/` 主树 | 含 `boot-switch`、`relocated` 清单与 `disabled-jobs` |
| `Library/Application Support/xiaomipad7pro-macos` | 项目运行时支持文件与默认资源 | 避免污染系统目录 |
| `Library/Firmware/Adreno735` | GPU 运行时固件（仅用户本地提取，不入仓） | 对应 SM8635 Adreno 735 |
| `Library/Firmware/WCN7850` | Wi-Fi/BT 固件（按板级策略只读供给） | 对应 `muyu` WCN7850 |
| `Library/Firmware/novatek` | 触控固件 | 对应 NT36532E |
| `System/Library/Extensions` | 若有需挂接的扩展视图 | 与系统密封目录策略保持一致，须复核 APFS 叠加顺序 |
| `System/Library/LaunchAgents`、`System/Library/LaunchDaemons` | 项目级启动项（含 `org.muyu.boot-healthy.plist`） | 仅随 `BOOT.BIN` 更新 |
| `System/Library/Video/Plug-Ins` | 视频编解码插件视图 | 与 Iris VPU 用户态服务匹配 |

共用可写目录保持可写，仅通过开机脚本 `project-links.sh`（对标上游）维护指向 `/opt/muyu/...` 的符号链接，并清理失效的旧镜像悬空链接：

- `usr/local/bin/` → `opt/muyu/bin/`（保留软链）
- `Applications/` → `opt/muyu/Applications/`（保留按 `.app` 包粒度的软链）
- `Library/Displays/` → `opt/muyu/share/Displays/`（保留软链）
- `usr/local/libexec/`、`Library/PrivilegedHelperTools/` → `opt/muyu/libexec/`（不留旧链）
- `Library/LaunchDaemons/`、`Library/LaunchAgents/` → `System/Library/LaunchDaemons/`、`System/Library/LaunchAgents/`（不留旧链）
- `disabled-jobs` 变更记录写入 `/private/var/db/muyu-disabled-jobs`，确保新版移除某个禁用项后能够自动恢复 `launchctl enable`，且不触碰用户自主禁用的系统服务。

**哈希锁清单（`overlay-manifest.json`）** 契约：

- 顶层必填字段：`schema_version`（整数）、`build_id`（如 `26C5035r` 或核实后的 `26C62`）、`root_sha256`、`seed_sha256`、`project_sha256`、`trustcache_sha256`（均为 64 位小写 hex）。
- `mounts`：严格有序白名单，禁止包含 `..`、前导 `/` 或共用目录（如 `usr/local/bin`、`Applications`）。
- `relocated`：`old` → `new` 映射列表（制表符分隔导出为 `opt/muyu/share/relocated`），禁止链接目标逃逸 `/opt/muyu/`。
- `entries`：按路径字典序排列的常规文件与符号链接清单（`path`、`kind`、`mode`、`sha256` 或 `link_target`），打包前后必须逐项一致性校验；任何未登记文件导致构建失败。

### 2.3 构建期全量 Mach-O trustcache 校验契约

在既有 [macho_inventory.c](../../image/macho_inventory.c)（`MACHINV1` 格式、`O_NOFOLLOW` 防符号链接穿透）与 [trust_gate.py](../../image/trust_gate.py) 基础上，产品化构建门禁必须满足：

1. **全卷只读遍历**：一次性只读挂载并扫描 `OS`、`Preboot`（含 Cryptexes）、`Data` 空种子及 `Project` Overlay 全部常规文件中的 Thin/Fat Mach-O 切片，输出绑定 `root_sha256`、`seed_sha256`、`project_sha256` 的 `inventory.json`。
2. **CDHash 选型与去重**：解析 `LC_CODE_SIGNATURE`（`0x1d`）→ SuperBlob（`0xfade0cc0`）→ CodeDirectory（`0xfade0c02`），按 XNU 优先级 `sha384(4) > sha256(2) > truncated-sha256(3) > sha1(1)` 截取前 20 字节，与 Apple 静态 `apple.trustcache` 求差集后生成版本 2 自定义层并置顶拼接。
3. **窄排除名单**：仅允许排除 `image/trust_gate.py:signable_records()` 已审定的三类对象（GPU ISA `cpu=0x1000013, filetype=13`；`/image/OS/System/Library/Kernels/` 下的启动内核镜像；存在已签名 ARM64 切片时的未选中 x86 FAT 切片），并单列写入 `non-user-executable.json` 供审计。**任何无签名 ARM64 用户态 Mach-O 必须直接失败退出。**
4. **需补齐的两项构建期校验缺口**（当前仓库尚未强制实现）：
   - **adhoc 与 CodeDirectory 结构完整性校验**：除魔数检查外，须校验 `CodeDirectory.version >= 0x20100`、`codeLimit <= slice_size`、索引偏移无溢出，并显式区分 `CS_ADHOC`（`0x00000002`）与带 CMS 签名二进制，拒绝截断或伪造签名槽。
   - **16 KiB 页对齐审计**：检查 ARM64 用户态 Mach-O 各段 `vmaddr`/`vmsize`/`fileoff` 的 16 KiB（`0x4000`）对齐契约及 `CodeDirectory.pageSize`（`14` = 16 KiB，`12` = 4 KiB）。因 SM8635 Gunyah EL1 内核运行 4 KiB 页而用户态维持 16 KiB 地址布局，初期建议以“记录告警 + 阻断非对齐且缺失预期标志的可执行文件”方式上线，实机回归确认后再决定是否对全部文件硬阻断。
5. **载荷终验门禁**：校验 `BOOT.BIN` 的 `parts[2]` 字节级等于 `seed + project`，`parts[3]` 内全部 v2 trustcache 模块覆盖 `inventory.json` 中 100% 的可签名 `(cdhash, hash_type)` 二元组，缺一项即构建失败。

---

## 3. `26C5035r` → `26C62` 的 `desktop-kc-keep.txt` 差异及升级前置条件

> [!IMPORTANT]
> 本仓库目前仅锁存 `26C5035r`（见 [apple.lock.toml](../../pins/apple.lock.toml) 与 [kernel-build.lock.toml](../../pins/kernel-build.lock.toml)），本地**没有** `26C62` IPSW、`kernelcache.release.mac17j`、OS 卷或匹配版本的 KDK。以下全部 `26C62` 差异均来自对上游 `onepluspad-2pro-macos`（提交 `5e80a46`、`90c912a`、`a8490c7`）的静态对照，**尚未在 `muyu` 完成构建或实机验证**。

### 3.1 `kernel/config/desktop-kc-keep.txt` 逐行 diff

对比本仓 [desktop-kc-keep.txt](../../kernel/config/desktop-kc-keep.txt)（33 行）与上游 `onepluspad-2pro-macos` 同名文件（36 行）：

```diff
--- kernel/config/desktop-kc-keep.txt (muyu, 33 lines)
+++ onepluspad-2pro-macos/kernel/config/desktop-kc-keep.txt (upstream 5e80a46, 36 lines)
@@ -31,3 +31,6 @@
 com.apple.driver.AppleActuatorDriver
 com.apple.driver.AppleCredentialManager
 com.apple.driver.FairPlayIOKit
+com.apple.filesystems.smbfs
+com.apple.filesystems.nfs
+com.apple.filesystems.autofs
```

- **删除 / 修改**：无（第 1–33 行完全一致）。
- **新增**：仅 3 个网络/自动挂载文件系统 kext：
  - `com.apple.filesystems.smbfs`
  - `com.apple.filesystems.nfs`
  - `com.apple.filesystems.autofs`
- **关键事实澄清**：这 3 行新增**并非**由 `26C5035r` → `26C62` 升级引入！上游提交 `5e80a46`（日期 `2026-12-10`）早于 `26C62` 迁移提交 `90c912a`（日期 `2026-12-18`），而 `90c912a` 未改动 `desktop-kc-keep.txt`。上游说明 `smbfs`/`nfs`/`autofs` 的用户态（`mount_smbfs`、`smbutil`、NetFS 插件、`NetAuthAgent`、`mount_nfs`、`automountd`、`autofsd`）已在系统卷内，其内核依赖闭包会额外拉入 `com.apple.kext.triggers` 与 `com.apple.kec.Compression`。

### 3.2 上游 `26C5035r` → `26C62` 的核心变更（来自 `90c912a`）

1. **桌面底本集合（`pins/kernel-build.lock.toml` `[desktop_collection]`）**：
   - `build`: `"26C5035r"` → `"26C62"`
   - `member`: 仍为 `"kernelcache.release.mac17j"`
   - `sha256`: `d1003b5143ffd88439b4d45b6017f587171cfe6855660bed05370a2ea5db9fe9` → `7e467fe71f477b9ccdb9aa6381f0531cf604d407d7df9cbdf69d4e95937b109e`
2. **Apple 恢复镜像成员锁（`pins/apple.lock.toml`）**：
   - 上游将 13 个 IPSW 成员统一切换至 `26C62`（`UniversalMac_27.3_26C62_Restore.ipsw`）。本仓 [apple.lock.toml](../../pins/apple.lock.toml) 当前仍指向 `26C5035r`（并保留 `26A434` 作为辅助来源）。
3. **`[mac17j_segments]` 段偏移变化**（`__PRELINK_TEXT` 增 1 页、`__TEXT_EXEC` 增 2 页；上游称各段尺寸未变）：

| 段名 | 本仓 `26C5035r` | 上游 `26C62` | 偏移增量 |
| --- | --- | --- | --- |
| `__TEXT` | `0x4000` | `0x4000` | `+0x0` |
| `__DATA_CONST` | `0xdc0000` | `0xdc4000` | `+0x4000` |
| `__LASTDATA_CONST` | `0xf38000` | `0xf3c000` | `+0x4000` |
| `__TEXT_EXEC` | `0x4a10000` | `0x4a1c000` | `+0xc000` |
| `__KLD` | `0x549c000` | `0x54a8000` | `+0xc000` |
| `__LAST` | `0x54ac000` | `0x54b8000` | `+0xc000` |
| `__KLDDATA` | `0x58a4000` | `0x58b0000` | `+0xc000` |
| `__DATA` | `0x58ac000` | `0x58b8000` | `+0xc000` |
| `__BOOTDATA` | `0x5a20000` | `0x5a2c000` | `+0xc000` |
| `__PRELINK_TEXT` | `0x54b8000` | `0x54c4000` | `+0xc000` |
| `__PRELINK_DATA` | `0x5b04000` | `0x5b10000` | `+0xc000` |
| `__PRELINK_INFO` | `0x5b08000` | `0x5b14000` | `+0xc000` |
| `__PLK_TEXT_EXEC` | `0x5b0c000` | `0x5b18000` | `+0xc000` |
| `__PLK_DATA_CONST` | `0x5b10000` | `0x5b1c000` | `+0xc000` |
| `__PLK_LLVM_COV` | `0x5b14000` | `0x5b20000` | `+0xc000` |
| `__PLK_LINKEDIT` | `0x5b18000` | `0x5b24000` | `+0xc000` |
| `__LINKINFO` | `0x5d3c000` | `0x5d48000` | `+0xc000` |

### 3.3 `muyu` 升级到 `26C62` 的前置条件清单

若后续决策将 `muyu` 从 `26C5035r` 迁往 `26C62`（及同步评估是否采纳 `smbfs`/`nfs`/`autofs`），必须依次满足：

1. **输入与锁文件备齐**：在本地准备合法取得的 `26C62` IPSW 成员并复算全部 SHA-256，同步更新 [apple.lock.toml](../../pins/apple.lock.toml)、[kernel-build.lock.toml](../../pins/kernel-build.lock.toml)（含 17 项 `[mac17j_segments]`）及 [build-muyu-volumes.sh](../../tools/build-muyu-volumes.sh) 提示文案；新增主机一致性校验确保锁文件与所有 ABI JSON  fixture 指向同一 build 号。
2. **依赖闭包核实（针对 3 项新增文件系统 kext）**：在 `26C62`（或当前 `26C5035r`）的 `mac17j` 底本内确认 `com.apple.kext.triggers` 与 `com.apple.kec.Compression` 可被完整解析，且在 `muyu` 的 4 KiB 页 EL1 XNU 内核下无未定义符号或页大小假设冲突，方可加入 [desktop-kc-keep.txt](../../kernel/config/desktop-kc-keep.txt)。
3. **xHCI ABI 重导出**：重新从 `26C62` `mac17j` 提取并替换 [abi-26C5035r-mac17j.json](../../drivers/soc/usb/host/data/usb-xhci/abi-26C5035r-mac17j.json)，同步更新 [xhci-abi.py](../../drivers/soc/usb/host/tooling/k27/xhci-abi.py) 与 [PianoXhciHost.cpp](../../drivers/soc/usb/host/PianoXhciHost/PianoXhciHost.cpp) 引用，确认 `AppleUSBXHCI` 全部 vtable slot、PAC diversity、目标符号及实例大小与旧版一致或完成适配。
4. **Wi-Fi / 蓝牙 / 显示与私有布局逐项复核**：
   - [WifiApple80211.h](../../drivers/soc/wifi/PianoWifi/WifiApple80211.h)：复核 `IO80211` / `Skywalk` 类布局与扫描事件位契约（上游 `Sm8750AirLink` 对 10 个类做了地址重导）。
   - [OriginalAESABI.h](../../drivers/common/crypto/OriginalAESABI.h)：复核 `IOCryptoAccelerator` / `IOAESAccelerator` vtable 与尺寸。
   - [DiagnosticDataReadOnly.cpp](../../drivers/common/platform/DiagnosticDataReadOnly.cpp)：复核 MobileGestalt 等待的 IOService 类契约。
   - [KeyStoreStandIn.cpp](../../drivers/common/platform/KeyStoreStandIn.cpp) 与 [keystore.cpp](../../drivers/common/platform/tests/keystore.cpp)：复核 `26C62` OS 卷中各守护进程的 keystore entitlements。
   - [Sm8750Bluetooth.cpp](../../drivers/soc/bluetooth/Sm8750Bluetooth.cpp)：复核 `IOServiceNameMatching` 契约。
   - [NativeGopDisplay/UPSTREAM](../../drivers/soc/display/NativeGopDisplay/UPSTREAM) 与自动生成的 `IOMobileFramebuffer` 声明：在 `26C62` 下重新生成并对拍差异。
5. **KDK 与构建器兼容性**：本地 [kernel-build.lock.toml](../../pins/kernel-build.lock.toml) 当前固定 `Kernel_Debug_Kit_26.5.2_build_25F84.dmg`，如升级 `26C62` 须确认 XNU 补丁栈（[collection.py](../../tools/build-support/collection.py) 与 `kernel/patches/xnu-12377.121.6/`）在 `26C62` 语义下无回归。
6. **门禁与回归**：升级后必须通过 `tools/pr-check --full`、全量 Mach-O trustcache 构建期校验，并在**纯 RAM 临时启动**模式下完成基础桌面、UFS、显示、USB、Wi-Fi 与看门狗回归后方可考虑推广。

---

## 4. SM8635（`muyu`）待实机 / 原厂核实项

在启动任何写入型持久化开发前，以下事项均须以 `muyu` 实时 FDT / 原厂驱动模块 / 官方备份只读核查为准（未核实前**禁止**套用 SM8750 参数）：

| 类别 | 待核实内容 | 当前状态 |
| --- | --- | --- |
| PMIC `SDAM2` 布局 | `pmk8550@0 sdam@7100` PPID、可写偏移区间、原厂占用 cell（核对与 `0x48` 重启原因、`0x50..0x57` 睡眠预留、`0x62..0x65` USB 跟踪的冲突） | 待对照 `muyu` 实时 FDT/厂商模块核实 |
| DRAM 邮箱与 `cont_splash` | 4 KiB 未缓存保留内存 `mailbox_base` 物理地址及 `splash_base`/`splash_size`（不得覆盖 ABL DTB 或内核窗口） | 待核实 |
| `Stage 0` 按键与启动模式 | `pmxr2230`/PON 按键 PPID、active-high/low 位与去抖时序；ABL `/chosen/bootargs` 中充电与 recovery token | 待核实 |
| 看门狗 SMC | Gunyah 看门狗 PING SMC ID（上游 SM8750 使用 `0x86000007`）与默认超时阈值 | 待核实 |
| 原厂 `boot_a` AVB 属性 | `muyu` `boot_a` 的 AVB 算法、rollback_index/location、props、分区名，以及 ABL 在缺失 AVB 尾部时是否拒绝 `fastboot boot` | 待核实 |
| AVB 封包工具 | [boot-hook.py](../../tools/boot/boot-hook.py) 引用的 `tools/build-support/avbtool.py` 当前缺失，需明确合法来源与哈希锁定 | 缺失 |
| 信任缓存命名空间 | [trust_gate.py](../../image/trust_gate.py) 第 309 行 UUID 命名空间仍为 `onepluspad-2pro-macos:` | 待清理 |

---

## 5. 与 `tools/pr-check` 统一门禁的衔接

仓库已新增纯只读统一门禁脚本 [tools/pr-check](../../tools/pr-check)（单测见 [test_pr_check.py](../../tests/tools/test_pr_check.py)），用于在不修改工作区文件的前提下汇总规范与测试状态：

- `python3 -B tools/pr-check --list`（可搭配 `--quick` / `--full`）：仅打印阶段与命令，不执行。
- `python3 -B tools/pr-check --quick`（默认）：串联 `git diff --check`、`privacy-scan.py`、`check-doc-links.py`、`gen-status.py --check`、`check-local-paths.py`、`check-licenses.py`、`check-repo-integrity.py`、`check-porting.py`、`check-patch-series.py`、`check-pins.py`，并显式将 `host-tests` 标记为 `SKIP`。
- `python3 -B tools/pr-check --full`：在 `--quick` 基础上追加 `tools/host-tests.py --all`（注意：无参调用 `host-tests.py` 仅列出测试而不执行）。
- `--diff BASE` / `--staged`：分别透传给 `privacy-scan.py` 与 `git diff --check`；所有子进程均注入 `PYTHONDONTWRITEBYTECODE=1` 与临时 `PYTHONPYCACHEPREFIX`，防止 `py_compile` 或导入在仓库内残留 `__pycache__/`。
- 任一阶段缺失脚本或返回非零时，仍继续执行其余阶段并输出完整 `PASS` / `FAIL` / `SKIP` 汇总表，最后以非零退出码返回（中断退出 `130`）。
