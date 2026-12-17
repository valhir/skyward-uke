# WCN7850 RXDMA：Boot 81–Boot 88 收尾（第 61–83 节）

> 本文由 [主索引与兼容锚点](WIFI-QWZ-RXDMA.md) 拆分而来；章节编号与原记录保持一致。

<a id="61-boot-81a-实机结果c19c4c0-mlo-tlv-0x26-修正首发-piano-wifi-fwlog0q6peek1device-verified2026-12-14"></a>
## 61. Boot 81a 实机结果（`c19c4c0` MLO TLV `0x26` 修正首发 + `piano-wifi-fwlog=0`、`q6peek=1`，`device-verified`，2026-12-14）

在获得用户明确实机授权后，使用 §60 构建的 `boot81a-mlo-fix`（历史构建清单目前不在本机归档） 对平板执行单次受控 **Boot 81a** 实机测试（单变量测试 `c19c4c0` 修复后的原厂对称 MLO TLV `0x26` `{0,2,0,1,1,1}` + `piano-wifi-qmi-stock=1`，`piano-wifi-fwlog` 保持默认 `0`）。

### 61.1 实机镜像校验、日志指纹与恢复核验（已证实）

- **测前与测中 `macos_esp`**：测前平板 `macos_esp` 为 `full-interactive`（SHA-256 `f5cb9e74416b4d135eec522af346eb37df640c0205a0099e1024ddb7273ecf6a`，已 APFS 克隆备份至 `../muyu-build/boot81a-mlo-fix/backup-orig` 并校验 `esp.img`/`esp.simg` OK）；刷入 Boot 81a 后实机核对 `macos_esp` == `7cb10b2efddd51018f7c77b0243cce33e9195f7bbffa7a90a48bed52a85723eb`。
- **捕获私有日志**：
  - `../muyu-private-dump/boot81a-xnu.log`：`263,841` bytes，SHA-256 `a8dbcd3fd6fa399fe83790a6153c99860708560d5dc1ebce28a9b88dba3ab439`。
  - `../muyu-private-dump/boot81a-wifi.log`：`113,923` bytes，SHA-256 `823ad6a43fb732fb820f958aaa205b3545d6da30ce330839449880cee5cea5b2`。
- **测后立即恢复**：立即执行 `run.zsh restore` 将 `macos_esp` 恢复至 `f5cb9e74416b4d135eec522af346eb37df640c0205a0099e1024ddb7273ecf6a`，平板回到 Android `_a`（`sys.boot_completed=1`）并实机核对完整 SHA-256 一致。

### 61.2 QMI、扫描与 `q6peek` 核心对照（已证实）

| 观测阶段 | 实测关键读数（`boot81a-wifi.log`） | 与 Boot 79 / Boot 80 对照结论 |
| :--- | :--- | :--- |
| Level 5 QMI（Run 1 / Run 2） | Run 1 `28 req / 28 rsp / 1 unexpected (0x0021)`, Run 2 `28 req / 28 rsp / 3 ind / 36 shadow / 0 unexpected`, `mlo=1 feat=0x6 cal_done=1 stock_qmi=1` | 修复 `stockQmi` MLO TLV `0x26` 后 QMI 双阶段全无错完成 |
| `before-scan` `q6peek` | `r2(rx1=0x18/0 rx0=0x10/0 rx3=0x18/0 dst0=0/0)`, `tp(rx0=0 rx1=0 rx3=0 dst0_hp=0)`（`2 ms rc=0`） | 与 Boot 79 / Boot 80 一致 |
| Level 6 扫描 | `3` 信道扫描完成（`+6109 ms`），`12 management frames`（`0 unreadable`），`8 BSSs` | `rxdma ctl88` / UMAC H2+H3 / H4 照旧齐整 |
| `after-scan` `q6peek`（`+6116 ms`） | `r2(rx1=0x30/0 rx0=0x28/0 rx3=0x30/0 dst0=0x90/0x60)`, `tp @0x0147f300 = [0, 0, 0x14, 0x18, 0, 0, 0, 0]` (`rx0=0x18`, **`rx1=0`, `rx3=0`**, `dst0_hp=0x90`) | **`rx1_tp=rx3_tp=0` 与全 `5` RXDMA SRC 环 `R2.tp=0` 仍原样复现**（`rx0_tp == (rx0_hw_hp - 0x10) mod 0x40`） |
| Level 7 退出 | 本轮 `8 BSSs` 未命中目标 AP（`no matching AP in scan`），`step 701` 等待 `10011 ms` 后于 `FAILED at stage 718` 退出（未进 `VDEV_START`/`line#845`） | `tools/wifi/boot/wifi-boot-matrix.py --check` 解析 `boot81a` 为 `scan ok`，零未解析日志 |

- **已证实**：在 `stockQmi=1` 下修复为与 `cnss2.ko` 逐字节对称的 MLO TLV `0x26`（`c19c4c0`）并经实机 **Boot 81a** 验证后，**`rx1_tp = rx3_tp = 0` 与 `R2_TP = 0` 依然复现**，从而正式排除“此前 `stockQmi=1` MLO TLV `0x26` 错位”作为 `rx1_tp=rx3_tp=0` 单因。
- **推断/仍未知**：主机端所有已知 L2–L6 静态配置与 MLO QMI 差异均已实机或离线排除后，下一条实机可观测路径为已打包好的 **`../muyu-build/boot81b-fwlog/image`**（开启 `piano-wifi-fwlog=3`，即 `sendIni=1` + 捕获 Q6 `0x1d011`/`0x1d003` 事件）或对未入窗 Q6 ROM 只读转储，须待用户明确授权后执行。

```sh
python3 tools/wifi/boot/wifi-boot-matrix.py --check --min 76
```

---

<a id="62-boot-81b-实机结果piano-wifi-fwlog3sendini1-q6-0x1d011-diag-有界捕获与-q6peek1device-verified2026-12-14"></a>
## 62. Boot 81b 实机结果（`piano-wifi-fwlog=3`：`sendIni=1` + Q6 `0x1d011` diag 有界捕获与 `q6peek=1`，`device-verified`，2026-12-14）

在用户授权后，使用 §60 构建的 `boot81b-fwlog`（历史构建清单目前不在本机归档） 对平板执行单次受控 **Boot 81b** 实机测试（同份 KC `354404f4b4150d3d109d03822e91b039bceb6fa668007088f923d061936c85eb`，在 Boot 81a 基础上仅开启 `piano-wifi-fwlog=3`，同时启用 bit 0 `sendIni=1` 与 bit 1 `captureFwlog`）。

### 62.1 实机镜像校验、日志指纹与恢复核验（已证实）

- **测前与刷机后 `macos_esp`**：测前平板 `macos_esp` 保持 `full-interactive`（`f5cb9e74416b4d135eec522af346eb37df640c0205a0099e1024ddb7273ecf6a`）；刷入 `boot81b` 后实机核对 `macos_esp == f170159b20049fb23a21a43714640c1fb363f0b4f55c39e619dbb22e189b0fb4`。
- **捕获私有日志**：
  - `../muyu-private-dump/boot81b-xnu.log`：`259,437` bytes，SHA-256 `561c665f2640407d2c81c2fd21a3b827d2c536583321090306e2ae6c335804dc`。
  - `../muyu-private-dump/boot81b-wifi.log`：`119,492` bytes，SHA-256 `781c4a2e858322af2df51099cae7c64c5962dbe4a9201afb7dcf6ff964d05da0`。
- **测后立即恢复**：立即执行 `run.zsh restore`，实机核对 `macos_esp` 完整恢复至 **`f5cb9e74416b4d135eec522af346eb37df640c0205a0099e1024ddb7273ecf6a`**（Android `_a`，`sys.boot_completed=1`）。

### 62.2 QMI INI (`0x002f`)、`fwlog` (`0x1d011`) 与 `q6peek` 对照（已证实）

| 观测阶段 | 实测关键读数（`boot81b-wifi.log`） | 实机证实含义 |
| :--- | :--- | :--- |
| Level 5 QMI（`sendIni=1`） | `options: fwlog 0x3`；Run 2 `step 515: answer to 0x002f (transaction 27) after 2 ms: result 0 error 0 (accepted)`（`29 req / 29 rsp / 3 ind / 36 shadow / 0 unexpected`） | **QMI `0x002f` INI 下发被固件明确接受** |
| `before-scan` | `r2(rx1=0x18/0 rx0=0x10/0 rx3=0x18/0 dst0=0/0)`, `tp(rx0=0 rx1=0 rx3=0 dst0_hp=0)`；`fwlog before-scan: total 0 (diag 0 dbg 0) bytes 0` | 扫描前零 `0x1d011`/`0x1d003` 事件 |
| Level 6 扫描 & `fwlog` | `3` 信道扫描完成（`14` 管理帧 / `8 BSSs`）；WMI `events by identifier` 首次出现 **`0x1d011 x29`**；`fwlog after-scan: total 29 (diag 29 dbg 0) bytes 42716 range 5..29`（`tlv=0x11`、`1444..1484 B`、头 8 字恒为 `0 0 4 0x10018568 0 0x20004 0x132a6 0`） | **`sendIni=1` 成功打开 Q6 WMI diag 事件流**，头 `8` 字为二进制 `diag` 封装头（无 `0x1d003`） |
| `after-scan` `q6peek` | `r2(rx1=0x34/0 rx0=0x2c/0 rx3=0x34/0 dst0=0x90/0x70)`、`tp @0x0147f300 = [0, 0, 0x14, 0x18, 0, 0, 0, 0]` 紧接着实得 `tp(rx0=0x1c rx1=0 rx3=0 dst0_hp=0x90)` | **开启 `sendIni=1` + `0x002f` 仍复现 `rx1_tp=rx3_tp=0` 与 `R2_TP=0`** |
| Level 7 退出 | 本轮 `8 BSSs` 无匹配 AP，`step 701` 等待 `10009 ms` 后于 `FAILED at stage 718` 退出 | `tools/wifi/boot/wifi-boot-matrix.py --check` 解析 `boot81b` 为 `scan ok`，无未解析日志 |

- **已证实**：(1) `piano-wifi-fwlog=3` 在实机同步验证了 QMI `0x002f`（`accepted`）及有界 `fwlog` 环形捕获（`29` 条 `0x1d011`、共 `42,716 B`）；(2) **正式排除“`sendIni=0` 未发 QMI `0x002f` INI”作为 `rx1_tp=rx3_tp=0` 与 `R2_TP=0` 单因**。
- **推断/仍未知**：主机侧已知静态/协议差与 `stockQmi`/`sendIni` 均已逐一排除；若不解析 `0x1d011` 后续 `1.4 KB` 二进制 diag 帧，唯一确定性根因定位入口为 **Android 零重启只读采集缺失的 Q6 ROM 代码段**（如 `0x01f2c348` 等 `amss28` 未入窗段）直读 `rx1`/`rx3` `tp_addr` 写回函数条件。

```sh
python3 tools/wifi/boot/wifi-boot-matrix.py --check --min 76
```

---

<a id="63-离线参考物料归档woa-fastconnect-78001043921500cab-拆解与-data20msc-rom-诊断字典匹配纯离线2026-12-14"></a>
## 63. 离线参考物料归档：WoA FastConnect 7800（`1.0.4392.1500`）CAB 拆解与 `Data20.msc` ROM 诊断字典匹配（纯离线，2026-12-14）

- **来源与仓外归档路径**：Microsoft Update Catalog `Qualcomm Communications Inc. - Net - 1.0.4392.1500`（Update ID `d8265830-14dc-43bb-9a44-33e654974577`，CAB SHA-256 `5b2933f8c066c392cc70a30cf65e96207d4e5cdc6d0e20fb2bbe998234494a41`，来自 WoA 通用打包 `UkeWoA_WiFi_ARM64_FastConnect7800_20261213.zip`；其 `README.txt` 注明尚未在平板 Windows 读取完整 `SUBSYS` ID，不适配小米板级 BDF）。按仓外隔离原则，仅从 CAB 提取 `3` 份具离线逆向/交叉对照价值的物料至 `../muyu-private-dump/woa-fastconnect7800-1.0.4392.1500/` 并写入 `SHA256SUMS`。

| 文件名 | 大小（bytes） | SHA-256 | 定位与适用边界 |
| :--- | ---: | :--- | :--- |
| `Data20.msc` | `1,510,137` | `44f472870771bb5022764e62e29c1f5625d53b47b0e0a79cd86849b5a446bbaa` | Q6 固件二进制诊断日志（`WMI 0x1d011`）解码字典；`VERSION:268535144`（`0x10018568`）；共 `15,007` 条解析词条，其中 `13,503` 条 `ID 16384..30280` 属 WCN7850 v2 硅片 Q6 ROM 共用词条（覆盖 `whal_sring_patch.c`、`whal_recv_recovery.c`、`whal_error_handler.c`、`wal_rx_recovery_control.c`、`wal_rx_fast.c` 等），`1,504` 条 `ID 0..1503` 属 Windows 分支 `WLAN.HMT.1.1.c5` RAM patch（与原厂 `2.0.c2` 不保证 1:1 对应） |
| `qcwlanhmt8380.sys` | `3,867,488` | `6088b3f894be99a83fcb0badd2393218473810252b66416803a479e9b7f155fd` | 高通 Windows ARM64 官方 `TARGET_TYPE_WCN7850` 独立驱动（单文件合入 MHI、QMI WLFW、DP/SRNG/RXDMA、HTT、WMI，保留 `dp_rxdma_ring_config`/`hal_srng_setup`/`htt_h2t_rx_ring_cfg`/`tp_addr`/`wlfw_*` 等字符串），可作脱离 Linux/Android `cnss2` 平台层的跨 OS 离线交叉参照（无 PDB 符号，优先级低于原厂 Android 基线） |
| `wlanfw20.mbn` | `6,082,624` | `74f2ffde049d523cba7bc7660f4d9806110bbe1d1ecac9565f50028652a861f3` | `WLAN.HMT.1.1.c5-00310-QCAHMTSWPL_V1.0_V2.0_SILICONZ-1`（同变体 `7850.wlanfw.eval_v2_TOQ`），仅作与原厂 `amss20.bin`（`WLAN.HMT.2.0.c2-00035`）的离线反汇编差异对照 |

- **已证实关键交叉匹配**：
  1. `Data20.msc` 的 `VERSION:268535144`（`0x10018568`）与平板原厂 `amss20.bin`（偏移 `0xdf098`：`0x10018568` / `0x000132a6`）、CAB 内 `wlanfw20.mbn`（偏移 `0xe8098`：`0x10018568` / `0x000132a6`）以及 **Boot 81b** 实机捕获的 `29` 条 `0x1d011` WMI diag 封装头（`00000004 10018568 00000000 00020004 000132a6`）完全一致。
  2. 当前 Boot 81b 仅打印每条 `0x1d011` 前 `8` 字（`kFwlogWords=8`，仅含外层版本头）；后续如需查看 Q6 内部运行期日志，只需扩展导出 `0x1d011` 完整 `tlv=0x11` 载荷，即可直接用 `Data20.msc` 解码全部 ROM 词条。
- **明确边界**：CAB 内 `bdwlan*.elf` 全为 PC OEM 模组（NCM825/NCM865A）配置、不含小米 `bd_o81.elf`，`wlanfw20.mbn` 与 `bdwlan*.elf` **严禁**直接替换平板 `modem_a` 原厂固件；`Install-WiFi.*`/`*.inf`/`*.cat` 对 macOS 移植无用未归档。

---

<a id="64-零重启-hyperos-只读补采候选-r1-缺失-q6-rom-窗与-boot-81b-0x1d011-交叉闭环device-verified-采集-host-verified-离线反汇编2026-12-14"></a>
## 64. 零重启 HyperOS 只读补采：候选 R1 缺失 Q6 ROM 窗与 Boot 81b `0x1d011` 交叉闭环（`device-verified` 采集 + `host-verified` 离线反汇编，2026-12-14）

在 §63 归档 WoA 离线字典并由 Boot 81a/81b 实机排除 MLO TLV `0x26` 与 `sendIni=0` 后，按零重启白名单流程对停在 HyperOS Android `_a`（`macos_esp` 保持 `f5cb9e74416b4d135eec522af346eb37df640c0205a0099e1024ddb7273ecf6a` 原封不动）执行候选 **R1** 只读补采，并完成 `100%` 纯离线 Hexagon 反汇编与脚本固化（[`tools/wifi/firmware/wifi-q6rom-rxdma-r1-xref.py`](../tools/wifi/firmware/wifi-q6rom-rxdma-r1-xref.py)）。

### 64.1 零重启白名单只读采集实证（`device-verified`）

- **仓外输出目录**：`../muyu-private-dump/android-q6rom-rxdma-r1-20261214/`（`12` 项只读读取、总计 **`30,336 B`**、`mem_type=0x25`，`0` 写入、`0` 重启）。
- **一致性与零扰动校验**：全部 `12` 次读取 `rc=0`、`hard=0`、`soft=0`、`wifi_ok=True`；首尾探针 `probe_hi == probe_hi_end == 4ddb9308348b...`；采完已清理 `/data/local/tmp/athdiag`，`macos_esp` 校验仍为 `f5cb9e74416b4d135eec522af346eb37df640c0205a0099e1024ddb7273ecf6a`。

| 文件 | Q6 VA 范围 | 大小（B） | SHA-256（前 16 位） | 主要涵盖入口 / 用途 |
| :--- | :--- | ---: | :--- | :--- |
| `probe_hi.bin` / `probe_hi_end.bin` | `0x0147f000+0x40` | 64 | `4ddb9308348bdf66` | 前后只读探针全等 |
| `w_1f20800.bin` / `w_1c92c00.bin` | `0x01f20800..1800`, `0x01c92c00..3400` | 4096 / 2048 | `cd2eda3542c25c1d` / `90ea297c368e11dc` | `HAL_SRNG` 虚表尾 `+0xa8..+0xdc`（`14` 槽）及 `0xe0906000/9000` |
| `w_1e56000.bin` / `w_1e57000.bin` | `0x01e56000..0x01e58000` | 4096 / 4096 | `c187d67e68f1033f` / `00a726e21810e8d3` | `w_e54800` 续段（`0xe090f008`、`0xe0954140`、`0xf30041a0..5580`） |
| `w_1c1fb00.bin` / `w_1c21200.bin` | `0x01c1fb00..0200`, `0x01c21200..1900` | 1792 / 1792 | `13b5e1a3aa227452` / `6cfdd4a3c371d999` | 填平 `w_1c1eb00..w_1c21900` 间空隙 |
| `w_1c23000.bin` / `w_1c24000.bin` | `0x01c23000..0x01c24800` | 4096 / 2048 | `71d7da114f6b59d0` / `89e3183dd287133a` | `0x01c23b28` (`0xe094afc0`) 与 `0x01c24020`（`w_c94400` 跳转目标） |
| `w_1c4b000.bin` / `w_1e43c00.bin` | `0x01c4b000..c000`, `0x01e43c00..4400` | 4096 / 2048 | `1a4d275a23cf83c8` / `e20da8d59a3064e5` | `line#845` 助手 `0x01c4be38` 与 `tp_addr` 槽分配器 `0x01e43ff0` |

### 64.2 纯离线 Hexagon 反汇编核心证实（`host-verified`）

