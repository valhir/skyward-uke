# WCN7850 RXDMA：固件与寄存器逆向（第 21–38 节）

> 本文由 [主索引与兼容锚点](WIFI-QWZ-RXDMA.md) 拆分而来；章节编号与原记录保持一致。

<a id="21-候选-f1q6-rom-0x01c9857c-与-wmi-0x4003-param-0xca1-完整因果链闭环及-boot-74a-离线裁定device-verified-离线"></a>
## 21. 候选 F1：Q6 ROM `0x01c9857c` 与 `WMI 0x4003 (param 0xca=1)` 完整因果链闭环及 Boot 74a 离线裁定（device-verified + 离线）

经用户授权，于 2026-12-13 在已停于 Android `_a` 的平板上完成**零重启、纯只读 13 次 `athdiag`**（仅使用 `mem_type=0x25`，合计 **`25,344 B`**，全部 `rc=0`、`hard_alerts=0`、`soft_alerts=0`、`wifi_ok=True`，首尾探针 `probe_hi == probe_hi_end == 40e9ebcc1ebd3380...`，已清理 `/data/local/tmp/athdiag` 且 `macos_esp` 保持 Boot 58C `fd879a62...` 不变）。原始二进制与 `manifest.json`/`SHA256SUMS` 归档于仓库外私有目录 `../muyu-private-dump/android-q6rom-f1-20261213/`，全部离线与实测断言固化于 [`tools/wifi/rxdma/wifi-halmac-f1-rom-xref.py`](../tools/wifi/rxdma/wifi-halmac-f1-rom-xref.py)（`--selftest` / `--check` 全部通过）。

### 21.1 受控只读 Q6 ROM 与 `wal_pdev` 实测结果（已证实）

| 观测项 | 地址 / 窗口 | 实测结果 | 说明 |
| --- | --- | --- | --- |
| `soc_ctxt` 表项 | `[0x015423ac/b0]` | `0x01621c1c` / `0x01621a78` | `wal_pdevs_ptr == soc_ctxt + 0x1a4` |
| `soc_sub_fc` | `[0x01621a78 + 0xfc]` | `0x01623188`（`+0x1c = 0x00000001`） | `bit0 = 1, bit1 = 0`（由 `0x01c98524`/`0x01c9857c` 维护） |
| `wal_pdev0` | `[0x01621a78 + 0x1a4]` | `0x015b9fd0`（`+0xe8 = 0x002200a8`） | **`bits[18:17] = 1`**, `bits[20:19] = 0`, `+0x1a8 = 0x01565450` |
| `wal_pdev1` | `[0x01621a78 + 0x1a8]` | `0x015cfff8`（`+0xe8 = 0x0023fea8`） | **`bits[18:17] = 1`**, `bits[20:19] = 0`, `+0x1a8 = 0x01565518` |
| ROM 控制器页 | `w_1c98000` + `w_1c99000` | `0x01c98000..0x01c997ff`（6 KiB） | 含 `0x01c9857c` / `0x01c985fc` / `0x01c98524` / `0x01c98650` |
| ROM `whalReset` 尾部 | `w_1c21900` + `w_1c20200` | `0x01c20200..0x01c228ff`（跨批 256 B 重叠全同） | `w_1c20200[0xf00:]` 与方案 E `w_1c21100[:0x100]` 逐字节一致 |

### 21.2 从原厂主机 WMI 到 `0xe0944090` bit 16 的 6 步指令级因果链（已证实 + 更正）

```text
1. Android qca_cld3_kiwi_v2 (kprobe L367/L1034, wmi_tlv +0x2dc idx 0xb7 -> 0xca)
   WMI_PDEV_SET_PARAM_CMDID (0x4003): w0=0x52000c, pdev_id=0, param_id=0xca, val=1
2. amss20.bin seg16 0x01820e64..78 -> 0x018283d8 -> 0x01828be8..fc (0xca -> r1=0x65)
   -> 0x01828e18..20 (pdev_id==0 broadcast) -> 0x01828fe8 -> 0x018293d0 (MAC0 & MAC1)
3. amss20.bin seg7 0x0136cc1c (wal_pdev_set_param): 0x0136cfa0..b0 (r17==0x65)
   -> 0x0136d33c..40 callr r2 (r2 = 0x01c9857c)
4. Q6 ROM w_1c98000 0x01c9857c(wal_pdev, 1): wal_pdev+0xe8 bits[18:17]=1,
   update soc_sub_fc+0x1c via 0x018ddf58/64, 0x01c985f8: direct jump 0x017a48c8!
5. amss20.bin seg16 0x017a48c8(whal_ctxt, 1): halmac0/1->byte_06 bits[2:1]=1 (0x48->0x4a),
   0xe0944090 bit16=1 (0x00060a3f->0x00070a3f), wmac+0xca5c bit31=0.
```

1. **解释方案 E 的“RAM 零生产调用点”现象（已证实 + 更正）**：第 20.2 节发现 `amss20.bin` 全 24 段对 `0x017a48c8` 的 32 位指针数为 `0`（不经 `seg10` 跳板调用）；F1 反汇编 `w_1c98000` 证实 **Q6 ROM `0x01c9857c` 在 `0x01c985f8` 直接以 PC 相对机器码 `0x5961e168`（`jump 0x017a48c8`）尾跳至 RAM `0x017a48c8(wal_pdev->+0x1a8, bits[18:17])`**，这正是 Android 在双 MAC 上同时置位 `halmac0/1->byte_06 = 0x4a` 与 `0xe0944090 = 0x00070a3f` 的真实生产链路。
2. **双 MAC 同步置位原因（已证实）**：原厂 Android 在冷启动 `WMI_READY` 后立即发送 `pdev_id = 0`（SOC 广播）的 `WMI 0x4003 (param_id = 0xca, val = 1)`（`kprobe_wmi_init_full.txt` L367 与 L1034，紧邻 `0xcf = 0`），经 `0x01828e18..20 → 0x01828fe8 → 0x018293d0` 循环调用 `0x0136cc1c(wal_pdev, 0x65, 1)` 覆盖 MAC0 与 MAC1。
3. **补充两项细化（已证实 + 更正）**：(a) `wal_pdev0/1 +0x1a8` 实测为 `0x01565450` / `0x01565518`（真实的 `whal_ctxt0/1` 句柄，不同于 `[0x014055f8/fc]` 的 `0x015699c0` / `0x01569c88`）；(b) `w_1c21900`（`0x01c21900..0x01c228ff`）完整覆盖 ROM `whalReset` `0x01c217b0..0x01c2215c` 尾部，全段含 `0` 条 `immext(#0xe0944080)`（`0x0e095102`）与 `0` 条 `immext(#0xca40)`（`0x00004329`），证实 `0xe0944090` bit 16 的运行期维护完全来自 `0x01369bd8`（由 RAM `whalReset` `0x017a2490` 与 `wow_enter`/`wow_resume` `0x0136f770`/`0x0136f9f4` 调用）。

### 21.3 与 `WifiLink.h` / Boot 74a 交叉核对：零重启离线排除候选 F2 与全 88 字 RXDMA 控制块（已证实）

- **代码核对（已证实）**：[`drivers/soc/wifi/PianoWifi/WifiLink.h`](../drivers/soc/wifi/PianoWifi/WifiLink.h) 第 537 行 `buildStockPreScanPdevParam`（由 `kPreStockPreScan = 1 << 16 = 0x10000` 门控）`case 2` 已构造出与 Android 逐位一致的 **`assocBuildPdevSetParam(w, at, capacity, 0xcau, 1u)`**（线值 `cmd=0x4003, w0=0x52000c, w1=0, w2=0xca, w3=1`），紧随 `case 3` `0xcf = 0`。
- **为什么 Boot 76 读到 `0x00060a3f` / `byte_06 = 0x48`（已证实）**：Boot 74b / Boot 75 / Boot 76 使用 `piano-wifi-l6pre = 0xf6f3bf`（**bit 16 = 0**，关闭 `kPreStockPreScan`），未发 `0x4003 (0, 0xca, 1)`，故 `wal_pdev->word_e8 bits[18:17]` 与 `halmac0/1->byte_06 bits[2:1]` 保持初值 `0`。
- **Boot 74a 已有实机结果直接否决候选 F2（已证实）**：此前 **Boot 74a**（`../muyu-private-dump/boot74a-xnu.log`，`piano-wifi-l6pre = 3666879 = 0x37f3bf`，**bit 16 = 1**，`stock init: preWmi=4 postWmi=0`）已在扫描前无报错完整发出包含 `0x4003 (0, 0xca, 1)` 在内的全部 4 条 `preWmi`（零 `line#456`，完成 Level 6 扫描并进入 Level 7 `VDEV_START`），但仍在 `VDEV +11 ms` 命中同一 **`0x1c01bfc:0x1cbbedc, line#845`**，且 Q6 SRAM 指针依旧为 **`rx1_tp[@0147f318]=00000000`、`rx3_tp[@0147f31c]=00000000`、`dst0_hp[@0147f320]=000000c0`、`rx0_tp[@0147f30c]=00000030`**。注：Boot 74a 早于 `rxdmadiag=1` 故日志未直接回读 `0x00944090`，但上述 6 步指令路径为无条件确定性写点，足以在不增加任何实机重启的前提下排除“单独补发 `0x4003 (0, 0xca, 1)` / 置位 `0x00944090` bit 16 修复 `line#845`”（即排除候选 F2）。

### 21.4 已证实 / 更正 / 推断 / 仍未知与下一步离线方向

- **已证实**：(1) Android 实时态下 `wal_pdev0/1`（`0x015b9fd0`/`0x015cfff8`）`+0xe8` 的 `bits[18:17]` 均为 `1`（`0x002200a8`/`0x0023fea8`），且完整 6 步链 `WMI 0x4003 (0, 0xca, 1) → 0x018283d8 → 0x018293d0 → 0x0136cc1c(0x65) → ROM 0x01c9857c → RAM 0x017a48c8` 精确解释了 Boot 76 与 Android 在 `0xe0944090` bit 16 与 `halmac0/1->byte_06` bit 1 上的唯一差异；(2) Boot 74a（`l6pre=0x37f3bf`, `preWmi=4`）已发 `0x4003 (0, 0xca, 1)` 却仍出现 `rx1_tp=rx3_tp=0` 与 `line#845`，故**全部 88/88 字 RXDMA `0xe094xxxx` 控制块（含 `0x00944090` bit 16）与全部静态 `R0` 环寄存器均已闭环排除**；(3) ROM `whalReset` 尾部 `w_1c21900` 不碰 `0xe0944090` 或 `wmac+0xca5c`。
- **更正**：(1) 第 20.2 节虽确认 `amss20.bin` 对 `0x017a48c8` 有 `0` 个 `seg10` 指针，但 Q6 ROM `0x01c9857c` 在 `0x01c985f8` 直接使用 PC 相对 `jump 0x017a48c8` 调用该 RAM 函数；(2) `wal_pdev0/1 +0x1a8` 实为 `0x01565450`/`0x01565518`（真实 `whal_ctxt0/1`），而非 `[0x014055f8/fc]`。
- **推断**：既然 88/88 RXDMA 控制寄存器、全部 `rx0`/`rx1`/`rx3` 静态 `R0`（含 `tp_addr` 翻译路径）以及 `halmac->byte_06` 均已证实无单因缺陷，且硬件确已消费全部 27 帧 `rx1`/`rx3` 并写出 `dst0_hp` 与 `rx0_tp`，则 **`rx1_tp` (`0x0147f318`) / `rx3_tp` (`0x0147f31c`) 写回门控或 DMA 通知缺失必然位于 `0xe094xxxx` RXDMA 控制块之外**——重点嫌疑集中在：`rx1`/`rx3` `R0` 写回触发条件（例如 `cint` / `RING_MISC` / `RXDMA_CMN` / `UMAC`/`CMN` 总线或门控寄存器）、`RXPCU`/`RXOLE`/`WBM`/`CE`/电源门控差异，或 Android `kprobe` 中尚未纳入 `preWmi=4` 的其余冷启动 WMI/QMI 命令（如 `0x35001`/`0x1c005`/`0x21001`/`0x1d009`/`0x0e003` 及未发 `postWmi` 项）。
- **仍未知**：(1) 在硬件已消费 `rx1`/`rx3` 缓冲并正常回写 `rx0_tp`（`0x0147f30c`）与 `dst0_hp`（`0x0147f320`）的同一片上总线上，究竟是哪一处非 `0xe094xxxx` 硬件门控/寄存器/WMI 初始化项阻止了 `rx1_tp`/`rx3_tp` 的回写；(2) 对应离线差异定位并经主机回归后再决定最小实机验证（本轮零重启，不触发候选 F2）。

---

<a id="22-候选-g纯离线跨启动取证与冷启动全栈对平host-verified-离线"></a>
## 22. 候选 G：纯离线跨启动取证与冷启动全栈对平（`host-verified` + 离线）

本轮全程纯离线分析（零 `adb` 命令、零平板重启、零驱动/KC 修改），结合 Boot 73/73b/74a/74b-r1/75/76 实机日志、`android-baseline-20261213` 冷启动全抓包、`android-rxdma-hwio-20261213` 及 `amss20.bin`/`qca_cld3_kiwi_v2.ko` 完成全栈交叉核对，全部可复现断言已固化至 [`tools/wifi/rxdma/wifi-rxdma-g-offline-xref.py`](../tools/wifi/rxdma/wifi-rxdma-g-offline-xref.py)（`--selftest --check` 全部通过）。

### 22.1 跨 6 次 macOS 启动定量对比、Boot 73 扫前锚定与 BAR0 `R2_TP` artifact（已证实 + 更正）

| 启动日志 | 阶段与条件 | 帧数（`dst0_hp/8`） | `dst0_hp` (`0147f320`) | `rx0_tp` (`0147f30c`) | `rx1_tp`/`rx3_tp` | `rx1` `misc` / `st` | 关键结论 |
| --- | --- | ---: | ---: | ---: | --- | --- | --- |
| `boot73` | **扫前 `step 637`**，`postWmi=4`，无 `VDEV`/`SCAN` | `4` | `0x20` | `0x08` (`4*2`) | **`0 / 0`** | **`0x80c0`** (`IDLE`) / `00360008` | **早于 `VDEV_CREATE`/`SCAN` 且 `rx1` 仍空闲即缺 `rx1/3_tp` 回写** |
| `boot75` | `line#845`（奇数帧，`rx0 empty=0`） | `21` | `0xa8` | `0x2a` (`21*2`) | **`0 / 0`** | `0x8040` / `003c0002` | `rx0_tp` 无须 `empty=1` 或 `batch=4` 倍数即逐帧回写 |
| `boot73b` | `line#845` | `24` | `0xc0` | `0x30` (`24*2`) | **`0 / 0`** | `0x8040` / `003e0000` | 启用 `httExtra=3`/`56Msi`/`dpStockMmio` 仍同态 |
| `boot74a` | `line#845`（`preWmi=4`，含 `0xca=1`） | `24` | `0xc0` | `0x30` (`24*2`) | **`0 / 0`** | `0x8040` / `003e0000` | 已发 `0x4003(0,0xca,1)` 仍逐字同态 |
| `boot74b-r1` | `line#845`（`postWmiReo`/`srngReset`） | `24` | `0xc0` | `0x30` (`24*2`) | **`0 / 0`** | `0x8040` / `003e0000` | `rx0 r2 hp=00 / tp=00`（BAR0 读 `R2_TP` 为 0） |
| `boot76` | `line#845`（奇数帧，`rx0 empty=1`） | `27` | `0xd8` | `0x36` (`27*2`) | **`0 / 0`** | `0x8040` / `003e0000` | `rx0 r2 hp=06 / tp=00`（BAR0 读 `R2_TP` 仍为 0） |

