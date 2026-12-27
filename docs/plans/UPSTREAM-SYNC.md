# 上游同步总览与分类（UPSTREAM-SYNC）

本文记录 `xiaomipad7pro-macos`（muyu / SM8635）与六个上游仓库的 **blob-hash 分叉点**、三层归属（[`layers.toml`](../../layers.toml)）以及上游PR/提交的分类评估。

分类标签：
- **已有**：当前仓库已包含完全相同或直接合入的改动
- **等价**：当前仓库已用本地实现达成相同目标（无需再移植）
- **直接移植**：可通过 `tools/upstream-diff` 或 `tools/upstream-sync/sync.py` 干净迁入
- **改写后移植**：逻辑有价值，但需适配 SM8635 / muyu / 现有接口
- **不适用**：针对其他 SoC（如 SM8750 / SM8550）、不同架构或已排除的功能

## 1. 分叉点与仓库状态汇总

| 上游仓库 | 本地 ref | HEAD（commit / tag） | 分叉点 / 最近祖先 | blob 匹配 | exact-path 匹配 | 角色 |
| --- | --- | --- | --- | --- | --- | --- |
| `yzddmr6/onepluspad-2pro-macos` (erhai) | `~/muyu-ref/erhai-full` | `190aa67f` (`v0.14.0`) | `821a644b`（2026-12-09） / path 峰值 `47bb61bf` | 706 | 496/2695 (`513/2549` @ `47bb61bf`) | L0 主结构祖先 |
| `UniXNU/UniXNU` | `~/muyu-ref/UniXNU` | `733ec93c` (PR #411) | `647db5f1`（2026-10-19） | 42 | 0/678 | 间接祖先（经 erhai / xiaomipad8pro） |
| `UniXNU/Adreno740` | `~/muyu-ref/Adreno740` | `0bd6c5e4` (PR #39) | `c6cb924f`（2026-11-03） | 34 | 34/106（`Adreno740/` 子树） | L0 KMD 祖先 |
| `UniXNU/NativeMetal` | `~/muyu-ref/NativeMetal` | `24d15979` (PR #88) | 已 pin 于 `24d15979` | — | 13 个本地补丁 | L0 用户态（已对齐 HEAD） |
| `UniXNU/Ath12kWifi` | `~/muyu-ref/Ath12kWifi` | `aa9a1b02` (PR #26) | 无直接分叉 | 0 | 0/296 | **参考上游**（同芯片 WCN7850） |
| `UniXNU/QcaBluetooth` | `~/muyu-ref/QcaBluetooth` | `2e10ce0c` (PR #10) | 无直接分叉 | 1 | 1/48 | **参考上游**（同芯片 WCN7850） |

> 注：以上所有仓库均已 unshallow（`UniXNU-sheng` 保持 shallow 作包布局与 `Wifi*.{h,cpp}` 参考）。

## 2. 同步基础设施

- **`layers.toml`**：将仓库内全部 1,540 个 tracked 文件唯一划分为 `L0`（上游 + patch queue）、`L1`（SM8635 SoC 共享层）、`L2`（muyu 设备层 + 文档/工具/测试），并在 `[references]` 注册 `Ath12kWifi`、`QcaBluetooth`、`UniXNU-sheng` 为参考上游（不替换 `PianoWifi` / `Sm8750Bluetooth`）。
- **`tools/checks/check-layers.py`**：校验 `layers.toml` 覆盖率（0 未分类）并在传入 `--refs-dir` 时报告 L0 漂移。已以 `--info`（非阻塞）方式接入 `tools/pr-check`。
- **`tools/upstream-diff`**：源自 erhai `tools/upstream-diff`，扩展支持 `drivers/`、`userland/`、`image/`、`tools/` 以及本仓库 `ORIGIN.toml` 的 `[files]` 重命名映射。
- **`tools/upstream-sync/sync.py`**：三方逐文件合并引擎（`ours unchanged -> take theirs`、`theirs unchanged -> keep ours`、`both changed -> git merge-file`），支持排除 SoC 目录与 JSON 冲突报告，附 11 项宿主单元测试（`tools/upstream-sync/tests/test_sync.py`）。

## 3. erhai（`onepluspad-2pro-macos`）

`821a644b` → `190aa67f`（`v0.14.0`）共 **577 个 first-parent 提交**。重点变化分类：

| 主题 / 提交 | 分类 | 说明 |
| --- | --- | --- |
| `tools/upstream-diff` 与 `ORIGIN.toml` 规范 | **已有** | 已在本分支采纳并扩展 `[files]` 映射 |
| `397ba248` EL0 fast-trap（`mach_absolute_time` / `mach_continuous_time`） | **改写后移植** | 需结合 XNU 12377.121.6 补丁栈与 `ux1-timebase` 评估 |
| `a1ee0762` / `af3d273b` / `21140f70` / `715577a5` UFS per-bank SMMU ASID、Auto-Hibern8、coherent DMA 测试 | **改写后移植** | 需对照 SM8635 DTS 核实 UFS 一致性属性与 ASID 分配 |
| `b4acdf49` boot: SM8750 CPU cluster/core 拓扑与频率 ADT | **不适用** | SM8750 拓扑；SM8635 需使用自身 CPU 集群表 |
| `bf8b4fa0` wifi: `Sm8750AirLink` enable/disable 队列与链路状态 | **改写后移植** | 可参考并合并到 `PianoWifi` / `WifiLink` |
| `f083c8bf` display: `FrameInfo` key 协商与经典通知 | **改写后移植** | 需与当前 `PianoDpu` 120 fps 稳定基线核对 |
| `d3bf800c` / `0dfb8fe8` metal: argument buffer sampler、raster order group fetch 顺序 | **改写后移植** | 当前使用 `NativeMetal` V2；确认是否已由 upstream NativeMetal 覆盖 |
| `619ba8cc` boot/menubar: one-shot fastboot mailbox | **改写后移植** | 需检查 Stage 0 mailbox 与 muyu ABL 兼容性 |
| `1bb5278f` / `724aac6b` / `2dd53c61` 等 on-tablet installer 体系 | **不适用** | erhai 专属平板端安装器，不在当前重构范围内 |

## 4. UniXNU 核心（`UniXNU/UniXNU`）

| 主题 / PR | 分类 | 说明 |
| --- | --- | --- |
| `d60f25b` PR #409 `fix/native-rodata-arm-vm-init` | **改写后移植** | 需结合本仓库 XNU 补丁栈核实是否影响 rodata 映射 |
| `748b5f7` / `733ec93` PR #411 `bump-nativemetal-24d1597` | **已有** | `pins/native-metal-v2.lock.toml` 已锁定 `24d15979` |
| `UniXNU` early `Toml.c` / build-driver | **等价** | 本仓库通过 erhai 分支与本地 `tools/` 维护 |

## 5. Adreno740 KMD（`UniXNU/Adreno740`）

当前 `drivers/soc/gpu/drivers/Adreno740/` 与上游 `c6cb924f` 有 34 个文件完全一致、31 个文件有本地漂移、5 个本地新增文件。

| 上游 PR / 提交 | 分类 | 说明 |
| --- | --- | --- |
| PR #36（`a8a41de`）物理页索引与 alias preflight | **已有** | 已按 `ORIGIN.toml` 选择性移植（含 `NativeAdrenoPhysPageIndex.h` / `NativeAdrenoVmAlias.h`） |
| PR #37（`fabdf17`）coherent imports 与两阶段 retirement | **已有** | 已按 `ORIGIN.toml` 选择性移植 |
| PR #38（`5c79c4f`）SMMU 观测有限重试 | **已有** | 已按 `ORIGIN.toml` 选择性移植 |
| PR #39（`00fb7c3`）`refactor/unixnu-v2-16k-nativemetal`（`gpu_render_sched` / GL broker） | **不适用** | `ORIGIN.toml` 明确排除；muyu 走 NativeMetal V2 + 双环恢复路径 |
| PR #29 / #30 / #32（`be70fb1` / `7972a72` / `18384cb`）提交失败保留快照、GPU 故障隔离、pool 零填充移出锁 | **改写后移植** | 建议逐项与本地双环恢复逻辑比对后筛选合入 |

## 6. NativeMetal（`UniXNU/NativeMetal`）

[`pins/native-metal-v2.lock.toml`](../../pins/native-metal-v2.lock.toml) 已直接 pin 在上游 `main` 的 HEAD（`24d15979cf470f90b312c2c5db42f41a80638e0b`，含 PR #78/#79/#80/#81/#82/#84/#85/#87/#88），本地仅维护 `userland/native-metal-v2/patches/` 下 13 个针对 A735/muyu 的补丁。

| 补丁 / 上游 PR | 分类 | 说明 |
| --- | --- | --- |
| PR #78–#88（UBWC4、WS async 解耦、RAII guard 等） | **已有** | 已包含于当前 pin `24d15979` |
| 本地补丁 `0001`–`0005`（A735 `0x43030b00`、1.5 MiB GMEM、UBWC4 scanout、HW VSC） | **等价** | muyu/A735 专属硅片配置，保留在 patch queue |
| 本地补丁 `0006`–`0013`（sysctl、shader cache、WS drain、`ir3_spill` guard） | **等价** | 本地性能优化与稳定性补丁，保留在 patch queue |

## 7. Ath12kWifi 与 QcaBluetooth（WCN7850 参考上游）

详细逐模块对比见 [`docs/WIFI-BT-UPSTREAM.md`](../archive/WIFI-BT-UPSTREAM.md)。两者均以 `role = "reference-only"` 登记于 [`layers.toml`](../../layers.toml)，**不替换**本仓库现有 `PianoWifi` 与 `Sm8750Bluetooth` 基座。

| 上游 PR | 分类 | 说明 |
| --- | --- | --- |
| `Ath12kWifi` PR #13（`wpa1-tkip-sae`） | **改写后移植** | 重点参考 SAE / `ec_sae_test.c` |
| `Ath12kWifi` PR #18 / #23 / #26（AWDL / AirDrop / STA ROC throttle） | **改写后移植** | 评估并对照 `PianoWifi/AwdlContract.h` 与 `UniXNU-sheng/package/WifiAwdl*.{h,cpp}` |
| `Ath12kWifi` PR #20（`mhi-m3-platform-sleep`） | **改写后移植** | M3 睡眠/唤醒状态机参考 |
| `Ath12kWifi` PR #21（16K refactor） | **不适用** | 针对 UniXNU v2 16K 接口重组，本仓库保持 `PianoWifi` 架构 |
| `QcaBluetooth` PR #2 / #3 / #4 / #6（extended discovery、classic inquiry、LE event mask） | **改写后移植** | 核对 `HciH4.h` / `QcaCodec.h` 与 macOS 27.3 daemon 交互 |
| `QcaBluetooth` PR #7（`wifi-awdl-le-scan-coex`） | **改写后移植** | AWDL 与 LE scan 共存策略及 `coex_test.c` |
| `QcaBluetooth` PR #10（`pagesize-16k-signing`） | **不适用** | 本仓库使用自有打包/签名流水线 |