1. **`HAL_SRNG` 虚表 `+0xa8..+0xdc`（`14` 槽）全部归因 `WFSS_PMM` 休眠保持（零 `tp_addr` 写回）**：`+0xa8`/`+0xac`/`+0xb0`/`+0xb4`/`+0xb8`/`+0xbc`/`+0xc0`/`+0xc4`/`+0xc8` 仅读写 `0xe0b42054`/`58`/`5c`/`60`/`6c`/`74`/`a0` 与 `0x01532780`，`+0xcc..+0xdc` 为调用 `0x01f21894` 与 `0x0141d0b8..dc` 的 PMM 存/取钩子。
2. **`tp_addr` 槽分配器（`0x01c9488c` -> `0x01e43ff0`）与 `line#845` Refill 助手（`0x01c4be38`）闭环**：
   - `0x01e43ff0` (`r7 = *(0x0141d878)` -> `0x01e43ffc` + `0x01e44194`) 为通用位图/空闲表分配器，以 `ct0` 从 `pool+0x48` 位图分配 `pool+0x20 + idx * pool+0x8` 槽位；`0x01c9488c` 在 `rx0`/`rx1`/`rx3` 三环统一分配 `4 B` SRAM `tp_addr` 并写 `0`。
   - `0x01c4be38` 检查 `*(r18+0x614)`/`*(r18+0x34c)`/`*(r18+0x2d4)` 并调用 `0x01e5504c`/`0x01e550f4`（SRNG `+0x20/+0x28`）与 `*(r18+0xcb4)` 门槛以完成 `line#845` 前的缓冲补给。
3. **`hal_srng_advance_tp` (`0x01e5582c`) 零新增调用者与 Boot 81b `0x1d011` 头证实**：`0x01c24020` 转入 `0x01e557a8`（`+0x74`），全 `10` 个 R1 新窗内对 `0x01e5582c` 仍为 **`0` 处直接调用**；另证实 Boot 81b `0x1d011` 头 `0x10018568` / `0x000132a6` 精确对应 `amss20.bin` `seg[14] @0x01405090 = {1, 0xe3, 0x10018568, 0x000132a6}` 与 §63 `Data20.msc` 版本一致。

- **已证实**：至此 `amss20` 及已采 `36` 块（`122,496 B`）Q6 ROM 窗中，**主机侧可控静态与 `HAL_SRNG` 虚表机制全量清零**。
- **推断/仍未知**：由于不解析 `0x1d011` `1.4 KB` 载荷内究竟上报了哪一条 `Data20.msc` 事件，Q6 内部在运行期跳过/阻塞 `rx1`/`rx3` `tp_addr` 推进的具体固件条件仍未知；下一步可在 `boot82` 导出完整 `0x1d011` `tlv=0x11` 二进制流配合 §63 `Data20.msc` 解码，或继续顺 `0x01e4` / `0x01c1e` 等零重启只读窗追索。

```sh
python3 tools/wifi/firmware/wifi-q6rom-rxdma-r1-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/q6rom-rxdma-r1-report.json
```

---

<a id="65-纯离线筹备boot-82栈安全-piano-wifi-fwlog-bit-2-tlv0x11-全量载荷捕获data20msc-离线解码器与持久化-kc镜像包host-verified2026-12-14"></a>
## 65. 纯离线筹备：Boot 82（栈安全 `piano-wifi-fwlog` bit 2 `tlv=0x11` 全量载荷捕获、`Data20.msc` 离线解码器与持久化 KC/镜像包，`host-verified`，2026-12-14）

结合 §62（Boot 81b 首次触发 `29` 条 `0x1d011` diag）与 §63–§64（`Data20.msc` 版本 `0x10018568` / `0x11038136`、含 `13,503` 条 WCN7850 ROM 词条），本节以 **`100%` 纯离线**方式完成 **Boot 82** 筹备（零 `adb`、零刷机、`macos_esp` 保持 `f5cb9e74416b4d135eec522af346eb37df640c0205a0099e1024ddb7273ecf6a` 于 HyperOS `_a` 原封不动）。

### 65.1 栈安全 bit 2 全量载荷捕获与离线解码器（本地提交 `3f1584a`，`host-verified`）

- [`WifiLink.h`](../drivers/soc/wifi/PianoWifi/WifiLink.h) / [`PianoWifi.cpp`](../drivers/soc/wifi/PianoWifi/PianoWifi.cpp)：为保护 `16 KiB` 内核线程栈（`linkReset` 会调用 `renew(link)`），全量 `32 KiB` 缓冲置于全局静态 BSS `gFwlogFullBuf[kFwlogFullMaxBytes]`（默认未挂接）；仅当启动参数 `piano-wifi-fwlog` 置位 bit 2（Boot 82 使用 `7` = bits `0|1|2`）时将 `options.fwlogFullBuf`/`fwlogFullCap` 指向 `gFwlogFullBuf`，`Link` 内仅增 `FwlogFullMeta[24]` 与偏移计数（`sizeof(Link) < 12288` 静态断言通过）。`dumpFwlog` 增量以 `fwlogfull` 与 `16` 字/行的 `fwloghex[seq] +off/len:...` 输出且跨阶段不重复。
- [`wmi_host.cpp`](../drivers/soc/wifi/PianoWifi/tests/wmi_host.cpp)：扩充 `testFwlogCapture()` 覆盖默认 OFF 零记录、外部缓冲 `64 B` 全量写入、非 `4 B` 奇数尾字节安全、满容量 `fwlogFullDropped` 递增及防越界保护；**`14/14` 项主机单测 + `5/5` ASan/UBSan（`wmi_host`、`qmi_host`、`sta_host`、`dp_host`、`ba_host`）+ `wifi-flow-audit.py` + `wifi-boot81-fwlog-audit.py --selftest --check` 全通过**。
- [`tools/wifi/firmware/wifi-fwlog-decode.py`](../tools/wifi/firmware/wifi-fwlog-decode.py)：实现 `Data20.msc`（解析全两段版本 `0x10018568`/`0x11038136`、共 `15,007` 条含 `13,503` ROM 词条）与 `WMI 0x1d011` `wlan_diag_data` 二进制子记录解码，`--selftest --check`（校验实机 `boot81b-wifi.log` `24` 条头均命中 `CONFIG_VERSION` / `CONFIG_BUILD_ID`、`--out` 拒写仓内 `rc=2`）PASS。

### 65.2 干净独立 worktree 持久化 KC 与 Boot 82 纯离线镜像包（已证实）

- **持久化 KC（来自提交 `3f1584a` 干净独立 worktree `.wt-boot82`，构完已移除 worktree）**：
  - `../muyu-build/boot82-fwlog-full-offline/kernelcollection-persistent.bin`（`112541696` bytes，SHA-256 `baaf8e368bdc8a2cd28adee4a05c6e49ac8f13b6d486475d83b54e7c336903dc`）；`78 entries and 321 private segments; all requested bundles present`、`0 problem slots`、`PianoWifi` (`871` pointers)、`PianoWifiEthernet` (`1675` pointers)。
- **离线 Boot 82 镜像包（`../muyu-build/boot82-fwlog-full/image/`，`piano-wifi-fwlog=7`，`shasum -a 256 -c` 全 `OK`）**：

| 工件 | 大小（bytes） | SHA-256 | 说明 |
| :--- | ---: | :--- | :--- |
| `esp.img` | `1,073,741,824` | `c956ffb93a49f9bc7042e677c3e93e1ec299e72d550574ae347e6d3755908d51` | 内含新 `BOOT.BIN` + `piano-wifi-fwlog=7` |
| `esp.simg` | `201,330,524` | `66c048b99d6941a953c727a9983d5f0f326c19f058b447b3a42db24642beffbd` | 稀疏烧录镜像（反解哈希与 `esp.img` 一致） |
| `BOOT.BIN` | `198,874,756` | `4c3b9689c9b37d29ec2b65f1b5517cf37827e95215e497290b4108fdb991bc23` | `KC=baaf8e36...`、`ADT=75296`、`seed=85805360` |
| `boot-esp-persistent.img` / `boot-args.txt` | `3,633,152` / `1,591` | `32b43a7cadbe4fca4b308732e2961f79672b8f1d324995479e58b2bc48910899` / `74051ad735d3df0e00ca619627c402382769810e77b73a321de71eefbdf0ef92` | 与前序 Boot 一致的持久启动镜像与参数 |

- **已证实**：栈安全 bit 2 全量捕获、`14/14` 主机单测 + `5/5` ASan/UBSan、`Data20.msc` + `boot81b` 头解码、`3f1584a` 干净 KC 与 Boot 82 镜像校验全部离线证实。
- **待实机判定（推断/仍未知）**：Boot 82 实机捕获的完整 `0x1d011` `tlv=0x11` 二进制流经 `Data20.msc` 解码后会报出何种 Q6 运行期内部消息，须待用户明确授权后刷入验证。

```sh
python3 tools/wifi/firmware/wifi-fwlog-decode.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/fwlog-decode-boot81b.json
```

---

<a id="66-boot-82-实机验证piano-wifi-fwlog7-全量-tlv0x11-捕获-原厂-kiwidata20msc-100-478478-解码device-verified-host-verified2026-12-14"></a>
## 66. Boot 82 实机验证（`piano-wifi-fwlog=7` 全量 `tlv=0x11` 捕获 + 原厂 `kiwi/Data20.msc` `100%` `478/478` 解码，`device-verified` + `host-verified`，2026-12-14）

经用户明确授权，使用 §65 构建的 Boot 82 镜像包（`../muyu-build/boot82-fwlog-full/image/`，`piano-wifi-fwlog=7`）完成单次受控实机并立刻执行 `run.zsh restore` 恢复 `macos_esp` 至原基线 `f5cb9e74416b4d135eec522af346eb37df640c0205a0099e1024ddb7273ecf6a`（Android `_a` 核验一致）；随后只读拉取本机原厂 HyperOS `/vendor/firmware_mnt/image/kiwi/Data20.msc` 并更新 [`tools/wifi/firmware/wifi-fwlog-decode.py`](../tools/wifi/firmware/wifi-fwlog-decode.py)，实现对捕获 `tlv=0x11` 固件日志的 **`478/478`（`100%`）精确解码**。

### 66.1 实机采集、立即回滚与 `WCN7850` `tlv=0x11` 线格式破译

- **实机日志与恢复证据**：
  - `../muyu-private-dump/boot82-xnu.log`：`286,037` bytes（SHA-256 `d8db4d02c9a717011e677656ec6adde91d24bb34d7e00c48b3cf046b1651dce7`）。
  - `../muyu-private-dump/boot82-wifi.log`：`158,333` bytes（SHA-256 `1f13e33d88ff6d5d0058cf82d281b7c054bb73512d740962723477d258470a8e`）。
  - 核心日志：`options: q6peek 0x1`、`options: fwlog 0x7`、QMI `0x002f` `result 0 error 0 (accepted)`、`after-scan` `q6peek` `rx0_tp=0x18, rx1_tp=0, rx3_tp=0, dst0_hp=0x80`、`fwlog after-scan: total 29 (diag 29 dbg 0) bytes 42700 range 5..29`、`fwlogfull after-scan: frames 0/22 bytes 32288/32768 dropped 7 [+4731 ms]`。
  - **线格式实测定型**：`tlv=0x11` 前缀为 `dropped`（`u32`）后接对齐子记录：
    - `diag_type == 0`：配置/时间戳记录（`rec_id=0` `VERSION=0x10018568`、`rec_id=2` `BUILD_ID=0x000132a6`、`rec_id=1` `8 B` `TS_BASE`）。
    - `diag_type == 7`（`WLAN_DIAG_TYPE_MSG_V2`）：`word0=0x07xxxxxx`、`word1=ts_delta`、`word2=(msg_id<<16)|(sub<<8)|arg_bytes`（低字节为参数字节数，后接 `arg_bytes/4` 个 `u32` 参数）。
- **原厂字典核对与 `100%` 解码结果**：
  - 只读提取原厂 HyperOS `/vendor/firmware_mnt/image/kiwi/Data20.msc` -> `../muyu-private-dump/kiwi-Data20.msc`（`1,488,166` bytes，SHA-256 `150cabef741bfbd0a59b7982f27e06ef9f72f57dc0e457cadab881e468617f5a`；含 `VERSION: 0x10018568` RAM `1,504` 条 + `0x20008023` ROM `13,287` 条，共 `14,791` 条）。
  - [`tools/wifi/firmware/wifi-fwlog-decode.py`](../tools/wifi/firmware/wifi-fwlog-decode.py) 对 `boot82-wifi.log` 完整解码 `seq 0..8`（`complete_trailing=0`，共 `13,196 B`）及部分打印的 `seq 9`（`320/1484 B`），产出 **`msgs=478, matched=478/478, exact_argc=478/478`**（输出写入 `../../muyu-private-dump/boot82-fwlog-decoded.json`）。

### 66.2 已解码 `seq 0..9` 的 Q6 运行期关键发现与 `seq 10..28` 截断原因

1. **HTT SRNG 配置（`seq 2..3`）**：`htt_tgt_sring_setup`（`htt_tgt_rx.c:76/213`）仅调用 `wal_rx_control.c:1550`（`rx_src_ring_setup ring_id:2` 与 `ring_id:4`）、`wal_rx_control.c:1837`（`rx_dest_ring_setup ring_id:2`）及 `wal_tx_mon.c`；`rx0`/`rx1`/`rx3` 并不经由 HTT SRNG 消息创建。
2. **`rx0` 挂起/恢复与硬件过滤（`seq 3, 7`）**：`wal_rx_control.c:2292`（`rx_suspend on pdev:0, module:12/2`）与 `wal_rx_mgmt.c:374`（`rx_suspend_resume_msg on pdev:0, data_value:1/0, status ring flag 1, head 10, tail 0`）直接追踪到 `caller: 0x189ca08`（HTT 建环期）及 `caller: 0x1c45f90`（切信道前）对 `head=0x10, tail=0` 状态环的处理；`whal_recv_config_patch.c:161` 在 `mac=0` 置位 `reg_rx_filter=00002000, reg_rx_filter2=00000000`。
3. **INI 与 CTL 告警（`seq 0, 8..9`）**：`wlan_firmware_ini.c:330` 报 `g_ini_iteminfo is not allocated. No need to print`；`hca_HwComponentTrxHamilton_bdf.cpp:15635` 在扫描 CTL 阶段连续刷屏 `CTL_ENGINE: Rule NOT FOUND! found_rule = 0, regDmn = 255`（`seq 8..9` 共 `58` 次）。
4. **`seq 10..28`（尤以 `+1885ms step=626` `seq 15..28` 为主）未完整打印原因**：`fwlogfull` 报告共缓存 `22` 帧（`32,288/32,768 B`），后 `7` 帧（`seq 22..28`）超出 `32 KiB` 上限被 `dropped 7`；且一次突发输出 `seq 0..21` 时在 `seq 9 +256/1484` 触发 XNU `IOLog` ~240 行/ms 突发限流，致使 `seq 10..21` 被内核串口/DBGC 丢失，扫描实际收包（`rx0_tp=0x18` / `dst0_hp=0x80`）所处的 `seq 15..28` 尚未完整落盘。

- **已证实**：Boot 82 栈安全采集正常、`macos_esp` 已无损恢复 `f5cb9e74...`、原厂 `kiwi/Data20.msc` 解码 `diag_type=7` 达 **`478/478`** 精确匹配。
- **推断/仍未知**：扫描实际收包窗口 `seq 15..28` 中的 RXDMA 固件消息尚待后续“限速分批输出 + 覆盖/扩大捕获窗”实机补采，或先纯离线交叉反汇编 `0x189ca08`/`0x1c45f90` 与 `wal_rx_control.c`/`whal_recv_config_patch.c`。

```sh
python3 tools/wifi/firmware/wifi-fwlog-decode.py --check \
  --msc /Users/yujiale/muyu-private-dump/kiwi-Data20.msc \
  --log /Users/yujiale/muyu-private-dump/boot82-wifi.log \
  --out /Users/yujiale/muyu-private-dump/boot82-fwlog-decoded.json
```

---

<a id="67-纯离线分析与-boot-83-筹备boot-82-q6-交叉反汇编gdeferdropped316-根因修复64-kib48-帧-notedrain-持久化-kc-与离线镜像包host-verified2026-12-14"></a>
## 67. 纯离线分析与 Boot 83 筹备（Boot 82 Q6 交叉反汇编、`gDeferDropped=316` 根因修复、`64 KiB`/`48` 帧 + `noteDrain()` 持久化 KC 与离线镜像包，`host-verified`，2026-12-14）

在零 `adb`、零刷机、`macos_esp` 保持 `f5cb9e74416b4d135eec522af346eb37df640c0205a0099e1024ddb7273ecf6a`（Android `_a`）原封不动的约束下，本节完成 Boot 82 解码暴露的 Q6 调用点纯离线反汇编、核平 `seq 10..21` 截断与 `316` 行日志丢失根因，并构出无损全量捕获的 **Boot 83** 持久化 KC 与离线镜像包（本地提交 `fe3d0d2`）。

### 67.1 Boot 82 Q6 交叉反汇编、`0x3003` 对比与 `gDeferDropped=316` 根因（`host-verified`）

- 新增纯离线脚本 [`tools/wifi/boot/wifi-boot82-fwlog-xref.py`](../tools/wifi/boot/wifi-boot82-fwlog-xref.py)（`--selftest --check` PASS、`--out` 拒写仓内 `rc=2`）：
  1. **`wpm_change_req` 函数定位与 `caller 0x0189ca08` Hexagon v68 反汇编**：解析 `amss20.bin` 内全部 `8` 个字符串地址（`0x014fb9bd` `wal_soc_fast_wake_request`、`0x01a5b044` `wal_rx_ring_setup_msg_handler`、`0x01a5b690` `wal_tx_mon_ring_setup_msg_handler`、`0x01a5b02d` `wal_rx_fse_msg_handler`、`0x01a5b00e` `wal_rx_fisa_config_msg_handler`、`0x01a5f3c0` `dispatch_wlan_pdev_cmds`、`0x01a5afea` `wal_rx_enable_lro`、`0x01a59ba8` `wal_channel_change___RAM`），并在 `seg[16]` `0x0189c940..0x0189cb00`（即 `wal_rx_ring_setup_msg_handler`，`0x189cadc` 加载 `##0x1a5b044`）精准还原 `0x189ca04: call 0x1c49c68`（`wal_rx_suspend`）-> `0x189ca5c: call 0x1288438`（`rx_ring_setup`）-> `0x189ca64: call 0x136fa90`（`wal_rx_resume`）；`wal_rx_control.c`、`wal_rx_mgmt.c`、`whal_recv_config_patch.c` 及 `caller 0x01c45f90` 均驻留 Q6 ROM。
  2. **Android vs Boot 82 `0x3003`（`CTL_ENGINE`）与 `g_ini_iteminfo`**：核平 `android-baseline-20261213/kprobe_wmi_init_full.txt` `cmd=0x3003`（`12` 行采样，`w16=0x221801, w17=0x170000, w18=0x11700`）vs Boot 82 解码 `SCAN_SET_CHAN_LIST` `13` 信道（`ch_info=0x1, reg_info_1=0x2e2e00, reg_info_2=0x2e00`）；Boot 82 `seq 8..9` 共报 `58` 次 `CTL_ENGINE: Rule NOT FOUND!`（`regDmn = 255`: `52` 次、`regDmn = 1`: `4` 次、`regDmn = 0`: `2` 次），`seq 0` 报 `1` 次 `g_ini_iteminfo is not allocated`。
  3. **`seq 10..28` 截断双因实证**：`boot82-wifi.log` 末行实录 **`316 line(s) came while 480 held ones were not printed yet and were not kept`**，证明并非单纯 `IOLog` 限流，而是 `dumpFwlog` 一次性突发写入超过 `kDeferLines = 480` 环形队列触发直接丢行（导致 `seq 9 +256/1484` 至 `seq 21` 丢失），同时后 `7` 帧（`seq 22..28`）超出原 `32 KiB`（`24` 帧上限）。