1. **扫前 `VDEV`/`SCAN` 之前即已复现故障（已证实）**：Boot 73 在 `step 637`（`VDEV_CREATE`/`RX_HASH`/`MAC_CONFIG`/`HTT 0x25` 与 `SCAN` 全未发生、`rx1` `RING_MISC=0x000080c0` 仍处 `IDLE` 且 `st=00360008` 有 `8` 字未预取）时，前 4 帧已令 `dst0_hp=0x20` 与 `rx0_tp=0x08` 同步推进，而 `rx1_tp`/`rx3_tp` 仍为 `0`。由此将故障因果严格收窄至 **`step 637` 之前的冷启动或硬件本身状态**。
2. **`rx0_tp` 写回条件排除与 Android 双对照（已证实）**：`boot75`（`21` 帧、`rx0 empty=0`）与 `boot76`（`27` 帧）均按 `rx0_tp = 2 * (dst0_hp / 8)` 逐帧回写，证明 `tp_addr` 回写既不受 `cint0`（`0x00040000`）4 批阈值阻塞，也不要求 `empty=1` 或高于 `LOW_THRESHOLD`。Android `s_tp_a.bin` → `s_tp_b.bin` 同窗口实测 `rx0_tp`（`0x1c→0x26`）、`rx1_tp`（`0x3a→0x30`）、`rx3_tp`（`0x12→0x08`）与 `dst0_hp`（`0x48→0x20`）全部非零推进。
3. **PCIe BAR0 `R2_TP` artifact 彻底闭合（已证实 + 更正）**：在 `boot74b-r1`/`boot75`/`boot76` 中，已正常推进至 `0x30`/`0x2a`/`0x36` 的健康源环 `rx0`，经 macOS PCIe BAR0 读 `0x0094302c`（`R2_TP`）同样返回 `0x00000000`（仅 `R2_HP` `0x00943028` 读回实时值），而 Android `h_r2.bin` 系经 `athdiag mem_type=0x0c`（Q6 侧读 `0xe094302c`）故非零——BAR0 `R2_TP=0` 并非硬件未更新内部指针的证据。
4. **未读 `R0` 尾部字段清点（已证实 + 仍未知）**：Android `h_r0_rx0m0`/`rx1m0`/`rx3m0.bin` 完整 `120 B`（30 字）中，`+0x38=0x00040000`、`+0x40=1`（`rx0`/`rx1`）或 `3`（`rx3`），而 Boot 76 仅采 `+0x00..+0x34`（`+0x38..+0x74` 在 macOS 尚未读回）。

### 22.2 冷启动全栈对平：WMI（`WMI_INIT` + 108 条 Run 1）、HTT、DP MMIO 与 QMI（已证实 + 更正）

1. **`WMI_INIT` 93 字逐字核对（已证实）**：[`drivers/soc/wifi/PianoWifi/WifiWmi.h`](../drivers/soc/wifi/PianoWifi/WifiWmi.h) `kStockLive`（`wmiBuildResourceConfigStockLive`）与 Android `kprobe_wmi_init_full.txt`（L331..L336）Run 1 `WMI_INIT`（`372 B`, `93` 字）相比，全部 83 个 `wmi_resource_config` 字（`w9..w91`）及固定头尾（`w0..w1`, `w3..w8`, `w92=0x00120000`）共 **92/93 字 100% 逐位一致**（仅 `w2` 回显固件 ABI 次版本 `0x5d2` vs `0x58c`）。
2. **Android Run 1 全量 108 条 / 30 种 WMI 与 `seg7 wal_pdev_set_param` 零 RXDMA 写点（已证实 + 更正）**：
   - 核查 `kprobe_wmi_init_full.txt` L331..L975 全部 **108 条 / 30 种 WMI**：首条 `VDEV_CREATE`（`0x5001`）位于 L518，Boot 73（`step 637` 前）之后的 `VDEV`/`PEER`/`WOW`/`MCAST`/`WLM`/`HT_VHT`/`COEX`/`DBGLOG`/`SET_IE`/`0x401f`/`OEM` 已先被排除为 `rx1_tp=0` 主因；其余建 VDEV 前命令（`0x1`, `0xa005`, `0x4034`×2, `0x1d01f`, `0x4003 0xca=1/0xcf=0`, `0x4031`×14, `0x3003`, `0x3007`, `0x3e001`, `0x0e003`）经 `amss20.bin` 反汇编定位均仅配置 DBR/OUI/扫描/TWT/EGAP 或 `wal_pdev_set_param`；对 `amss20.bin` `seg7` `wal_pdev_set_param`（`0x0136cc00..0x0136e800`）全段二进制扫描确认 **`0` 条 `immext(#0xe0xxxxxx)`**，完全不触碰 UMAC RXDMA 寄存器。
   - **更正 Boot 73 `postWmi=4` 与 `line#456`**：[`drivers/soc/wifi/PianoWifi/WifiLink.h`](../drivers/soc/wifi/PianoWifi/WifiLink.h) `buildStockPostHttPdevParam` 在 `case 1`（`VDEV_CREATE` 之前）发送了 `0x4003(0, 0x2c, 1)`，而 Android 仅在建 VDEV 之后（**L968**）才发送 `0x2c=1`；且 Boot 73 `boot73-wifi.log` 显示 `line#456` 位于主机 `SOC_RESET_REQ (level 6)` 之后（属主机超时强行触发的 RDDM 转储断言，而非 Boot 70 式的自发 FW 断言）。
3. **HTT H2T、UMAC DP 控制与 QMI `HOST_CAP` 对平，及未排除增量清单（已证实）**：
   - `kprobe_cold_init.txt`（10 条 `HTT 0x0b` `[5,6,9,0,7,1,10,0,1,10]` + 2 条 `HTT 0x0c` `kiwi-112B` + `HTT 0x12` FST + `HTT 0x15` FISA）、`kprobe_mmio_init.txt`（21 个非 SRNG WBM/REO/TCL 控制寄存器写入）与 `ipc_logs_pre.txt`（`QMI HOST_CAP` `feat=0x6`, `iova=0x98000000+0x18010000`, `cal_done=1`, `36` 影子槽）均与 [`WifiHw.h`](../drivers/soc/wifi/PianoWifi/WifiHw.h)/[`WifiHtt.h`](../drivers/soc/wifi/PianoWifi/WifiHtt.h)/Boot 76 对平。
   - **仍保留的冷启动结构差异**（已明文记录，未下因果结论）：(a) Android 建 **44 个** `hal_srng`（含 `REO2SW1..8`、`TCL1..4`、`WBM2SW0/2/3/4/5` 等）而移植版为子集；(b) Android 不对 MAC1 建 `RXDMA_ERR_DST`（`rid=7(m2)`），仅发送 `m1` 单个 `ERR_DST`；(c) macOS QMI 经自建 BHI/MHI/PARF/SMMU 启动而非 `cnss2`；(d) 下列 `amss20.bin` 已定位但尚未在实机对照的 `0xe094xxxx` 相邻寄存器块：

| 候选未查 `0xe094xxxx` 位点 | `amss20.bin` 段与 VA | 作用线索 |
| --- | --- | --- |
| `0xe0942060` / `0xe0942064` | `seg7` `0x013694c4..d4` | `RXDMA` 控制/队列掩码（`& 0x1ff` 与 `0xe0946000`/`0xe0949000` 并列日志采样） |
| `0xe094455c` / `0xe09445a0` | `seg7` `0x013688b4..c0`、`seg11` `0x014c7050..60` | `RXDMA` 内部超时/暂停控制块（含 `memw(r2+#0x9288)` bit24 轮询后写） |
| `0xe0946000` / `0x018`、`0xe0947018` | `seg7` `0x013694d8`、`seg11` `0x014c2a48..b18` | MAC0/MAC1 `RXDMA` 状态字（检查 bit8 / bit7） |
| `0xe0949000`、`0xe094c008` | `seg7` `0x013694e0`、`seg11` `0x014c7098` | 相邻 UMAC 单元寄存器 |

### 22.3 已证实 / 更正 / 推断 / 仍未知与下一步建议