### 67.2 Boot 83 栈安全无损 `64 KiB`/`48` 帧 + `noteDrain()` 改造与离线镜像（本地提交 `fe3d0d2`）

- [`WifiLink.h`](../drivers/soc/wifi/PianoWifi/WifiLink.h) / [`PianoWifi.cpp`](../drivers/soc/wifi/PianoWifi/PianoWifi.cpp) / [`wmi_host.cpp`](../drivers/soc/wifi/PianoWifi/tests/wmi_host.cpp)：将 `kFwlogFullMaxBytes` 扩至 `65536u`、`kFwlogFullMaxFrames` 设为 `48`（保留 `kFwlogRingMax = 24, kFwlogWords = 8` 不变），并将 `gFwlogFullMeta[kFwlogFullMaxFrames]` 与 `gFwlogFullBuf[kFwlogFullMaxBytes]` 同置全局静态 BSS（零栈增量，`sizeof(Link) < 12288`）；`dumpFwlog` 于输出头后及每帧 `fwloghex` 后调用 `noteDrain()` 排空 `480` 行队列，阻止 `gDeferDropped`。**`14/14` 项主机单测 + `5/5` ASan/UBSan + 全套审计 PASS**。
- **干净独立 worktree `.wt-boot83`（`fe3d0d2`，构完已移除）持久 KC 与离线 Boot 83 镜像包（`../muyu-build/boot83-fwlog-all/image/`，`piano-wifi-fwlog=7`，`shasum -a 256 -c` 全 `OK`）**：

| 工件 | 大小（bytes） | SHA-256 | 说明 |
| :--- | ---: | :--- | :--- |
| `kernelcollection-persistent.bin` | `112,541,696` | `1541a64cf933b5bf5a1b3f4c5d5c4a26c67859da7680183a57b50bfdf3fcf94c` | `78` entries、`0 problem slots`、`PianoWifi` `871` ptrs |
| `esp.img` | `1,073,741,824` | `6ae81dcd64ab4eb251e08e5f43b291a99adc32c744e1c801293ca7a3db0fba1d` | `../muyu-build/boot83-fwlog-all/image/` |
| `esp.simg` | `201,330,524` | `98b01ede22b6f1d02edb0c704f1b4e3be1c46b61a0257d84686725b563bbbc18` | 稀疏镜像（反解哈希与 `esp.img` 一致） |
| `BOOT.BIN` | `198,874,756` | `d5daeeac5b62c664751958dcfe70885c1e9ab48c024a9a9d066cc2bdca0eaa24` | `KC=1541a64c...`、`ADT=75296`、`seed=85805360` |
| `boot-esp-persistent.img` / `boot-args.txt` | `3,633,152` / `1,591` | `32b43a7cadbe4fca4b308732e2961f79672b8f1d324995479e58b2bc48910899` / `74051ad735d3df0e00ca619627c402382769810e77b73a321de71eefbdf0ef92` | 与前序 Boot 一致（`piano-wifi-fwlog=7`） |

- **已证实**：Boot 82 Q6 调用链/告警全部离线交叉定位、`gDeferDropped=316` 根因已修、Boot 83 全 `14/14` 单测 + `5/5` ASan/UBSan + KC/镜像包纯离线证实。
- **待实机判定（推断/仍未知）**：扫描收包窗 `seq 15..28`（含 `+1885ms step=626` 收帧至 `rx0_tp=0x18, dst0_hp=0x80` 全过程）的 Q6 `tlv=0x11` 消息，须待用户授权 **Boot 83** 实机采集后由 `wifi-fwlog-decode.py` 全量解码。

```sh
python3 tools/wifi/boot/wifi-boot82-fwlog-xref.py --selftest --check \
  --out /Users/yujiale/muyu-private-dump/boot82-fwlog-xref.json
```

<a id="68-boot-83-实机验证无损全量-2828-帧-16081608-q6-日志解码锁定-dst0-中断失灵whalstoppcureceive-status0x8-与延迟排水根因device-verified-host-verified2026-12-14"></a>
## 68. Boot 83 实机验证（无损全量 `28/28` 帧 `1608/1608` Q6 日志解码：锁定 `dst0` 中断失灵、`whalStopPcuReceive status:0x8` 与延迟排水根因，`device-verified` + `host-verified`，2026-12-14）

- **单次受控实机采样与即时恢复（`device-verified`）**：按严格流程将离线镜像 `../muyu-build/boot83-fwlog-all/image/`（`esp.img` SHA-256 `6ae81dcd...`，`piano-wifi-fwlog=7`）单次刷入 `macos_esp` 后立即恢复 HyperOS `macos_esp`（`Android muyu _a, ESP verified`，`/Users/yujiale/muyu-build/boot83-fwlog-all/restore/device.sha256 == f5cb9e74416b4d135eec522af346eb37df640c0205a0099e1024ddb7273ecf6a`）：
  - `../muyu-private-dump/boot83-xnu.log`：`396988` bytes（SHA-256 `d2b4d0cca411d865f35bf0229346a1e0e590052db70f76bd6b07f3cc16ff7ea6`）
  - `../muyu-private-dump/boot83-wifi.log`：`245874` bytes（SHA-256 `2a3379eca4a882fb3759a096b476e30e7100f0e2ff94eb8a194824a21faae209`）
- **无损日志完整性实测（彻底消除 Boot 82 截断）**：
  - `options: q6peek 0x1`、`options: fwlog 0x7`，QMI `0x002f` `result 0 error 0 (accepted)`；
  - `fwlog after-scan: total 28 (diag 28 dbg 0) bytes 41272 range 4..28 [+6782 ms]`；
  - `fwlogfull after-scan: frames 0/28 bytes 41160/65536 dropped 0 [+10839 ms]`（`64 KiB` / `48` 帧环形缓冲零溢出）；
  - `log: 1117 line(s) held for 23592 ms, 1117 printed by the helper thread and 0 now`（零 `were not kept` 丢行，`noteDrain()` 完全生效）；
  - 使用 [`tools/wifi/firmware/wifi-fwlog-decode.py`](../tools/wifi/firmware/wifi-fwlog-decode.py) 对照 `../../muyu-private-dump/kiwi-Data20.msc`（`VERSION 0x10018568/0x20008023`，`13287` ROM / `14791` total）全量离线解码产出 `../../muyu-private-dump/boot83-fwlog-decoded.json`：**`CHECK PASS: ... headers=24, full=28, partial=0, complete_trailing=0, cfg_ver=28, cfg_build=28, msgs=1608, matched=1608/1608, exact_argc=1596/1608`**（`host-verified`）。
- **核心硬件/固件阻塞机理突破（解码 `seq 0..27` 与 `q6peek` 实证）**：
  1. **停留期间无 RX 中断，仅靠信道切换冲刷被动排出**：首个信道 `2412 MHz` 驻留约 `350 ms` 期间 `ring snap 0..2`（`+100/+200/+300 ms`）始终卡在 `events 13` 且 **0 条** `wal_rx.c:2256` 事件，尽管主机 `rxdma stage first-non-idle (step=609)` 已见 `dst0=004080c0`（bit 22 置位）与 `dst0_hp=0x18`。直至 `2412 -> 2462 MHz` 切信道时，Q6 才触发 `seq=19 +103605: [ROM #17216 s=0d] [ whal_recv_recipes.c : 1409 ] whalStopPcuReceive: RX flush failure status: 0x8` → `rx_suspend on pdev:0, module:2, status:16, flags 1, caller: 1c45f90` → `rx_suspend_resume_msg on pdev:0, data_value:1, status ring flag 1, head 10, tail 0`（`s=15`），进而唤醒 Q6 RX 线程 `s=15` 排出滞留的 `8` 个信标（`seq=19 +107192..123977 wal_rx.c:2256`, `gid:12, dup_drop|mask:0x137`），随后 `seq=24 +7923: WAL_DBGID_CHANNEL_CHANGE_FORCE_RESET: rx_stop|tx_stop = 0x90001 pf_cnt = 65535`、`seq=24 +20436: rx_suspend_resume_msg ... data_value:0 ... head 20, tail 0`、`seq=25 +1115: wal_channel_change: ... rx_suspend = 110367 ... rx_resume = 2884` 及 `seq=26` `FORWARD_TO_HOST: mgmt pkt` → `WMI_EVT_SEND EvtId=0x7001`；末信道 `2437 MHz` 因无后续切信道，残余 `3` 帧（`dst0=0xb0/0x80`）继续滞留未排。
  2. **`rx0`/`rx1`/`rx3` 消费与补充正常，`dst0`（`RXDMA2FW`）实为阻塞焦点**：`q6peek after-scan summary` 实测 `r2(rx1=00000038/00000000 rx0=00000030/00000000 rx3=00000038/00000000 dst0=000000b0/00000080) tp(rx0=00000020 rx1=00000000 rx3=00000000 dst0_hp=000000b0)`，`rx0_hp`（`0x10->0x30`）、`rx1_hp`（`0x18->0x38`）、`rx3_hp`（`0x18->0x38`）均正常递增 `+0x20`，证实 Q6 已正常消费并补充 `rx1`/`rx3` buffer，真正卡死点在于 **`dst0`（`RXDMA2FW`）驻留期内未能触发 Q6 实时 RX 中断**及 `whalStopPcuReceive` 返回 `status: 0x8`。
  3. **`whal_ilp.c` 满/空计数器排除 REO/RXDMA 环溢满**：扫描前（`seq=5..6`）与扫描后（`seq=26 +891624..892130`）`whal_ilp.c:101..125` 均打印 `PRODUCER RING FULL COUNTERS: REO2SW0..8=0x0, REO2FW=0x0, RXDMA2REO=0x0, RXDMA2FW: M0 0x0 M1 0x0`；`CONSUMER RING EMPTY COUNTERS` 除扫描前已存在且扫描后保持不变的 `WBM2RXDMA_LINK 0x1` 外其余均为 `0x0 0x0`。
  4. **扫描汇总实测**：`scan batch 1/1 id 0xa000 freq 2412/2462/2437 MHz sent 0 ms visits 3 completed 1 duration 1071 ms BSS total 9 passive`，`probe results at exit: 9 BSSs, 15 management events, 0 ignored, 68 WMI events, last event 0x1d004`。
- **离线交叉复现与下一步路线（纯离线优先）**：
  - 优先离线交叉反汇编 `Data20.msc` / `amss20.bin` / Q6 ROM：`whal_recv_recipes.c:1409`（`whalStopPcuReceive status:0x8` 触发条件与 SRNG/PCU 注册表检查）、`rx_suspend` `caller 0x1c45f90` 与 `wal_channel_change_hw_patch` / `wal_rx.c:2256`、`dst0` (`RXDMA2FW`) UMAC/CE/MSI-X 或 LM/MAC 中断映射，并核对 MHI/QMI 阶段（含 `0x0024`/`0x002f`/BDF/regDmn）是否有导致 `dst0` IRQ 未路由或 `WBM2RXDMA_LINK=0x1` 的初始化差异。

```sh
python3 tools/wifi/firmware/wifi-fwlog-decode.py --check \
  --msc /Users/yujiale/muyu-private-dump/kiwi-Data20.msc \
  --log /Users/yujiale/muyu-private-dump/boot83-wifi.log
```

<a id="69-boot-83-q6-固件日志纯离线交叉反汇编whalstoppcureceive-status0x8dmac_m0-中断路由与-slp_tmr0host-verified2026-12-14"></a>
## 69. Boot 83 Q6 固件日志纯离线交叉反汇编：whalStopPcuReceive status:0x8、DMAC_M0 中断路由与 SLP_TMR=0（host-verified，2026-12-14）

- **100% 纯离线**（零 `adb`、零 `fastboot`、零 `run.zsh`、未修改任何 C++/驱动/KC/ESP 与无关脏文件）：新增 [`tools/wifi/boot/wifi-boot83-fwlog-xref.py`](../tools/wifi/boot/wifi-boot83-fwlog-xref.py)（`--selftest --check` 全过、`--out` 拒写仓内返回 `rc=2`），对 Boot 83 无损解码全量 `28/28`（`1608/1608`）消息、`amss20.bin`、`w_1c20200.bin` / `w_1e52600.bin`、`kiwi-Data20.msc`、`boot80`/`boot83` 实机日志与 Android 基准完成交叉反汇编与定量对平：

### 69.1 核实 `Data20.msc` 与 Hexagon `VA` 映射公式（已证实）

- 核对 `kiwi-Data20.msc` 与 `amss20.bin`：Q6 ROM 日志虚地址（`0xf2000000+`）满足 `id = 16384 + ((va - 0xf2000000) >> 4)`，RAM 日志（`0xf0000000+`）满足 `id = (va - 0xf0000000) >> 4`：
  - `0xf2003400` → **`#17216`**（`whal_recv_recipes.c:1409 whalStopPcuReceive: RX flush failure  status: 0x%x`）；
  - `0xf2002860` → **`#17030`**（`whal_power_config_seq_patch.c:574 ... D_ISR_BUS_REQ:0x%x D_ISR_RX_OK:0x%x`）；
  - `0xf2012cb0` → **`#21195`**（`wal_rx_mgmt.c:374 rx_suspend_resume_msg`）；
  - `0xf2011180` → **`#20760`**（`rx_dest_ring_setup`）；
  - `0xf2002670` → **`#16999`**（`whal_wmac_recipes_patch.c:2605 aon_pmm_sync_success`）；
  - `0xf0003f30` → **`#1011`**（RAM 版 `D_ISR_RX_OK`）。

### 69.2 Boot 83 停留期零中断与切信道突发排水时间线（已证实）

| 时刻 / 事件 | 信道 | `boot83-wifi.log` 主机观测 | 对应 Q6 `boot83-fwlog-decoded.json` 证据 |
| --- | --- | --- | --- |
| `+21 ms` `scan event 1` | `2412 MHz` | `ring snap 0..2`（`+100..+300 ms`）恒卡 **`events 13`**（0 信标） | 期间 `dst0.misc=0x004080c0`, `dst0_hp=0x18`, **0 条** `wal_rx.c:2256` |
| `+432 ms` `scan event 2` | `2462 MHz` | `ring snap 4`（`+500 ms`）跳 **`events 37`**（突发 8 信标），`5..6` 卡 `37..38` | `seq=19 +103605`：`status: 0x8` → `rx_suspend(status:16)` → 唤醒 `s=15` 排出 **8/8** `wal_rx.c:2256` |
| `+729 ms` `scan event 3` | `2437 MHz` | `ring snap 7`（`+801 ms`）跳 **`events 61`**（突发 7 信标），`8` 卡 `61` | `seq=24 +7923` `FORCE_RESET rx_stop\|tx_stop=0x90001` → `seq=24 +20436` `head 20` 排出 7 信标 |
| `+1071 ms` `scan event 4` | `COMPLETED` | `9 BSSs, 15 mgmt`（ch6 报告 `0`），`dst0=0xb0/0x80` | 无下次切信道，`2437 MHz` **3 帧**继续滞留 `dst0` 未排 |

### 69.3 `whalStopPcuReceive: RX flush failure status: 0x8` 与 `status: 16` 反汇编闭环（已证实）

- `amss20.bin` `seg7` `whalStopPcuReceive`（`0x013687c0..0x01368e40`）于 `0x01368b64` 调用 `0x01364dc8`（跳至 Q6 ROM [`w_1c20200.bin`](../../muyu-private-dump/android-q6rom-f1-20261213/w_1c20200.bin) `0x01c20a08 → 0x01c20798`）。
- ROM `0x01c20798..0x01c209c4` 将 `r17` 初始化为 4 位掩码 **`0xf`（`0b1111`）**，逐项等待清零：
  - **bit 0（`0x1`）**：`mac_base + 0xc4ec` bit 17（`RXPCU` 冲刷）→ `and(r17,#0x1e)` 已清；
  - **bit 1（`0x2`）**：`0xe090e01f - 0x7feb = 0xe0906034` bit 0 → `and(r17,#0x1d)` 已清；
  - **bit 2（`0x4`）**：`mac_base + 0x9288` bit 24 → `and(r17,#0x1b)` 已清；
  - **bit 3（`0x8`，`0x01c20944..0x01c20984`）**：轮询 **`0xe0906020`**（`0xe090e01f - 0x7fff`，即 `DMAC_M0_R0_DMCMN_DMAC_IDLE`）**bit 24（`0x01000000`）** 5 次超时未置 1 → 保留 `r17 = 0x8` 返回！
- 回到 `seg7` `0x01368dbc` 记录 `ROM #17216`（`status: 0x8`），并在 **`0x01368de8` 测试 `tstbit(r20,#0x3)`** 后直接置 **`r19 = #0x10`（`status = 16`）** 传给 `rx_suspend`（从而正式排除此前猜测 `0x014c8664` `0xe094c004==0x3aa0` 作为本处 `status:16` 的成因）。
- **跨启动硬件实证**：Boot 78 零帧/扫描前 `0x00906020 = 0x03850cf1`（bit 24=1 `IDLE`、`6030/34/3c = 0`）；Boot 80 `before-scan` 刚收 2 帧（`dst0_hp=0x10`）即观测到 **`0x00906020 = 0x02850cd0`**（`xor 0x01000021`：bit 24/5/0 全清零），伴随 **`0x00906030 = 0x2`**、**`0x00906034 = 0xe000`**（`D_ISR_BUS_REQ` bits 13/14/15）、**`0x0090603c = 0x2`**。对照 Android `h_906000.bin` 为 `0x03850cf1`（`0/0/0/0`）、Android MAC1 `h_909000.bin` 为 `0x02850cd0`（`0/0/0/0`）。

### 69.4 `FORCE_RESET (rx_stop=0x9)`、`DMAC_M0` 中断控制器与 `SLP_TMR=0`（已证实 / 推断与仍未知）

- **`rx_stop = 0x9` 与 `D_ISR_RX_OK`（`0xe0906074`/`6078`）**：
  - `amss20.bin` `0x018d6b3c..0x018d6c10` 在信道重置路径先调 `0x018d6ad8` 检查 `rx1 R2_HP == R2_TP`；因 macOS `rx1 R2_TP == 0` 跳过 `dst0`（`0x018d6ae0`）及 `0x01e53764`（读 `0xe0906074` 并 **`tstbit(r0,#0x1)`**，bit 1 对应 `dst0` 就绪状态），直接返回 `0x9`（`rx_stop|tx_stop = 0x90001`）。
  - `whalEnableInterrupts` ROM（`w_1e52600.bin` `0x01e527e0`）通过 `[0x0141a7ac]` 重定向至 `amss20.bin` **`0x01363ae4`**；在 `r1=4`（`dst0_setup` 尾部 `0x0191a18c` 所调）分支向 `0xe0903030 |= 1`、`0xe0903070 |= 0x54`、**`0xe0906078 |= 0x54`**（ROM 原版为 `0x64`，RAM 补丁均为 **`0x54` = bits 6/4/2**——均不含 bit 1 `0x2`）；`0x013648c0`（`ROM #17030`）证实 `0xe0906034/6058` 为 `D_ISR_BUS_REQ`、`0xe0906074/6078` 为 `D_ISR_RX_OK`。另确认 `0x01c01d2c` 所调 `0x01850d64` 仅更新 `+0x37a8..+0x37cc` 计数（非中断控制）。
- **`aon_pmm_sync_success 0` 与 `dst0 R0_MISC`**：
  - `seg11` `0x014c37d4..0x014c3900`（`ROM #16999`）同时读 `0xe0b51030`（`GLOTIM_US_TIMER` 正常走时）与 **`0xe0b900a8`**（`SLP_TMR_VAL_LO/HI`，Boot 83 `seq=15`/`24` 共 `8` 次均卡在 **`0 / 0`**；初始化位于 `0x01819fd0` 写 `0xe0b9001c` bit 8）。
  - Android `h_r0_dst0m0.bin` `R0_MISC = 0x028080c0`（`+0x2c = 0x2b`）、`h_r0_dst0m1.bin = 0x01c080c0`，而 macOS 驻留期间始终停留 `0x004080c0`（`bits[29:22]` 含义尚待核实）。
- **明确仍未知 / 待采证边界**：
  1. Android `h_906000.bin` 仅采 `0xe0906000..3f`（`64 B`），双平台均缺 `0xe0906040..0xe090607f`（`D_IMR_BUS_REQ`、`D_ISR_RX_OK`、`D_IMR_RX_OK`）实机值，未知 bit 1 是否于运行期其它路径开启或被屏蔽；
  2. 未采 Android 实机 `0xe0b900a8`（`SLP_TMR_VAL_LO/HI`），尚不能判定 `SLP_TMR=0` 系宿主未提供睡眠时钟抑或正常行为；
  3. `caller 0x1c45f90` 所在 Q6 ROM 窗口（`0x01c45800..0x01c46400`）未采集；
  4. `0xe0906020` bit 24 在首帧到达即清 0 且伴生 `6034=0xe000` / `6030=0x2` / `603c=0x2` 的根因尚待确定（仍与 `rx1_tp=rx3_tp=0` 共同指向 RXDMA/DMAC 写回或中断阻断）。

```sh
python3 tools/wifi/boot/wifi-boot83-fwlog-xref.py --selftest --check \
  --out /Users/yujiale/muyu-private-dump/boot83-fwlog-xref.json
```

<a id="70-候选-r2hyperos-零重启只读补采-dmac_m0m1-中断屏蔽slp_tmr-32-khz-基准与-q6-rom-caller-0x1c45f90rx_suspenddevice-verified-host-verified2026-12-14"></a>
## 70. 候选 R2：HyperOS 零重启只读补采 DMAC_M0/M1 中断屏蔽、SLP_TMR 32 kHz 基准与 Q6 ROM caller 0x1c45f90/rx_suspend（device-verified + host-verified，2026-12-14）

- **零重启安全采集（`device-verified`）**：在已 root HyperOS `_a`（`wifi_ok=True`, `connected=True`）经 `/proc/cldkiwi_v2/athdiagpfs` 完成 **15/15 次** 受控只读读取（共 `8,612 B`，归档至 `../muyu-private-dump/android-dmac-irq-slp-r2-20261214/`，均未进仓库）：全部 `rc=0`、`0` 硬/软 `dmesg` 告警、`probe_hi == probe_hi_end == 40e9ebcc1ebd...`、`h_probe == h_probe_end == 0x09249249`、已验证清除 `/data/local/tmp/athdiag` 且 `macos_esp` 测前测后均保持 **`f5cb9e74416b4d135eec522af346eb37df640c0205a0099e1024ddb7273ecf6a`** 不变。

### 70.1 彻底排除 `D_IMR_RX_OK` bit 1 (`0x2`) 缺失（已证实）

| 寄存器 / 偏移 | Android R2 实测 (`M0` / `M1`) | `amss20.bin` 对比与裁定 |
| --- | --- | --- |
| `0xe0903030` / `0xe0903070` | `0x00000000` / **`0x00000dbf`** | `DMAC_CMN` RX_OK 含 bits 11/10/8/7/5..0 |
| `0xe0906020` / `6030..3c` | `0x03850cf1` / `0, 0, 0, 0` | `M0` 空闲（bit 24=1）且零挂起中断 |
| `0xe0906048..58` (`+0x48..58`) | `0x3fffd / 0x105 / 0x16f / 0x148 (M1: 0x48) / 0x5c0` | 与 `0x01363ae4` 写入掩码 **100% 逐位一致** |
| **`0xe0906074` / `6078` (`D_ISR/IMR_RX_OK`)** | `0x00000000` / **`0x00000054`**（`M1` `9078=0x54`） | **健康运行 Android 同样为 `0x54`（bit 1 = `0`）**，排除 `whalEnableInterrupts` 漏设 `0x2` |

### 70.2 重大新实机差异：`PMM_TOP_AON_SLP_TMR_VAL`（`0xe0b900a8`，已证实）

- **Android 实机**：`0xe0b51030`（`GLOTIM_US_TIMER_L/H`）= **`0x25d9fb7c / 0x0`**（`635.04 s`），`0xe0b9001c = 0x00000100`（bit 8 = 1），**`0xe0b900a8`（`SLP_TMR_VAL_LO/HI`）= `0x013e24aa / 0x0`**（约 `20.85M` 计数 ≈ **`32.83 kHz` 外部睡眠时钟正常走时**）；同时 `s_tp_area`（`0x0147f300`）全部活跃（`rx0=0x1c, rx1=0x22, rx3=0x34, dst0_hp=0xd0`）。
- **macOS Boot 83 对照**：`boot83-fwlog-decoded.json` `seq=15` 与 `seq=24` 共 **`8/8` 次** `aon_pmm_sync_success 0` 期间 `GLOTIM_US_TIMER_L` 正常递增（`0x52ab78 → 0x58f572`），而 **`SLP_TMR_VAL_LO/HI` 全程停死于 `0 / 0`**。
- **DT 时钟/电源契约核查**：[`os4040/live-fdt.dts`](../../muyu-private-dump/os4040/live-fdt.dts) 中 `pmk8550`（`pinctrl@b800`）配置了 `alt_sleep_clk_default`（`pins = "gpio3"`, `function = "func1"`, `output-enable`），且 `qcom,cnss-kiwi@b0000000` 带有 `qcom,pdc_init_table`（`PianoWifi` 当前均未编程或核对）。

### 70.3 Q6 ROM `caller 0x1c45f90` 与 `rx_suspend`（`0x01c49c68`）反汇编闭环（已证实）

- [`w_1c45800.bin`](../../muyu-private-dump/android-dmac-irq-slp-r2-20261214/w_1c45800.bin) `0x01c45f84..8c` 三指令包调用 `0x01c49c68`，返回 `LR = 0x01c45f90`（精确对应 Boot 83 日志 `caller: 1c45f90`）；邻接 `0x01c4638c` 使用 `immext(#0xf200e940)` 记录 `ROM #20116`（`WAL_DBGID_CHANNEL_CHANGE_FORCE_RESET`）。
- [`w_1c49800.bin`](../../muyu-private-dump/android-dmac-irq-slp-r2-20261214/w_1c49800.bin) **`0x01c49c68`**（`ROM #20761 wal_rx_control.c:2292 rx_suspend`）：`0x01c49de0` 调 `0x01c4a08c → 0x01368784`（`whalStopPcuReceive` 返回 `status=16`）、`0x01c49dfc` 记 `ROM #20761`、**`0x01c49e60..64`（`cmp.eq(r22,#0x10)` → `mux(p0,#0x9,#0x3)`）映射 `status=16` 为 `0x9`**，并仍于 `0x01c49f50` 调 `0x1c965fc` 向 `s=15` 投递 `rx_suspend_resume_msg` 排空滞留帧。
- **推断 / 仍未知**：(1) 目前尚无证据证明 `SLP_TMR = 0` 直接导致 `dst0` 驻留期无 RX 中断或 `rx1_tp=rx3_tp=0`（需离线核查 `SLP_TMR` 对 `WMAC`/`DMAC` 的实际依赖，并在 `PMK8550` GPIO 3 `0xba00` 上核实 macOS 实际配置）；(2) `0xe0903070`（Android `0x0dbf`）的来源与 macOS 实测值（含 `0xe0906040..7f` 与 `0xe0b9001c/a8`）尚待确认。

```sh
python3 tools/wifi/rxdma/wifi-dmac-irq-slp-r2-xref.py --selftest --check \
  --out /Users/yujiale/muyu-private-dump/android-dmac-irq-slp-r2-xref.json
```

<a id="71-纯离线闭环0xe09030303070-dmac_cmn-总控中断slp_tmr-全部-5-处固件引用与-cnss2pmk8550-时钟契约host-verified2026-12-14"></a>
## 71. 纯离线闭环：0xe0903030/3070 DMAC_CMN 总控中断、SLP_TMR 全部 5 处固件引用与 cnss2/PMK8550 时钟契约（host-verified，2026-12-14）

- **100% 纯离线**（零 `adb`、零 `fastboot`、零 `run.zsh`、未改任何 C++/驱动/KC/ESP 与无关脏文件）：新增 [`tools/wifi/rxdma/wifi-dmac3070-slptmr-offline-xref.py`](../tools/wifi/rxdma/wifi-dmac3070-slptmr-offline-xref.py)（`--selftest --check` 全过、`--out` 拒写仓内 `rc=2`），完成以下三项离线闭环：

### 71.1 `0xe0903030` / `0xe0903070` 硬件身份与 `whalDisableInterrupts`（已证实）

- 反汇编 Q6 ROM [`w_1c1eb00.bin`](../../muyu-private-dump/android-q6rom-f1-20261213/w_1c1eb00.bin) **`0x01c1ef04..0x01c1efcc`**（`whalDisableInterrupts`）：
  - 以 `r5 = 0xe090b02f` 计算 `0xe0903030`（`#-0x7fff`）、`0xe0903070`（`#-0x7fbf`）、`0xe0906074`（`#-0x4fbb`）、`0xe0906078`（`#-0x4fb7`）。
  - MAC0 关断使用 `combine(#0x1,#-0x2)`（`0xe0903030 |= 1` W1C 状态、`0xe0903070 &= ~1` 总使能）、MAC1 使用 `combine(#0x8,#-0x9)`（bit 3），并向 `0xe0906074` 写 `0x54`、清零 `0xe0906078`。
  - 对照 Android R2 `0xe0903030 = 0x0`、**`0xe0903070 = 0x00000dbf`**（含 **bit 0 = 1** 与 **bit 3 = 1**），而 `whalEnableInterrupts`（`0x01363b90`）在 `0xe0903070` 仅或入 `0x54`（不含 bit 0/3）——使 `0xe0903070` 成为 macOS 尚未采测的重点目标。

### 71.2 Boot 80 `u14` 证明 Q6 在 macOS 已执行 `0x01819fd0` 且全部 5 处 `SLP_TMR` 属 PMM（已证实）

- **已排除 Q6 漏跑 `SLP_TMR` 初始化**：`amss20.bin` `0x01819fd0..0x0181a038` 同时置 `0xe0b9001c` bit 8、`0xe0140008 = 3`、`0xe0140240` bit 0 与 `0xe0ba0134` bit 3；而 Boot 80 `before-scan` `u14_0000`（`+0x08 = 0x00000003`）与 `u14_0200`（`+0x40 = 0x0000fdff`, bit 0=1）与 Android H5 全部 16+32 字 **0 差异**。这证明 Q6 在 macOS 上已执行 `0x01819fd0`，故 Boot 83 `0xe0b900a8 == 0` 指向芯片外部 `32.768 kHz` 睡眠时钟输入缺失。
- **穷举全部 5 处 `0xe0b90080` 引用**：扫描 `amss20.bin` 所有可执行 `PT_LOAD` 段（`va >= 0x01300000`），精确命中 **5 处**：`0x013654c0`（`ROM #17055`）、`0x014c0248`、`0x014c1ae8`（`SLP_TMR_EXP`）、`0x014c2194`、`0x014c3820`（`ROM #16999 aon_pmm_sync_success`），全属 PMM/AON 同步与休眠定时，无一处直接门控 `rx1`/`rx3` `tp_addr` 或 `dst0` `D_ISR_RX_OK`。

### 71.3 `cnss2.ko` 与 `PMK8550` 32.768 kHz 时钟 / PDC 契约（已证实 + 仍未知）

- 反汇编 [`cnss2.ko`](../../muyu-private-dump/os4040/modules/wifi-ref/cnss2.ko)：`cnss_set_xo_clk_gpio_state` 仅针对 `0x1103`（WCN7850 `0x1107` 跳过）；`cnss_get_sleep_clk_supported` 查找 `qcom,sleep-clk-support`，而 [`live-fdt.dts`](../../muyu-private-dump/os4040/live-fdt.dts) 中 `qcom,cnss-kiwi@b0000000` 不含该属性；`cnss_aop_pdc_reconfig` 通过 `qcom,qmp = <0x23>`（`aoss_qmp@c300000`）下发 11 项 `qcom,pdc_init_table`；32.768 kHz 外部时钟由 `pmk8550`（`SID 0`）`pinctrl@b800` 默认 `alt_sleep_clk_default`（`gpio3`, `func1`, `output-enable`，`PPID 0xba`）直接提供。
- **仍未知**：macOS 上 `0xe0903070`（是否缺 bit 0 / 偏离 `0x0dbf`）、`0xe0906040..7f`、`0xe0b9001c/a8` 与 `PMK8550` GPIO 3（`0xba40..46`）的真实状态尚待单次只读采集确认。

```sh
python3 tools/wifi/rxdma/wifi-dmac3070-slptmr-offline-xref.py --selftest --check \
  --out /Users/yujiale/muyu-private-dump/dmac3070-slptmr-offline-xref.json
```

<a id="72-纯离线筹备-boot-84默认关闭只读-r2-dmac_cmnslp_tmr-q6peek-bit-2-与-pmk8550-gpio-3-spmi-探针1414-单测55-asan-及离线-kc镜像host-verified2026-12-14"></a>
## 72. 纯离线筹备 Boot 84：默认关闭只读 R2 `DMAC_CMN`/`SLP_TMR` `q6peek` bit 2 与 `PMK8550` GPIO 3 SPMI 探针、`14/14` 单测、`5/5` ASan 及离线 KC/镜像（host-verified，2026-12-14）

在 `100%` 纯离线约束下（零 `adb`、零 `fastboot`、零 `run.zsh`，`macos_esp` 保持 `f5cb9e74416b4d135eec522af346eb37df640c0205a0099e1024ddb7273ecf6a` 原封不动，不触碰任何无关脏文件），完成 **Boot 84** 默认关闭只读诊断代码、主机测试、比对脚本与干净独立 worktree 持久化 KC / 离线镜像构建。

### 72.1 默认关闭只读诊断扩展与主机测试（本地提交 `3768383`）

- [`WifiDp.h`](../drivers/soc/wifi/PianoWifi/WifiDp.h)：新增 `kQ6PeekR2Specs[8]`（`220 B`，`mem_type=0x0c` HWIO 只读 QMI `0x0030`，门控于 `piano-wifi-q6peek` bit 2 = `0x4`），1:1 对齐 Android 候选 R2：`h_903030`（`4 B`）、`h_903070`（`4 B` `DMAC_CMN` 总中断使能）、`h_906000`（`64 B` `DMAC_M0` 空闲位 `0xe0906020`）、`h_906040`（`64 B` `D_ISR_RX_OK`/`D_IMR_RX_OK`）、`h_909040`（`64 B` MAC1 镜像）、`h_b51030`（`8 B` `GLOTIM`）、`h_b9001c`（`4 B`）与 `h_b900a8`（`8 B` `SLP_TMR_VAL`）。
- [`WifiSurvey.h`](../drivers/soc/wifi/PianoWifi/WifiSurvey.h) 与 [`PianoWifi.cpp`](../drivers/soc/wifi/PianoWifi/PianoWifi.cpp)：新增 `kPmk8550GpioPins[4]`（`SID 0` 页 `0xb8..0xbb`，含 `pmk8550_gpio3` = `PPID 0x0ba` `alt_sleep_clk`）与 `surveyPmk8550Gpios`（严守 `kOpExtReadL` 只读、`piano_wcn_pmu_lock` 持锁运行）；`gArgs.q6peek` 保持默认 `0`，仅当 `gArgs.q6peek & 4u` 时在 `reportPmic()` 读 PMIC GPIO 且在 `dumpQ6Peek()` 各阶段读 `8` 块并输出 `r2_summary` 后调用 `noteDrain()`。
- [`dp_host.cpp`](../drivers/soc/wifi/PianoWifi/tests/dp_host.cpp) 与 [`wifi_host.cpp`](../drivers/soc/wifi/PianoWifi/tests/wifi_host.cpp)：新增 `kQ6PeekR2Specs` 长度/对齐/非重叠/220 B 约束断言及 `testPmk8550Gpios` 只读 SPMI 模型测试；实跑 **`14/14` 主机单测 + `5/5` ASan/UBSan**（`wmi`/`sta`/`dp`/`ba`/`qmi`，`UBSAN_OPTIONS=halt_on_error=1`）全数 `PASS`。
- 新增 [`tools/wifi/boot/wifi-boot84-dmac3070-compare.py`](../tools/wifi/boot/wifi-boot84-dmac3070-compare.py)：`--selftest --check` PASS（`specs=8/8 bytes_per_stage=220 pmk_gpio3=0x0ba artifacts=kc=ab56b9df83cc`），对平 Android R2 `manifest.json`/`.bin`、`live-fdt.dts` 与离线产物，且 `--out` 指向仓内直接以 `rc=2` 拒绝；同步通过 `wifi-boot80-q6peek-h5-compare.py`、`wifi-dmac3070-slptmr-offline-xref.py`、`wifi-dmac-irq-slp-r2-xref.py` 与 `wifi-flow-audit.py`。

### 72.2 干净独立 worktree 持久 KC 与 Boot 84 离线镜像（`.wt-boot84` 构建完毕已清理）

- 在干净独立 detached worktree `.wt-boot84`（指向 `3768383`，使用隔离 APFS CoW 暂存避免干扰共享目录、构后立即移除且 `git worktree list` 仅余主库）编出持久 KC 与 `../muyu-build/boot84-dmac3070/image/`（`shasum -a 256 -c SHA256SUMS` 全 `OK`，相对 Boot 83 仅将 `piano-wifi-q6peek=1` 升为 `piano-wifi-q6peek=5`，保持 `piano-wifi-fwlog=7`、`dp-full23` 为 `0`）：