- **已证实**：(1) Boot 73 在 `VDEV_CREATE`/`SCAN` 前及 `rx1 IDLE(0x80c0)` 态即已发生 `dst0_hp=0x20 / rx0_tp=0x08 / rx1_tp=0 / rx3_tp=0`，且 6 次启动严格遵循 `rx0_tp == 2 * (dst0_hp / 8)` 而 `rx1_tp=rx3_tp=0`；(2) `WMI_INIT` 92/93 字（含 83/83 `kStockLive`）、10 条 `HTT 0x0b` 关键参数 / 2 条 `HTT 0x0c` / `0x12` / `0x15`、21 个 DP 控制字及 QMI `HOST_CAP` 已全部与 Android 对平；(3) `amss20.bin` `seg7 wal_pdev_set_param` 含 `0` 条 `0xe0xxxxxx` `immext`。
- **更正**：(1) macOS BAR0 `R2_TP=0` 是 PCIe 侧读取特征（健康的 `rx0` 亦读为 `0`），非硬件指针归零证据；(2) Boot 73 `postWmi=4` 将 Android L968（建 VDEV 后）的 `0x4003(0,0x2c,1)` 提前到建 VDEV 前，且 Boot 73 `line#456` 系主机 `SOC_RESET_REQ` 触发的 RDDM 转储标记。
- **推断**：结合 Boot 73（`step 637` 前故障）与 88/88 RXDMA 控制块闭环，全部 `WMI_INIT` 后 WMI 与 `0xe0944000..9c/5500..7c/6700..5c` 控制字均非根因；问题高度收敛于未核查的 `0xe094xxxx` 邻接控制/门控寄存器（`0xe0942060/455c/45a0/6000..18/7000..18/9000/c008`）、`rx0/1/3 R0 +0x38..+0x74` 未采尾部，或硬件自身/SMMU/44 环子集/PCIe 初始化差异引起的 `tp_addr` DMA 写回门控。
- **仍未知**：(1) Android 实时运行态与 macOS Boot 76 在上述未查 `0xe094xxxx` 块及 `R0 +0x38..+0x74` 上是否存在差异位；(2) 若存在差异，对应硬件门控或主机差异（如 44 环/单 `ERR_DST`）能否直接恢复 `rx1_tp`/`rx3_tp` 写回。
- **下一步候选（待用户授权）**：
  - **候选 H1（零重启，首选）**：在已停于 Android `_a` 的平板上只读采集 `0xe0942060/64`、`0xe0944500..ff`、`0xe0946000..30`、`0xe0947000..30`、`0xe0949000`、`0xe094c000..3f` 与对应 `WBM/UMAC` 状态字建立对照基准，离线识别与 `rx1`/`rx3` 写回相关的非零控制/门控寄存器。（已于 [第 23 节](WIFI-QWZ-RXDMA.md#23-候选-h1零重启-android-只读采集剩余-0xe094xxxx-寄存器基准device-verified) 完成。）
  - **候选 H2（单次可选 macOS 只读诊断，视 H1 需要）**：若 H1 发现可疑差异寄存器，可安排单次仅读 macOS `BAR0` 对应新偏移及 `rx0/1/3 R0 +0x38..+0x74` 进行同址逐字比对，或单独验证 `m1 ERR_DST` 开关。

---

<a id="23-候选-h1零重启-android-只读采集剩余-0xe094xxxx-寄存器基准device-verified"></a>
## 23. 候选 H1：零重启 Android 只读采集剩余 `0xe094xxxx` 寄存器基准（`device-verified`）

经用户确认，于 2026-12-13 在已停于 Android `_a` 的平板上完成**零重启、纯只读 16 次 `athdiag` 采集**（`mem_type=0x0c` 与首尾 `mem_type=0x25` 探针，合计 **`848 B`**；当前处于 `Wifi is enabled / connected=False` 空闲未连态，`rc=0`、`hard_alerts=0`、`soft_alerts=0`、`wifi_ok=True`、`probe_hi == probe_hi_end == 40e9ebcc1ebd3380...`、`h_probe == h_probe_end == 0x09249249`；已清理 `/data/local/tmp/athdiag` 且 `macos_esp` 保持 `fd879a62...` 不变）。原始二进制归档于仓库外私有目录 `../muyu-private-dump/android-rxdma-h1-20261213/`，全部断言已固化至 [`tools/wifi/rxdma/wifi-rxdma-h1-ext-xref.py`](../tools/wifi/rxdma/wifi-rxdma-h1-ext-xref.py)（`--selftest --check` 通过）。

### 23.1 12 块剩余 `0xe094xxxx` 空间逐字分类与关键实测值（已证实）

| 窗口名 | 起始 VA | 长度（B） | 空洞 / 零 / 非零 | 实测非零寄存器与 `amss20.bin` 线索 |
| --- | --- | ---: | :---: | --- |
| `h_2060` | `0xe0942060` | `8` | `2 / 0 / 0` | 全 `0xdeadc0de`（未映射空洞） |
| `h_9000` | `0xe0949000` | `64` | `16 / 0 / 0` | 全 `0xdeadc0de`（整块未映射） |
| `h_b040` / `h_f000` | `0xe094b040` / `f000` | `64` × 2 | `0 / 16 / 0` | 各全 `0`（静息未置位） |
| `h_4500` | `0xe0944500` | `64` | `5 / 9 / 2` | `4500=0x0000003f`、`4504=0xbffe0002`（`seg16@0x017a17b4` 引用） |
| `h_4540` | `0xe0944540` | `64` | `0 / 12 / 4` | `456c=0x09000021`、`4570=0x21`、`4574=0x1800`、`4578=0x1fffb`；`455c=0` |
| `h_4580` | `0xe0944580` | `64` | `5 / 6 / 5` | `4594/98=0x00000200`、`45a0/a4/a8=0x5dc05dc0`（`seg16@0x018d31e8..268` 初值 `0x200`/`0x5dc0`） |
| `h_6000` (MAC0) | `0xe0946000` | `64` | `7 / 6 / 3` | `6014=0x000005ff`、`6018=0x00000099`（bit7=1, bit8=0）、`601c=0x1` |
| `h_7000` (MAC1) | `0xe0947000` | `64` | `7 / 6 / 3` | `7014=0x000005df`、`7018=0x00000099`（bit7=1, bit8=0）、`701c=0xc0000001` |
| `h_b000` | `0xe094b000` | `64` | `0 / 6 / 10` | `b000=0xf478f`, `b004=0xc7ff000f`, `b010/14=0xfc78f`, `b018=0xffffffff`, `b020=0xc78fc78f`, `b024=0x10e0e` 等 |
| `h_b080` | `0xe094b080` | `64` | `2 / 5 / 9` | `b080=0x61111`, `b098=0x03000000`, `b09c=0xff00`, `b0a0=1`, `b0a4=0xa8a8`, `b0a8/b4=0xfcfc`, `b0ac=0xec00`, `b0b0=0xc000` |
| `h_c000` | `0xe094c000` | `64` | `1 / 13 / 2` | `c018=0x0001ffff`、`c020=0x00000040`（`seg11@0x014c64c4`/`0x014c87f8`） |

### 23.2 离线调用链反汇编与 38/38 非零寄存器闭环（`host-verified` + 离线）

对 `amss20.bin`（`seg7` / `seg10` / `seg11` / `seg16`）进一步反汇编全部写点与调用者，38 个实测非零寄存器按启动路径完整拆分如下（**已证实**，全部指令经 `wifi-rxdma-h1-ext-xref.py --check` 逐字验证）：

```text
seg10[0x0141ec08] -> 0x018d3f88 (无条件硬件初始化):
  ├─ call 0x018d3328 -> 写 0xe0945548=7 / 0xe0946748=7 (macOS Boot 76 已实测为 7)
  ├─ call 0x018d3130 -> 写 4594/98=0x200, 45a0/a4/a8=0x5dc05dc0 (5 字, 零动态改写)
  └─ call 0x018d2ef0 -> 配 0xe090001c..58; 另 seg10[0141ebfc]->0x018d3074->0x018d2f90
                          从复位 0 确定性写出 b0a0..b4 = [1, a8a8, fcfc, ec00, c000, fcfc] (6 字)
```

1. **11 个字来自无条件固化的 UMAC 启动初始化（非主机 WMI/HTT 控制）**：
   - **共执行实证**：`0x018d3f88`（`seg10[0x0141ec08]`）依次无条件调用 `0x018d3328`（已在 macOS Boot 76 验证生效：`0xe0945548=0xe0946748=7`）与零参数常量初始化器 `0x018d3130`（填 `4594/98=0x200` 及 `45a0..a8=0x5dc05dc0`，与 H1 实测 5/5 逐位一致）；而唯一的动态改写 `45a0` 路径（`0x018a5718` `case 0xa` 调试命令 → `0x0190de38` → `0x014c6f50/71a0`）在 Android 未激活。
   - **VLIW 逐位复现**：`0x018d3074`（`seg10[0x0141ebfc]`）调用 `0x018d2f90`，按 Hexagon VLIW 同包读入并行语义（`0x018d3030..34` 使用旧 `r0=0xe094b0a8` 或入 `0xc`）从全 0 硬件初值精确算出 `0xe094b0a0..b4 = [0x1, 0xa8a8, 0xfcfc, 0xec00, 0xc000, 0xfcfc]`（6/6 与 Android 逐位一致）。
2. **WMI 邻接 `0xe094b07c` 路径未激活 & 其余 27 字属只读硬件/状态寄存器**：
   - `0x018217dc → 0x01821af0 → 0x018d595c`（写 `0xe094b07c`）在 Android 实测为 `0`（`h_b040` 16/16 全零）。
   - 其余 27 个非零字（`4500/04` 仅由 `whalReset` `0x017a23e4 → 0x017a1778` 在配 `WMAC 0xc5a0..ac=-1` 时读回；`456c..78`；`6014..1c` / `7014..1c` 含 `seg11@0x014c2a48..b18` 只读状态检查；`b000..24`、`b080/98/9c`；`c018/20` 仅在 `seg11@0x014c64bc..c8` / `0x014c87f8` 只读检查）全为硬件默认或只读硬件状态，**`11 + 27 = 38 / 38` 闭环，零主机 WMI/HTT 门控差异**。

### 23.3 已证实 / 推断 / 仍未知与后续排查转向

- **已证实**：(1) H1 12 块（200 字）含 `45` 个 `0xdeadc0de` 空洞、`119` 个零字与 **38 个有效非零寄存器**（`+ h_probe`）；(2) H1b 离线反汇编与 VLIW 仿真彻底闭环该 38/38 寄存器（11 个来自 `0x018d3f88`/`0x018d3074` 无条件冷启动初始化，27 个属只读硬件/默认状态），WMI 邻接 `0xe094b07c` 与调试 `45a0` 写点在 Android 均未激活；(3) 至此**整个 `0xe094xxxx` UMAC RXDMA/控制地址空间（88 字控制块 + 全部剩余 38 字）均已排除“漏发主机 WMI/HTT 配置导致不相同”**。
- **推断**：既然全部 `0xe094xxxx` 控制面与 `WMI_INIT` 后主路径已完全排清，问题必然位于 `0xe094xxxx` 主控制字之外——重点剩余嫌疑集中在：`rx0/1/3 R0 +0x38..+0x74` 未采尾部（仅读确认）、DP 44 环与移植版子集 / Android 单 `m1 ERR_DST` 差异、以及硬件 `tp_addr` DMA 写回通路自身的片上条件（SMMU / PCIe / QMI / WBM / REO / RXOLE / RXPCU）。
- **仍未知 & 下一步选择（待用户授权）**：(1) 离线核查 `WBM` / `REO` / `RXOLE` / `RXPCU` 与 `HAL_SRNG` `0x98` B 结构体之外的写回相关寄存器或 PCIe/SMMU 差异；或 (2) 单次可选 macOS 只读对比/单变量开关（例如对比 `rx0/1/3 R0 +0x38..+0x74`、`m1` 单 `ERR_DST` 等）。

<a id="24-候选-i0xe094xxxx-之外纯离线全量审计host-verified-离线2026-12-13"></a>
## 24. 候选 I：`0xe094xxxx` 之外纯离线全量审计（`host-verified` + 离线，2026-12-13）

> 边界：`../muyu-private-dump/`（6 份启动日志、`kprobe_mmio_init.txt`、`ipc_logs_pre.txt`、`h_r0_rx{0,1,3}m0.bin`、`amss20.bin`、`cnss2.ko`）与源码由 [`tools/wifi/rxdma/wifi-rxdma-i-outside-xref.py`](../tools/wifi/rxdma/wifi-rxdma-i-outside-xref.py) 离线交叉验证；零 `adb`、零重启、零驱动或 KC 修改。

### 24.1 两项既定推测的即时更正与 SMMU 彻底排清

1. **更正 #1：`rx0`/`rx1`/`rx3` `R0 +0x38..+0x48` 已在 macOS 采齐并逐位一致**：[`PianoWifi.cpp:3985-4001`](../drivers/soc/wifi/PianoWifi/PianoWifi.cpp#L3985-L4001) 在 Boot `74b-retry1`/`75`/`76` 均已打印 `cint_st=00040000`、`empty`、`pf_tmr=1/1/3`、`pf_st=0`、`tmr_thr=0`，对照 `android-rxdma-hwio-20261213/h_r0_rx{0,1,3}m0.bin`（各 30 字），全部静态配置（`base`/`base_msb`/`ring_id`/`tp_addr`/`cint0/1`/`cint_st`/`pf_tmr`/`pf_st`/`tmr_thr`）**100% 逐位相等**，仅动态 `RING_MISC` bit 7（`SRNG_IS_IDLE`）与 `empty` 随收包变化。
2. **更正 #2：单 `m1 ERR_DST`（10/10 `HTT 0x0b`）已在 Boot 67–76 启用**：[`WifiLink.h:227`](../drivers/soc/wifi/PianoWifi/WifiLink.h#L227)（`if ((pre & kPreSingleErrDst) && slot == kHttErrDst1) return false;`）在 `boot76-wifi.log` 已稳定发出 `rings announced 10 of 10`，并非未测变量。
3. **SMMU 6/6 启动零故障排清**：[`WifiSmmuWindow.h:59`](../drivers/soc/wifi/PianoWifi/WifiSmmuWindow.h#L59) 定义 `kFsrFaults = 0xc00001feu`；全部 6 份日志（`boot73`、`boot73b`、`boot74a`、`boot74b-retry1`、`boot75`、`boot76`）实测 **`sGFSR == 00000000`** 且 `bank 69 fsr == 00000400`（bit 10，不在 `kFsrFaults` 内，`0x400 & 0xc00001fe == 0`），不存在翻译/权限/格式错误。

### 24.2 `kprobe_mmio_init.txt` 非 SRNG 控制字、44 环 SRNG 与 QMI 全量对照

- **39 个非 SRNG / 非影子 / 非 PPT 控制寄存器**：除影子槽（`0x8fc..0x990`）与 CMEM PPT（`0x0113000..0x0113dfc`）外，Android 冷启动仅写 **39** 个唯一 BAR0 控制寄存器——**5 WBM**（`0xa34040/44/7c/90/94` 与 Boot 76 `wbm0..3`/`conv` 全等）、**14 REO**（`0xa38000/04/0c/10/28/2c/4c/50/54/b08..b14/b7c` 与 [`WifiDp.h`](../drivers/soc/wifi/PianoWifi/WifiDp.h) `dpStockMmio=1` + `dpProgramPostWmiReo` 全等）、**17 TCL**（除建 VDEV 前尚未写 MAC 站点的 bank0/bank1 `0xa4408c/90` 外，其余与 `WifiDp.h` 全等）与 **3 CE DST CTRL**（`0x1b830b0=0x800`、`0x1b850b0=0xdc0`、`0x1b8f0b0=0x800`，精确匹配 [`WifiHw.h`](../drivers/soc/wifi/PianoWifi/WifiHw.h) `kCeHostPipes`）。

| 类别 / 环 | Android (`kprobe_mmio_init.txt`, 44 环) | `PianoWifi` (`WifiHw.h` / `WifiDp.h`) | 关键差异与备注 |
| --- | --- | --- | --- |
| CE (9 环) | `CE0/3_SRC`(16/32), `CE4_SRC`(256), `CE1/2/7_DST+STAT`(512/256/32) | 相同 6 条管道；`CE4_SRC BAR0=32` | **`CE4_SRC` QMI (`kCePipes[4]=256`) 与 BAR0 (`32`) 不一致**；无 MSI/轮询 |
| WBM/REO/TCL 主机 DP (23 环) | `WBM_IDLE`(32768), `SW2WBM`(1024), `REO_REINJ`(128), `WBM2SW3`(1024), `REO_EXC`(256, `rid=0`), `REO_CMD/STAT`(128/256), `TCL1..4`(5120×3+1024), `WBM2SW0/2/4/5`(8192×3+1024), `REO2SW1..8`(6144×8) | 缺 `REO2SW5..8`/`WBM2SW5`/`TCL4`；`WBM2SW3=16384`, `SW2WBM=64`, `REO_REINJ=32`, `REO_EXC=128 (rid=0)`, `REO_CMD/STAT=256/2048`, `TCL1..3=512`, `WBM2SW0/2/4=1024`, `REO2SW1..4=2048` | `WBM_IDLE`（`32768×2`, `misc=0x43`）与 `REO_EXC` `rid=0` 一致；macOS `dpStockMmio=1` 写 `IX0/IX2/IX3` 指向 SW5..8 但仅建 1..4 |
| FW / HTT (12 环) | `rt=14,15,17,20,24,25`（零 BAR0 写） | 10 条 `HTT 0x0b` | `rt=20/24/25` 为片上固件/监控环 |
| 中断 / MSI | MSI `0x98000040` + `0x03..0x1f` + `cint/pint` | `INT_SETUP=0, MSI=0` | macOS 全程轮询 |

- **QMI Mission Pass 对平（`ipc_logs_pre.txt` vs `boot76-wifi.log` / [`WifiWlfw.h`](../drivers/soc/wifi/PianoWifi/WifiWlfw.h) / `cnss2.ko`）**：
  - **已一致**：前置冷启动校准 Pass 1（`mode=7`, `0x003e CAL_DONE`）、`HOST_CAP`（`feat=0x6`, `ddr=0x98000000+0x18010000`, `build=2`）、2 段 `fw_mem`（`0x730000` type 1 + `0x810000` type 4）、4/4 下载文件与字节数（`regdb_xiaomi.bin` `24278 B`、`bd_o81.elf` `88800 B`、`phy_ucode20.elf` `299628 B`=`0x4926c`、`qdss_trace_config_v2.cfg` `4939 B`）、36 项 `shadow_reg_v3`，且 `cnss2.ko` `cnss_wlfw_tme_patch_dnld_send_sync` 仅对 `0x110e` 下发 TME 补丁（`0x1107` 双方均不发）。
  - **仅剩 3 项可见差异**：(1) macOS 在 `0x0020 IND_REGISTER` 前先发 `0x0057 PHY_CAP`；(2) Android `FW_READY` 后发送 `pcss recovery status: 1`（`cnss_send_subsys_restart_level_msg` / `req 55`）；(3) Android 发送 `0x002f INI`（`fw_log_mode: 1`），Boot 76 默认 `sendIni=false`。

### 24.3 `amss20.bin` `HAL_SRNG` 虚表（`0x0141d000..c0`）与 `0x014c609c`

- **已证实**：虚表 `[0x0141d000]=0x01e54c98`（写 `cint0/1`/`pint` 及仅非零时写 MSI）、`[0x0141d080]=0x014c609c`（SRNG 启停：读取 `[0x014052a0]+#0xc` bit 2 与 `memw(0xe09030a4)` bit 0 并结合 `RING_MISC` bit 7）、`[0x0141d0a0]=0x014c602c` 已由脚本逐字验证。
- **验证命令与边界**：

```sh
python3 tools/wifi/rxdma/wifi-rxdma-i-outside-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/i_outside_94_report.json
```

### 24.4 已证实 / 更正 / 推断 / 仍未知

- **已证实**：(1) SMMU 6/6 启动零故障（`sGFSR=0`、`bank 69 fsr=0x400` 非故障位）；(2) Android 39 个非 SRNG/非影子/非 PPT 寄存器、4/4 QMI 下载、2 段 `fw_mem`、36 影子槽及 TME `0x110e` 空操作已完全核对清楚；(3) `CE4_SRC` 在 macOS 存在 QMI `256` vs BAR0 `32` 长度不一致，且 DP 缺 `REO2SW5..8`/`WBM2SW5`/`TCL4`、全无 MSI；(4) QMI 仅剩 `PHY_CAP` 时序、`pcss recovery`（`req 55`）与 `0x002f INI` 三项差异，以及 `0x014c609c` 引用片外开关 `0xe09030a4`。
- **更正**：(1) macOS `Boot 74b-r1/75/76` 已采 `rx0/1/3 R0 +0x38..+0x48` 且与 Android 30 字静态字段 100% 逐位一致；(2) 单 `m1 ERR_DST` 已自 Boot 67–76 生效，非未测开关。
- **推断**：`Q6` 拒绝把 `rx1_tp`/`rx3_tp` 写回 `0x0147f318/1c` 高度可能与 `0xe090xxxx`/`0xe095xxxx`/片上 SRNG 门控或上述 DP/CE4/QMI 门控之一有关（需进一步离线对照确认）。
- **仍未知**：Android 在线运行态下 `0xe09030a4`、`0x0147f300..40`、`0x015189f8/b28/d88` 实测值，以及 Boot 75/76 `q6dump hram` 剩余非 IOVA 簇 `#08/#25/#27/#28` 与 `CE4`/`REO2SW5..8`/`pcss recovery` 在 `amss20.bin` 中的精确语义。

<a id="25-候选-h2零重启-android-只读采集-0xe090xxxx-0x014052a0-与运行态-rx_ring-基准device-verified2026-12-13"></a>
## 25. 候选 H2：零重启 Android 只读采集 `0xe090xxxx` / `[0x014052a0]` 与运行态 `rx_ring` 基准（`device-verified`，2026-12-13）

> 边界：在已 root Android `_a`（`Wifi is enabled / connected=False`）经 `/proc/cldkiwi_v2/athdiagpfs` 完成 **14 次只读读取（928 B）**；零重启、零写入、零硬/软告警（`rc=0, hard=0, soft=0, wifi_ok=True`），`probe_hi == probe_hi_end`、`h_probe == h_probe_end == 0x09249249`，已清理 `/data/local/tmp/athdiag`；`macos_esp` 采集前后保持不变（`412e9bad4598...`，由之前并行非 Wi-Fi 测试设置）。原始归档于私有 `../muyu-private-dump/android-umac90-h2-20261213/`，离线由 [`tools/wifi/rxdma/wifi-umac90-h2-xref.py`](../tools/wifi/rxdma/wifi-umac90-h2-xref.py) 验证。

### 25.1 `0xe090xxxx` 寄存器与 `0x014c609c` 分支实测

| 块 / 地址 | 读取字节 | 分类（洞/零/非零） | 关键实测值 | 离线对应逻辑 |
| --- | --- | --- | --- | --- |
| `u_3080` (`0xe0903080..bc`) | 64 | `0 / 8 / 8` | **`0xe09030a4=0x0000003f` (`bit0=1`)**; `3084=0x7fff`, `3088=0x2ed54`, `309c=0x1000000`, `30ac=0x4a`, `30b0=0x20020000`, `30b8=0x43`, `30bc=8` | `0x014c609c` 读取 `0xe09030a4` bit0 |
| `u_0000` (`0xe0900000..5c`) | 96 | `0 / 20 / 4` | `+1c=0x22000001`, `+30=0x22000004`, `+44=0x22000002`, `+58=0x1a000004` | `0x018d2ef0` 设 bit25（`0x02000000`） |
| `u_c000` (`0xe090c000..1c`) | 32 | `0 / 5 / 3` | `+00=0x44380`, `+10=1`, `+14=2` | `0x018d3f88` `#8`/bit14 初始化 |
| `u_f000` (`0xe090f000..1c`) | 32 | `3 / 1 / 4` | `+00=0x1020`, `+04=0x20`, `+0c/+10=0xffff`, `+14..1c=0xdeadc0de` | `0x018d3f88` 调用前段 |
| `s_14052a0` / `+obj` | 16 / 32 | `0/2/2` / `0/7/1` | `[0x014052a0]=0x01569568`（`+0xc=0x800`）; `obj +00=0x7fff`, **`+0c=0` (`bit2=0`)** | `0x014c60b0`: `bitsclr(r2,#4) -> True` |

- **`0x014c609c` 分支实证**：Android 上 `[0x014052a0] = 0x01569568` 的 `+0xc` 字节为 `0x00`（bit 2 = `0`），故 `0x014c60b4` 的 `p0 = bitsclr(r2, #4)` 为 **真**，直接走 `0x014c60bc..d0` 常规分支而跳过 `0x014c60dc` 读 `0xe09030a4`；同时 `0xe09030a4` 本身也为 `0x3f`（`bit 0 = 1`）。

### 25.2 运行态 `tp_area`（`0x0147f300..3c`）与 `rx_ring[0/1/3].hw` 对平 Boot 76

- **Android `s_tp_area @0x0147f300`**：在已启用未关联（`connected=False`）态下，共已接收 `9` 帧（`dst0_hp[@0x0147f320] = 0x48`），而 **`rx0_tp[@0x0147f30c] == rx1_tp[@0x0147f318] == rx3_tp[@0x0147f31c] == 0x12`**（全部按 `2 * (dst0_hp / 8)` 精确 1:1:1:4 同步推进）；`rx2_tp[@0x0147f338] = 0`（无数据帧）。
- **`rx_ring[0/1/3].hw`（38 字）34/34 静态逐位一致**：对比 `s_rx0_hw`（`0x015189f8`）、`s_rx1_hw`（`0x01518b28`）、`s_rx3_hw`（`0x01518d88`）与 Boot 76 日志，全部 **34/34 静态配置字 100% 逐位相等**；仅 4 个运行期动态字不同：`rx0`（`+0x3c=00220020` vs `00060004`, `+0x40=0x12` vs `0x36`）、`rx1`（`+0x38=1` vs `0`, `+0x3c=002a0028` vs `003e003e`, `+0x40=0x12` vs `0`, `+0x94=0x18` vs `0x40`）、`rx3`（`+0x3c=002a0028` vs `003e003e`, `+0x40=0x12` vs `0`, `+0x94=0x18` vs `0x40`）。
- **验证命令与边界**：

```sh
python3 tools/wifi/rxdma/wifi-umac90-h2-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/h2_umac90_report.json
```

### 25.3 已证实 / 推断 / 仍未知

- **已证实**：(1) H2 实测 Android `[0x014052a0]=0x01569568`（`+0xc=0`）且 `0xe09030a4=0x3f`（`bit0=1`），`u_0000/c000/f000` 匹配 `0x018d2ef0`/`0x018d3f88`；(2) 未关联闲置 Android 上 `rx0_tp == rx1_tp == rx3_tp == 0x12` 与 `dst0_hp=0x48` 精确按 `2×帧数` 同步推进；(3) macOS Boot 76 的 `rx_ring[0/1/3].hw` 全部 **34/34** 静态字与 Android 运行态 100% 逐位一致。
- **推断**：既然 `rx_ring[0/1/3].hw` 静态配置、`0xe094xxxx` 主控制字（88 + 38）及 SMMU 均与 Android 一致，`rx1_tp`/`rx3_tp` 不写回的原因要么在 macOS `0xe090xxxx`/`0xe095xxxx`/Q6 SRAM 某控制字不同（尚未从 macOS 实机读回），要么在主机侧未建环/不同协议参数（`CE4_SRC BAR0 32 vs QMI 256`、`REO2SW5..8`、`pcss recovery req 55` 等）。
- **仍未知**：macOS 启动态下 `0xe09030a4` 与 `[0x014052a0]` 实值，以及 Boot 75/76 `q6dump hram` 剩余非 IOVA 簇 `#08/#25/#27/#28` 与 `CE4`/`REO2SW5..8`/`0xe090xxxx`/`0xe095xxxx` 在 `amss20.bin` 中的确切写法。

<a id="26-候选-j纯离线深度审计-hram-082527280xe0900xe095ce4qmi-0x0055-闭环host-verified2026-12-13"></a>
## 26. 候选 J：纯离线深度审计 — HRAM `#08/#25/#27/#28`、`0xe090/0xe095`、`CE4`/QMI `0x0055` 闭环（`host-verified`，2026-12-13）

> 边界：纯离线对照 `amss20.bin`、`cnss2.ko`、`boot75/76-wifi.log`、`hram_post_*.bin` 与 `PianoWifi` 源码，由 [`tools/wifi/rxdma/wifi-j-deep-offline-xref.py`](../tools/wifi/rxdma/wifi-j-deep-offline-xref.py) 自动验证；零 `adb`、零重启、零驱动或 KC 修改。

### 26.1 剩余 HRAM 稳定差异簇 `#08`、`#25`、`#27`、`#28` 语义闭环

| HRAM 簇 / 地址 | Boot 75/76（macOS） | Android（`hram_post`） | 离线定性（`amss20.bin` / `WifiLink.h`） |
| --- | --- | --- | --- |
| `#08` `0x0147fd9c/a0/bc` | `0x0198a648`, `0x0198a830`, `0x018c21c8` | 完全一致 | `WMI_PEER_SET_PARAM`(`#0x7006`), `WMI_PEER_CREATE`(`#0x7001`), HTC 服务 ID `0x100/0x107` 路由检查 |
| `#08` `0x0147fdc0/c4` | `0x00000107`, `0x7f8` | `0x00010107`, `0x7f8` | HTC 最大载荷 `2040 B`（`0x7f8`）及状态字 |
| `#08` `0x0147fdf4..fef4` (6 槽) | 仅槽 0 激活（`0x02000504`），槽 1–5 全 0 | 全 6 槽激活（`0x00090001..0e0001`） | 对应主机仅连接 2 个 HTC 服务（[`WifiLink.h`](../drivers/soc/wifi/PianoWifi/WifiLink.h) 仅连 `kSvcWmiControl` + `kSvcHttData`）vs Android 多服务 |
| `#25` `0x0147f508/0c` | `0x01000401`, `0x07f80102` | `0x01070401`, `0x07f80102` | HTC 控制端点状态字（`+0x04` 随运行次变化 `0x1708`/`0x1608`/`0x3f08`）；非 RXDMA `tp_addr` 逻辑 |
| `#28` `0x0147f58c` | `0x00000500` | `0x00000600` | 邻近状态/缓冲计数字（与 `#25` 同区）；非 RXDMA 写回路径 |
| `#27` `0x0147f000` | `0x00000000` | `0x01439148` | `PF_X` 仅 `0x01857878`（`athdiag` HRAM 区段表）引用；属 `athdiag` 访问触发填充 |

### 26.2 `amss20.bin` `0xe090xxxx` / `0xe095xxxx` 全景与主机候选差异常识排清

1. **`0xe090xxxx`（20 组 64 B 基址 / 89 处 `immext`）**：`0x014c6b24/30` 证明 `0xe09000c0` 与 `0xe0a300c0`（WBM/REO）成对，属 **`UMAC_CMN` 公共时钟/电源/遥测模块**；`0x014be69c/a4` 将 `0xe0903000` 与 `0x014052a0` 投票指针（`0x01569568 +0 = 0x7fff == 0xe0903084`）配对；`0x014c9380..45c` 为调试日志转储（`0x1276e00`）。
2. **`0xe095xxxx`（14 组 64 B 基址 / 34 处 `immext`）**：`0x018d3154/1f0/2ac`（`0xe0959500/5000/2000`）与 `0x018d815c/1f4`（`0xe095c000/a500`，经 `seg10@0x0142222c → 0x018d8be4`）均为 UMAC 无条件冷启动初始化/只读表与遥测转储，**未发现依赖主机额外 WMI/HTT 开关门控 `rx1`/`rx3` 写回的分支**。
3. **QMI `0x0055`（`pcss recovery`）、`CE4_SRC` 与 `REO2SW5..8` 排清**：
   - `cnss2.ko` `cnss_send_subsys_restart_level_msg` 编码 `mov w3, #0x55`（`0x52800aa3`），对应 `amss20.bin` `0x01a3995c`（`0x0055`）与 `pcss_ssr.bin`——即 **PCSS 子系统 SSR 恢复级别配置**，而非 RXDMA 使能开关；同表 `0x01a39880..980` 完整收录 `0x0020/22/23/2f/30/34/55/57`。
   - `CE4_SRC`（[WifiHw.h](file:///Users/yujiale/xiaomipad7pro-macos/drivers/soc/wifi/PianoWifi/WifiHw.h#L437) `kCePipes[4]=256` vs `kCeHostPipes[4]=32`）在 `boot76-wifi.log` 全程仅发送 **`16 message(s) out`**（`< 32` 且零回绕）；而 `REO2SW5..8`/`WBM2SW5`/`TCL4` 为主机侧消费环（`rx1`/`rx3` 属片上内部 RXDMA→FW/WBM 填充与释放环，且 Boot 49–57 `IX2=IX3=0x11111111` 仅指 SW1 时同样触发 `line#845`）。
4. **验证命令与边界**：

```sh
python3 tools/wifi/rxdma/wifi-j-deep-offline-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/j_deep_offline_report.json
```

### 26.3 已证实 / 推断 / 仍未知

- **已证实**：(1) `#08`/`#25`/`#27`/`#28` 已全部离线定性为 **HTC 服务槽数量（2 vs 多服务）与 `athdiag` 区域填充**，非 `rx1`/`rx3` `tp_addr` 写回缺环原因；(2) `amss20.bin` 全部 **20/89** `0xe090xxxx` 与 **14/34** `0xe095xxxx` 引用均属 `UMAC_CMN` 时钟/投票、无条件冷启表或调试遥测；(3) QMI `0x0055` 属 `pcss_ssr.bin` SSR 级别开关、`CE4_SRC` 在 Boot 76 未回绕（16 < 32）、`REO2SW5..8` 不门控片上 `rx1`/`rx3` `tp_addr` 写回。
- **推断**：至此，整个已知 `0xe094xxxx`、`0xe090xxxx`、`0xe095xxxx`、HRAM 非 IOVA 差异簇、44 环与 QMI 主流程均已闭环或大幅排清；`rx1_tp`/`rx3_tp` 拒绝写回高度收敛至 **(a) 硬件描述符/环地址本身在 PCIe/iATU/MHI/WBM/RXOLE 中的片上访问或冷启时钟差异**（而非主机少发某个 WMI/HTT 命令），或 **(b) 位于 Q6 ROM `0x01c00000+` 中的冷启/传输条件**。
- **仍未知**：Boot 75/76 `q6dump hram` 内部真实 `rx0`/`rx1`/`rx3` 缓冲体/描述符与冷启阶段 `PCIe`/PMIC 电源域或 `RXOLE`/`WBM` 默认初始化寄存器是否存在隐藏差异。

<a id="27-候选-k纯离线-rx0rx1rx3-描述符本体0x0147f300-全部-16-槽pmicpcie-与-0xe0xxxxxx-外设全景审计host-verified2026-12-13"></a>
## 27. 候选 K：纯离线 `rx0`/`rx1`/`rx3` 描述符本体、`0x0147f300` 全部 16 槽、PMIC/PCIe 与 `0xe0xxxxxx` 外设全景审计（`host-verified`，2026-12-13）

> 边界：纯离线对照 `boot75/76-wifi.log`、`hram_post_*.bin`、`s_tp_area.bin` 与 `amss20.bin`，由 [`tools/wifi/rxdma/wifi-k-desc-pmic-xref.py`](../tools/wifi/rxdma/wifi-k-desc-pmic-xref.py) 验证；零 `adb`、零重启、零驱动或 KC 修改。

### 27.1 `rx0`/`rx1`/`rx3` 环形描述符本体与 `0x0147f300` 16 槽对比

| 环 / 基址 | 缓冲池结构 | Android (`hram_post`) | Boot 75 / Boot 76 (`q6dump`) | 定性结论 |
| --- | --- | --- | --- | --- |
| `rx0.m0` (`0x01482910`) | 8 × 1024 B (`0x014a2340..3f40`) | 32/32 非零回绕，`W1&0xfff=0x410` | 32/32 非零回绕，与 Android 池与 `W1` 全等 | `rx0` 正常填消费回绕 |
| `rx1.m0` (`0x01484aa8`) | 12 × 960 B (`0x01495530..7e70`) | 32/32 非零回绕，`W1&0xfff=0x410` | **0..30 槽全非零（31 条），槽 31 全 0**（`hp=0x3e`；B76 按 `k%12` 顺序、B75 17..30 乱序回收） | 宿主投递完整无错，因未回绕而停在第 31 槽 |
| `rx3.m0` (`0x01484bb0`) | 12 × 128 B (`0x014a9880..9e00`) | 32/32 非零回绕，`W1&0xfff=0x410` | **0..30 槽全非零（31 条），槽 31 全 0**，同池且 `W1&0xfff=0x410` | 宿主投递完整无错，仅缺 HW 写回 `tp_addr` |
| `s_tp_area` (`0x0147f300..3c`) | 16 个 4 B 指针槽 | H2: `+0c/+18/+1c=0x12`, `+20=0x48`; POST: `+0c=4,+18=14,+1c=22,+20=88` | 仅 `+08=0x14`, `+0c=0x2a/0x36` (`rx0`), `+20=0xa8/0xd8` (`dst0`) 非零 | `rx1_tp` (`+18`) 与 `rx3_tp` (`+1c`) 零写回 |

### 27.2 Boot 76 PMIC / PCIe0 / MHI 与 `amss20.bin` `0xe0xxxxxx` 全景

- **PMIC 与 PCIe0 / MHI 全链正常（`boot76-wifi.log`）**：7 路 WCN7850 供电（`vddio 1800 mV`、`vddio1p2 1200 mV`、`vddaon 940 mV`、`vdddig 984 mV`、`vddrfa1p8 1900 mV`、`vddrfa1p2 1304 mV`、`vddantshare 1800 mV`）与 2 路 PCIe 供电（`vdda-phy 904 mV`、`vdda-pll 1200 mV`）均处于 `en 80`；`SN4` 投票 `1000000 kB/s`，PCIe0 训成 **`Gen2 x2`（`LTSSM 0x11 L0`）**，BAR0 `2048 KiB @0x60400000`，BHIe 完成 `67074` 次 DMA 读（0 次失败），进入 `EE AMSS (mission mode)` 且 MSI vector 1（`00004d41`）写入正常。
- **`amss20.bin` 全部 43 个 `0xe0xxxxxx`（64 KiB）外设空间**：扫描全部 `PF_X` `immext` 共覆盖 **43** 个区间，核心数据路径/UMAC 模块分布为：`0xe090xxxx`（20 基址，`UMAC_CMN`）、`0xe091xxxx` / `0xe092xxxx`（10 组/25 次 + 16 组/66 次，`RXOLE`）、`0xe093xxxx`（6 组/16 次）、`0xe094xxxx`（33 组，`RXDMA`）、`0xe095xxxx`（14 组）、`0xe0a3xxxx`（54 组，`WBM`/`REO`）、`0xe0a4xxxx`（22 组，`TCL`）。
- **验证命令与边界**：

```sh
python3 tools/wifi/rxdma/wifi-k-desc-pmic-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/k_desc_pmic_report.json
```

### 27.3 已证实 / 推断 / 仍未知

- **已证实**：(1) Boot 75/76 的 `rx0`/`rx1`/`rx3` 描述符池、地址与 `W1=0x...410` 字段全部正常，且 `rx1`/`rx3` 已填满 0..30 槽（含 B75 乱序回收与 B76 顺序投递，均差最后 1 槽停在 `hp=0x3e`）；(2) Boot 76 冷启 9 路 PMIC、PCIe0 `Gen2 x2 L0`、BAR0、MHI 与 MSI 均正常；(3) 已完整测绘出 `amss20.bin` 全 43 个 `0xe0xxxxxx` 外设空间，除已采的 `0xe094xxxx`/`0xe090xxxx` 外，剩余未知实机差集中于 `0xe091/92`（`RXOLE`）、`0xe093`、`0xe095` 及部分未采样 UMAC/PCIE 内部域。
- **推断**：现有离线日志与静态固件的审计空间已经穷尽；继续“猜写”某个 WMI/HTT/DP 寄存器缺乏依据。要确认 macOS 运行态到底哪一处片上开关（`0xe09030a4` / `[0x014052a0]` / `RXOLE` / `0xe093` / `0xe095`）与 Android（H2/D2）存在真实数值差异，最具性价比的下一步是**单次只读 macOS 诊断采样**。
- **仍未知**：macOS 启动态下 `0xe0903080..bc`、`[0x014052a0]`、`0xe091/92`（`RXOLE`）、`0xe093` 与 `0xe095` 寄存器的真实读回值。

<a id="28-候选-h3零重启-android-只读采集-rxole-0xe091920xe093-与-0xe095-基准device-verified2026-12-13"></a>
## 28. 候选 H3：零重启 Android 只读采集 `RXOLE (0xe091/92)`、`0xe093` 与 `0xe095` 基准（`device-verified`，2026-12-13）

> 边界：在已 root Android `_a`（`Wifi is enabled / connected=False`）经 `/proc/cldkiwi_v2/athdiagpfs` 完成 **18 次只读读取（1,416 B）**；零重启、零写入、零硬/软告警（`rc=0, hard=0, soft=0, wifi_ok=True`），`probe_hi == probe_hi_end`、`h_probe == h_probe_end == 0x09249249`，已清理 `/data/local/tmp/athdiag`；`macos_esp` 采集前后保持 `412e9bad4598...` 不变。原始归档于私有 `../muyu-private-dump/android-rxole-h3-20261213/`，离线由 [`tools/wifi/rxdma/wifi-rxole-h3-xref.py`](../tools/wifi/rxdma/wifi-rxole-h3-xref.py) 验证。

### 28.1 `0xe091 / 0xe092 / 0xe093 / 0xe095` 实测汇总与对称性

| 块名 / 基址 | 字节 | 分类（洞/零/非零） | 关键基准与结构特征 |
| --- | --- | --- | --- |
| `r91_0000` / `r91_3000` | 64×2 | `9 / 3 / 4` | 两块完全相等：`+00=0x781f0734`, `+04=6`, `+08=0x7ffe0002`, `+18=0x325a` |
| `r91_e000` (`0xe091e000`) | 64 | `8 / 1 / 7` | `+00=0x5555`, `+04=0x8870`, `+08=0x1ee103`, `+0c=0xbe008`, `+10=0xffffffff`, `+14=0x100`, `+18=0x73c6ee02` |
| `r91_f000` (`0xe091f000`) | 64 | `0 / 10 / 6` | `+00=0x7ffe0002`, `+14=0xd4`, `+18=0xf`, `+28=0x39f`, `+38=1`, `+3c=1` |
| `r92_1000` vs `r92_4000` | 128×2 | `13 / 1 / 18` | `+00=0x231080`, `+04=0x82`, `+08=0x9240`, `+7c=0x1b6db`；仅 `+10..+60` 共 14 字按 MAC 路由差分（MAC0 `0xd9` vs MAC1 `0xdd`） |
| `r92_1080` / `r92_1200` | 128×2 | `11/1/20` / `17/7/8` | `1080` 含 `0x02492492`/`0x09249249` 环掩码；`1200` 含 `+38=0x81000024`, `+4c/+50=0x6590` |
| `r93_9000` | 64 | `0 / 3 / 13` | `+00=5`, `+10=0x200`, `+14=0x8e`, `+18=0x10190402`, `+2c..38=0x3fffffff` |
| `r93_a000` / `r93_b000` | 64×2 | `0 / 8 / 8` | 两块完全相等：`+00=0xa30`, `+04=0x7f`, `+08/+0c=0x6590`, `+20=0x1000000c`, `+3c=0x18000` |
| `r95_4000` | 128 | `0 / 20 / 12` | `+00=0x20`, `+08=0x1c`, `+10=0x38`, `+18=0x40`, `+30=0x100`, `+40=0xc0`, `+58=0x30` |
| `r95_a500` / `r95_c000` | 128 / 64 | `14/6/12` / `4/5/7` | 前 16 字（`+00..+3c`）完全镜像：`+00=0x3d1`, `+08/+10=0x3ef`, `+20=0xffffffff`, `+28=0x4000015` |

- **验证命令与边界**：

```sh
python3 tools/wifi/rxdma/wifi-rxole-h3-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/h3_rxole_report.json
```

### 28.2 已证实 / 推断 / 仍未知

- **已证实**：至此 Android 正常基线侧的 **`0xe094`、`0xe090`、`0xe091/92`（`RXOLE`）、`0xe093` 与 `0xe095`** 五大 UMAC/RXDMA 外设域，连同 `[0x014052a0]`、`0x0147f300..3c`、`rx_ring[0/1/3].hw` 及核心 Q6 ROM 窗口，均已**零重启只读采集归档并完成自检闭环**。
- **推断**：全部 Android 对照基准与离线逆向已完全就绪；下一轮唯一值得上机的动作是**单次只读 `Boot 77` 诊断启动**，在不改变驱动收发逻辑的前提下补采 macOS 侧的 `0xe0903080..bc`、`[0x014052a0]`、`0xe091/92/93/95`，直接与 H2/H3/H1/Boot 76 一键比出唯一实机寄存器差异。
- **仍未知**：上述 macOS 运行态 `0xe090/91/92/93/95` 与 `[0x014052a0]` 读回值（待后续授权单次 `Boot 77` 只读采集获取）。

<a id="29-boot-77-只读诊断扩展与离线比对器host-verified2026-12-14"></a>
## 29. Boot 77 只读诊断扩展与离线比对器（`host-verified`，2026-12-14）

> 边界：**100% 离线实现与主机自检**（零 `adb`、零平板重启、零写入 `macos_esp`、零构建 KC/镜像）。新增能力全部置于默认关闭（`0`）的只读启动参数位之后，默认开机行为零改动，实机 `Boot 77` 采样另待授权。

### 29.1 只读扩展位与安全洞表设计

- **`piano-wifi-rxdmadiag` bit 1（`& 2u`）**（[`WifiDp.h`](../drivers/soc/wifi/PianoWifi/WifiDp.h)、[`PianoWifi.cpp`](../drivers/soc/wifi/PianoWifi/PianoWifi.cpp)）：在 `before-scan` 与 `fail-state` 阶段调用只读 `dumpUmacH2H3`，按 `kUmacH2H3Blocks[18]` 逐行打印 `47` 条 8 字记录（覆盖 H2 的 4 块 `0x0090xxxx` 与 H3 的 14 块 `0x0091/92/93/95xxxx`）；总计 **`376` 字 = `275` 次安全 BAR0 读取 + `101` 个 `0xdeadc0de` 硬件洞跳过**（经 H2/H3 原厂 `.bin` 位掩码实测核验，绝不触碰未映射 HWIO）。
- **`piano-wifi-q6dump` bit 4（`& 16u`）**（[`PianoWifi.cpp`](../drivers/soc/wifi/PianoWifi/PianoWifi.cpp)）：在 RDDM `crashReport` 阶段追加转储 `clkvote`（`0x014052a0` 起 `0x20` B，满足 `rddmDumpSramRows` 32 B 对齐）并解引用 `clkobj`（`[0x014052a0] & ~3u` 起 `0x20` B，覆盖决定 `0x014c609c` 分支走向的 `byte[+0xc]`）。
- **离线比对器**（[`tools/wifi/boot/wifi-boot77-umac-compare.py`](../tools/wifi/boot/wifi-boot77-umac-compare.py)）：离线校验 `WifiDp.h::kUmacH2H3Blocks` 与 H2/H3 原始抓包 1:1 对齐，并支持 `--log <boot77.log>` 全量解析 `umac h2h3` 与 `clkvote`/`clkobj` 并与 Android 逐字差分：

```sh
python3 tools/wifi/boot/wifi-boot77-umac-compare.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/boot77_spec_report.json
```

### 29.2 已证实 / 推断 / 仍未知

- **已证实**：14 组 `*_host` C++ 主机测试（含 [`dp_host.cpp`](../drivers/soc/wifi/PianoWifi/tests/dp_host.cpp) 验证 18 块、`376` 字、`275` 读、`101` 洞零误读与 `0xdeadc0de` 填充）、4 组 ASan/UBSan、全套 Wi-Fi Python 审计及比对器 `--selftest --check` 已全部离线通过。
- **仍未知**：macOS 实机态 `0x00903080..bc`（含 `0x009030a4` bit0）、`[0x014052a0]->byte[+0xc]` 与 `0xe091/92/93/95` 运行值（待授权后执行 `piano-wifi-rxdmadiag=3 piano-wifi-q6dump=27` 单次只读 `Boot 77` 采集并用本比对器闭环）。

<a id="30-boot-77-实机只读采样umac-h2h3-266275-一致与-9-处精确差集device-verified2026-12-14"></a>
## 30. Boot 77 实机只读采样：UMAC H2+H3 266/275 一致与 9 处精确差集（`device-verified`，2026-12-14）

> 边界：单次只读诊断启动 **Boot 77**（`piano-wifi-q6dump=27 piano-wifi-rxdmadiag=3`；KC `ddd9af0e...`，`esp.img` `9983a840...`），采得 `../muyu-private-dump/boot77-xnu.log`（`252,174 B`）与 `boot77-wifi.log`（`106,382 B`），结束后立即执行 `restore` 将 `macos_esp` 恢复至原 `bt-stage3-l4`（`4936e8e93a21b593a3203064536305805ebb158a65c2ea9b882b6bfa54c22431`）并实机核对 SHA-256（Android `_a`，`sys.boot_completed=1`）。

### 30.1 266/275 一致项排除与精确 9 处寄存器差异表

`before-scan` 阶段（`dst0_hp=0`）完整采得 18 块共 `47` 行 / `376` 字，全部 `101` 个洞均匹配 `0xdeadc0de` 跳过。其中 **`266/275` 个安全字与 Android H2+H3 完全一致**——直接证实 **`0x009030a4 = 0x0000003f`（bit0=1）无需修复**，且 **`0xe093` 与 `0xe095` 域零差异排除**；全部差异仅集中于下表 **9** 字：

| 块 / BAR0 | 对应 VA | Android H2+H3 | macOS Boot 77 | 初步定位 `amss20.bin` 线索 |
| --- | --- | --- | --- | --- |
| `u_3080` `@0x00903084` | `0xe0903084` | `0x00007fff` | `0x00000000` | `0x013643e4` 检查 `0xe0903080/84` |
| `u_c000` `@0x0090c00c` | `0xe090c00c` | `0x00000000` | `0x00004000` | UMAC 初始化 `0x018d3fbc` `setbit(#14)` |
| `u_f000` `@0x0090f008` | `0xe090f008` | `0x00000000` | `0x00000008` | UMAC 初始化 `0x018d3fb8` `= 8` |
| `r91_e000` `@0x0091e00c` | `0xe091e00c` | `0x000be008` | `0x000be009` | `r91_e000` +0c 位0 状态/门控差 1 |
| `r91_f000` `@0x0091f014` | `0xe091f014` | `0x000000d4` | `0x00000000` | RXOLE `0xe091f014`（`f038/3c=1/1` 已一致） |
| `r92_1000` `@0x00921000` | `0xe0921000` | `0x00231080` | `0x00231020` | `0x01888798..8828` 写段 +`0x1080` 模式位 |
| `r92_1080` `@0x00921088` | `0xe0921088` | `0x00000fff` | `0x00000aaa` | `r92_1080` 掩码 `0xfff` vs `0xaaa` |
| `r92_1200` `@0x0092123c` | `0xe092123c` | `0x00610073` | `0x00610070` | `0x01888798` `r1==2` 分支 vs `r1==0` |
| `r92_4000` `@0x00924000` | `0xe0924000` | `0x00231080` | `0x00231020` | 与 MAC0 `0x00921000` 对称 |

- **扫描与 RDDM 状态**：Level 6 扫描完成（`13` 个 BSS，`after-scan` `dst0_hp=0xc0` 共 24 帧，`rx1_tp=rx3_tp=0` 仍复现）；因当前未匹配测试 AP（`step 701` 超时 `10016 ms`），未进 `VDEV_START` / RDDM，故未生成 `fail-state` 与 `q6dump clkvote`/`clkobj`。

```sh
python3 tools/wifi/boot/wifi-boot77-umac-compare.py --selftest --check \
  --log ../muyu-private-dump/boot77-wifi.log \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/boot77_live_report.json
```

### 30.2 已证实 / 推断 / 仍未知

- **已证实**：macOS `0x009030a4` 为正常 `0x0000003f`、`0xe093` 与 `0xe095` 100% 正常一致；真正只剩上表 **9** 处差异字，集中在 `0xe0903084`/`0xe090c00c`/`0xe090f008` 与 RXOLE `0xe091/0xe092`。
- **推断**：`0x00921000/4000`（`0x00231020→0x00231080`）与 `0x0092123c`（`0x00610070→0x00610073`）共出于 `amss20.bin` `0x01888798` 函数的参数分流（`r1=0` vs `r1=2`），而 `0x00903084`/`0x0091f014`/`0x00921088` 可能直接对应某项尚未发送或不同值的 WMI/HTT 配置。
- **仍未知**：上述 9 处差异各自在 `amss20.bin` 与 `qca_cld3_kiwi_v2.ko` 中的精确触发源头，以及 `clkvote`/`clkobj` 在 RDDM 下的 `byte[+0xc]` 运行值——下一步应**先纯离线反汇编与全链追踪这 9 处**，暂不上机。

<a id="31-boot-77-全部-9-处-umacrxole-差异纯离线闭环与-kstocklive13-错配发现host-verified2026-12-14"></a>
## 31. Boot 77 全部 9 处 UMAC/RXOLE 差异纯离线闭环与 `kStockLive[13]` 错配发现（`host-verified`，2026-12-14）

> 边界：**100% 纯离线**（零 `adb`、零平板重启、零驱动 C++ / KC 改动），通过 [`tools/wifi/boot/wifi-boot77-9diffs-xref.py`](../tools/wifi/boot/wifi-boot77-9diffs-xref.py)（`--selftest --check`）交叉核验 `amss20.bin`、Android H2/H3/`s_14052a0_obj.bin`/`s_pdev0-1.bin`、主机 `kprobe_*.txt`、`WifiWmi.h` 与 `boot77-wifi.log`。

### 31.1 全部 9 处寄存器差异的固件与主机闭环表

经 [`kprobe_mmio_init.txt`](../../muyu-private-dump/android-baseline-20261213/kprobe_mmio_init.txt) 全量检索确认，Android 主机对以下 **9 个 BAR0 偏移写入数为 `0`**，全部均由 `amss20.bin` Q6 固件写入：

| BAR0 / VA | Android | macOS B77 | `amss20.bin` 写点 / 虚表槽 | 因果来源与 SRAM / `kprobe` 实证 | 对 `rx1_tp`/`rx3_tp` 影响 |
| --- | --- | --- | --- | --- | --- |
| `0x00903084` | `0x00007fff` | `0x00000000` | `seg10@0x0141a82c`→`0x014be69c` | Error IRQ 使能掩码写进 `0xe0903084` 与 `[0x014052a0][0]`（`s_14052a0_obj.bin[0]=0x7fff`）；Boot 77 状态 `0x00903080==0` 无待清错误 | 非写回门控（无错误） |
| `0x0090c00c` | `0x00000000` | `0x00004000` | `0x018d3fc8..d4` `setbit(#14)` | UMAC 冷启无条件置位（0 处 RAM 清零指令） | 非主机门控（冷启常置） |
| `0x0090f008` | `0x00000000` | `0x00000008` | `0x018d3fac..d0` `memw=#8` | UMAC 冷启无条件置 `8`（0 处 RAM 清零指令） | 非主机门控（冷启常置） |
| `0x0091e00c` | `0x000be008` | `0x000be009` | `0x0141a21c`→`0x018d45f0` / `0x0141a220`→`0x01366b24` | 双 OS 均发 `HTT 0x15` 置 `bit0=1` 与 `+476=1`；`0x01366b24` 于双 MAC idle/suspend 清 `bit0` | 状态差异（macOS 处于扫前活跃态） |
| `0x0091f014` | `0x000000d4` | `0x00000000` | 全镜像 0 条 `u32` 指针；7 处 `0xe091f000` `immext` 均不写 `+0x14` | `r91_f000` 其余字（含 `f038/3c=1/1`）全一致；Android 运行态计数 `0xd4` vs Boot 77 扫前 0 帧 | 硬件只读/统计计数 |
| `0x00921000` | `0x00231080` | `0x00231020` | `0x0141a2a0`→`0x0188842c`（`0x01888488..90` VLIW `asl`/`cmp`/`#128`） | Boot 77 `l6pre=0xf6f3bf` 置位 `kPreNoMonStatusRxSel`（bit13），跳过 `HTT 0x0c ring_id=1`（`w0=0x801010c`） | 已在前期启用 `mon_status` 启动排除单因 |
| `0x00924000` | `0x00231080` | `0x00231020` | 同 `0x0188842c` | MAC1 对称跳过 `HTT 0x0c ring_id=1`（`w0=0x801020c`） | 同上已排除 |
| `0x00921088` | `0x00000fff` | `0x00000aaa` | `0x0141a2ac`→`0x01367878` | 同上 `HTT 0x0c ring_id=1`（`mon_status`）掩码更新跳过 | 同上已排除 |
| `0x0092123c` | `0x00610073` | `0x00610070` | `0x0141a1d4`→`0x01888754`（`+52`=`r1`，`+68`=`r2`） | `0x00921240==4` 在双 OS 均成立（证明 `0x01888754` 均已执行）；Android 传 `r1=2`（`s_pdev0/1.bin +52=2`）vs Boot 77 传 `r1=0`（见下节） | 非 `tp` 门控（Boot 58c–66 用 `cfg[13]=2` 仍停 `tp=0`），但属必修 802.3 decap 错配 |

### 31.2 新发现主机错配：`WifiWmi.h` `kStockLive[13]` 误采自 Android `con_mode=4` 首轮初始化

- **两轮 `WMI_INIT` 仅差 1 字**：重建 `kprobe_wmi_init_full.txt` 全部 2 条 `cmd=0x1`（`len=372`，`93` 字），Init #1（L331，`con_mode=4` FTM/Monitor）与 Init #2（L998，`con_mode=0` Mission）在全部 93 字中 **仅 `w[22]`（`wmi_resource_config[13]` `rx_decap_mode`）不同**：Init #1 为 `0`（`RAW`），Init #2 为 `2`（`ETHERNET`）。
- **错配源头定位**：[`drivers/soc/wifi/PianoWifi/WifiWmi.h`](../drivers/soc/wifi/PianoWifi/WifiWmi.h#L511-L513) 中的 `kStockLive[83]` 逐字等同 Init #1（即 **`kStockLive[13] = 0`**），导致 Boot 77（`piano-wifi-wmiinit-ext=0x10`）将 `rx_decap_mode=0` 发给固件并经 `0x01888754(r1=0)` 写入 `0x0092123c = 0x00610070`；而 Android 正式 Mission 态经 `Init #2` 传入 `r1=2`（`s_pdev0/1.bin +52 = 2`），写入 `0x00610073`。
- **附加静态缺口记录**：[`WifiDp.h`](../drivers/soc/wifi/PianoWifi/WifiDp.h#L690-L699) `httBuildRxSelectionMonStatusKiwi` 发送 `ring_id=1` 时略去了 `kHttRxSelDropThreshValid`（`1<<27`）与 `w11=0x20`（Android `kprobe_cold_init.txt` 为 `w0=0x801010c/20c`、`w1=0x580`、`w11=0x20`），而 `ring_id=0` `httBuildRxSelectionKiwi` 已逐位一致。
- **阶段结论与全局收敛**：计入早先已闭环的 `88` 字 `0xe094xxxx` RXDMA 控制字与本次 `275` 字 H2/H3 UMAC/RXOLE 字，**整个 `0xe090..0xe095` 空间共 `363` 个已审计安全 BAR0 字现已 100% 闭环解释**，不存在任何悬而未决的控制寄存器差异能解释 `0x0147f318/1c == 0`。

```sh
python3 tools/wifi/boot/wifi-boot77-9diffs-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/boot77_9diffs_report.json
```

<a id="32-纯离线主机双项修复与-0xe0900xe095-之外片上写回通路闭环审计host-verified2026-12-14"></a>
## 32. 纯离线主机双项修复与 `0xe090..0xe095` 之外片上写回通路闭环审计（`host-verified`，2026-12-14）

> 边界：**100% 纯离线**（零 `adb`、零平板重启、零 `macos_esp` / KC 触碰），完成两部分工作：(1) 修复两项经 Boot 77 闭环确认的主机配置对平缺陷并更新全套主机单测与 Python 比对器；(2) 对 `0xe090..0xe095` 之外的全部未审计硬件写回、未发送 WMI、`clkobj`/`HAL_SRNG`、CMEM HWCC 及外设基址完成全景测绘与交叉验证（[`tools/wifi/rxdma/wifi-rxdma-outside-95-xref.py`](../tools/wifi/rxdma/wifi-rxdma-outside-95-xref.py)）。

### 32.1 Part 1：主机双项对平修复与校验对齐

- **Mission `WMI_INIT` `cfg[13]` 对齐**：[`drivers/soc/wifi/PianoWifi/WifiWmi.h`](../drivers/soc/wifi/PianoWifi/WifiWmi.h#L506-L521) 中 `kStockLive[13]` 由 `0`（原误采自 Android `con_mode=4` FTM Init #1）改为 **`2`**（`kWmiCfgDecapModeEthernet`，与 Android Mission `con_mode=0` Init #2 L998..L1003 全 83 字逐位一致）。
- **`HTT 0x0c` `RXDMA_MONITOR_STATUS` 补全**：[`drivers/soc/wifi/PianoWifi/WifiDp.h`](../drivers/soc/wifi/PianoWifi/WifiDp.h#L689-L702) `httBuildRxSelectionMonStatusKiwi` 补入 `kHttRxSelDropThreshValid`（`w0` bit 27：`0x0801010c`/`0x0801020c`）与 `put32(at + 4 * 11, kHttRxSelKiwiDropThresh)`（`w11=0x20`），与 Android `kprobe_cold_init.txt` 逐位一致。
- **单测与审计器同步**：同步更新 [`tests/wmi_host.cpp`](../drivers/soc/wifi/PianoWifi/tests/wmi_host.cpp)、[`tests/dp_host.cpp`](../drivers/soc/wifi/PianoWifi/tests/dp_host.cpp)、[`tools/wifi/qwz/wifi-qwz-rxdma.py`](../tools/wifi/qwz/wifi-qwz-rxdma.py)、[`tools/wifi/rxdma/wifi-rxdma-g-offline-xref.py`](../tools/wifi/rxdma/wifi-rxdma-g-offline-xref.py) 及 [`tools/wifi/boot/wifi-boot77-9diffs-xref.py`](../tools/wifi/boot/wifi-boot77-9diffs-xref.py)。

### 32.2 Part 2：`0xe090..0xe095` 之外片上写回通路闭环与外设全景收敛

| 审计对象 / 地址 | 离线取证锚点 | 核心证实与排清结论 |
| --- | --- | --- |
| Run 1 未发 WMI `0x4034` / `0xa005` / `0x1d01f` / `0x5008` | `amss20.bin` `0x0151f918`→`0x0198411c`（DBR）、`0x01a7c3d8`→`0x019b0b58`（DFS）、`0x01a7bd98`→`0x01983810`、`0x0151fbc4`→`0x01826a64` | `0x4034` 仅写 Spectral/CFR 环元数据；`0xa005` 仅置 DFS phyerr 位3；`0x5008` 属 VDEV 建后参数（而 Boot 73 扫前已 `rx1_tp=0`），均非停滞源头 |
| `HAL_SRNG` 与 `[0x014052a0]`（`clkobj->byte[+0xc]`） | `0x0141d080`→`0x014c609c`、`0x0141d0a0`→`0x014c602c`（`setbit(#15)`）；全 `PF_X` 对 `0x01405280..bf` 共 `17` 处 `immext`（精准 `7` 处读/存 `0x014052a0`） | `0x0181aba4` 创建并初始化 `clkobj`，全 RAM 仅在 `0x014befa4`/`0x014c60b0/1e4` 只读 `bit2`，**`0` 处写非零值到 `+0xc`**——`clkobj` 绝不会将 `0x014c609c` 带入异常门控分支 |
| 主机 MMIO `0x00113000` CMEM LUT | `kprobe_mmio_init.txt` 仅写 `5` 个 64 KiB 域，其中 `0x00113000..3dfc` 共 `224` 次 | 已定位为 CMEM HWCC SPT 查表写，Boot 76 实机日志已证实 `cmem valid 1 (0x113000, 20480 B) hwcc 1 spt 65` 对平生效 |
| 30 字 `R0`（`rx0/1/2/3/dst0`）与 Boot 76 `rxhw` | Android `h_r0_*m0.bin`（`rx0/1/3 == _b`）+ Boot 76 `s_rx{0,1,3}_hw` **34/34 静态字全同** | `rx0/rx1/rx3` `R0+0x20 == 0x00000010`（`TP_ADDR_MSB=0x10` 直写 Q6 片上 SRAM `0x0147f30c/18/1c`，不走 PCIe/SMMU），仅 `R0+0x34` 阈值 `4` vs `8` 与 Boot 76 运行态 `rx1.m0 +0x3c=0x003e003e/+0x40=0` 不同 |
| `0xe090..0xe095` 之外剩余外设普查 | `amss20.bin` 全 `PF_X` `immext` 扫描 | 主机不碰的 **`0xe0b4..0xe0bb`**（WMAC/RXPCU/TXPCU/PDG/SCH：**257 处 / 24 个 4 KiB 页**，含 `0xe0b50000` `67` 处与 `0xe0bb0000` `35` 处）及 Q6 侧 **`0xe0a3xxxx`**（WBM/REO：**115 处 / 10 页**）与 **`0xe0a4xxxx`**（TCL：**45 处 / 7 页**）是目前仅剩未审计硬件域 |

```sh
python3 tools/wifi/rxdma/wifi-rxdma-outside-95-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/outside95_report.json
```

<a id="33-0xe0a3xxxxwbmreo与-0xe0b40xe0bbpmmcxc及-38-项芯片-mmio-表纯离线闭环host-verified2026-12-14"></a>
## 33. `0xe0a3xxxx`（WBM/REO）与 `0xe0b4..0xe0bb`（PMM/CXC）及 38 项芯片 MMIO 表纯离线闭环（`host-verified`，2026-12-14）

> 边界：**100% 纯离线**（零 `adb`、零平板重启、零 `macos_esp` / KC / C++ 触碰），通过 [`tools/wifi/rxdma/wifi-e0a3-e0b4bb-xref.py`](../tools/wifi/rxdma/wifi-e0a3-e0b4bb-xref.py)（`--selftest --check`）校验 `amss20.bin` 中 §32 留待审计的 `0xe0a3xxxx`、`0xe0b4..0xe0bb`、38 项完整 MMIO 描述符表、`seg12` 硬件字符串及 [`WifiHw.h`](../drivers/soc/wifi/PianoWifi/WifiHw.h#L512-L520) `RING_MISC` 定义。

### 33.1 完整 38 项 WCN7850 MMIO 描述符表（`0x01a6af00..0x01a6b600`）

经 ELF 16B 元组 `(va, bar0, 0, size)` 精确解析（`20` 项 `u32` 锚点全匹配），`amss20.bin` 该描述符表恰好包含 **38** 个区间，覆盖 host/UMAC/MAC 侧区域而**不含** `0xe0b4..0xe0bb`（`0` 项）：

| 域 / VA 范围 | 项数 | 代表表项 (`entry_va -> hwio_va`, `size`) | 说明 |
| --- | --- | --- | --- |
| TCL (`0xe0a4xxxx`) | `3` | `0x01a6afc0 -> 0xe0a47000` (`0x0dc`)、`0xe0a44000` (`0x8b0`)、`0xe0a40000` (`0x2010`) | TX/TCL 控制块 |
| WBM/REO (`0xe0a3xxxx`) | `4` | `0x01a6b088 -> 0xe0a30000` (`0x514`)、`0xe0a38000` (`0x30b0`)、`0xe0a3c000` (`0x3040`)、`0xe0a34000` (`0x3108`) | REO/WBM 与 CMN 基址 |
| UMAC/RXDMA/RXOLE (`0xe090..0xe095`) | `13` | `0xe094b000` (`0x7058`)、`0xe0903000` (`0x700c`)、`0x01a6b1a0 -> 0xe0942000` (`0x5504`) 等 | 与 §31/§32 已闭环空间一致 |
| MAC0 (`0xe0a8..0xe0a9`) | `9` | `0xe0a92000..0xe0a8f000`（含 `0x01a6b3a8 -> 0xe0a80000`） | 9 块尺寸与 MAC1 完全镜像 |
| MAC1 (`0xe0ac..0xe0ad`) | `9` | `0xe0ad2000..0xe0acf000`（含 `0x01a6b510 -> 0xe0ac0000`，相对 MAC0 固定 `+0x40000`） | 镜像尺寸 `0x1078..0x214c` |

### 33.2 `0xe0a3xxxx` 与 `0xe0b4..0xe0bb` 指令簇及 `RING_MISC` 对照

- **WBM/REO `0xe0a3xxxx`（`115` 处 `immext` / `28` 簇，gap `> 0x200`）**：涵盖 `hal_reo_enable`（`0x01888ac8 -> 0xe0a38000`）、与 UMAC `0xe0900100`（`0x014c6bb8`）配对的公共寄存器 `0xe0a300fc`/`0xe0a30100`（`0x014c6b30`/`c4`）、WMI 只读 HP/TP 查询 `0xe0a3b050`（`0x01823dc8`），以及跨越 `0xe09430xx` 的 `R2` 指针写点（`0x01888c64` `RXDMA2REO_CMD_RING`、`0x014ca864` `WBM2RXDMA_DESC_RING`、`0x014ca8c4` `RXDMA2WBM_REL_RING`，对应 `seg12` 字符串 `0x014faf94/a7/ba`）。
- **PMM/GDSCR `0xe0b4..0xe0ba`（`212` 处 `immext`，其中 `0xe0b50000..0fff` 共 `67` 处 / `29` 簇）**：集中于低功耗/电源序列检查，如双 MAC 睡眠定时器 `0x014c1668 -> 0xe0b50254`、`WCORE_DMAC_GDSCR/PWR_ON` 检查 `0x013642c0 -> 0xe0b601c8` 及 `seg12` 调试字符串 `0x014faaa9`/`0x014faae7`/`0x014fafce`（`whal_umac_request_individual_module_idle`）。
- **CXC COEX `0xe0bbxxxx`（`45` 处 `immext`，其中 `0xe0bb0000..0fff` 共 `35` 处 / `7` 簇且全部位于 ELF `seg16`）**：含 `0x018ff228 -> 0xe0bb000c` BT-WLAN 共存逻辑。
- **`RING_MISC` 对齐**：[`WifiHw.h`](../drivers/soc/wifi/PianoWifi/WifiHw.h#L512-L520) 定义 `kRingMisc = 0x10`、`kRingMiscEnable = 1u << 6`、`kRingMiscReset = 1u << 7`；固件 `0x014c69dc`（`0x0e095085` → `0xe0942140`，`+0x38` 访问 `rx1.m0` `RING_MISC` `0xe0942178`）通过切换 bit 6 暂停/恢复环（而 Boot 76 扫前/收包实测表现为 bit 7 由 `0x80c0` 变为 `0x8040`）。
- **收敛与后续离线范围**：至此 `0xe090..0xe095`、`0xe0a3xxxx`、`0xe0b4..0xe0bb` 与 38 项 MMIO 表基线均已建立静态索引；剩余未深挖分支收敛至 `0xe0a4xxxx`（TCL：`45` 处）及 `seg10`/`seg16` 中 `rx1`/`rx3` 消费与丢包路径，暂不上机或打包，待先确定主机已修复双项（Part 1）之上再选定实机或继续深挖 `rx1`/`rx3` 分支。

```sh
python3 tools/wifi/rxdma/wifi-e0a3-e0b4bb-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/e0a3_e0b4bb_report.json
```

<a id="34-0xe0a4xxxxtcl与全-874-处-0xe0xxxxxx-收口官方-rxdma-环表及-rx1rx3-消费通路纯离线闭环host-verified2026-12-14"></a>
## 34. `0xe0a4xxxx`（TCL）与全 `874` 处 `0xe0xxxxxx` 收口、官方 RXDMA 环表及 `rx1`/`rx3` 消费通路纯离线闭环（`host-verified`，2026-12-14）

> 边界：**100% 纯离线**（零 `adb`、零平板重启、零 `macos_esp` / KC / C++ 触碰），通过 [`tools/wifi/rxdma/wifi-tcl-rxdma-rings-xref.py`](../tools/wifi/rxdma/wifi-tcl-rxdma-rings-xref.py)（`--selftest --check`）校验 `amss20.bin` 全部 `874` 处 `0xe0xxxxxx` `PF_X` `immext`、`0xe0a4xxxx`（TCL）、`4` 张官方固件环表（`27` 环）、`s_rxhw.bin` 152B/MAC 结构及 Boot 75/76 `R2 TP` 日志。

### 34.1 全局 `874` 处 `0xe0xxxxxx` 分区与 `0xe0a4xxxx`（TCL）全量收口

全 `amss20.bin` `PF_X` 段共检出 **`874` 处 `0xe0xxxxxx` `immext`（`43` 个 `64 KiB` 块）**，全部分区严格加总闭环：

| 分区 | `immext` 数 | 说明 |
| --- | --- | --- |
| `0xe090..0xe095` | `360` | §31/§32 已闭环 UMAC/RXDMA/RXOLE 域 |
| `0xe0a3xxxx` | `115` | §33 已闭环 WBM/REO 域（`28` 簇） |
| `0xe0a4xxxx` (TCL) | `45` | **本节闭环**：`18` 簇 / `7` 个 `4 KiB` 页（`seg11` `21`、`seg16` `24`），纯属 TX/TCL 控制/状态与 `R2`（`0x014c68f4`、`0x01888fb4/931c`、`0x018d80a4`） |
| `0xe0b4..0xe0bb` | `257` | §33 已闭环 PMM/GDSCR（`212`）+ CXC COEX（`45`） |
| `0xe0a8` / `0xe0ac` | `2` (`1+1`) | 仅 `0x014c79b8`/`0x014c79d4` 两处基址分派，证明 WMAC/RXPCU 访问**均经 `memw(mac_handle+#4)` 间接读写** |
| 其余（`HWIO`/SOC/CMEM/ALU） | `95` | `0x018c3ce8`（`0xe0000000` `'HWIO'`）及总线/位掩码常量 |

### 34.2 官方 `4` 张固件环名表（`27` 环）、`s_rxhw.bin` 结构与 `rx1`/`rx3` 消费通路

- **`4` 张高通官方环名表（`1:1` 校验 `27` 项）**：`0x014fac08`（`TCL`/`TQM`/`WBM` `12` 环）、`0x014faf70`（`RXDMA2WBM_REL_RING`/`RXDMA2REO_CMD_RING`/`WBM2RXDMA_DESC_RING` `3` 环）、`0x01a4aa80`（`7` 个 `RX_SRC_RING_*`）及 `0x01a4ab80`（`5` 个 `RX_DEST_RING_*`）。其中主核实测关注的源/目的环精确对应：**`rx0` = `RX_SRC_RING_LOCAL_STATUS`、`rx1` = `RX_SRC_RING_LOCAL_PKT`、`rx2` = `RX_SRC_RING_REMOTE_PKT`、`rx3` = `RX_SRC_RING_LOCAL_DESC`、`rx4` = `RX_SRC_RING_MONITOR_STATUS`、`dst0` = `RX_DEST_RING_FW_DEST`**。
- **`s_rxhw.bin`（`0x015189e0`, 3680 B）与 `s_tp_a.bin`（`0x0147f300`）1:1 对齐**：`0x015189f8`（`src[0]` 起，偏移 `0x18`，步长 `304` B = 双 MAC × `152` B）与 `0x01519250`（`dst[0]`，偏移 `0x870`）精确映射全部环虚实指针——如 `rx0.m0` (`0x01482910`/`0x0147f30c`/`0xe0943028`/`tp=0x1c`/`0xe0942258`/`cint1=4`)、`rx1.m0` (`0x01484aa8`/`0x0147f318`/`0xe0943018`/`tp=0x3a`/`0xe0942168`/`cint1=8`)、`rx3.m0` (`0x01484bb0`/`0x0147f31c`/`0xe0943050`/`tp=0x12`/`0xe09424b0`/`cint1=8`) 及 `dst0.m0` (`0xe0943074`/`0x0147f320`/`0xe0942690`/`hp=0x48`)。
- **`seg7`/`seg10`/`seg11`/`seg16` 消费/补环/异常路径**：虚表 `0x0142245c`（`0x01692b34` 引用）提供 `0x01368ee4`（`whal_rxdma_release_ring_leaked`）、`0x01369160`（unpause）、`0x01368784`（flush，经 `memw(r0+#4)+0xa220` 操作 MAC 句柄）及 `0x013691dc/f4`（源/目的环索引器）；配置/监控链由 `0x0189c008..cd60`（`wal_rx_ring_setup_msg_handler`，写入 `0x015189f8/9250` 与 `0xe0943018/50/74`）、`0x014c5ca4`（HWIO 快照）、`0x014c5e8c`（停顿检查 `0xe0b50230` + `0xe09425a0`）、`0x014c627c`（读 `0xe0a370f0/b060`）、`0x018d65f8`（满/空判断）、`0x018d6ae0`（HP/TP 异或判等）与 `0x01936dd8`（`0xe0a3b000/04` → `0xe0943060/64`）闭环。

### 34.3 Boot 75/76 交叉验证与剩余唯一未审计硬件域

- **Boot 75/76 `R2 TP` 行为证实**：`boot76-wifi.log` 与 `boot75-wifi.log` 中 `rx0` 的 PCI BAR0 `R2 TP` 始终读为 `0`（即使 Q6 SRAM `0x0147f30c` 已推进至 `0x36` / `0x2a` 且 Boot 76 上 `rx0` BAR0 `R2 HP` 已回绕 `0x36 → 0x06`），说明 Q6 HWIO 侧才保留真实源环消费进度；而 **`rx1`/`rx3` 则停在 `hp=0x3e, tp[@0147f318/1c]=0`**，直接说明 `rx1`/`rx3` 未曾收到 `1` 笔硬件消费推回。
- **剩余离线收敛边界**：在全部 **`874`** 处直指 `0xe0xxxxxx` 指令完成闭环分类后，全固件仅剩的未逐行审计硬件访问域已严格收敛为**通过 `memw(mac_handle+#4)` 间接寻址的 WMAC/RXPCU 区域**（即 `0xe0a8xxxx`/`0xe0acxxxx` 上的 `+0xc384`、`+0xcdd4`、`+0xcc98`、`+0xa220` 等，含 `0x01369080` RXPCU bufsize 与 `0x0136fe50` RX Health check 关联偏移）。

```sh
python3 tools/wifi/rxdma/wifi-tcl-rxdma-rings-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/tcl_rxdma_rings_report.json
```

<a id="35-间接寻址-wmacrxpcu-域0xe0a8xxxx0xe0acxxxx与-rxpcurxdma-联动链纯离线闭环host-verified2026-12-14"></a>
## 35. 间接寻址 WMAC/RXPCU 域（`0xe0a8xxxx`/`0xe0acxxxx`）与 RXPCU↔RXDMA 联动链纯离线闭环（`host-verified`，2026-12-14）

> 边界：**100% 纯离线**（零 `adb`、零平板重启、零 `macos_esp` / KC / C++ 触碰），通过 [`tools/wifi/rxdma/wifi-wmac-rxpcu-indirect-xref.py`](../tools/wifi/rxdma/wifi-wmac-rxpcu-indirect-xref.py)（`--selftest --check`）核验 `amss20.bin` `seg2` 重叠段剥离、运行时 `PF_X`（`seg 7/10/11/16`）`8` 个 WMAC 子块真实 `immext`（`3,635` 处）、`RXPCU↔RXDMA` 调用链（`17` 条直接调用/跳转边）及 Android `s_pdev0/1.bin` / `kprobe_cold_init.txt` `0x4003` 对平。

### 35.1 `mac_handle+#4` 间接寻址、`seg2` 重叠剥离与运行时 `8` 块 WMAC 普查

- **唯一基址写点证实间接寻址模型**：`seg11` `0x014c79b4..0x014c79e4` 在整份 `amss20.bin` 中仅此处直接加载 `0xe0a80000`（`0x014c79b8 = 0x0e0a6000`）与 `0xe0ac0000`（`0x014c79d4 = 0x0e0a7000`），并于 `0x014c79dc..e0` 写入 `memw(r26+#4)`，证明 `WMAC/RXPCU` 全部通过 `memw(mac_handle+#4) + offset` 间接读写。
- **ELF 段重叠与双字指令（duplex）边界处理**：`amss20.bin` 的 `seg2`（`0x01795000..0x017a7504`, `fl=0x3000005` PBL/SBL 覆盖段）与 `seg16`（`0x01792000..0x01a36000`, `fl=0x100005` 主运行代码）虚拟地址重叠；扫描小偏移量 `0x00003000..0x0001f084` 时必须限定运行时段 `seg 7/10/11/16` 并校验 Hexagon parse bits `((w>>14)&3) in {1,2}`（排除 `pb==0` duplex 指令）。
- **运行时 `PF_X`（`seg 7/10/11/16`）8 块 WMAC 偏移全量统计（总计 `3,635` 处真实 `immext`）**：`blk_3000_cmn` (`0x03000..0x03514`): `198`、`blk_6000_pdg` (`0x06000..0x077b4`): `222`、`blk_9000_txpcu` (`0x09000..0x0a23c`): `397`、**`blk_c000_rxpcu` (`0x0c000..0x0d234`): `724`**（`seg7=55`, `seg11=39`, `seg16=630`, `103` 簇）、`blk_f000_ole` (`0x0f000..0x1114c`): `1,346`、`blk_12000`: `72`、`blk_15000`: `656`、`blk_1e000`: `20`。

### 35.2 `RXPCU` `724` 处指令簇分类与 `RXPCU↔RXDMA` 关键联动链

- **Top-3 `seg16` 簇占 `414 / 724`**：`0x017a3bf8..0x017a4918`（`229` 处）与 `0x018ddae4..0x018ddee8`（`51` 处）均集中操作 `+0xca5c`/`+0xca74` 等 PHY/capture/sounding 配置；`0x018d4658..0x018d50f4`（`134` 处）系 `rxpcu_cdd0_bit8`（`0x018d4658`）与 `rxpcu_set_param`（`0x018d4670`，覆盖 `+0xc058..+0xca10` 共 `22` 处偏移，被 `seg7` `0x0136d8e0..dc7c` 与 `seg16` `0x018a3408/38` 调用）。
- **已闭环的 `RXPCU↔RXDMA` 联动链（`17` 条调用/跳转边实证）**：
  - `0x0136f740 → 0x01369080`（`0x0136f788` 调用）：置位 `+0xc384 = memuh(0x01519248)` 并于 `+0xcdd4` 置 bit 4/10/12/16，同时构造 `0x09249249`/`0x01249249` 状态字并清 `pdev+1140`；
  - `0x0136f938 → 0x01369108`（`0x0136f95c` 调用）：将 `+0xc384=12800`、`+0xcdd4=0`，并联动清除 `0xe0944078` bit 0、对 `rx2`/`rx4` R0+0x10 重置 bit 6 及写 `pdev+552`；
  - `0x017a18f8`（`0x017b50d4` 调用，`pdev+552` 为非零门控写入 `+0xc384=1`、清 `+0xcdd4` bit 10）与 `0x017a1960`（`rxdma_dst_stall_check`，读 `0xe09425a0`，被 `0x01368990`/`0x01368bb0`/`0x017b9044`/`0x018d6bf0` 四处调用）；
  - 其余主要簇：`0x017a17c8`（冷启 `+0xc5a0..b0`/`+0xc090`/`+0xc0bc`）、`0x01366300`（`0x0141a1c8` 虚表 RX filter `+0xc06c`）、`0x014c4ea0`（休眠保存 `+0xc080/+0xc2bc`）、`0x017a2b00`（BSSID 滤镜 `+0xc08c/+0xc708`）及 `0x018d3c98`（看门狗 `+0xc09c`）。

### 35.3 Android `s_pdev0/1.bin` 与 `kprobe_cold_init.txt` `0x4003` 对平闭环

- **SRAM 与冷启 WMI 对平**：`android-halmac-4090-20261213/s_pdev0.bin` 与 `s_pdev1.bin` 实测 `+52 == 2`、`+58 == 0`、`+64 == 0`、`+508 == 1/0`；Android `kprobe_cold_init.txt` 全量 `422` 条 `wmi_cmd`（`91` 个唯一 cmd ID）中 **`cmd=0x4003`（`WMI_PDEV_SET_PARAM`）共 `12` 条**，仅涉及 `7` 个参数 ID **`0x2c, 0x34, 0x97, 0x9a, 0x9b, 0xca, 0xcf`**，且**不含**参数 ID `0x33`（`51`）或 `0x72`（`114`）。至此 `amss20.bin` 全部直接与间接硬件域静态测绘均已闭环。

```sh
python3 tools/wifi/rxdma/wifi-wmac-rxpcu-indirect-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/wmac_rxpcu_indirect_report.json
```

<a id="36-android-mission-建-vdev-前全-4-层冷启动-11-差集闭环host-verified2026-12-14"></a>
## 36. Android Mission 建 VDEV 前全 4 层冷启动 1:1 差集闭环（`host-verified`，2026-12-14）

> 边界：**100% 纯离线**（零 `adb`、零平板重启、零 `macos_esp` / KC / C++ 改动），通过 [`tools/wifi/rxdma/wifi-pre-vdev-cold-init-diff.py`](../tools/wifi/rxdma/wifi-pre-vdev-cold-init-diff.py)（`--selftest --check`）对 Android Mission 态（`con_mode=0`）`VDEV_CREATE` 之前全部 4 层线序（`QMI`、`BAR0 DP/CE MMIO`、`HTT H2T`、`WMI`）及 `amss20.bin` 分发函数进行 1:1 差集闭环，核验 [`ipc_logs_pre.txt`](../../muyu-private-dump/android-baseline-20261213/ipc_logs_pre.txt)、[`kprobe_mmio_init.txt`](../../muyu-private-dump/android-baseline-20261213/kprobe_mmio_init.txt)、[`kprobe_cold_init.txt`](../../muyu-private-dump/android-baseline-20261213/kprobe_cold_init.txt)、[`kprobe_wmi_init_full.txt`](../../muyu-private-dump/android-baseline-20261213/kprobe_wmi_init_full.txt)、[`boot76-wifi.log`](../../muyu-private-dump/boot76-wifi.log)、`amss20.bin` 与 [`PianoWifi`](../drivers/soc/wifi/PianoWifi/) 源码。

### 36.1 建 `VDEV_CREATE` 前全 4 层 1:1 差集总览

| 协议层 | Android Mission 实抓锚点 | `PianoWifi` / Boot 76 对齐状态 | 精确剩余差异（未闭环 / 已排除说明） |
| --- | --- | --- | --- |
| **L1 QMI** (`ipc_logs_pre.txt`) | 校准前置 Pass、`ddr=0x98000000+0x18010000`、`feat=0x6`、4 下载文件（`24278/88800/M3/4939`）、`shadow_reg_v3=36` | 已对齐（`calPass=1`、`shadow 36`、4 文件全同；`TME` 仅 `0x110e` 发） | `0x0057 PHY_CAP` 前置顺序、Android `0x0055` SSR、`Boot 76` `sendIni=false`、IOVA `128 MiB` vs `384 MiB + 64 KiB` |
| **L2 BAR0 DP/CE MMIO** (`kprobe_mmio_init.txt`) | `3,305` 次写入分属 `5` 个 64 KiB 域（`0x0:2605` 门铃[触及 `22` 影子槽]、`0x110000:224` CMEM LUT、`0xa30000:280`、`0xa40000:64`、`0x1b80000:132`）与 `WBM_IDLE_LINK`（`0x43`/`0xfffe`） | CMEM HWCC LUT、REO/WBM/TCL 控制字（含 `dpProgramPostWmiReo` / `0xc04` / `0xfac688`）与 `CE DST` 全同 | `23` vs `17` 主机 DP 环（缺 `REO2SW5..8`、`WBM2SW5`、`TCL4`）、`CE4_SRC` QMI(`256`) vs BAR0(`32`)、DSCP-TID `2` vs `32` 表、轮询 vs MSI |
| **L3 HTT H2T** (`kprobe_cold_init.txt` L68..L131) | `10` 条 `HTT 0x0b` `[5,6,9,0,7,1,10,0,1,10]`（含 `w3` loop-disable 与 `w4/w6` `head/tail` 方向一致）、`2` 条 `HTT 0x0c`（112 B `w7=0x110/w11=0x20`，零 `mon_status 0x0c`）、`HTT 0x12` FST（`0x114000`）与 `HTT 0x15` FISA（`0x1f/0xffffffff`） | `14/14` 消息常量与 [`WifiHw.h`](../drivers/soc/wifi/PianoWifi/WifiHw.h)/[`WifiHtt.h`](../drivers/soc/wifi/PianoWifi/WifiHtt.h)/[`WifiDp.h`](../drivers/soc/wifi/PianoWifi/WifiDp.h) 1:1 逐位一致；Boot 76 `rings announced 10 of 10` | `MON_STATUS 0x0c` 在 `799bb82` 补齐但未实机测；Boot 76 运行 `rx_decap` 缺 `799bb82` `kStockLive[13]=2` 修复（下文说明） |
| **L4 建 VDEV 前 WMI** (`kprobe_wmi_init_full.txt` Run 2 `c0[160..191]`) | 共 **`32`** 条初始化命令（`kprobe_cold_init` L68..L130 为 `35` 条 = 同 `32` 条 + WoW 闲置 `0x13004`×2/`0x13005`）：`WMI_INIT`（`w[22]=2`）、`0xa005`、`0x4034`×2、`0x1d01f`×5 + `0x4003`×5（`23` 组参数）、`0x4031`×14、`0x3003`、`0x3007`、`0x3e001`、`0x0e003` | `kStockLive[13]=2` 与 `WifiLink.h` `buildStockPreScanPdevParam`（12 项）+ `buildStockPostHttPdevParam`（11 项）= **`23/23`** `pdev` 参数全齐；`0xa005`/`0x3003` 已支持 | **更正 §22.2**：Mission `con_mode=0` 中 `0x4003(0, 0x2c, 1)` 在建 VDEV 前发出（L119）；仅 **`4` 种**命令 `PianoWifi` 从未发出（见 36.2）；`799bb82` 后尚未上机叠加组合验证 |

### 36.2 从未发送的 `4` 种建 `VDEV_CREATE` 前 WMI 命令固件闭环

在 Android Mission 态建 `VDEV_CREATE` 之前的全部 `10` 种 WMI 命令中，除已核清的 `0x1`/`0xa005`/`0x4034`×2/`0x1d01f`×5/`0x4003`×5/`0x3003`（及仅 `kprobe_cold_init` 闲置切换出现的 WoW `0x13004`/`0x13005`）外，`PianoWifi` **仅剩以下 `4` 种命令从零未发**；经 `amss20.bin` 反汇编与全段 `immext` 扫描证实均含 **`0` 处 `0xe0xxxxxx` 直接硬件访问**：

| WMI 命令 | Run 2 次数 | 分发槽位 → 函数入口（`seg`） | `u32` 锚点 | `0xe0xxxxxx` `immext` | 结论 |
| --- | :---: | --- | --- | :---: | --- |
| `0x04031` (`ACTION_OUI`) | `14` | `seg13@0x0151f90c` → `0x018207b4`（`seg16`, `0x01821508→0x01821998`） | `0x88c14884` | `0`（`0x018207b4..0x01822000`） | 仅配置 Action OUI 过滤表，无 `RXDMA`/`RXPCU` 写点 |
| `0x03007` (`ADAPT_DWELLTIME`) | `1` | `seg18@0x01a6ce74` → `0x01990f54→0x01990df8`（`seg16`） | `0x73226020` | `0`（两段各 `+0x300 B`） | 仅配置扫描动态驻留时间 |
| `0x3e001` (`TWT_ENABLE`) | `1` | `seg18@0x01a7c848` → `0x019e947c`（`seg16`） | `0x5b1963ae` | `0`（`+0x300 B`） | 仅配置 TWT 会话参数 |
| `0x0e003` (`EGAP_CONF`) | `1` | `seg17@0x01a61078` → `0x019dfb94`（`seg16`） | `0x5b1a7022` | `0`（`+0x300 B`） | 仅配置增强省电隙参数 |

### 36.3 诚实收敛与仍未解决的根因边界

- **明确结论**：`rx1_tp`（`0x0147f318 == 0`）与 `rx3_tp`（`0x0147f31c == 0`）停滞及 `line#845` **尚未修复**；至此建 `VDEV_CREATE` 前全部 4 层线协议中，仅有上述可数几项明确可辨识的结构差集尚未在 `799bb82` 基础上闭环排除：
  1. **待验已修代码**：`799bb82` 已对齐 `kStockLive[13]=2` 与 `MON_STATUS 0x0c`（且尚未同 `kPreStockPreScan | kPreStockPostHttParams` 在 `kStockLive[13]=2` 下组合实测）；
  2. **仍存在的协议/主机差异**：`6` 条未建主机 DP 环（`REO2SW5..8`/`WBM2SW5`/`TCL4`）、`CE4_SRC` QMI(`256`) vs BAR0(`32`)、`128 MiB` vs `384 MiB` IOVA、`QMI 0x002f`/`0x0057`/`0x0055`；
  3. **仍待查片上路径**：`Q6 ROM`（`0x01c00000+`）里 `rx1`/`rx3` `tp_addr` 写入/提交前置门控，以及 Android 实机 `WMAC/RXPCU`（`0xe0a8c000..d234`）与 `WBM/REO`（`0xe0a3xxxx`）对比基线。

```sh
python3 tools/wifi/rxdma/wifi-pre-vdev-cold-init-diff.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/pre_vdev_cold_init_diff_report.json
```

<a id="37-q6-rom-hal_srng-全虚表未测-0xe090xxxx-基线与-cnss2kodts-主机平台层纯离线闭环host-verified2026-12-14"></a>
## 37. Q6 ROM `HAL_SRNG` 全虚表、未测 `0xe090xxxx` 基线与 `cnss2.ko`/DTS 主机平台层纯离线闭环（`host-verified`，2026-12-14）

> 边界：**100% 纯离线**（零 `adb`、零平板重启、零 `macos_esp` / KC / C++ 改动），通过 [`tools/wifi/firmware/wifi-q6rom-srng-cnss2-xref.py`](../tools/wifi/firmware/wifi-q6rom-srng-cnss2-xref.py)（`--selftest --check`）核验全部 **`26` 个 Q6 ROM 窗口（`92,160 B`, `25` 项 `u32` 锚点）**、`amss20.bin` 完整 `HAL_SRNG` 虚表（`16` 项 `u32` 锚点）、`android-srng-h2-20261213` 未测 `0xe090xxxx` 基线、`boot73`/`boot76` 预取时序，以及 `cnss2.ko` / `xiaomi_wifi_gpio.ko` / `live-fdt.dts` / `ipc_logs_pre.txt` 主机平台层。

### 37.1 全 `26` 个 Q6 ROM 窗口与 `HAL_SRNG` 虚表（`0x0141d000..a0`）闭环

- **`HAL_SRNG` 虚表 `37/37` 非零槽位全分区证实**：扫描 `amss20.bin` `seg10@0x0141d000..0x0141d0a0`（41 槽、4 空槽）确认全部 `37` 个非零函数指针仅由 **`34` 个 Q6 ROM 槽位**（`0x01e54c98..0x01e55d7c`，含 `w_e54800`）与 **`3` 个 RAM 补丁槽位**（`0x0141d00c -> 0x014c604c`、`0x0141d080 -> 0x014c609c`、`0x0141d0a0 -> 0x014c602c` `setbit(#15)`）构成，`0` 个未知指针。
- **Q6 软件绝不手写 `*0x0147f30c/18/1c`**：反汇编 `w_f2c000`（`0x01f2c348`）、`w_e54800`（`0x01e54c98`/`200`/`3b8`/`570`/`82c`/`908`）与 `w_d1a000`（`0x01d1abfc` `loop0(#37)`）证实：`hal_srng_setup` 通过 `0x01d1abfc` 翻译 `tp_addr` 并写入物理 `R0 +0x1c`、`hal_srng_access_start` 仅从 `*tp_addr` 读回缓存、而 `hal_srng_access_end` 在 `barrier`（`0x01e5529c`）后仅写物理 `R2 HP`（`r16+#40`）；同时 `w_1c20200`（`0x01c20d54..f2c`）仅对 `rx0`/`rx1`/`rx3` 做只读健康检查，**`0xe0943018`/`0xe0943050` 上的 `rx1`/`rx3` 硬件回写完全由 RXDMA 硬件主动执行**。

### 37.2 `R0+0x0c` 预取演进（`boot73`/`boot76`）与 `4` 块未测 `0xe090xxxx` Android 基线

- **`rx1` `R0+0x0c` (`FREE<<16 | VALID`) 预取与停滞定量轨迹**：`boot76` 在 `post-wmi-ready` 态 `rx0=002e0010`、`rx1/rx3=00260018`（均预取 `24` 字 = `12` 条目）并在 `post-htt-srng` 同步推进至 `003e0000`（全空闲、`TP_PREFETCH` 归 `0`）；而 `boot73` 在 **`step 637`（早于 `VDEV`/`SCAN` 且 `rx1` 仍处 `IDLE=0x80c0`）** 已出现前 4 帧被消费、回补与写入 `dst0`（`dst0 hp=tp=0x20`、`rx0_tp=0x08`），但 `rx1` 的 **`st = 0x00360008`**（`0x36 + 0x08 == 0x3e`，硬件预取消费已将内部 `TP_PREFETCH` 停留在 `0x18` 未随 `HP=0x20` 同步写回 `0x0147f318`），随后在 `boot75` (`003c0002`) / `boot76` (`003e0000`) 逐帧耗尽并触发 `line#845`；同期 `android-srng-h2` `5` 帧实测严格保持 `rx0_tp=rx1_tp=rx3_tp=0x0a` / `dst0_hp=0x28`。
- **补齐 Boot 77 未采的 `4` 块 `0xe090xxxx` Android 基线与固件写点**：

| Android 抓包 (`android-srng-h2-20261213`) | 实测关键非零字（Boot 77 尚未采读） | `amss20.bin` / Q6 ROM 精确写点与检查者 |
| --- | --- | --- |
| `h_903000.bin` (`0xe0903000..3f`, `1` 洞) | `+0x00=0x1`, `+0x38=0x4000` | `UMAC_CMN` 全局使能与配置寄存器 |
| `h_9030c0.bin` (`0xe09030c0..ff`) | `+0x00=0x9f`, **`+0x04..+0x20 = [0x1f] × 8`** | `seg11@0x014c3c90` + `seg16@0x0181a2f8`（冷启写 8 路 bit0..4=1） |
| `h_906000.bin` (MAC0 `0xe0906000..3f`) | `+0x00=0x7810`, `+0x04=0x7ffffbff`, `+0x0c/10=0x3fcff`, `+0x14=6`, `+0x18/1c=0xa`, **`+0x20=0x03850cf1`** | `w_1c1eb00`（`0x01c1ef04`/`f378`）、`w_1e53800`（`0x01e5410c` bit5）、`seg16@0x018d6898`（只读态与 MAC1 `+0x20=0x02850cd0` 对称） |
| `h_909000.bin` (MAC1 `0xe0909000..3f`) | `+0x00..+0x1c` 与 MAC0 全同，**`+0x20=0x02850cd0`** | `w_1e52600@0x01e535b4`（W1C IRQ 状态清零）；另 `seg16@0x018d3288` 配 `0xe094f008/14` & `0xe0952008/14` |

### 37.3 主机平台层（`cnss2.ko` / `xiaomi_wifi_gpio.ko` / `live-fdt.dts`）纯离线闭环

- **`xiaomi_wifi_gpio.ko` 仅含 SAR 功能**：ELF64 `.text` 全部 6 个函数（`sar_status_set`/`sar_send_status`/`xiaomi_wifi_gpio_probe`/`remove`/`gpio_debounce_work`/`gpio_testing_threaded_irq_handler`）仅负责 SAR GPIO，不触碰 WCN7850 PCIe/QMI/数据路径。
- **`cnss2.ko` 对 `0x1107` 零隐藏 BAR0 数据路径初始化**：ARM64 反汇编确认 `cnss_pci_config_regs` 仅匹配 `#0x1103` 与 `#0x1101`（对 `0x1107` 直接跳过）；[`live-fdt.dts`](../../muyu-private-dump/os4040/live-fdt.dts) 中 `qcom,cnss-kiwi@b0000000` 虽启用 `qcom,wlan-cbc-enabled` 与 `qcom,pdc_init_table`，但**不含 `qcom,set-wlaon-pwr-ctrl`**，因此 `cnss_pci_set_wlaon_pwr_ctrl`（`0x01f8031c`）在 `muyu` 实为无操作；结合 `ipc_logs_pre.txt`，`cnss2.ko` 在 `muyu` 运行期的唯一 BAR0 写入即 `cnss_pci_time_sync_reg_update: Updated time sync regs [0x98c]`（QTIMER 同步）。

### 37.4 全现有离线物料审计收口

- **当前结论**：所有已归档本地离线物料（`amss20.bin`、`26` 个 Q6 ROM 窗口、建 VDEV 前全 `4` 层协议、`cnss2.ko`、`xiaomi_wifi_gpio.ko`、`live-fdt.dts` 及 `Boot 73–77` 日志）均已闭环排查，`rx1_tp=rx3_tp=0` **仍未解决**且纯靠已有本地转储已无新增线协议/驱动盲点；后续收敛需在授权后选择：(a) 零重启 Android 补采 `WMAC/RXPCU` + `WBM/REO` 只读基线，(b) 单次受控 macOS 只读采集未采的 `0x00903000/30c0/6000/9000` + `RXPCU` + `799bb82` 修复验证，或 (c) 继续离线核对 PCIe/MHI/SMMU 底层寄存器细节（`pci-msm-drv.ko` / `mhi.ko`）。

```sh
python3 tools/wifi/firmware/wifi-q6rom-srng-cnss2-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/q6rom_srng_cnss2_report.json
```

<a id="38-候选-h4零重启-android-只读采集-wbmreo-0xe0a3xxxx-与-wmacrxpcu-0xe0a80xe0ac-基准device-verified2026-12-14"></a>
## 38. 候选 H4：零重启 Android 只读采集 `WBM/REO (0xe0a3xxxx)` 与 `WMAC/RXPCU (0xe0a8/0xe0ac)` 基准（`device-verified`，2026-12-14）

> 边界：在已 root Android `_a`（`Wifi is enabled / connected=False`）经 `/proc/cldkiwi_v2/athdiagpfs` 完成 **20 次只读读取（`1,268 B`）**；零重启、零写入、零硬/软告警（`rc=0, hard=0, soft=0, wifi_ok=True`），首尾双探针均不变（`probe_hi == probe_hi_end == 40e9ebcc...`、`h_probe == h_probe_end == 0x09249249`），已清理 `/data/local/tmp/athdiag` 且 `macos_esp` 保持 `fd879a62bb61...` 不变。原始归档于私有 `../muyu-private-dump/android-rxpcu-wbm-h4-20261214/`，离线由 [`tools/wifi/rxdma/wifi-rxpcu-wbm-h4-xref.py`](../tools/wifi/rxdma/wifi-rxpcu-wbm-h4-xref.py) 验证。

### 38.1 `WBM/REO (0xe0a3xxxx)` 与 `WMAC/RXPCU (0xe0a8/0xe0ac)` 实测基线对照

| 抓包块 / 域 | 关键非零实测值 | 对照 `Boot 76` / `amss20.bin` 结论 |
| --- | --- | --- |
| `a3_00c0` (`0xe0a300c0..11c`) | `+0xd8/dc=0x808`, `+0xe0=0x44000000`, `+0xe4=0x12`, `+0xe8/f4=0x02000000`, `+0x11c=0x303`, `0x00fc/100=0` | `0xe0a300fc/100` 运行态均 0；公共配置与状态基准建立 |
| `a3_4040` / `a3_70b0` (WBM) | **`4040=0x113000, 4044=0x51310, 407c=0x201d4, 4090=0x4b, 4094=0x1ba`**; `405c=0x7ffff, 4098=0x800100, 409c=0x240000`; `70b8=0xfffe, 70bc=0x1d0` | `5/5` WBM HWCC（`wbm0..3`/`conv`）及 `WBM_IDLE_LINK R2 HP=0xfffe` 与 Boot 76 **100% 逐位一致** |
| `a3_8000` / `a3_b000` (REO) | **`8000=0x807bff0d, 8004=0x66543211, 800c=0x21987321, 8010=0x73219873, 8028/2c=0, 804c=1, 8050=0x113000, 8054=0x1d1310`**; `b018=0x70` | `dpStockMmio=1` + `dpProgramPostWmiReo` + REO HWCC 与 Boot 76 **100% 逐位一致** |
| `m0/m1_c060` (`c060..dc`) | `22/23` 非零字双 MAC 完全对称（含 `c064/68=0xffffffff`, `c06c=0x102407`, `c080=0x8000800`, `c09c=0xf9f0002`, `c0cc=0x4a8000`, `c0d0=0x8080`），仅 `+c084` 差 `0x5ac` vs `0x5ae` | 建立完整 `RXPCU` 滤镜/看门狗/参数基线 |
| `m0/m1_c380`、`m0_c4e0/c5a0` | **`+c384 = 0x00003200` (`12800`)**, `+c38c/98=0x200`, `+c390/94=0x1000`; `c4f0/f4=0x40/0x300`; `c5a0..b0=[-1×4, 1]` | 与 §35 `0x01369108` (`+c384=12800`) 及 `0x017a17d0` (`+c5a0..ac=-1`) 逐位一致 |
| `m0/m1_ca50`、`m0/m1_cdc0` | **`+ca5c = 0x5d0c245e` (`bit31 == 0`!)**, `+ca50=0x4f003f`, `+ca74=0x5000`, `+ca7c=0x380`; **`+cdd0=0x0703402d` (`bit8==0`)**, **`+cdd4=0`**, `+cddc=0x071ff1ff` | 直接实证 §21/§35：`byte_06=0x4a` 使双 MAC `+ca5c` bit31 保持 `0`、非 WoW `+cdd4=0` |

### 38.2 结论与可对比性

- **已证实**：(1) WBM/REO 全部已审计控制字（`wbm0..3`/`conv`、`reo0..1`、`REO1_GEN_ENABLE=0x807bff0d`、`DEST_IX0/2/3`、`PN_IN_DEST=1`、`WBM_IDLE_LINK HP=0xfffe`）在 Android 实时态与 macOS Boot 76 上 **100% 逐位一致**，排除了宿主 REO/WBM HWCC 配置残余偏差；(2) 双 MAC `WMAC/RXPCU`（`0xe0a8/0xe0ac`）实时值完整补齐了 macOS 下次对比所需全部锚点（含 `+c384=0x3200`、`+ca5c=0x5d0c245e [bit31=0]`、`+cdd0=0x0703402d`、`+cdd4=0`）。

```sh
python3 tools/wifi/rxdma/wifi-rxpcu-wbm-h4-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/h4_rxpcu_wbm_report.json
```