| 工件 | 大小（bytes） | SHA-256 | 说明 |
| :--- | ---: | :--- | :--- |
| `kernelcollection-persistent.bin` | `112,541,696` | `ab56b9df83ccbe6a6b484d44b7928b43d2164a019c4428b033d5c7422ddaf80b` | `78` entries、`0 problem slots`、`PianoWifi` `879` ptrs |
| `esp.img` | `1,073,741,824` | `4f61a7e7e494afaa12277fcbf3aa16926448815ad3a77ec744ee8adb6a1dac52` | `../muyu-build/boot84-dmac3070/image/` |
| `esp.simg` | `201,330,524` | `8a986deec35d1ae5f4ed5840b83418cbfc1b0a22d7da4ed970bc801f1852313e` | 稀疏镜像（反解哈希与 `esp.img` 一致） |
| `BOOT.BIN` | `198,874,756` | `879d0ea745818690ddd5cf54ad3198578993ee09a579b8063008cbd0f60dea11` | `KC=ab56b9df...`、`ADT=75296`、`seed=85805360` |
| `boot-esp-persistent.img` / `boot-args.txt` | `3,633,152` / `1,591` | `32b43a7cadbe4fca4b308732e2961f79672b8f1d324995479e58b2bc48910899` / `8e7c956d4248fa69049c095dd9b7ddc50bdeef96c6e6a8624e5c93bc20a503f3` | `piano-wifi-q6peek=5 piano-wifi-fwlog=7` |

- **已证实**：Boot 84 只读诊断默认关闭、`14/14` 单测 + `5/5` ASan/UBSan + 全套审计、持久 KC（`0 problem slots`）与离线镜像包全部纯离线验真。
- **待实机判定（推断/仍未知）**：macOS 运行期 `0xe0903070`（是否缺失 bit 0 / 偏离 Android `0x00000dbf`）、`0xe0906040..7f`/`9040..7f`、`0xe0b9001c/a8` 与 `PMK8550` GPIO 3（`0x0ba`）实时配置是否处于关断态，须待用户授权单次 **Boot 84**（`piano-wifi-q6peek=5`）实机采样后由 `--log` 解码核实。

```sh
python3 tools/wifi/boot/wifi-boot84-dmac3070-compare.py --selftest --check \
  --out /Users/yujiale/muyu-private-dump/boot84-dmac3070-prep-check.json
```

<a id="73-boot-84-实机验证macos-0xe09030700x9缺-0x0db60xe09060407f90407f-全等与-pmk8550-gpio-3-未配为-func1-slp_tmr0device-verified-host-verified2026-12-14"></a>
## 73. Boot 84 实机验证：macOS `0xe0903070=0x9`（缺 `0x0db6`）、`0xe0906040..7f`/`9040..7f` 全等与 `PMK8550` GPIO 3 未配为 `func1` / `SLP_TMR=0`（device-verified + host-verified，2026-12-14）

经授权刷入 `../muyu-build/boot84-dmac3070/image/`（`esp.img` `4f61a7e7...`，`piano-wifi-q6peek=5 piano-wifi-fwlog=7`，`dp-full23` 关闭）完成单次受控 **Boot 84** 只读采集，测后立即通过 `run.zsh restore` 将 `macos_esp` 恢复至原 `f5cb9e74416b4d135eec522af346eb37df640c0205a0099e1024ddb7273ecf6a`（`Android muyu _a, ESP verified`）。采得 `boot84-xnu.log`（`392,188 B`, SHA-256 `0b3619cf318532f5d2e9f3f938f59902e0f487324373e16f04a2a134d90a454d`）与 `boot84-wifi.log`（`252,034 B`, SHA-256 `2c99350147d3e72557a372d3f82299bd94705d86061f2645a0f090e8c3e8352a`），全日志 `1157/1157` 行零丢行、`fwlogfull` `28/28` 帧 `dropped=0`（`wifi-fwlog-decode.py --check` `1610/1610` 全解码）；扫描收 `12` 帧/`7` BSS（无匹配目标热点，于 `step 701` 超时退出），`after-scan` 仍为 `rx0_tp=0x18, rx1_tp=0, rx3_tp=0, dst0_hp=0x88`。

### 73.1 Boot 84 R2 8 块 `q6peek`（`220 B`）vs Android 候选 R2 实机对平（`device-verified`）

- [`tools/wifi/boot/wifi-boot84-dmac3070-compare.py`](../tools/wifi/boot/wifi-boot84-dmac3070-compare.py) `--log` 在 `before-scan`（`+3556..3572 ms`）与 `after-scan`（`+5422..5439 ms`）均 `2–3 ms` 内零错误取回全 `8/8` 块（`rc=0, ok=0xff`）：

| 区域 / 偏移 | macOS `before-scan` | macOS `after-scan` | Android 候选 R2 | 裁定 |
| :--- | :--- | :--- | :--- | :--- |
| `0xe0903030` (`DMAC_CMN` W1C) | `0x00000000` | `0x00000000` | `0x00000000` | **全等（`1/1`）** |
| `0xe0903070` (`DMAC_CMN` 总使能) | **`0x00000009`** | **`0x00000009`** | **`0x00000dbf`** | **差异 `0x0db6`（bits 1,2,4,5,7,8,10,11 为 0）** |
| `0xe0906020` (`DMAC_M0` 空闲) | `0x03850cf1` (`bit24=1`) | `0x02850cd0` (`bit24=0`) | `0x03850cf1` | **扫描后跌出空闲 + `6030=2/6034=e000/603c=2`** |
| `0xe0906040..7f` (`D_IMR_RX_OK` 等) | `6074=0, 6078=0x54` | `6074=0, 6078=0x54` | `6074=0, 6078=0x54` | **全等（`16/16` 字）** |
| `0xe0909040..7f` (MAC1 镜像) | `9054=0x48, 9078=0x54` | `9054=0x48, 9078=0x54` | `9054=0x48, 9078=0x54` | **全等（`16/16` 字）** |
| `0xe0b51030` (`GLOTIM_US_TIMER`) | `0x0031f7a7` (`3.27 s`) | `0x004e73cd` (`5.14 s`) | `0x25d9fb7c` (`635.04 s`) | **正常递增** |
| `0xe0b9001c` | `0x00000100` | `0x00000100` | `0x00000100` | **全等（`1/1`）** |
| `0xe0b900a8` (`SLP_TMR_VAL`) | **`0x00000000:0`** | **`0x00000000:0`** | **`0x013e24aa:0`** | **macOS 停 `0`（Q6 `aon_pmm_sync_success 0`）** |

- **两项决定性排除与定位**：
  1. **排清 `0xe0906040..7f` / `0xe0909040..7f` 差异**：macOS 与 Android 在 `before-scan` 和 `after-scan` 的这 `32` 个字 `100%` 逐位一致；真正缺失的是 **`0xe0903070` 上的 `0x0db6` 位掩码**（MAC0 bit 0 与 MAC1 bit 3 已在位呈 `0x9`，而 `0x0db6` 未置位）。
  2. **`0xe0b9001c == 0x100` 且 `GLOTIM` 递增，但 `0xe0b900a8 == 0`**：再次实证 `Q6` 本身已完成时钟控制字初始化，外部 `32.768 kHz` 睡眠时钟未起振。

### 73.2 `PMK8550` GPIO 1..4 只读 SPMI 观测：实证 GPIO 3（`alt_sleep_clk`）处于静态高电平输出态

- Boot 84 持 `piano_wcn_pmu_lock`（`kOpExtReadL` 只读）采得 `PMK8550` `pinctrl@b800` 全部 `4` 路 GPIO：

| 引脚 | `PPID` / `APID` / `owner` | `type/sub` | `status` | `mode` / `vin` / `pull` | `src` / `out` / `en` | 含义 |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `pmk8550_gpio1` | `0x0b8` / `107` / `EE 4` | `10/12` | `0x80` | `00 / 00 / 04` | `00 / 01 / 80` | 使能态静态输出高（owner EE4） |
| `pmk8550_gpio2` | `0x0b9` / `108` / `EE 4` | `10/12` | `0x80` | `00 / 00 / 04` | `00 / 01 / 80` | 使能态静态输出高（owner EE4） |
| **`pmk8550_gpio3`** | **`0x0ba` / `494` / `EE 0`** | **`10/12`** | **`0x80`** | **`00 / 00 / 04`** | **`00 / 01 / 80`** | **APPS `EE 0` 拥有，但 `src=00`（未配 `func1` `alt_sleep_clk`）** |
| `pmk8550_gpio4` | `0x0bb` / `109` / `EE 4` | `10/12` | `0x80` | `00 / 00 / 04` | `00 / 01 / 80` | 使能态静态输出高（owner EE4） |

- **已证实**：(1) `macos_esp` 在测后立即恢复 `f5cb9e74...`；(2) `0xe0906040..7f`/`9040..7f` 与 `0xe0b9001c` 与 Android 逐位相同；(3) `0xe0903070` 在 macOS 为 `0x00000009`（缺 `0x0db6`）；(4) `PMK8550` GPIO 3（`PPID 0x0ba`, APPS `EE 0` 拥有）在 UEFI/macOS 冷启后呈 `mode=00, src=00, out=01, en=80`（未切换至 `func1` 时钟复用），且芯片内 `SLP_TMR_VAL` 始终为 `0`。
- **推断与下一步（纯离线先行）**：建议先 **100% 纯离线**追查两项：(1) 在 Q6 镜像/ROM 与 `whalEnableInterrupts`（`0x01363ae4`）逆向确认 `0xe0903070` 中 **`0x0db6`** 的每一位归属及为何 macOS 仅剩 `0x9`；(2) 在 HyperOS/UEFI/`PMK8550` 文档或只读检查下确认 Android `PMK8550` GPIO 3（`0x0ba`）正常时的 `mode/src/en` 寄存器值，以及 `qcom,pdc_init_table` 与 `alt_sleep_clk` 对 `dst0` 中断 / `rx1_tp=rx3_tp=0` 的实际因果。

```sh
python3 tools/wifi/boot/wifi-boot84-dmac3070-compare.py --selftest --check \
  --log ../muyu-private-dump/boot84-wifi.log \
  --out /Users/yujiale/muyu-private-dump/boot84-dmac3070-compare.json
```

<a id="74-纯离线闭环-boot-84-实机差值0xe0903070-的-0x0db6boot-77-0xe0903084-与-0xe09060140x6-归因host-verified2026-12-14"></a>
## 74. 纯离线闭环 Boot 84 实机差值：`0xe0903070` 的 `0x0db6`、Boot 77 `0xe0903084` 与 `0xe0906014=0x6` 归因（host-verified，2026-12-14）

在 `100%` 纯离线条件下（零 `adb`、零 `fastboot`、零 C++/KC/ESP 改动），新增 [`tools/wifi/boot/wifi-boot84-0db6-offline-xref.py`](../tools/wifi/boot/wifi-boot84-0db6-offline-xref.py)（`--selftest --check` PASS、`--out` 拒写仓内 `rc=2`），反汇编 `amss20.bin` 彻底闭环 Boot 84 测得的全部 `3` 处寄存器差值：

1. **修正 `whalEnableInterrupts` Hexagon VLIW 语义（解释 Boot 84 `0xe0903070 == 0x9`）**：
   - `0x01363b8c..0x01363b94` 为同一 VLIW 指令包：`{ r7 = #0x54; memw(r9+#0x0) |= r7 }` 随后 `{ memw(r6+#0x0) |= r7 }`。
   - 因此 `0xe0903070`（`r9`）实际或入的是**旧 `r7`**（MAC0 为 `0x1`、MAC1 为 `0x8`，合计 **`0x00000009`**），而新值 **`0x54`** 仅写入 `0xe0906078`/`0xe0909078`（`r6`）。`Boot 84` 实机读数 `0x00000009` 正是 `whalEnableInterrupts` 在正常未进 UMAC 错误使能前/后（PM 关断）的预期值。
2. **`0x0db6`（`0x00000dbf ^ 0x00000009`）与 `0xe0903084 = 0x7fff` 完全闭环为 UMAC 错误/Panic 中断**：
   - `seg10` 虚表 `[0x0141a828] = 0x014be7ec`（错误/Panic ISR，于槽位 `0xc` 处理 `and(r17,##0xdbf)` 与 `and(r17,##0xdb6)`）及 `[0x0141a82c] = 0x014be69c`（错误使能）：`0x014be69c` 向 `0xe0903030`/`0xe0903070` 置入 **`0x0db6`**，并向 **`0xe0903084`** 与 `clkobj[0]`（`[0x014052a0]`）写入 **`0x7fff`**（对平 Android H2 `h_903080.bin[1] == 0x7fff`）。
   - 配对关断函数 `0x014bee18` 以 `0x0db6`/`~0x0db6` 清零 `0xe0903070`、`0xe0903084` 与 `clkobj[0]`（对平 Boot 77 `u_3080[1] == 0x0` 及 Boot 84 `0xe0903070 == 0x9`），受 `[0x0141ce18] = 0x013647c4 -> 0x01364748` PM 门控调用——**正式排除 `0xe0903070` 缺 `0x0db6` 与 `0xe0903084 = 0` 为 `dst0` 中断静默或 `rx1_tp=rx3_tp=0` 病因**。
3. **`0xe0906014 = 0x6` 闭环为 PMM 休眠序列标志**：
   - `[0x0141ce48] = 0x01364e48`（引用 `0x01a4a74e` `"_whal_pmm_wlan_pwr_seq_sleep_cmn___RAM"`）在 `0x01364f94..fa4` 向 `0xe0906014`（MAC1 `+0x3000`）置入 **`0x6`**，解释运行期有 PM/WoW 休眠循环的 Android 读得 `0x6` 而冷启未眠的 macOS 读得 `0x0`。
- **仍未知 / 下一步收敛方向**：Boot 84 全 `UMAC`/`DMAC_CMN` 中断差异已全部闭环排除；实机仍待排查的两条物理主线仅为：(1) 扫描收帧后 `DMAC_M0` 为何持续非空闲（`6020=0x02850cd0 bit24=0`、`6030=2/6034=0xe000/603c=2`、`dst0_hp=0x88/tp=0x60` 滞留 `2` 帧）及 Q6 `rx1`/`rx3` `tp_addr` 未写回的硬件原因；(2) `PMK8550` GPIO 3（`0x0ba` `alt_sleep_clk`、`owner EE 0`）与 `SLP_TMR=0` 在 HyperOS 零重启下的实际寄存器对照，以及 `SLP_TMR=0` 是否间接阻止扫描期内正常中断/休眠状态机。

```sh
python3 tools/wifi/boot/wifi-boot84-0db6-offline-xref.py --selftest --check \
  --out /Users/yujiale/muyu-private-dump/boot84-0db6-offline-xref.json
```

<a id="75-候选-r3hyperos-零重启只读采样-pmk8550-gpio-3alt_sleep_clk基线与-boot-84-对照device-verified-host-verified2026-12-14"></a>
## 75. 候选 R3：HyperOS 零重启只读采样 `PMK8550` GPIO 3（`alt_sleep_clk`）基线与 Boot 84 对照（device-verified + host-verified，2026-12-14）

在零重启、零刷机、Wi-Fi 持续连接（`_a` 槽 `sys.boot_completed=1`）下，临时只读挂载 `debugfs`（`mount -t debugfs -o ro`，采后立即 `umount` + `rmdir` 清理），将 HyperOS 实机 `PMK8550` `pinctrl@b800` 采样归档至 `../muyu-private-dump/android-pmk8550-gpio3-r3-20261214/`（`12` 份校验文件、`SHA256SUMS` 全通过，`macos_esp` 前后均保持 `f5cb9e74416b4d135eec522af346eb37df640c0205a0099e1024ddb7273ecf6a` 不变）。

| 观测维度 | HyperOS `_a` 实机（候选 R3） | macOS Boot 84 实机 | 结论 |
| :--- | :--- | :--- | :--- |
| `PMK8550` `gpio3`（`0x0ba`）引脚复用 | `pmk8550@0:pinctrl@b800` **`(HOG) function func1 group gpio3`**（`gpio1/2/4/5/6` 均 `UNCLAIMED`） | **`owner 0, mode=00, vin=00, pull=04, src=00, out=01, en=80`**（静态高输出，非 `func1`） | **已证实硬件时钟复用分叉** |
| `PMK8550` DTS 默认 hog 契约 | `alt_sleep_clk_default`: `pins="gpio3"`, `function="func1"`, `output-enable`, `bias-disable` | UEFI 未执行该 hog，`pinctrl-spmi-gpio` 在 macOS 侧尚无驱动 | **解释为何停留在 `src=00 out=01`** |
| WCN7850 `0xe0b900a8` (`SLP_TMR_VAL`) | `0x013e24aa`（约 `32.83 kHz` 递增，候选 R2） | `0x00000000`（Boot 83/84 全程为 `0`，`GLOTIM` 正常递增） | **直接吻合 `32.768 kHz` 输入缺失** |

- 新增 [`tools/wifi/rxdma/wifi-pmk8550-gpio3-r3-xref.py`](../tools/wifi/rxdma/wifi-pmk8550-gpio3-r3-xref.py)（`--selftest --check` PASS、`--out` 拒写仓内 `rc=2`）自动对平上述 `12` 份归档文件、[`live-fdt.dts`](../../muyu-private-dump/os4040/live-fdt.dts)、`boot84-dmac3070-compare.json` 与 `android-dmac-irq-slp-r2-20261214/h_b900a8.bin`。
- **已证实**：(1) HyperOS 仅通过 `pmk8550@0:pinctrl@b800` `(HOG)` 将 `gpio3` 切到 **`function func1`**，其余 `gpio1/2/4/5/6` 均为未认领；(2) macOS 上 `gpio3`（`PPID 0x0ba`）归属 **`owner EE 0`**，因 UEFI 未接管该 hog 而停在 `mode=00 src=00 out=01 en=80` 静态高电平态，致使芯片 `SLP_TMR_VAL = 0`。
- **仍未知（待判断）**：`PMK8550` GPIO 3 `32.768 kHz` 缺失究竟仅导致 `aon_pmm_sync_success 0` 还是同时影响扫描期内 `dst0` 中断 / `DMAC_M0` 排水，须通过纯离线追踪 `0xe0906030/34/3c` 硬件握手或受控对比验证。

```sh
python3 tools/wifi/rxdma/wifi-pmk8550-gpio3-r3-xref.py --selftest --check \
  --out /Users/yujiale/muyu-private-dump/android-pmk8550-gpio3-r3-xref.json
```

<a id="76-纯离线闭环-dmac_m0-0xe0906020-6030-6034-603c-6074-与-slp_tmr-耦合审计host-verified2026-12-14"></a>
## 76. 纯离线闭环 `DMAC_M0` `0xe0906020 / 6030 / 6034 / 603c / 6074` 与 `SLP_TMR` 耦合审计（host-verified，2026-12-14）

在 `100%` 纯离线条件下（零 `adb`、零 `fastboot`、零 C++/KC/ESP 改动），新增 [`tools/wifi/rxdma/wifi-dmac-m0-6030-offline-xref.py`](../tools/wifi/rxdma/wifi-dmac-m0-6030-offline-xref.py)（`--selftest --check` PASS、`--out` 拒写仓内 `rc=2`），基于 [`amss20.bin`](../../muyu-private-dump/os4040/firmware/kiwi/amss20.bin)、Q6 ROM 窗口（`w_1c92c00.bin`/`w_1c20200.bin`/`w_1c1eb00.bin`/`w_1e52600.bin`/`w_1e53800.bin`）、Android 候选 R2 与 `Boot 80/84` 实机日志完成 `DMAC_M0` 与 `SLP_TMR` 全链路审计：

1. **`0xe0906024..603c` 实为 7 通道 `DMAC_M0` 错误/Panic + 状态 W1C ISR，且与 IMR 交集全为 `0`**：
   - `amss20.bin` `0x014c9e40..a8` 索引 `0x01528cc8` `24` 项 `8 B` 子模块名表；ROM `w_1c92c00.bin`（`[0x0141a7a0]` `whalGetPendingDmcmnInterrupts`）读取总 ISR/IMR `0xe090606c`/`6070`，按 bit 0..6 分别以 `0x01..0x15` 调 `0x01e51db8`：

| `DMAC_M0` ISR / IMR | `6070` 位 | 模块表 ID/名 | `w_1c92c00` Panic / Err 掩码 | Android R2 `IMR` | Boot 84 扫前 / 扫后 | Boot 80 扫前 | `ISR & IMR` |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `6024` / `6048` | bit 0 | `0x01` `TXDMA` | `0x3fffd` / `0x0f5d` | `0x0003fffd` | `0x0` / `0x0` | `0x0` | `0` |
| `6028` / `604c` | bit 1 | `0x10` `RXPCU1` | `0x00105` / `0x411fd` | `0x00000105` | `0x0` / `0x0` | `0x0` | `0` |
| `602c` / `6050` | bit 2 | `0x00` `CRYPTO` | `0x0016f` / `0x0163` | `0x0000016f` | `0x0` / `0x0` | `0x0` | `0` |
| `6030` / `6054` | bit 3 | `0x11` `SFM` | `0x00148` / `0x2240` | `0x00000148` | `0x0` / **`0x2`** | **`0x2`** | **`0`** |
| `6034` / `6058` | bit 4 | `0x02` `RXDMA` | `0x00580` / `0x0238` (+b6 `0x40`) | `0x000005c0` | `0x0` / **`0xe000`** | **`0xe000`** | **`0`** |
| `6038` / `605c` | bit 5 | `0x14` `RXDDRG` | `0x00db6` | `0x00000000` | `0x0` / `0x0` | `0x0` | `0` |
| `603c` / `6060` | bit 6 | `0x15` `RXD1SRG` | `0x0000c` | `0x00000000` | `0x0` / **`0x2`** | **`0x2`** | **`0`** |

   - 上述 `Boot 84` 扫后（`after-scan`）与 `Boot 80` 扫前（`before-scan`）出现的 `0xe0906030=0x2`、`6034=0xe000`、`603c=0x2` 与 Android R2 `IMR`（`0x148`/`0x5c0`/`0`）及 `w_1c92c00` 全错误/Panic 掩码的按位与**全为 `0`**；同时 `w_1c1eb00.bin` `0x01c1f388..d0` 将 `6030` bit 0 作状态轮询，`w_1c20200.bin` `0x01c208cc..0x01c209c0` 将 `6034` bit 0 作 `D_ISR_BUS_REQ`（见 `0x013648c0`）刷新完成位。

2. **`0xe0906020`（`DMAC_M0_R0_DMCMN_DMAC_IDLE`）位级解剖（`0x03850cf1 -> 0x02850cd0`）**：
   - 两态 XOR 严格等于 **`0x01000021`**（仅清零 **bits `{0, 5, 24}`**，而 `0x01364b78` 检查的 bit 4 与 `0x01c1f3a0` 检查的 bit 7 仍为 `1`）：
     - **bit 0**（`0x1`）：`amss20` `0x014c276c..74`、`0x014c2830..4c`（`"whal_wmac_dmac_assert_idle"` / `"DMAC_M0_R0_DMCMN_DMAC_IDLE/MAC"`）与 `0x014c51e0..214` 读作 MAC0 总 DMAC 空闲位。
     - **bit 5**（`0x20`）：虚表 `[0x0141a1f4] = 0x01e5410c`（`w_1e53800.bin`）提取 `extractu(r2,#0x1,#0x5)`。
     - **bit 24**（`0x01000000`）：`w_1c20200.bin` `0x01c20948..84` 读取 `0xe0906020` 并检测 `tstbit(r2,#0x18)`（通过时清返回值 bit 3 `& 0x17`）。交叉 `boot84-fwlog-decoded.json` 相邻两行：`whalStopPcuReceive: RX flush failure  status: 0x8` -> `rx_suspend on pdev:0, module:2, status:16, flags 1, caller: 1c45f90`（证实 `0xe094f034`/`0xe094e000`、`6034` bit 0 与 `PMAC_IDLE` bit 24 已全过，仅 `6020` bit 24 为 `0`）。

3. **`0xe0906074`（`D_ISR_RX_OK`）W1C 语义与 `Boot 84` `dst0` 已消费 vs `rx1/rx3` 停滞解耦**：
   - `[0x0141a804] = 0x01e535b4`（`w_1e52600.bin`）读取 `0xe0906074` 并 W1C 回写清零，`[0x0141a820] = 0x01e53770` 只读 `0xe0906074`；`0x01364424..5c` 与 `0x013648c0..954` 按 `6074 & 6078`（`0x54`）计算挂起 `D_ISR_RX_OK`。
   - `Boot 84` 扫后实证 `dst0_hp=0x88, dst0_tp=0x60`（已消化 `24` dword = `96 B`，匹配 `rx0 tp_addr=0x18`，仅余 `10` dword 待取，且已触发 `12` 帧/`7` BSS 收包）、`0xe0906074 == 0` 符合 Q6 常规 W1C 清零；而 `rx1_hp=rx3_hp=0x30` 下其 `R2_TP` 与 SRAM `tp_addr`（`0x0147f318`/`0x0147f31c`）仍为 **`0`**。

4. **`SLP_TMR`（`0xe0b900a8`/`0xe0b9001c`）在 `amss20.bin` `PF_X` 的穷举扫描**：
   - 全可执行段仅命中 `5` 处：`0x013654c0`（PMM/GLOTIM 日志）、`0x014c1ae8`（PMM 休眠时长 `* 31 us`）、`0x014c2194`（64 位休眠唤醒阈值比较）、`0x014c3820`（PMM 休眠日志结构体）及 `0x01819fec`（初始化 `0xe0b9001c |= 0x100`）——**全部属于 PMM/休眠子系统，对 `RXDMA`/`rx1`/`rx3`/`dst0`/`DMAC_M0` 存在 `0` 条直接软件代码边**。

- **已证实**：(1) `6030=0x2`（`SFM`）、`6034=0xe000`（`RXDMA`）、`603c=0x2`（`RXD1SRG`）全为**被屏蔽的非错误/非 Panic 状态位**（与 Android R2 `IMR` 交集为 `0`），非错误断言诱因；(2) `6020` 收帧后仅清零 **bits `{0, 5, 24}`**，其中 bit 24=`0` 直接解释 Boot 83/84 日志中的 `whalStopPcuReceive status: 0x8` / `rx_suspend status: 16`；(3) `amss20.bin` 中 `SLP_TMR` 与 RXDMA 无直接固件代码耦合。
- **推断 / 仍未知**：(1) 缺少内部 HWIO 文档，`6030` bit 1、`6034` bits 13..15、`603c` bit 1 及 `6020` bit 5 的各自精确硅片子字段名未命名（按现象推断为 DMA/SFM/FIFO 忙闲或未清空排队指示）；(2) `PMK8550` GPIO 3 `32.768 kHz` 缺失（`SLP_TMR=0`）或未转储 ROM 是否存在**纯硬件或芯片级间接副作用**导致 `rx1`/`rx3` `tp_addr` 不写回与 `6020` bit 24 不回 `1`，目前纯离线尚不能排除，须在「深追 `rx1`/`rx3` 消费者指针写回链」或「受控打开 `PMK8550` GPIO 3 `func1` 实机对照」之间二选一。

```sh
python3 tools/wifi/rxdma/wifi-dmac-m0-6030-offline-xref.py --selftest --check \
  --out /Users/yujiale/muyu-private-dump/dmac-m0-6030-offline-xref.json
```

<a id="77-纯离线深挖hal_srng-rx_suspend_resume_msg-写回闭环rx0-vs-rx1rx3-8-轮实机规律与-android-h2-活态-dmac_m1-对照host-verified2026-12-14"></a>
## 77. 纯离线深挖：`HAL_SRNG` / `rx_suspend_resume_msg` 写回闭环、`rx0` vs `rx1/rx3` 8 轮实机规律与 Android H2 活态 `DMAC_M1` 对照（host-verified，2026-12-14）

在 `100%` 纯离线条件下（零 `adb`、零 `fastboot`、零 C++/KC/ESP 改动），新增 [`tools/wifi/rxdma/wifi-rx-tp-writeback-offline-xref.py`](../tools/wifi/rxdma/wifi-rx-tp-writeback-offline-xref.py)（`--selftest --check` PASS、`--out` 拒写仓内 `rc=2`），深入闭合软件写回路径、全 `24` 份 Android 与 `8` 轮 macOS 实机指针规律以及 Android H2 活态对照：

| 对比维度 | Android H2 MAC0（闲态） | Android H2 **MAC1（活态）** | macOS Boot 80 `before-scan`（收 `2` 帧） | macOS Boot 84 `after-scan`（收 `17` 帧） |
| :--- | :--- | :--- | :--- | :--- |
| `s_tp_area`（`rx0/rx1/rx3/dst0_hp`） | `0a / 0a / 0a / 28` | **`20 / 20 / 20 / 80`** | `00 / 00 / 00 / 10` | `18 / 00 / 00 / 88` |
| `DMAC_IDLE`（`6020` / `9020`） | `0x03850cf1` | **`0x02850cd0`** | `0x02850cd0` | `0x02850cd0` |
| `6030/34/3c`（`9030/34/3c`） | `0 / 0 / 0` | **`0 / 0 / 0`**（无置位） | `0x2 / 0xe000 / 0x2` | `0x2 / 0xe000 / 0x2` |
| `rx0/1/3 R0_RING_MISC` | `0x000080c0` | `0x000080c0` | **`0x00008040`** | **`0x00008040`** |

1. **`HAL_SRNG` 软件只读闭环与 `R0_RING_MISC`（bit 6/7/15/`LOOP_CNT`）**：
   - 核实 [`amss20.bin`](../../muyu-private-dump/os4040/firmware/kiwi/amss20.bin) `HAL_SRNG` 虚表 `0x0141d000..dc` 与 `w_e54800.bin`：`hal_srng_access_start`（`0x01e553b8`）仅读 `*(srng->tp_addr)`，`hal_srng_access_end`（`0x01e55200`）仅写 `R2_HP`；**仅** `hal_srng_advance_tp`（`0x01e5582c`, `[0x0141d078]`）与 `hal_srng_rewind_tp`（`0x01e55908`, `[0x0141d07c]`）写回 `*(srng->tp_addr)` 与 `R2_TP`，而全部 `8` 个 `WAL RX` ROM 窗对其调用数为 **`0`**（同时 `w_c00c00.bin` 在 `line#845` 前仅调用 `0x1e553ac/5d70/5408/5564`）。
   - `amss20.bin` `0x014c602c..0x014c6174`（`[0x0141d0a0]/[0x0141d080]`）置 bit 15、开关 bit 6（`SRNG_ENABLE`）并轮询 bit 7（`SRNG_IS_IDLE`, `#0x28` 次）；`dst0 R0_RING_MISC` `LOOP_CNT`（`bits[25:22]`）在 Boot 84 从 `0x000080c0`（`0`）进至 `0x004080c0`（`1`），Android `h_r0_dst0m0`/`m1` 分别为 `0x028080c0`（`10`）与 `0x01c080c0`（`7`）。
2. **`rx_suspend_resume_msg` 延迟排水路径闭环（`w_1c4b000.bin` + `w_c4c000.bin`）**：
   - `0x01c4be44` 检查 `rx_ctxt->+0x614/+0x34c/+0x2d4`（`0x1e550f4`/`0x1e5504c`）；`0x01c4bf70..bfbc` 读 `rx0 R2_HP/TP` 并打 `0xf2012cb0`（`rx_suspend_resume_msg`）；`w_c4c000.bin` 于 `0x01c4c040` 调 `0x1e535a8` W1C 清 `0xe0906074`，依次执行 `0x1c4be44` -> `0x1c4cdc4/cf2c/e7bc`（排空）与 `0x1c017cc/1d2c`（复环补填）。
3. **全 `24` 份 Android 与 `8` 轮 macOS 实机定量定律**：
   - Android `4` 组 `10/10` 连续跃迁严守 **`Δrx1 == Δrx3 == Δ(dst0/4) (mod 0x40)`**（同时 `ping_01->02` 实证 `Δrx0=0x20 > Δ(dst0/4)=0x04`）。
   - macOS 全 `8/8` 轮 `q6peek`（`boot79/79b/80/81a/81b/82/83/84`）扫后严守 **`rx0_tp == (rx0_hp - 0x10) & 0x3f == dst0_tp/4`**（且 `Boot 80` 扫前 `rx0_hp=0x10 -> rx0_tp=0` 验证预取深度 `0x10`），而 `rx1_hp == rx3_hp >= 0x30`（远超 `0x18` 预取深度）下 **`rx1_tp == rx3_tp == 0` 且全 `R2_TP == 0`**。

- **已证实**：(1) 协议/软件层对 `rx1`/`rx3` `tp_addr` 写回已全排查闭环，`rx1`/`rx3` 缺失回写发生于硬件侧且与 `rx0` 正常消费/写回并存；(2) Android H2 活态 `DMAC_M1`（`0x02850cd0`）下 `9030=9034=903c=0` 与 `misc=0x80c0`，与 macOS 活态 `DMAC_M0` 形成直接硬对比。
- **推断 / 仍未知**：纯离线静态边界已基本触顶；`macOS` 尚未采集 `dst0 R0 (+0x24/+0x28/+0x2c)` 与 `WBM2RXDMA_LINK R0`，且 `PMK8550` GPIO 3（`32.768 kHz`）与上述硬件差集是否关联需下一步零重启采数或受控实机 A/B 验证。

```sh
python3 tools/wifi/rxdma/wifi-rx-tp-writeback-offline-xref.py --selftest --check \
  --out /Users/yujiale/muyu-private-dump/rx-tp-writeback-offline-xref.json
```

<a id="78-候选-r4hyperos-零重启只读补采突发-t0t1wbm2rxdma_link-等-3-环-r0-与缺失-q6-rom-w_1c4cc001c4e4001e51800device-verified-host-verified2026-12-14"></a>
## 78. 候选 R4：HyperOS 零重启只读补采（突发 `t0/t1`、`WBM2RXDMA_LINK` 等 `3` 环 `R0` 与缺失 Q6 ROM `w_1c4cc00/1c4e400/1e51800`，device-verified + host-verified，2026-12-14）

在用户授权下对已停留在 HyperOS `_a` 的平板执行零重启、零刷写、全只读采集（通过 `/proc/cldkiwi_v2/athdiagpfs` 完成 **31/31 次白名单只读读取，合计 `12,716 B`**，全部 `rc=0`、零硬/软 `dmesg` 告警、`wifi_ok=True`、`probe_hi == probe_hi_end == 40e9ebcc1ebd...`、`h_probe == h_probe_end == 0x09249249`，采毕立即清理 `/data/local/tmp/athdiag` 并复核 `macos_esp` SHA-256 保持 `f5cb9e74416b4d135eec522af346eb37df640c0205a0099e1024ddb7273ecf6a` 不变）。原始镜像与 `manifest.json`/`SHA256SUMS` 归档于仓外私有 `../muyu-private-dump/android-rxdma-r4-20261214/`，所有结论由 [`tools/wifi/rxdma/wifi-rxdma-r4-xref.py`](../tools/wifi/rxdma/wifi-rxdma-r4-xref.py) 离线验真。

1. **活态突发流量采样（`t0 -> 网关 3 包 ping -> t1`）实证 `MAC0` 跨越 3 圈回绕下的指针定律与 `DMAC` 态**：
   - `t0..t1` 间 `m1` 保持静止，`m0` 的 `dst0` 推进并回绕 3 圈：`dst0_m0_misc` `LOOP_CNT`（`bits[25:22]`）从 `6` 升至 `9`（`0x018080c0 -> 0x024080c0`），`s_tp_area` `dst0.m0` 由 `0x0f8 -> 0x0c0`（线性推进 **`0x2c8` B = 178 个描述符**，`mod 0x40 = 0x32`）；同步测得 `rx1.m0` (`0x26 -> 0x18`) 与 `rx3.m0` (`0x3e -> 0x30`) 均为 **`+0x32 (mod 0x40)`**，与 **`Δrx1 == Δrx3 == Δ(dst0/4)`** 实时吻合（`rx0.m0`: `0x1a -> 0x14`，`rx2.m0`: `0xc8a -> 0xc92`）。
   - 在上述活跃突发下，双 MAC 的 `DMAC_M0/M1` (`0xe0906000`/`9000`) 快照均返回 **`6020=9020=0x03850cf1`**、**`6030=6034=603c=9030=9034=903c=0`** 及 **`6074=9074=0`**；且 `m0` 与 `m1` 的 `rx0/rx1/rx3` `R0_RING_MISC` 在 `t0` 和 `t1` 全部读回 **`0x000080c0`**（`SRNG_ENABLE=1, SRNG_IS_IDLE=1`），与 macOS Boot 80/84 扫后仍滞留 `0x00008040`、`6020=0x02850cd0` 及 `6030=0x2/6034=0xe000/603c=0x2` 形成直接硬对比。
2. **补齐缺失 `3` 块 RXDMA `R0` 原厂基线（`120 B/块`）**：
   - **`WBM2RXDMA_LINK` (`0xe0942438`)**：`SIZE=0x00280056`、`MISC=0x000080c3`、`TP_ADDR=0x00a3709c`（`0xe0a3709c`）、`+0x3c/+0x40/+0x44 = 0x1 / 0x3 / 0x2a`（对照 macOS Boot 83/84 `whal_ilp.c` 唯一非零空环计数 `WBM2RXDMA_LINK 0x1`）。
   - **`RXDMA2REO_CMD` (`0xe09425a0`)**：`SIZE=0x01f80000`、`MISC=0x028080c3`（`LOOP_CNT=10`）、`HP_ADDR=0x00a3b000`（`0xe0a3b000`）、`+0x2c=0x73`；**`RXDMA_ERR_DST` (`0xe0942618`)**：主机 `BASE=0x2009b540000`、`SIZE=0x1ff80000`、`MISC=0x000080c0`、`+0x24/+0x28 = 0x10008 / 0x10000`。
3. **缺失 Q6 ROM 窗（`w_1c4cc00` / `w_1c4e400` / `w_1e51800`）Hexagon v68 反汇编闭环**：
   - **`w_1c4cc00.bin` (`0x01c4cdc4` & `0x01c4cf2c`)**：`rx_suspend_resume_msg`（`w_c4c000.bin` `0x01c4c060..68`）调用的两处工作者均为纯软件/描述符队列清理与轮询（`0x01c4cdc4` 循环 `7` 个 `0x78`-stride 源项与 `5` 个 `0xc0`-stride 目的项调用 `0x01c4a094`；`0x01c4cf2c` 轮询状态字调用 `0x01c4d054` `timeout=0x2710`），**含 `0` 处 `0xe09xxxxx` HWIO 访问**；同窗 `0x01c4d0e0..d184` 调用 `amss20` `0x014c40a0` 快照 `0xe0906020` 与 `dst0 R2`（`0xe0943070/74`）至 `0x01564328`。
   - **`w_1c4e400.bin` (`0x01c4e7bc`)**：`rx_suspend_resume_msg` 第三工作者仅围绕 **`dst0` (`*(rx_ctx+0x2d4)`)** 工作（调 `0x01e54e60`/`0x01c4be44(3,1)` 存 `##0x0151e298`，若 `rx_ctx+0xaf4` bit 4 与 `+0xd44` 非零则调 `0x01e54f70/53ac/5cf4/5564` 排空并写 `##0x0151e29c` 后调 `0x01c4be44(1,0)`），**同样含 `0` 处 `0xe09xxxxx` HWIO 访问**且不涉及 `rx1`/`rx3`。
   - **`w_1e51800.bin` (`0x01e51db8` & `[0x0141a784..98]`)**：`0x01e51db8` 实为经 `[0x0141a788]` 跳往本窗 **`0x01e51dc4`** 的跳转桩（DMAC/UMAC 中断日志记录器，被 `w_1c92c00.bin` 在 `16` 处调用并受 `0x01405006/07` 等门控）；邻接 `[0x0141a784]=0x01e51c88`、`[0x0141a78c]=0x01e51f24`、`[0x0141a790]=0x01e520f0` 及 RAM 补丁 `[0x0141a794]=0x014befac` 则构成 `0xe0a40034` / `0xe0b682c4` `UMAC_CMN` 总控中断分发链。

- **已证实**：(1) Android 活态突发（178 帧回绕 `dst0`）下 `Δrx1 == Δrx3 == Δ(dst0/4)` 实时成立，同时 `6030/34/3c == 0` 且 `rx0/1/3 R0_RING_MISC == 0x80c0`；(2) `rx_suspend_resume_msg` 全 3 个延迟工作者仅软件排空 `dst0`，零直接 HWIO 或 `rx1`/`rx3` 写回；(3) `0x01e51db8` 系经 `[0x0141a788]` 指向 `0x01e51dc4` 的 DMAC/UMAC 中断日志桩；(4) `WBM2RXDMA_LINK` / `RXDMA2REO_CMD` / `RXDMA_ERR_DST` 原厂 `R0` 基线已完整采样。
- **推断 / 仍未知**：因 `athdiagpfs` 快照在发/收 ping 后微秒级捕获时 Q6 已排空并回 `IS_IDLE=1`（故 `t0/t1` `6020=0x03850cf1` 属稳态间隔）；macOS 上 `rx1/rx3` 未写回与 `6020 bit 24=0` / `6030=2` / `6034=0xe000` / `603c=2` 滞留的最终区分点仍在两项硬件对比：（A）**macOS 单次只读 `WBM2RXDMA_LINK` / `dst0 R0` 与（B）受控开启 `PMK8550 GPIO 3` `func1`（恢复 `32.768 kHz` `SLP_TMR`）的实机单变量 A/B 验证**。

```sh
python3 tools/wifi/rxdma/wifi-rxdma-r4-xref.py --selftest --check \
  --out /Users/yujiale/muyu-private-dump/android-rxdma-r4-xref.json
```

<a id="79-纯离线筹备-boot-85默认关闭只读-r4-4-环-q6peek-bit-3可选-pmk8550-gpio-3-func1-时钟与双单变量隔离镜像包host-verified2026-12-14"></a>
## 79. 纯离线筹备 Boot 85：默认关闭只读 R4 4 环 `q6peek` bit 3、可选 `PMK8550` GPIO 3 `func1` 时钟与双单变量隔离镜像包（host-verified，2026-12-14）

在 `100%` 纯离线条件下（**零 `adb`、零 `fastboot`、零刷机、`macos_esp` 保持 `f5cb9e74416b4d135eec522af346eb37df640c0205a0099e1024ddb7273ecf6a` 原封不动**，不触碰无关脏文件），完成 **Boot 85** 单变量对照筹备（C++ 提交 `cf00fbf`），使实机阶段可在不重编内核的前提下严格单变量验证 `WBM2RXDMA_LINK`/`dst0 R0` 与 `PMK8550` GPIO 3 `32.768 kHz` `alt_sleep_clk` 的影响：

1. **默认关闭代码与单元测试（`cf00fbf`，`0` 默认行为变化）**：
   - [`WifiDp.h`](../drivers/soc/wifi/PianoWifi/WifiDp.h) 与 [`PianoWifi.cpp`](../drivers/soc/wifi/PianoWifi/PianoWifi.cpp)：新增受 `piano-wifi-q6peek` bit 3（`0x8`）控制的 `kQ6PeekR4Specs[4]`（`480 B`/阶段，纯 `QMI 0x0030 mem_type=0x0c` 只读：`r0_wbm2rxdma_link` `0xe0942438`、`r0_rxdma2reo_cmd` `0xe09425a0`、`r0_rxdma_err_dst` `0xe0942618` 与 `r0_dst0_m0` `0xe0942690`，输出 `r4_summary`）；默认仍为 `0`。
   - [`WifiSurvey.h`](../drivers/soc/wifi/PianoWifi/WifiSurvey.h) 与 [`PianoWifi.cpp`](../drivers/soc/wifi/PianoWifi/PianoWifi.cpp)：新增严格门控于 `piano-wifi-pmk-sleep-clk=1`（默认 `0`）的 `configurePmk8550SleepClk` 与 `kPmk8550SleepClkWrites[5]`（`{0x41:0x00, 0x42:0x05, 0x40:0x01, 0x44:0x02, 0x46:0x80}`，精确对齐主线 `pinctrl-spmi-gpio.c` `GPIO_LV_VIN2` 寄存器语义与 [`live-fdt.dts`](../../muyu-private-dump/os4040/live-fdt.dts) `alt_sleep_clk_default`），写入前锁定检查 `arbiter.v7`、`owner == EE 0` 与 `type=0x10 / subtype=0x12`，仅临时映射目标 `APID` 写通道（`0x0c500000 + 0x1000 * apid`），写毕读回校验并打印 `pmk8550_sleep_clk` 行（保持 `spmiWr()` 观察窗口只读不变）。
   - [`dp_host.cpp`](../drivers/soc/wifi/PianoWifi/tests/dp_host.cpp) 与 [`wifi_host.cpp`](../drivers/soc/wifi/PianoWifi/tests/wifi_host.cpp)：补齐 `kQ6PeekR4Specs` 与 `testPmk8550SleepClk`（含正确路径、`owner != 0` 拒绝、`subtype != 0x12` 拒绝与写错早停）；实跑 **`14/14` 全部 C++ 主机测试 + `6/6` ASan/UBSan（`wifi`/`wmi`/`sta`/`dp`/`ba`/`qmi`，`UBSAN_OPTIONS=halt_on_error=1`）+ Python 审计全 PASS**。
2. **干净独立 worktree `.wt-boot85` 持久化 KC 与双单变量隔离离线镜像（构后已清理 `.wt-boot85`）**：

| 工件 | 大小（bytes） | SHA-256 | 单变量差异 / 说明 |
| :--- | ---: | :--- | :--- |
| `boot85-pmk-clk-offline/kernelcollection-persistent.bin` | `112,541,696` | `52e2382cb0fd8ada0010c1b5a0b24e18a6bffddee78758d353eb4d1381c924ec` | `78` entries、全虚表 `0 problem slots`、`PianoWifi` `889` ptrs |
| `boot85a-r0-ro/image/esp.img` / `esp.simg` | `1,073,741,824` / `201,330,524` | `f1481a20e2be11db2bd6af4c7b990ce7554ce41c595ac47e8e5bc7bbfea9df40` / `b03fdb135d63949e636199a8297e01954c47821c6f3760f546bce26133994782` | **85A 基线对照**：`piano-wifi-q6peek=13`（仅只读 `+R4`），无 `pmk-sleep-clk` |
| `boot85b-pmk-clk/image/esp.img` / `esp.simg` | `1,073,741,824` / `201,330,524` | `4b54f10066f789a040c2502574294d54d1f55f9406254df1389d12789009af10` / `d0e3b8b4e8127ee2edf58380dbfa216c2c9f7e18c109eaa54b9f3203d3f7dbfb` | **85B 单变量实验**：同 KC + `boot-esp-persistent.img`（`32b43a7c...`），仅新增 **`piano-wifi-pmk-sleep-clk=1`** |

- **已证实**：(1) 全 `14` 组主机单测、`6` 组 ASan/UBSan、持久化 KC（`0 problem slots`）与双单变量镜像（`SHA256SUMS` 全 `OK`，[`tools/wifi/boot/wifi-boot85-prep-compare.py`](../tools/wifi/boot/wifi-boot85-prep-compare.py) 验真仅相差 `["piano-wifi-pmk-sleep-clk=1"]`）全部纯离线通过；(2) `macos_esp` 保持 `f5cb9e74...` 未动，`.wt-boot85` 与临时暂存目录均已清理。
- **待实机判定（推断 / 仍未知）**：`WBM2RXDMA_LINK`/`dst0 R0` 在 macOS 运行期的真实值（85A），以及恢复 `PMK8550` GPIO 3 `func1`（`SLP_TMR` 32.768 kHz 恢复计数）后 `rx1`/`rx3` `tp_addr` 写回与 `DMAC_M0` `6020`/`6030`/`6034`/`603c` 是否发生变化（85B），均须待用户授权单次实机验证。

```sh
python3 tools/wifi/boot/wifi-boot85-prep-compare.py --selftest --check \
  --out /Users/yujiale/muyu-private-dump/boot85-prep-check.json
```

---

<a id="80-boot-85b-单变量实机突破恢复-pmk8550-gpio-3-func132768-khz-alt_sleep_clk一并修通-slp_tmrrx1rx3-tp_addr-回写dmac_m0-空闲与实时收帧device-verified-host-verified2026-12-14"></a>
## 80. Boot 85B 单变量实机突破：恢复 `PMK8550` GPIO 3 `func1`（`32.768 kHz` `alt_sleep_clk`）一并修通 `SLP_TMR`、`rx1`/`rx3` `tp_addr` 回写、`DMAC_M0` 空闲与实时收帧（device-verified + host-verified，2026-12-14）

在用户显式授权下对严格单变量对照包 **`boot85b-pmk-clk`**（`esp.img` SHA-256 `4b54f10066f789a040c2502574294d54d1f55f9406254df1389d12789009af10`，仅较 `boot84`/`boot85a` 多出 **`piano-wifi-pmk-sleep-clk=1`**，带只读 `q6peek=13`）执行单次实机启动，随后立即执行 `restore` 退回 HyperOS `_a`（`macos_esp` 核验恢复 `f5cb9e74416b4d135eec522af346eb37df640c0205a0099e1024ddb7273ecf6a`）。离线日志 [`boot85b-wifi.log`](../../muyu-private-dump/boot85b-wifi.log) 与 [`boot85b-fwlog-decoded.json`](../../muyu-private-dump/boot85b-fwlog-decoded.json)（[`tools/wifi/firmware/wifi-fwlog-decode.py`](../tools/wifi/firmware/wifi-fwlog-decode.py) `msgs=1583, matched=1583/1583, exact_argc=1573/1583`）证实 **`PMK8550` GPIO 3 `alt_sleep_clk` 缺失即导致 `rx1`/`rx3` 停滞在首访信道末才被动刷新与 `DMAC_M0` 假忙的总硬件根因**：

1. **`PMK8550` GPIO 3 `func1` 在 UEFI/macOS 接管期可无阻塞直配并恢复 32.768 kHz `SLP_TMR`**：
   - 探测到 `ppid 0x0ba`, `apid 494`, `owner EE 0`, `type=0x10/subtype=0x12`，`writes=5` 零失败：`before(mode=00 vin=00 pull=04 src=00 out=01 en=80)` -> **`after(mode=01 vin=00 pull=05 src=02 out=01 en=80)`**（与 Android R3 `func1` 一致）。
   - Q6 `SLP_TMR_VAL`（`0xe0b900a8`）立即按 **`32,765.87 Hz`** 稳定递增：扫前 `glotim=00269fce` / `slptmr=0001448f` -> 扫后 `glotim=004d5f05` / `slptmr=00028992`（`dg=2,539,319 us`, `ds=83,203 ticks`）；FWLOG `aon_pmm_sync_success` 由 Boot 84 的 **`0`（8 次全败）**变为 **`1`（2/2 一次通过：`SLP_TMR_VAL_LO 1ff14`, `22b72`）**。
2. **仅补这一路 32.768 kHz 时钟，`rx1`/`rx3` `tp_addr` 写回、`DMAC_M0` 与 `RXDMA` 全链路同步恢复**：
   - | 观测项 | Boot 84（无 `pmk-sleep-clk`） | Boot 85B（`+piano-wifi-pmk-sleep-clk=1`） | 变化结论 |
   - | :--- | :--- | :--- | :--- |
   - | **`SLP_TMR` / `aon_pmm_sync_success`** | `0` / `0`（8 次失败） | `0x1448f -> 0x28992`（`32.766 kHz`）/ **`1`**（`2/2`） | **32 kHz 同步恢复** |
   - | **扫后 `rx0 / rx1 / rx3` `tp_addr`** | `0x18 / 0x00 / 0x00`（`dst0_hp=0x88`） | **`0x30 / 0x30 / 0x30`**（`dst0=0xc0/0xc0` `1:1:1:4`） | **`rx1`/`rx3` 回写彻底恢复** |
   - | **扫后 SRC `R2` (`rx0 / rx1 / rx3`)** | `0x28/0, 0x30/0, 0x30/0`（TP 停 `0`） | **`0x00/0x30, 0x08/0x30, 0x08/0x30`**（DST 满排 `0xc0/0xc0`） | **三环双向 100% 消费** |
   - | **扫后 `R0_RING_MISC` (`rx0/1/3`)** | 全卡 `0x00008040`（`IS_IDLE=0`） | 全回 **`0x000080c0`**（`SRNG_ENABLE=1, IS_IDLE=1`） | **与 Android R4/H2 一致** |
   - | **扫前 -> 扫后 `DMAC_M0 0xe0906020`** | `0x03850cf1 -> 0x02850cd0`（失空闲） | **`0x03850cf1 -> 0x03850cf1`**（`bit24=1` 保持空闲） | **不再卡忙（`6038=0x241`）** |
   - | **`whalStopPcuReceive status: 0x8` / `rx_suspend status:16`** | 各 **`1`** 次 | 双双清零：**`0` / `0`**（`status:0` x4） | **扫描尾刷新失败清零** |
   - | **管理帧实机到达与 `wal_rx.c:2256`** | `+727 ms` (`visits 3`) 才吐 `12` 帧 / `7 BSSs`（`wal_rx=8`） | **`+73 ms` (`visits 1`) 即实时出帧**，共 `24` 帧 / `12 BSSs`（`wal_rx=20`） | **首信道实时投递，零迟滞** |
   - 另核对扫前/扫后 `DMAC_M0` `6030=0x2`/`6034=0xe000`/`603c=0x2` 在 Boot 85B 正常空闲态下仍现（`ISR & IMR == 0`，见 §76 证明其为无害正常状态锁存而非阻塞源），驱动最终按预期无报错停于 **`step 701: waiting for the join profile, no join profile was set`**。
3. **只读 `q6peek` bit 3（R4 4 环 `R0`）对照 Android R4/H2 完全闭环**：
   - Boot 85B 扫后 `r0_wbm2rxdma_link` (`28/30` 词全同；仅 `+0x0c SIZE` `0x280056` vs `0x2e0050`、`+0x44` 计 `0x2a` vs `0`)、`r0_rxdma2reo_cmd` (`28/30` 词全同；仅 `+0x10` `LOOP_CNT` `0x028080c3` vs `0x000080c3`、`+0x2c` `0x73` vs `0`)、`r0_dst0_m0` (`28/30` 词全同；仅 `+0x10` `0x028080c0` vs `0x004080c0`、`+0x2c` `0x2b` vs `0`) 与 `r0_rxdma_err_dst` (`25/30` 词全同；仅 5 处宿主 IOVA/运行指针不同) 全部一致，排除任何隐藏 SRNG 结构差异。
4. **已证实 / 下一步判断边界**：
   - **已证实**：macOS 下 WCN7850 Level 6 `RXDMA`/`DMAC_M0` 不空闲与 `rx1`/`rx3` 首轮停滞的唯一根因为 **`PMK8550` GPIO 3 `func1` (`32.768 kHz`) 未使能**；开启 `piano-wifi-pmk-sleep-clk=1` 后 Level 6 扫描期实时收帧、双环回写、三环归零空闲与 `DMAC_M0` 空闲已 **100% 通畅**。回归锁已固化至 [`tools/wifi/boot/wifi-boot85-prep-compare.py`](../tools/wifi/boot/wifi-boot85-prep-compare.py)（`--check-boot85b`）。
   - **下一步（尚未上机验证）**：(1) 将 `PMK8550` GPIO 3 `func1` 时钟恢复从调试开关转为默认安全初始化路径（或先在正常模式加 `piano-wifi-pmk-sleep-clk=1` 并闭关调试 peek）；(2) 进行 **Level 7 真实关联（WPA2-PSK/开放热点入网 + DHCP/EAPOL/数据面）** 实机推进（需先筹备 KC 与单步计划，并待用户明确授权后执行）。

```sh
python3 tools/wifi/boot/wifi-boot85-prep-compare.py --selftest --check --check-boot85b \
  --log ../muyu-private-dump/boot85b-wifi.log \
  --out /Users/yujiale/muyu-private-dump/boot85b-compare.json
```

---

<a id="81-纯离线将-pmk8550-32768-khz-时钟修复并入默认初始化并完成-level-7-入网路径对平审计host-verified2026-12-14"></a>
## 81. 纯离线将 `PMK8550` 32.768 kHz 时钟修复并入默认初始化，并完成 Level 7 入网路径对平审计（host-verified，2026-12-14）

在 Boot 85B 实机确认根因后，100% 纯离线（零 `adb`、零 `fastboot`、零实机刷机、零 `git push`）完成两项收口工作：将 **`PMK8550` GPIO 3 `func1`（`32.768 kHz` `alt_sleep_clk`）** 提升为 Level 2+ 默认初始化并保住 Level 1 只读零写语义，同时对照原厂 Android `kprobe_cold_init.txt` 与 `qca_cld3_kiwi_v2.ko` 核查全套 Level 7 关联命令、时序与交接开关。

1. **`PMK8550` 32.768 kHz 修复并入默认 Level 2+ 上电流程**：
   - **默认开启 + 显式退回开关**：[`PianoWifi.cpp`](../drivers/soc/wifi/PianoWifi/PianoWifi.cpp) 将 `gArgs.pmkSleepClk` 默认值由 `0` 改为 **`1`**（`bootArg("piano-wifi-pmk-sleep-clk", 1) != 0`；保留 `=0` 作纯 A/B 退回），同时维持所有调试采数参数（`q6peek` / `rxdmadiag` / `q6dump` / `fwlog` / `dpFull23`）默认 **`0`**。
   - **保住 Level 1 只读零写入契约**：将该配置从 Level 1 `reportPmic()` 迁出至独立辅助函数 **`ensurePmk8550SleepClk(stageName)`**，并在 Level 2 校准流 **`runCalPass()`** 与常规流 **`runPass()`**（持 `piano_wcn_pmu_lock(&gWcn.rails, 1)` 且紧邻 `powerUp()` 前）调用——Level 1（`piano-wifi=1 piano-wifi-spmi=1`）维持 `0 other stores`。
   - **幂等快路径（`already configured`）**：[`WifiSurvey.h`](../drivers/soc/wifi/PianoWifi/WifiSurvey.h) 新增 `pmk8550SleepClkConfigured()` 辅助函数。若 `before` 回读已匹配目标值（`mode=01 vin=00 pull=05 src=02 en=80`），`configurePmk8550SleepClk()` 直接返回 `ok=true, writesDone=0, why="already configured"`，避免冷校 Pass 1 → 任务 Pass 2 或重复重启多次触发无谓 SPMI 写；若 `!ok` 仅记日志不阻断非目标板流程。[`wifi_host.cpp`](../drivers/soc/wifi/PianoWifi/tests/wifi_host.cpp) 新增 `1b` 幂等快路径测试并重置失败路径前置状态。
2. **Level 7 入网路径纯离线对平审计（[`tools/wifi/firmware/wifi-l7-join-audit.py`](../tools/wifi/firmware/wifi-l7-join-audit.py)）**：
   - **默认状态机时序与 Android Mission 1:1 一致**：[`WifiSta.h`](../drivers/soc/wifi/PianoWifi/WifiSta.h) 默认 `qwzOrder = false`，按 `PEER_CREATE (0x6001)` -> `PEER_PARAM (0x6004)` -> `17x REO (0x6013)` ->（`0x1f3f` 可选 `0x5021`/`0x5019`）-> `VDEV_START (0x5003)` -> `MGMT_TX Auth/Assoc (0x7008)` -> `PEER_ASSOC (0x6005)` -> `VDEV_UP (0x5005)` -> `INSTALL_KEY (0x5009)` 推进，与 `kprobe_cold_init.txt` 冷启序列完全一致。
   - **10 条 Level 7 WMI 线格式核查（`8/10` 逐字节相等，记下 `2` 处 Kiwi v2 尾字观察项）**：
     - | WMI 命令 | 移植版 TLV 净荷 | Android `kprobe` / `.ko` | 对平判断 |
     - | :--- | :--- | :--- | :--- |
     - | `0x6001` `PEER_CREATE` / `0x6004` `PEER_PARAM` / `0x6013` `REO` (`x17`) | `32 B` / `24 B` / `40 B` | `32 B` / `24 B` / `40 B` | **精确相等** |
     - | `0x5021` `NSS_CHAIN` / `0x5019` `AGGR_SIZE` (`x2`) / `0x5003` `VDEV_START` | `76 B` / `20 B` / `180 B` | `76 B` / `20 B` / `180 B` | **精确相等** |
     - | `0x7008` `MGMT_TX` (Auth 30 B / Assoc >=64 B) / `0x5009` `INSTALL_KEY` | `92 B` / `124 B` / `124 B` | `92 B` / `124 B` / `124 B`（CCMP 计算一致） | **精确相等** |
     - | **`0x5005` `VDEV_UP`** | `kWmiVdevUpWords=8` (`36 B` TLV, `32 B` body) | `send_vdev_up_cmd_tlv` **`40 B` TLV (`36 B` body `0x005c0024`, 9 词)** | **少 `1` 尾字（待观察）** |
     - | **`0x6005` `PEER_ASSOC`** | `kWmiPeerAssocWords=61` (`248 B` 定长 TLV, `244 B` body) | `send_peer_assoc_cmd_tlv` **`252 B` 定长 (`248 B` body `0x006500f8`, 62 词)** + EHT/MLO 共 `428 B` | **少 `1` 尾字 + 扩展数组（待观察）** |
   - **交接与配置边界澄清**：[`PianoWifi.cpp`](../drivers/soc/wifi/PianoWifi/PianoWifi.cpp) 确认两处 `rxLayoutForSelectionMode(HttRxSelMode(gArgs.l6rxsel))` 严格配对 `HTT 0x0c` 与 `RX` 解析偏移（`level8Selection()` 在 `l6rxsel != 0` 时不重发 18 词旧包）；`piano-wifi-l7target` 探针强制 `l7file=0` 且无密钥（故无匹配 AP 时预期停于 `step 701`），后续真机关联应切用实网配置/菜单触发（并保持 `kBhiErrDbg2=0x014fbff9`/`kBhiErrDbg3=0x4d8` 预检哨兵与 `piano-wifi-l7=0x1f3f`/`kStaFlagsDefault` 基线）。
3. **验证与已证实 / 下一步边界**：
   - **已证实（`host-verified`）**：`14/14` C++ 主机单测 + `6/6` ASan/UBSan（`wmi`/`sta`/`dp`/`ba`/`qmi`/`wifi`）+ `tools/wifi/firmware/wifi-l7-join-audit.py --selftest --check` + `tools/wifi/boot/wifi-boot85-prep-compare.py --selftest --check --check-boot85b` + `tools/wifi/firmware/wifi-flow-audit.py` 全部 PASS。
   - **尚未实机验证**：新版 KC 编译打包、默认开启 `pmkSleepClk` 在冷启校准/正常扫描的实机表现，以及 **Level 7 真实入网（Auth/Assoc/PEER_ASSOC/VDEV_UP/EAPOL/DHCP 与 `0x5005`/`0x6005` 尾字固件实收反应）**，均须待用户授权单次实机实验。

```sh
python3 tools/wifi/firmware/wifi-l7-join-audit.py --selftest --check \
  --out /Users/yujiale/muyu-private-dump/l7-join-audit.json
```

<a id="82-boot-86e86g-通网收官与-boot-87-离线加固device-verified-host-verified2026-12-15"></a>
## 82. Boot 86e–86g 通网收官与 Boot 87 离线加固（device-verified + host-verified，2026-12-15）

1. **Boot 86e–86g 实机闭环（`device-verified`）**：
   - **Boot 86e 根因定位**：确认开启 `piano-wifi-dp-full23=1` 时 REO `IX2/IX3` 将流哈希路由至宿主未轮询的 `REO2SW5..8`，导致关联后数据面无收包；恢复默认 `dp-full23=0`（`REO2SW1..4` + `IX2/IX3=0x11111111`）即可正常投递数据帧。
   - **Boot 86f 实机通网**：打通 macOS 原生 Wi-Fi 菜单扫描与关联、WPA2-PSK 四次握手（`piano-wifi-supplicant`）、DHCP、DNS 与公网访问，以及 2.4 GHz / 5 GHz 热点切换。
   - **Boot 86g HE 80 MHz / BA256 验证**：启用 `piano-wifi-phy=3` 后实机协商至 Wi-Fi 6 HE 80 MHz 2×2 MIMO（PHY `1201 Mbps`）并激活 RX BA256；连续传输 `126.7 MB` 零错零掉线。
2. **Boot 87 驱动收尾与两轮审查加固（`host-verified`）**：
   - **16 位安全 RX BA `descId`（[`WifiBa.h`](../drivers/soc/wifi/PianoWifi/WifiBa.h)）**：定义 `kBaDescBase = 0x0000ba00u`、`kBaDescSeqMask = 0xffu` 与 `baMakeDescId`/`baIsDescId`，解决 `seq == 0` 碰撞与 16 位截断，并在 [`PianoWifi.cpp`](../drivers/soc/wifi/PianoWifi/PianoWifi.cpp) 移除 `baTxComplete()` 冗余块作用域。
   - **802.11w PMF / WPA2-PSK-SHA256 / BIP-CMAC-128 IGTK**：[`WifiHw.h`](../drivers/soc/wifi/PianoWifi/WifiHw.h) 新增 `kRsnCipherBip = 6`；[`WifiWmi.h`](../drivers/soc/wifi/PianoWifi/WifiWmi.h) `wmiParseRsn()` 标记 1 字节截断 `rsnCaps` 并解析 Group Management Cipher；[`WifiDot11.h`](../drivers/soc/wifi/PianoWifi/WifiDot11.h) 提取共享 `dot11BuildRsnElement()`（`WifiNet.h::netRsnElement()` 复用）；[`WifiSta.h`](../drivers/soc/wifi/PianoWifi/WifiSta.h) 新增 `Sta::pmf` 与 `securityFits()` PMF 协商逻辑（完整保留既有非 MFPR 的 WPA2-PSK 与 WPA2/WPA3-Transition 路径）；[`PianoWifiNet.h`](../drivers/soc/wifi/PianoWifi/PianoWifiNet.h) / [`WifiNet.h`](../drivers/soc/wifi/PianoWifi/WifiNet.h) / [`PianoWifi.cpp`](../drivers/soc/wifi/PianoWifi/PianoWifi.cpp) 支持 `PIANO_WIFI_KEY_IGTK`（`index=4|5`, `cipher=6`, `16 B`）、`kWmiCipherCmac` 安装与每关联周期 `assocRefused` 重置；用户态 `../muyu-build/boot87-daily-wifi/piano-wifi-supplicant.c` 实现 RFC 4493 AES-CMAC-128、IEEE 802.11 KDF-SHA256、IGTK KDE 解析与 PMF M3 强制校验。
   - **安全与代码风格加固**：`AUTHORIZE` 门控要求 `pairwiseDone && assocRefused == 0 && !pairwiseWaiting && !groupWaiting && !igtkWaiting`（密钥安装失败返回 `EIO`）；[`PianoWifiEthernet.cpp`](../drivers/soc/wifi/PianoWifi/PianoWifiEthernet.cpp) 在 `apple80211On` 与 `attachInterface()` 失败/析构路径防护空指针并释放 `fMedium`/`fMedium11`；`PianoWifi.cpp` 将 64 KiB `gFwlogFullBuf`/`gFwlogFullMeta` 改为 `(gArgs.fwlog & 4u) != 0` 时惰性 `IOMallocZero` 分配，并清理匿名命名空间内冗余 `static`；supplicant 侧增加常量时间 MIC 比较 `ct_eq`、`CCCrypt` 返回值/溢出校验与可移植 `#include "PianoWifiNet.h"`；同步消除 [`WifiDp.h`](../drivers/soc/wifi/PianoWifi/WifiDp.h) / [`WifiChannels.h`](../drivers/soc/wifi/PianoWifi/WifiChannels.h) / `tests/` 的全部 `-Wshadow` 警告并扩展 [`ba_host.cpp`](../drivers/soc/wifi/PianoWifi/tests/ba_host.cpp) / [`net_host.cpp`](../drivers/soc/wifi/PianoWifi/tests/net_host.cpp) / [`sta_host.cpp`](../drivers/soc/wifi/PianoWifi/tests/sta_host.cpp) 单元测试。
3. **严格验证与离线日用归档（`host-verified`）**：
   - `14/14` Wi-Fi 主机单测在 `-std=c++20 -O2 -Wall -Wextra -Wshadow -Wundef -Wimplicit-fallthrough -Werror -fsanitize=address,undefined` 下零警告全过；`WifiQrtr.c` C11 `-Wall -Wextra -Werror` 全过；全目录 `0` Tab / `0` CRLF / `0` 行尾空格 / `100%` SPDX；`piano-wifi-supplicant --self-test` 在 `-std=c11 -Wshadow -Wconversion -Werror -fsanitize=address,undefined` 下 `PASS: 0 failure(s)`。
   - **持久 KC**：`../muyu-build/boot87-daily-wifi-kc/kernelcollection-persistent.bin`（`79b04e56c94952b2924ef97651aa9575aa222c551490399588521a9d2796ca23`，`0 problem slots`）。
   - **日用 `data-persist=2` ESP**：`../muyu-build/boot87-daily-wifi/image/`（`shasum -a 256 -c SHA256SUMS` 全过：`esp.img` `b5f982cc47e9cfb54ebbf769b31cf84d6a691a81ad1760b8e1772306c5cd5ddc`、`esp.simg` `a6d44f15e56ba9f34c85a5e4bbad6073ffb8d7d12b919cb57f5b3baf7b0212ed`、`BOOT.BIN` `459be1a16432e67d44b2422d6929685328e61373645a0cd5a950af43dea72f85`、`boot-esp-persistent.img` `32b43a7cadbe4fca4b308732e2961f79672b8f1d324995479e58b2bc48910899`、`boot-args.txt` `54187dd6f4fdc2fa5e81179ce8f7a19163908fa7bda547b6d3a3489c6d0d9ef9`）。
   - **`arm64` supplicant & TrustCache**：`../muyu-build/boot87-daily-wifi/piano-wifi-supplicant`（`9301530875761f33140d9dc50f207f77718d091b8cc9ff0dda9c7ac4fb3d37d7`，CDHash `68811bcfc66aad2d55eec851769652d842730d64`）、`../muyu-build/boot87-daily-wifi/apple-gpu-wifi.trustcache`（`59cbd04b5993f5107352741beb6c2b7d7d38d11a2eccb2552cb3f954f71b49bf`）、安装脚本 `../muyu-build/boot87-daily-wifi/install-piano-wifi-supplicant.sh`（`95907 B`）、刷机脚本 `../muyu-build/boot87-daily-wifi/run.zsh`。
4. **已知遗留项（已记录，未阻塞日用）**：
   1. 纯 WPA3-Only（SAE Dragonfly P-256 + 内核↔用户态 Auth 中继 + `airportd` WPA3 能力位逆向）；WPA2/WPA3-Transition 仍可按 WPA2-PSK 正常接入。
   2. 真实 802.11w PMF 热点下，Kiwi 固件对 Robust Management Frame（Category 3 ADDBA/DELBA 及单播 Deauth/Disassoc）TX/RX 加密的实机核验。
   3. Boot 86g 已协商 HE 80 MHz 1201 Mbps 链路，实测外网单流吞吐约 7–9 Mbps，外部限速 vs 2 ms 轮询周期 A/B 留作后续专项。

<a id="83-pure-wpa3-onlywpa3-sae-group-19-nist-p-256-pmf-required全栈离线实现与-boot-88-就绪"></a>
## 83. Pure WPA3-Only（WPA3-SAE / Group 19 NIST P-256 / PMF-Required）全栈离线实现与 Boot 88 就绪

1. **macOS `Apple80211` 能力位与认证参数核实（静态反汇编 `IO80211::Apple80211Associate2`，`0x25ed243d0`）**：
   - `WifiApple80211.h` 补齐 `kCapBits`：`kCapMfp = 48`（`handle+0x5e` bit 0）、`kCapMfpRequired = 49`（`handle+0x5e` bit 1）、`kCapWpa3Sae = 75`（`handle+0x61` bit 3）。
   - `parseAssociate()` 依据实机二进制逻辑接纳 `auth_upper & (0x1000 | 0x2000)` 发起 Pure WPA3-SAE 关联（仅允许 key cipher `10` 与 1..63 字节口令，拒绝 cipher `6` 原始 PMK）；`kCurrentNetwork` 与 `kAuthType` 按 `auth_type` 返回 `0x0400`（`3`, WPA2-PSK-SHA256）或 `0x1000`（`4`, WPA3-SAE），新增 `kRsnXe` 属性并联动扫描发布的 `"rsnxe"`（IE `244`）。
2. **内核 SAE Auth 中继、RSNXE 与 PMF-Required 联动**：
   - [PianoWifiNet.h](../drivers/soc/wifi/PianoWifi/PianoWifiNet.h) 与 [WifiNet.h](../drivers/soc/wifi/PianoWifi/WifiNet.h)：新增 `PIANO_WIFI_8021X_AUTH_MAX = 512`、`STATE_AUTHENTICATING = 3`、`AUTH_RX = 5`、`AUTH_TX = 21`、`AUTH_DONE = 22`、`PIANO_WIFI_AKM_SAE = 8` 与 12 字节 `struct piano_wifi_8021x_auth`；WPA3-SAE 使用 `RSN` MFPR+MFPC 与 `RSNXE` H2E 能力位 `1u << 5`。
   - [WifiSta.h](../drivers/soc/wifi/PianoWifi/WifiSta.h) 与 [PianoWifi.cpp](../drivers/soc/wifi/PianoWifi/PianoWifi.cpp)：新增 8000 ms `awaitAuthentication()` SAE 认证窗口、双向 Auth 帧收发队列、认证通过后复用 `generation` 切换到 `STATE_ASSOCIATED`，以及 SAE 阶段 Deauth 不盲目重试约束。
3. **`piano-wifi-supplicant` 常时间 P-256 实现与外部 Oracle 校验**：
   - 外部构建目录 `../muyu-build/boot88-wpa3-sae/piano-wifi-supplicant.c` 实现常时间 Montgomery 域 NIST P-256、无分支 40 轮 H&P 与 H2E（`HKDF-Extract/Expand` + RFC 9380 SSWU）、Anti-Clogging（status `76`：H&P 原始 token 与 H2E Container EID `255` ext `93`）、SAE Commit/Confirm（status `0/77/126` 处置、`KCK`/`PMK`/`PMKID` 及结束后清零 `rand`）以及 AKM `8` 四次握手（`desc_ver = 0`、`AES-CMAC-128`、`KDF-SHA256`、`M2 RSNXE`、`M3 IGTK`）；补充审查修复 `WifiProfile.h` 重复分支、`PianoWifi.cpp` `saeAuthRx()`/`AUTH_DONE` 竞态门控、`load_profile_state()` 缓存命中时补派 WPA2 PMK、`h.sae_h2e` 作用域约束、`say()` `-Wformat=2` 属性与 `WifiApple80211.h`/`wmi_host.cpp` codestyle 清理。
   - `--self-test` 在 C11 ASan/UBSan + `-Wformat=2 -Wunreachable-code -Wnull-dereference -Werror` 下零警告零失败通过（`PASS: 0 failure(s)`），导出的 `PT`、`PWE_H2E`、`PWE_HP`、`KCK_DET`、`PMK_DET`、`PMKID_DET` 向量与独立纯 Python P-256 / SSWU / SAE 参考脚本逐比特一致；14 组主机测试 `ALL_14_STRICT_PASS`、59 份源码风格与零双空行检查 `STYLE_OK`，Clang Static Analyzer 全扫描（14 组测试、C 源码与 supplicant，`qmi_host.cpp` 补空指针防护并清理死存储后）0 告警。
4. **`boot88-wpa3-sae` 离线镜像与脚本就绪（外部目录，未执行刷写）**：
   - `../muyu-build/boot88-wpa3-sae/piano-wifi-supplicant`（`bf626146c297f8d1d169628da24c58ddc5b87feb2dbc2b57666307c93066ae95`，`CDHash=59042b86497eddac1ec459288953d9dfbd96f658`）、`install-piano-wifi-supplicant.sh`（内嵌 base64 SHA-256 校验通过）、`apple-gpu-wifi.trustcache`（`d02ed05ff4df33de5b8ba91c7c909f875e51fd88857494cd24230f60c2a31866`）。
   - `../muyu-build/boot88-wpa3-sae-kc/kernelcollection-persistent.bin`（`0e4f700529a194d391194764b727c0699eeed9df435175f94e233e0852d93cb8`）与 `../muyu-build/boot88-wpa3-sae/image/{BOOT.BIN,esp.img,esp.simg,boot-esp-persistent.img,boot-args.txt}`（`BOOT.BIN`：`8558b61e040bb05dc2c2b8e4457469fe6b8701faa38087ee93547dea205fc292`、`esp.img`：`a25af07d938782bbcfaf4d71ae2bdd16e042034202f024f7e200bda901cd385b`、`esp.simg`：`19769f3665fa45e5a1bd227b511d9bb82a2da802c6675415d4938746dc70735a`）打包并通过 `shasum -a 256 -c SHA256SUMS` 校验，`../muyu-build/boot88-wpa3-sae/run.zsh`（本机路径；此处目标当前不存在） 语法检查通过；实机 WPA3-Only 入网待下次上机验证。
