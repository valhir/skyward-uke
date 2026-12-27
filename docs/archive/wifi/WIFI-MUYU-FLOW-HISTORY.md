# WCN7850 驱动流程核查：Boot 与复测历史

> 历史实验记录从 [流程核查索引](WIFI-MUYU-FLOW.md) 拆分而来；章节标题和验证记录按原文保留。

<a id="复测与判断"></a>
## 复测与判断

| 日志 | 物理层 | Peer 路由与队列 | 响应后 BHI 观察 | 认证已排队 | 最后一个 WMI 事件 / RDDM 关键证据 |
| --- | --- | --- | --- | ---: | --- |
| 51，原始行 1843 至 1914 | legacy | 开，17 | +2 ms 初值 / +7 ms 异常标记 | 0 | `0x1d011`（无 RDDM） |
| 51b，1517 至 1748 | legacy | 关，0 | +2 ms 初值 / +7 ms 异常标记 | 0 | `0x7001`（无 RDDM） |
| 51c，1638 至 1753 | HT20 | 开，17 | +2 ms 初值 / +7 ms 异常标记 | 0 | `0x1d011`（无 RDDM） |
| 52（实验 0，离线修复基线） | legacy | 开，17 | +2 ms 初值 / +7 ms 异常标记 | 0 | 首次实机证实 `EXT/EXT2`、`4 B` HTT `3.129`、`service 99=yes`、`173=yes`、`292=no`、`W53=0`、`W54=0`、`HAL 17` 关（`l6pre=0x5bf`）、持续 `dpPoll` |
| 53-retry1（Level 7 预认证 RDDM） | legacy | 开，17 | +2/+5 ms 初值 / +12 ms 异常标记 | 0 | 首次在 Level 7 捕获完整 `Q6-SFR.bin`：`cmnos_thread_patch.c:1240:0x400Asserted in:0x1c01bfc:0x1cbbedc, line#845`，`q6 err params: 01c01bfc 0000034d 00000000`，SMMU 零故障 |
| 54（单变量 `W53=1` + `W54=7`） | legacy | 开，17 | +3 ms 初值 / +5 ms 异常标记 | 0 | `WMI_INIT` `W53=1 W54=0x7` 获固件接受，且 `VDEV_START_RESP` `MAC ID raw` 由 `0` 变为 `1`（证明固件生效）；仍触发逐字相同的 `0x1c01bfc:0x1cbbedc, line#845` 与零 SMMU 故障（`refill tail 4640`） |
| 55（单变量 `l6rxsel=2`，Kiwi 112 B `HTT 0x0c`） | —（未到 Level 7） | — | Level 6 扫描期间 `+728..+801 ms` 异常标记（stage 613） | 0 | `step 631` 在 `VDEV_CREATE` 前发出 2/2 条 112 B Kiwi `0x0c`；**`refill tail` 立即从 `4640` 跳升至 `8191`（全环耗尽）**；被动扫描 ch 1（3 beacon）与 ch 11（8 beacon + 12 条 `0x1d011`）后切 ch 6 即触发逐字相同的 `0x1c01bfc:0x1cbbedc, line#845`，零 SMMU 故障，`REO/EXC/REL=0/0/0` |
| 56（单变量 `l6pre=0x7bf`，`kPreRbmSw1` / `RBM=6`） | legacy | 开，17 | +2/+5 ms 初值 / +12 ms 异常标记 | 0 | `posted RBM 6`（`software ring 1`），`refill tail 4640`，扫描 14 BSS 完成，`VDEV_START` 36 ms 返回状态 0，仍于 +12 ms 触发逐字相同的 `0x1c01bfc:0x1cbbedc, line#845` 与零 SMMU 故障，`REO/EXC/REL=0/0/0` |
| 57（Stage A+B：`l6pre=447` + `l6rxsel=2`，KC `1f497b2a...`） | legacy | 开，17 | +2 ms 初值 / +6 ms 异常标记 | 0 | **128 MiB SMMU 窗口、`htt/dp 1/1` 堆分配、7/7 RXDMA 环、16384 Refill、原厂 `W11/W12`、Kiwi 112 B `0x0c` 及 Stage B REO/HWCC（`wbm2=0x4b wbm3=0x201d4 conv=0x1ba`）全部实机跑通**；**彻底消除 Boot 55 抽干与 Level 6 扫描崩溃**（`refill tail = 8222 < 16383`，扫描 12 BSS / 16 管理帧正常交接 Level 7）；但 `VDEV_START`（37 ms 状态 0）后 `+0 ms` 收到 8 条非目标 `0x7001`，`+6 ms` 仍触发逐字相同的 `0x1c01bfc:0x1cbbedc, line#845`（`RBM=4`、`REO/EXC/REL=0/0/0`、零 SMMU 故障） |
| 58A（P0/P1 KC `34c5fb9c...`：`hwcc=0` + REO QDESC；`l6pre=447` + `l6rxsel=2`） | —（未到 Level 7） | — | Level 6 扫描期间 `+730..+800 ms` 异常标记（stage 613） | 0 | 启动参数与 Boot 57 逐字一致，仅替换 KC；新默认 `hwcc=0` 实机生效（`reo0=0 reo1=0x111700 wbm0=0 wbm1=0 wbm2=0x40 wbm3=0x1d4 conv=0`），`WMI_INIT` `W43 0x40000600 W56 0 W68 0x32 (ext 0)`、`7/7` 环、`2/2` Kiwi `0x0c`、`refill tail = 8222`（未耗尽）；被动扫描 ch 1（8 beacon）与 ch 11（8 beacon，12 BSS）后切 ch 6（2437 MHz，+730 ms）即于 `+800 ms` 触发逐字相同的 `0x1c01bfc:0x1cbbedc, line#845`（`q6 err params 01c01bfc 0000034d 00000000`、零 SMMU 故障、`mac/err/status/REO = 0/0/0`）→ **排除 `hwcc=1` 为单因，并再次证实触发位于 Level 6 活跃 RX，早于 Level 7 / REO QDESC / `VDEV_START`** |
| 58B（同 KC `34c5fb9c...`；单变量 `l6pre=959`，`RBM=6 + 7/7 环 + l6rxsel=2 + hwcc=0`） | —（未到 Level 7） | — | Level 6 扫描期间 `+727..+800 ms` 异常标记（stage 613） | 0 | 相对 Boot 58A 仅改 `l6pre=959`（`0x3bf`，`the buffers return to software ring 1` / `RBM=6`）；`hwcc=0`、`7/7` 环、`2/2` Kiwi `0x0c`、`refill tail = 8222` 正常；被动扫描 ch 1（8 beacon）与 ch 11（5 beacon，9 BSS / 13 管理帧）后切 ch 6（2437 MHz，+727 ms）即于 `+800 ms` 触发逐字相同的 `0x1c01bfc:0x1cbbedc, line#845`（`q6 err params 01c01bfc 0000034d 00000000`、零 SMMU 故障、`mac/err/status/REO = 0/0/0`）→ **排除原厂 `RBM=6 + 7/7 环 + l6rxsel=2 + 16384 refill` 组合为单因** |
| 58C（`boot58c-retry1`，同 KC `34c5fb9c...`；单变量 `wmiinit-ext=14`） | —（未到 Level 7） | — | Level 6 扫描期间 `+733..+801 ms` 异常标记（stage 613） | 0 | 相对 Boot 58B 仅追加 `piano-wifi-wmiinit-ext=14`；`WMI_INIT` 线值实机生效（`W43 0xc4180600 W56 50 W68 0x607b (ext 0xe)`）且获固件接受，`RBM=6`、`hwcc=0`、`7/7` 环、`2/2` Kiwi `0x0c`、`refill tail = 8222` 正常；被动扫描 ch 1（8 beacon）与 ch 11（1 beacon，6 BSS / 9 管理帧）后切 ch 6（2437 MHz，+733 ms）仍于 `+801 ms` 触发逐字相同的 `0x1c01bfc:0x1cbbedc, line#845`（`q6 err params 01c01bfc 0000034d 00000000`、零 SMMU 故障、`mac/err/status/REO = 0/0/0`）→ **排除 `WMI_INIT` `W43/W56=50/W68` 缺失为单因；本轮全部 Level 6 开关均已实机排除，须转回纯离线深度逆向** |

前四次（51、51b、51c、52）启动响应均为状态 0、耗时 37 ms（53-retry1 为状态 0、耗时 36 ms）。`DBG2/3` 从 `cafecace/cafecace` 变为 `014fbff9/000004d8`，认证帧构造和提交数均为 0。51/51b/51c 的 +2 与 +7 ms WMI 累计事件数保持在 89、78、92。

**Boot 53-retry1 实机 RDDM 关键突破**：在 `PianoWifi.cpp::level7` 检测到预认证 BHI 异常后（`piano-wifi-rddm=1`），驱动在拆链前调用 `dumpL6FailureState()` 并在拆链后触发 `forceRddmAndReport("level 7 pre-TX assertion")`，首次于 Level 7 抓到完整 `Q6-SFR.bin`、`Q6-SRAM.bin` 与 SMMU 寄存器快照：
- **与历史 Level 6 扫描崩溃逐字一致**：`Q6-SFR.bin` 文本为 `"cmnos_thread_patch.c:1240:0x400Asserted in:0x1c01bfc:0x1cbbedc, line#845"`，`q6 err params` 为 `01c01bfc 0000034d 00000000`（`0x34d = 845`），`q6 regs[0..3]` 为 `01575ce8 01575cf0 0121dc58 0121dbb0`。这些字段与历史上 **Boot 44、Boot 45、Boot 48 在纯 Level 6 扫描阶段（尚未进入 Level 7、`PEER_CREATE`、`REO_QUEUE` 或 `VDEV_START`）发生的断言完全一致**。
- **排除 SMMU 页错误**：拆链前 SMMU 全局错误寄存器 `sGFSR = 00000000`，`bank 69 fsr = 00000400`（仅 bit 10 AArch64 格式位，**零 SMMU 故障**）；DP 状态 `gen=807bff0d misc=0c000008 reoCc=(00113000 001d1310) wbmConv=0000013a idle=(misc=000000c3 hp=0000fffe tp=000001d0)`，refill 投放 8191 个缓冲区、固件尾指针 4640，`REO consumed 0/0/0/0`。
- **排除 Level 7 命令与认证帧首因**：Boot 51b 已排除 17 个 REO 队列与默认路由，Boot 51c 已排除 legacy PHY，Boot 52 已排除旧版 `EXT/EXT2`/`WMI_INIT` 链掩码 `0x7`/`8 B` HTT 版本请求与 `dpPoll` 停转，Boot 53 首次运行（扫描未命中目标并在 step 701 空闲等待 10,000 ms 未触发断言、正常删 VDEV）及 Boot 48c 共同说明**纯空闲驻留不会触发该断言**；一旦在活跃信道（如 2462 MHz）执行空口接收，Level 6 扫描即可能偶发、而 `VDEV_START` 驻留后 `+2..+12 ms` 内 100% 稳定触发同一条 Q6 ROM 断言（`0x01c01bfc`/`0x01cbbedc` 位于 `amss20.bin` 外的 Q6 ROM 区域，`0x014fbff9` 为 `amss20.bin` 内字符串 `"cmnos_thread_patch.c"`）。
- **结论收缩到 Level 5 / Level 6 初始化与 RX 路径配置**：`VDEV_START` 本身只是稳定复现器，真正首因位于 Level 5/6 与原厂的初始化/RX 路径差异中。同时证实 Boot 44–56 均携带 `kPreNoMonStatus`（`HAL 17` 监控状态环关闭，`rings announced 4 of 6`）。

**Boot 54、55、56 三次单变量实机排障结果（均使用同一归档 KC `75799dcf...`）**：
- **Boot 54（`piano-wifi-w53=1 piano-wifi-w54=7`）排除 `W53/W54`**：固件明确执行了 `W53=1`（`VDEV_START_RESP` `MAC ID raw` 由基线 `0` 变为 `1`，与原厂 `wma_vdev_start_resp_handler` 在 `use_pdev_id != 0` 时减一完全一致），但 `+5 ms` 仍触发逐字相同的 `0x1c01bfc:0x1cbbedc, line#845`（零 SMMU 故障、`refill tail 4640`）。
- **Boot 55（`piano-wifi-l6rxsel=2`，Kiwi 112 B `HTT 0x0c`）产生两条核心新线索**：在 `VDEV_CREATE` 之前发出两条 112 B `0x0c` 后，（1）**`refill tail` 从此前 Boot 50–54/56 恒定的 `4640` 瞬间跳至 `8191`**（8191 个缓冲区 100% 被固件取空，且主机侧 `REO/EXC/REL = 0/0/0`、`mac heads = 0/0`）；（2）**无需 `VDEV_START`，被动扫描阶段就在 `+728..+801 ms` 触发同一条 `0x1c01bfc:0x1cbbedc, line#845`**（同样零 SMMU 故障、`REO/EXC/REL = 0/0/0`）。这既排除了“单纯缺少 `HTT 0x0c` 即为根因”，也首次在受控单变量下把该断言提前稳定复现到了纯 Level 6，并直接指向 **RX 缓冲区/环消费与归还（或 `HTT 0x0c` 激活后的 RXDMA/监控环行为）**。
- **Boot 56（`piano-wifi-l6pre=1983` = `0x7bf`，开启 `kPreRbmSw1` / `RBM = 6`）排除单纯 `RBM = 4` vs `6`**：在 `posted RBM 6` 下 `refill tail` 仍为 `4640`，扫描正常完成，`VDEV_START` 后 `+12 ms` 仍触发逐字相同的 `0x1c01bfc:0x1cbbedc, line#845`（零 SMMU 故障、`REO/EXC/REL = 0/0/0`）。

<a id="boot-55-后系统离线逆向结论q6-wal_rx-rxdma-reo-ce"></a>
### Boot 55 后系统离线逆向结论（Q6 `wal_rx` / RXDMA / REO / CE）

本轮对原厂 `amss20.bin`、`WCNSS_qcom_cfg.ini`、`qca_cld3_kiwi_v2.ko` 与 `cnss2.ko` 与移植版（`WifiHw.h`、`WifiHtt.h`、`WifiDp.h`、`WifiLink.h`、`WifiWlfw.h`、`WifiSta.h`）完成逐层静态对照（纯离线，未触碰平板）：

1. **固件断言子系统定位（`amss20.bin`）**：
   - `Q6-SFR.bin` 指向的 `0x01c01bfc:0x01cbbedc, line#845`（`0x34d`）位于 Q6 ROM **`wal_rx` 接收环管理子系统**（紧邻 ROM 函数 `0x01c01c0c` 前 16 字节）；RAM 补丁侧 `0x1850f30` / `0x18510dc` 经 `0x1850d64`（RX 环计数与满检查辅助函数）调用 `0x01c01c0c(pdev, 0, 1|2)` 与 `(pdev, 1, 4..6)`。
   - 无论 `l6rxsel=0`（Boot 50–54/56，`VDEV_START` 后 `+5..+12 ms`、`refill=4640`）还是 `l6rxsel=2`（Boot 55，纯 Level 6 扫描 `+728..+801 ms`、`refill=8191`），均命中同一处 `wal_rx` ROM 断言且零 SMMU 故障，指向 **RXDMA 环配置/容量/门槛与原厂的共用缺口**。
2. **已核实完全一致（排除为首因）的子系统**：
   - **CE 管道与服务映射**：`WifiHw.h::kCePipes`（9 条管道 0..8）与 `kCeServices`（15 条有效映射）与原厂 `target_ce_config_wlan_kiwi`（`.data+0x43f0`，24 字节步长）和 `target_service_to_ce_map_kiwi`（`.data+0x41ec`）逐比特一致。
   - **UMAC SRNG 基址与步长**：`WifiHw.h` 中 `TCL`、`WBM_IDLE_LINK`、`SW2WBM`、`WBM2SW`、`REO2SW*`、`REO_REINJECT`、`REO_CMD`、`REO_STATUS` 基址与步长与 `hw_srng_table_kiwi`（`.data+0x10df0`，28 项）一致。
   - **HTT `0x0b` 环号/类型/HP-TP 指针顺序与 `W3[25]`**：`htt_srng_setup` 跳转表（`.rodata+0x179388`）证实 `HAL 14`（`refill`: `id=5, type=2, mac=0, W3[25]=0`；`mac_buf`: `id=0, type=1, mac=1/2, W3[25]=1`）、`HAL 15`（`err_dst`: `id=7, type=0, mac=1/2, W3[25]=0`）、`HAL 17`（`monitor_status`: `id=1, type=1, mac=1/2, W3[25]=1`）；`dp_mon_htt_dest_srng_setup` 在 `full_mon_mode=0` 时跳过 `HAL 16/18`。
   - **HTT `0x0c`（Kiwi 112 B）字段核对**：`dp_rxdma_ring_sel_cfg_be` → `htt_h2t_rx_ring_cfg` 编码的 `W0..W11` 与 `WifiDp.h::httBuildRxSelectionKiwi`（`W0` 含 `offset_valid` + `drop_thresh_valid`、`W1=2048`、`W4=0x01000000`、`W5=0x00200000`、`W6=0x0d`、`W7=272`、`W8=144<<16`、`W9=0`、`W11=32`）逐字吻合。
   - **WMI `VDEV_START` 与 `PEER_REORDER_QUEUE_SETUP` 长度**：原厂 `send_vdev_start_cmd_tlv`（32 字 / `0x80` 字节 + `+0x84` 信道 TLV）与 `send_peer_rx_reorder_queue_setup_cmd_tlv`（9 字 / `0x24` 字节，标签 `0x225`）与 `WifiHw.h` 一致。
3. **按优先级排序的实质差异与根因候选（P0 直接崩溃嫌疑 / P1 功能与数据面缺口）**：

| 级别 | 差异项 | 原厂 `qca_cld3_kiwi_v2.ko` + `WCNSS_qcom_cfg.ini` | 移植版当前状态 | 因果与实机印证 |
| --- | --- | --- | --- | --- |
| **P0-1** | **RX Refill 环容量不足 2 倍** | INI `dp_rxdma_buf_ring=4096`、**`dp_rxdma_refill_ring=16384`**、**`dp_rx_sw_desc_num=16384`** | `WifiHw.h:768` `kRxRefillEntries = 8192`（最多投放 8191 个缓冲区），对应双 MAC 各 4096 | **Boot 55 直接实证**：单 MAC 已抽走 4640；下发双 MAC `HTT 0x0c` 后总需求 `4640 + 4096 = 8736 > 8191`，`+101 ms` 内即抽干 `refill`（`tail=8191`）并在扫描期触发 `wal_rx` ROM line#845 |
| **P0-2** | **HTT `0x0b` 缺少双 MAC 完整环集（缺 MAC 2 `HAL 15`、双 MAC `HAL 17` 均关闭且尺寸小 16 倍）** | `dp_soc_attach_target_wifi3` 对 **MAC 1 与 MAC 2** 全配：`HAL 14` (`4096`) + `HAL 15` (`err_dst`, **`1024`**，`cfg_parse +0x1dc=0x400`) + `HAL 17` (`monitor_status`, **`1024`**，`cfg_parse +0x1d4=0x400`，`cfg+0x313=2`)，共 7 条 RXDMA HTT 环 | `WifiHtt.h` 仅给 MAC 1 配 1 条 `HAL 15`（**缺 MAC 2 `err_dst`**）；Boot 44–56 因 `kPreNoMonStatus` 关闭双 MAC `HAL 17`（仅宣告 `4 of 6`）；且 `kRxMonStatusEntries = 64`（比原厂 1024 小 16 倍，甚至小于原厂 `low_threshold=128`） | `wal_rx` 环初始化/满检查按双 MAC 索引环表；缺 MAC 2 `err_dst` 与双 MAC `monitor_status` 环直接改变固件接收异常与状态写回路径 |
| **P0-3** | **HTT `0x0b` `W11`/`W12` 中断与低水位阈值全 0** | `wlan_srng_rxdma_buf_cfg` = `[0x200, 0x0, 0x200]`（`timer=512, batch=0, low=512`，`dp_rxdma_refill_lt_disable=0`）；`wlan_srng_rxdma_monitor_status_cfg` = `[0x200, 0x1, 0x80]`（`timer=512, batch=1, low=128`）；`wlan_srng_default_cfg` (`HAL 15`) = `[0x8, 0x1, 0x0]` | `WifiHtt.h` 对所有环均发 `W11 = 0`、`W12 = 0` | 影响固件对 `SW2RXDMA_BUF` 与 `MONITOR_STATUS` 的低水位补给触发与批处理 |
| **P0-4** | **默认路径缺少 `HTT 0x0c`（且 Boot 55 未同步补齐 P0-1..P0-3）** | `dp_soc_attach_target_wifi3` 在 `HTT 0x0b` 后、创建 VDEV 前无条件向双 MAC 下发 112 B `HTT 0x0c` | 默认 `l6rxsel=0` 完全不发 `0x0c`；Boot 55 仅单开 `l6rxsel=2`，在 `8192` refill 与缺失环下立刻耗尽 | 需与 P0-1..P0-3 组合对齐后方可正确评估 `HTT 0x0c` |
| **P1** | **REO / WBM / HWCC 寄存器缺口** | 非 IPA Kiwi 写 `hal_reo_set_err_dst_remap_kiwi`（`0xa38028/0x2c = 0`）与 `hal_reo_enable_pn_in_dest_kiwi`（`0xa3804c = 1`；`IX_0/1` 仅由 `dp_ipa_*` 经 `hal_reo_read_write_ctrl_ix` 写入，非 IPA 路径不写）；HWCC 经 `hal_cookie_conversion_reg_cfg_generic_be` 写 `REO_SW_COOKIE_CFG1=0x001d1310`、`WBM_SW_COOKIE_CFG1=0x00051310`、`WBM_SW_COOKIE_CFG2 |= 0x4b`、`WBM_SW_COOKIE_CONVERT_CFG |= 0x1ba` 与 `WBM+0x7c |= 0x20000` | 原先未写 `0xa38028/0x2c/0x4c`，HWCC 写 `0xa34090 |= 0x0b`、`0xa34094 |= 0x13a` 且未写 `0xa3407c |= 0x20000` | 已于 Stage B 离线逐比特补齐；`REO2SW1..4` 保持不变 |

<a id="stage-a-stage-b-离线补丁主机回放与-kc-构建2026-12-12"></a>
### Stage A + Stage B 离线补丁、主机回放与 KC 构建（2026-12-12）

本轮严格离线完成 Stage A + Stage B 驱动补丁、主机回放与本地持久内核集合构建（未触碰平板）：

1. **Stage A（P0 RXDMA 7 环全量对齐 + 16384 Refill + 原厂 `W11/W12` 阈值 + 128 MiB DMA 窗口）**：
   - `WifiHw.h`：将 `kRxRefillEntries` 由 `8192` 升至 **`16384`**（16383 个 2 KiB 缓冲区）、`kRxMonStatusEntries` 由 `64` 升至 **`1024`**（每 MAC 1023 个 2 KiB 缓冲区），新增 `kHttSrngW11/W12` 原厂常量（`HAL 14`: `0x00400000 / 0x00000400`、`HAL 15`: `0x00010008 / 0x00000000`、`HAL 17`: `0x00400002 / 0x00000100`）及独立诊断关闭位 `kPreZeroSrngThresh = 1u << 11`（`0x800`，默认关闭即下发原厂阈值）；因 `httPlan` 占用从 `16.46 MiB` 增至 `36.41 MiB`（`38,176,768 B`），将 `kDmaWindowBytesL5` 由 `96 MiB` 升至 **`128 MiB`**（64 × 2 MiB SMMU 块，完全落于 `0x98000000` 单页 L2 表内，`PianoWifi.cpp::dmaWindow()` 支持 `128 → 96 → 64 MiB` 回退）。
   - `WifiHtt.h` / `WifiLink.h`：将 `kHttRings` 由 6 扩至 **7**，严格按原厂 `dp_soc_attach_target_wifi3` 顺序规划并宣告：`refill0`（`HTT 5, radio 0`）→ MAC 1（`mac_buf HTT 0`、`err_dst HTT 7`、`mon_status HTT 1`）→ MAC 2（`mac_buf HTT 0`、`err_dst HTT 7`、`mon_status HTT 1`）；补齐 MAC 2 `HAL 15` 错误环的轮询消费（`httTurn()` 同时排空 `kHttErrDst0/1`，`RingSnap` 记录 `errHead`/`errHead1`）；`httBuildSrngSetup(..., withThresholds)` 默认写入 `W11/W12`，支持 `kPreZeroSrngThresh` 单变量回退置零。
   - `PianoWifi.cpp`：由于 `HttRx` + `Dp` 扩容后静态 `__DATA` 达 `0x89490` 超过桌面 KC 单 kext 最大空隙（`0x7d964`），按既有 `allocateLists()` 模式在 `level >= 6` 启动时改为 `IOMallocZero` 堆分配 `gHttPtr` / `gDpPtr`，彻底解除 KC `__DATA` 空间瓶颈。
2. **Stage B（Kiwi REO & HWCC 逐比特寄存器补齐）**：
   - 二次反汇编 `qca_cld3_kiwi_v2.ko` 核实：`hal_reo_read_write_ctrl_ix`（`IX_0/1`）仅在 `dp_ipa_*` 路径调用，非 IPA Kiwi 不写 `IX_0/1`；`hal_cookie_conversion_reg_cfg_generic_be` 在 `dp_soc_init_be` 传入 `w8=0x35d109a3` 时对五个寄存器逐比特写入 `REO_SW_COOKIE_CFG1=0x001d1310`、`WBM_SW_COOKIE_CFG1=0x00051310`、`WBM_SW_COOKIE_CFG2 |= 0x4b`、`WBM_SW_COOKIE_CONVERT_CFG |= 0x1ba`、`WBM+0x7c |= 0x20000`。
   - `WifiDp.h`：`kDpBlockReoSetup` 补写 `kDpReoErrDstRemap0 (0xa38028) = 0`、`kDpReoErrDstRemap1 (0xa3802c) = 0`、`kDpReoPnInDest (0xa3804c) = 1`；`kDpBlockCc` 将 `kDpWbmCookieCfg2En` 修正为 `0x4b`、`kDpWbm2SwCcEnable` 修正为 `0xba`（`0x1ba` 含全局使能）、补写 `kDpWbmSwCookieCfg3 (0xa3407c) |= 0x20000` 并回读 `dp.wbmCookieCfg3` 至 `level 6: DP phase 2` 日志。
3. **离线主机回放与 KC 验证结果**：
   - `tests/wmi_host.cpp`、`tests/dp_host.cpp`、`tests/bringup_host.cpp` 与 `tests/sta_host.cpp`（将测试 `Model::htt` 移至堆避免 ASan 栈溢出）已更新并覆盖：7/7 与 5/7（`kPreNoMonStatus`）环序/尺寸、双 MAC `err_dst` 排空、1024 项 `mon_status` 回收、原厂 `W11/W12` 与 `kPreZeroSrngThresh` 置零回放、`38,176,768 B` HTT 窗口预算、Stage B REO `0xa38028/0x2c/0x4c` 与 HWCC `0x001d1310/0x00051310/0x4b/0x1ba/0x20000` 逐比特校验。
   - **全部 14 组主机测试（`-O2 -Wall -Wextra -Werror`）+ WMI/STA/DP 三组 ASan/UBSan + `wifi-flow-audit.py`（227 函数 / 230 调用）全部通过**；本地持久内核集合构建通过（`78 entries and 321 private segments; all requested bundles present`，`PianoWifi` 与 `PianoWifiEthernet` 均已链接，`0 problem slots`），归档至 `../muyu-build/kiwi-rxdma-stageab-offline/`，`kernelcollection-persistent.bin` SHA-256：`1f497b2a60431cd419346a509d71a2c9799f6cf7a29f24dc8accacb32550570a`。

<a id="stage-c-受控实机验证boot-572026-12-12device-verified"></a>
### Stage C 受控实机验证（Boot 57，2026-12-12，`device-verified`）

使用归档持久 KC `../muyu-build/kiwi-rxdma-stageab-offline/kernelcollection-persistent.bin`（SHA-256 `1f497b2a60431cd419346a509d71a2c9799f6cf7a29f24dc8accacb32550570a`）打包 `../muyu-build/boot57/`（`esp.img` SHA-256 `8dac8acbee88bb66b1f8db1e7bfe4f40eb50ea738c3062360ac3fd7c721ecdd4`，`BOOT.BIN` SHA-256 `9da898c66c3ed2c6d5cca86812465dbaf699c4b4c96ce53fbb51ffec67e41248`），在 Boot 53 基线上将 `piano-wifi-l6pre` 改为 `447`（`0x1bf`：启用 7/7 RXDMA 环含 MAC 2 `HAL 15` 1024 与双 MAC `HAL 17` 1024、原厂 `W11/W12` 阈值、`RBM=4`）并追加 `piano-wifi-l6rxsel=2`（Kiwi 112 B `HTT 0x0c`），默认 `128 MiB` DMA 窗口与 Stage B REO/HWCC，仅备份校验并刷写 `macos_esp`，临时启动后安全回退 Android `_a` 并复核 `macos_esp` 哈希一致，提取 `boot57-xnu.log`（240,577 B）与 `boot57-wifi.log`（102,450 B）：

1. **Stage A + Stage B 全部改动实机无误跑通**：
   - 堆分配与 SMMU：`start: ... htt/dp state 1/1`；`iova: window 0x98000000 + 128 MiB -> 0x89c000000 in 64 blocks of 2 MiB (2 seg(s))`；`DP phase 1 planned (10579968 B; 73922560 of 117440512 used)`（剩余约 `43.5 MiB` 余量）。
   - Stage B 硬件回读：`DP phase 2 before WMI_INIT: blocks 13/13 programmed 1 hwcc 1 (reo0=0x113000 reo1=0x1d1310 wbm0=0x113000 wbm1=0x51310 wbm2=0x4b wbm3=0x201d4 conv=0x1ba)`，与原厂 `hal_cookie_conversion_reg_cfg_generic_be` 逐比特吻合。
   - 7 环与 `0x0c`：`rings announced 7 of 7; refill: 16383 buffer(s) given, the firmware's tail at 8222`；`HTT RX selection mode 2 (kiwi-112B), sent 2 of 2, DP RX layout 1 (pkt offset 272)`。
2. **实机证实并彻底解决 Boot 55 的 refill 抽干与 Level 6 扫描崩溃**：
   - Boot 55 在 `8192` refill + `l6rxsel=2` 下于 `+101 ms` 抽干至 `8191` 并在被动扫描崩溃；Boot 57 扩容至 `16384` 后，`refill tail` 精确稳定在 **`8222`**（恰比 `8191` 多 31 项，定量印证双 MAC 各 4096 环 + 内部预取耗尽旧上限），**Level 6 被动扫描完整通过**（12 个 BSS、16 条管理帧、`compare mode 4: 2412=8 2437=0 2462=8`、0 错误）并顺利交接至 Level 7。
3. **Level 7 `VDEV_START` 后仍命中逐字相同的 Q6 ROM 断言（精确排除范围再大幅收缩）**：
   - 目标 AP 命中（2462 MHz，WPA2-PSK），`PEER_CREATE` → `HTT peer map`（`peer 2, hw peer 58`）→ 17 个 REO 队列 → `VDEV_START` 耗时 37 ms 返回状态 0。
   - 启动后 `+0 ms` 收到 8 条非目标 `0x7001` 管理帧（`WMI 8 STA 8 AP 8`、`diag 0`、`DP 0`、`REO/EXC/REL = 0/0/0`）；`+2 ms` BHI 为 `cafecace/cafecace`；**`+6 ms` 变为 `014fbff9/000004d8`**（认证帧 0）。
   - 完整 RDDM 抓包：`Q6-SFR.bin` 仍为 `"cmnos_thread_patch.c:1240:0x400Asserted in:0x1c01bfc:0x1cbbedc, line#845"`（`q6 err params: 01c01bfc 0000034d 00000000`），`SMMU sGFSR 00000000`、`bank 69 fsr 00000400`（**零 SMMU 故障**），且退出时 `refill tail` 保持 `8222`、`radio buffer rings filled to 0 and 0`、`status buffers given back 0, error entries 0`、`REO/EXC/REL = 0/0/0`。
   - **Boot 57 实机排除了**：`8192` vs `16384` refill、缺 MAC 2 `HAL 15` 与双 MAC `HAL 17` 1024、`HTT 0x0b` 零阈值 vs 原厂 `W11/W12`、`l6rxsel=2`（Kiwi 112 B `0x0c`）、Stage B REO（`0xa38028/0x2c/0x4c`）与 HWCC（`0x4b/0x1ba/0xa3407c|=0x20000`）作为 Level 7 `VDEV_START` 后断言的单独根因。

<a id="boot-57-后深度离线逆向核查reo-qdesc-hwcc-wmi_init-pre-start-wmi2026-12-12host-verified"></a>
### Boot 57 后深度离线逆向核查（REO QDESC / HWCC / WMI_INIT / Pre-Start WMI，2026-12-12，`host-verified`）

本轮严格保持 **100% 纯离线**（未触碰平板、未修改驱动源码），对原厂 `qca_cld3_kiwi_v2.ko`、`cnss2.ko`、`WCNSS_qcom_cfg.ini` 与 `PianoWifi` 源码（`WifiHw.h`、`WifiWmi.h`、`WifiWlfw.h`、`WifiDp.h`、`WifiSta.h`、`WifiAssoc.h`）做逐函数反汇编对照，并结合 Boot 44/45/48（纯 Level 6 扫描同断言）与 Boot 51b（Level 7 关闭 Peer 路由与 17 队列同断言）两项结构性约束，严格区分 **A 类（Level 5/6 与活跃 RX 共享路径，可同时解释 Boot 44/45/48、51b 与 57）** 与 **B 类（Level 7 已实证硬件描述符或前置命令缺口，虽不能单独解释 Boot 44/45/48 或 51b，但正常入网路径必踩、须同期修复）**：

| 优先级 | 类别 | 差异项 | 原厂反汇编实证 | 移植版现状 | 影响与排障结论 |
| --- | --- | --- | --- | --- | --- |
| **P0-A** | A 类（Level 6/7 共享 RX/DP） | **HWCC 已开（`hwcc=1`）但 SPT 二级页表全 0 + 未测原厂组合 `RBM=6` + 7/7 环 + `l6rxsel=2`** | `dp_hw_cookie_conversion_init`（`0x3b917c`）写 CMEM PPT 后，每分配一条 RX/TX SW 描述符均向 SPT 页写入有效 VA；Kiwi RX Refill 固定使用 **`RBM=6`**（`WBM2SW1_BM_ID`） | Boot 53–57 均打开 `hwcc=1`（Boot 57 `reo1=0x1d1310 wbm2=0x4b conv=0x1ba`），但 `WifiDp.h:300-302,494-514` 分配的 128 页 `dp.sptVa` **全程全 0 从未填充**；且 Boot 57 运行在 `posted RBM=4`（Boot 56 测 `RBM=6` 时未开 7/7 环和 `0x0c`，原厂组合尚未同场验证） | 未实现 SPT 填充前打开 `hwcc=1` 会令硬件查表全部得到 `0`；且 `0x0c` 激活双 MAC 接收后需按原厂组合验证 `RBM=6`（与 `hwcc=0` 隔离） |
| **P0-B** | A 类（Level 6 `WMI_INIT`） | **`WMI_INIT` `W43`（`flag1`）、`W56`、`W68` 关键位缺失** | `wma_rx_service_ready_ext_event`（`0x399b00`）+ `init_cmd_send_tlv`（`0x13b3e4`）：`W43` 置位 `0x80000`（`PEER_MAP_UNMAP_V2`）、`0x100000`（`PEER_UNMAP_RESPONSE_SUPPORT`）、`0x4000000`、`0x80000000`；`W56 = 50`（`0x32`）；`W68` 另置位 bit `0/3/6/13/14` | `WifiWmi.h` `W43` 仅发 `0x40000600`、`W56 = 0`、`W68` 仅发 `(1<<1)|(1<<4)|(1<<5)` | 发生于 Level 6 `WMI_INIT`，同时覆盖扫描与关联；需在离线核清 `W43`/`W56`/`W68` 各位服务门控后以独立诊断开关补齐 |
| **P0-C** | B 类（已实证 HW 描述符 Bug #1） | **REO 队列扩展描述符 `type` 字段错误（`9` 应为 `10`）** | `hal_reo_qdesc_setup_be`（`0x3d3ebc..0x3d3edc`）：主描述符字 0 写 `0xddbeef84`（`owner=4, type=8`），但 `+0x80/+0x100/+0x180` 三个扩展描述符写 **`0xadbeefa4 / 0xbdbeefa4 / 0xcdbeefa4`**（`0xa4 = (10<<4)|4`，即 **`type = 10` = `0xA`**） | `WifiHw.h:1008` 定义 `kReoDescTypeQueueExt = 9`（写出错误魔数头 `0xef94`） | 实证硬件描述符错误；不解释 Boot 51b（0 队列），但 17 队列入网路径中必须修正 |
| **P0-D** | B 类（已实证 HW 描述符 Bug #2） | **Kiwi QoS REO 队列描述符步长少分配 3 倍（`0x200` vs 原厂 `0x600`）且 `ba_window=1` 编码不一致** | `hal_get_reo_qdesc_size_kiwi`（`0x3de430`）对任意 QoS TID（`tid != 16`）**无条件返回 `0x600`（1536 字节，对应 `hal_get_rx_max_ba_window_kiwi` `0x3de424` = 1024）**，仅 TID 16 返回 `0x80`；且 `hal_reo_qdesc_setup_be`（`0x3d3dfc..0x3d3e14`）在 `ba_window==1` 时写 `ba_window_size=0, retry=1 (0x103)`（`dp_peer_rx_tid_setup` `0x3d0194..0x3d0254` 对 TID 16 与 1..15 均传 `ba_window=1`，TID 0 按能力传 `1` 或 `1024`） | `WifiHw.h:1006` / `WifiSta.h:518-537` 以 **`0x200`（512 B）步长**紧排 16 个 QoS TID（总计 `8320 B`，应为 `16×1536+128 = 24,704 B`），且将 QoS `ba_window=1` 强改为 `2`（`retry=0`） | 实证 DMA 相邻 TID 越界重叠风险；必须扩至 `0x600` 步长并按原厂编码 `ba_window=1` |
| **P1-A** | B 类（`VDEV_START` 前置 WMI） | **缺少 `wma_vdev_pre_start` 前置命令（`0x5021` NSS 链参数等）** | `wma_vdev_pre_start`（`0x384db4`）在 `VDEV_START` 前依次调用 `wma_vdev_nss_chain_params_send`（**WMI `0x5021`**，tag `0x2fb`，72 B）、`ucfg_coex_send_btc_chain_mode`、`wma_set_tx_rx_aggr_size` 及 `wma_set_tx_rx_aggr_size_per_ac` | `PianoWifi` 在 `step 704..708` 从未下发 `0x5021`、BTC 链模式或聚合尺寸命令 | 与 `VDEV_START` 切信道后的链/NSS 状态直接相关，宜作为可开关前置命令离线补齐并回放 |
| **P1-B** | A 类（Level 5 WLFW QMI） | **Kiwi v2（`0x1107`）`shadow_reg_v3_cfg`（TLV `0x17`）表项与原厂 Kiwi SRNG 表不对齐**（*更正：下文 2026-12-13 `amss20.bin` QMI IDL 解码证实 TLV `0x17` 本身即是 `shadow_reg_v3_cfg`，`v2` 为 TLV `0x14`*） | `cnss_wlfw_wlan_cfg_send_sync`（`0x29cb8`）对 PCI `0x1107` 通过 TLV `0x17` 发送 `shadow_reg_v3_cfg`（上限 38 项，由 `hal_construct_srng_shadow_regs` + `ce_prepare_shadow_register_v3_cfg_srng` 构造；Kiwi `hw_srng_table_kiwi` 中 `TCL_CMD`/`TCL_STATUS` `max_rings=0`，非 CE 项仅 27 项） | `WifiWlfw.h:449` 已使用 TLV `0x17`（`shadow_reg_v3_cfg`），但 `WifiWlfw.h:151-152` 多塞入 2 个 Kiwi 不存在的 TCL 寄存器（`0x00a46028`、`0x00a4604c`），导致后续 WBM 与 CE 影子槽位整体后移 +2 | CE0..CE4 当前可工作，属中优先级对齐项；移除这两项可恢复与原厂 `hw_srng_table_kiwi` 一致的槽位映射 |

**本轮同步核实无误（排除误判）的子系统**：
- **CE 9 管道与 15 服务映射**：`WifiHw.h::kCePipes` / `kCeServices` 与 `target_ce_config_wlan_kiwi` / `target_service_to_ce_map_kiwi` 逐项一致。
- **WBM Idle Link RBM 与 REO 配置**：`hal_get_idle_link_bm_id_kiwi`（`0x3e2798`）返回 `1`（与 `kDpRbmIdleDescDev0 = 1` 一致）；`hal_reo_config_kiwi`（`0x3e1bb0`）与 `hal_reo_set_err_dst_remap_kiwi`（`0x3de33c`）与 `WifiDp.h` 一致。
- **`WMI_VDEV_PARAM` `0x30` / `0x5b` 线值**：`target_if_vdev_mlme_id_2_wmi`（`0x9c8a0`，跳转表 `.rodata+0x17cfa0`）证实 `mlme_id 0x3d`（`TX_ENCAP_TYPE`）→ **`0x30`**、`mlme_id 0x3e`（`RX_DECAP_TYPE`）→ **`0x5b`**、`0x05`（`NSS`）→ **`0x22`**，与 `WifiHw.h:977` 一致。
- **`WMI_VDEV_CREATE` / `WMI_VDEV_START` / `WMI_PEER_REORDER_QUEUE_SETUP` 结构**：`send_vdev_create_cmd_tlv`（`0x12fa3c`，含 `vdev_create_add_mlo_params` 末尾空 `0x00120000`）、`send_vdev_start_cmd_tlv`（`0x130104`，184 B / `0x580080` / `0x500018` / MLO 20 B）与 `send_peer_rx_reorder_queue_setup_cmd_tlv`（`0x13df58`，40 B / `0x225`）均与 `WifiWmi.h` / `WifiAssoc.h` 吻合。

<a id="boot-57-后-p0p1-离线补丁主机回放与持久-kc-构建2026-12-12host-verified"></a>
### Boot 57 后 P0/P1 离线补丁、主机回放与持久 KC 构建（2026-12-12，`host-verified`）

本轮保持 **100% 纯离线**（未重启或写入平板），落地上述 P0-C/D 硬件描述符修复、P0-A `hwcc=0` 安全默认值以及 P0-B / P1-A 受控诊断开关，并完成主机回放与本地持久内核集合归档：

1. **Kiwi REO QDESC 硬件描述符修复（P0-C + P0-D）**：
   - `WifiHw.h`：`kReoDescTypeQueueExt` 由 `9` 修正为 **`10`**（`0xA`，与 `hal_reo_qdesc_setup_be` 的 `0xadbeefa4 / 0xbdbeefa4 / 0xcdbeefa4` 逐字节一致）；`kReoQueueQosBytes` 由 `512`（`0x200`）扩至 Kiwi 原厂 **`0x600`（1536 字节）**，`kStaReoqBytes` 自动更新为 `16 × 1536 + 128 = 24,704 B`（`WifiBa.h` 静态断言与 `kReoPoolStep = 1536` 同步对齐，2 MiB 池可容纳约 80 次入网或 1365 个 BA 协议）。
   - `WifiAssoc.h::reoQueueInit`：取消 QoS TID `ba_window=1 → 2` 强改，按原厂 `hal_reo_qdesc_setup_be`（`0x3d3dfc..0x3d3e14`）对所有 TID 的 `ba_window==1` 统一写入 `ba_window_size=0` 与 `retry=1`（`0x103`），同时清零完整 `0x600` 字节并写入 3 个 `type=10` 扩展头。
2. **HWCC 安全默认值（P0-A）**：
   - `PianoWifi.cpp`：`piano-wifi-hwcc` 默认值由 `1` 改为 **`0`**（在 `dp.sptVa` 128 页实现有效 VA 填充前避免硬件查表读到全 0，同时保留 `piano-wifi-hwcc=1` 供 A/B 对照）；Stage B REO 寄存器（`0xa38028/0x2c/0x4c`）不受影响。
3. **`WMI_INIT` 扩展标志与 `VDEV_START` 前 `0x5021` 受控开关（P0-B + P1-A，默认关闭不改变基线）**：
   - `WifiHw.h` / `WifiWmi.h` / `WifiLink.h` / `PianoWifi.cpp`：新增 `piano-wifi-wmiinit-ext`（默认 `0`）位掩码：`bit 0` 置 `W43 |= 0x180000`（`peer_map_unmap_v2 | peer_unmap_resp`）、`bit 1` 置 `W43 |= 0x84180000`（Kiwi 全量额外 `flag1` 位）、`bit 2` 设 `W56 = 50`（`0x32`，对应 `wma_rx_service_ready_ext_event` 无条件写 `cfg+0x105=50`）、`bit 3` 置 `W68 |= 0x6049`（Kiwi 额外 `host_service_flags` 位）；`logWmiInitWire` 同步打印 `W43/W53/W54/W56/W68` 与 `ext`。
   - `WifiHw.h` / `WifiAssoc.h` / `WifiSta.h` / `PianoWifi.cpp`：新增 `kWmiCmdVdevNssChainParams = 0x05021`、`kWmiTagVdevNssChainParamsCmd = 0x2fb`（18 字 / 72 B 载荷，总长 80 B）、`assocBuildVdevNssChainParams`（逐字对齐 `sme_populate_nss_chain_params` → `send_vdev_nss_chain_params_cmd_tlv` 的 2G/5G NSS 与链数布局）及 `kStaFlagNssChainParams = 1u << 11`（`piano-wifi-l7` bit 11，默认关闭；开启时在 17 个 `PEER_REORDER_QUEUE_SETUP` 之后、`WMI_VDEV_START` 之前发送 `0x5021`）。
4. **离线验证与归档（100% 通过）**：
   - 新增并更新主机回放：`tests/sta_host.cpp`（`testReorderQueues`、`testNssChainParams`）、`tests/ba_host.cpp`、`tests/wmi_host.cpp`（`initExt` 逐位与整链回放）、`tests/dp_host.cpp`（`hwcc=0` 保持 HWCC 寄存器未写且保留 Stage B REO）。
   - 全部 **14 组主机测试**（`-std=c++20 -O2 -Wall -Wextra -Werror`）、**4 组 ASan/UBSan**（`wmi_host` / `sta_host` / `dp_host` / `ba_host`，`UBSAN_OPTIONS=halt_on_error=1`）及 `python3 tools/wifi/firmware/wifi-flow-audit.py` 全部通过。
   - 本地持久内核集合构建成功并归档至 `../muyu-build/kiwi-p0-reodsc-wmi-offline/`：`78 entries and 321 private segments; all requested bundles present`、`PianoWifi`（808 指针）与 `PianoWifiEthernet`（1675 指针、`0 problem slots`）链接通过，`kernelcollection-persistent.bin` SHA-256 为 **`34c5fb9c4b0bc787da52005665467103d81d503da0baca4e96cff193fcc42743`**。

<a id="boot-58a-受控单变量实机验证hwcc0-p0p1-kc2026-12-12device-verified"></a>
### Boot 58A 受控单变量实机验证（`hwcc=0` + P0/P1 KC，2026-12-12，`device-verified`）

使用归档持久 KC `../muyu-build/kiwi-p0-reodsc-wmi-offline/kernelcollection-persistent.bin`（SHA-256 `34c5fb9c4b0bc787da52005665467103d81d503da0baca4e96cff193fcc42743`）打包 `../muyu-build/boot58a/`（`esp.img` SHA-256 `2eb2d112136dbff358fcc817d3771ce2a1df41bc79266a6aea69e627efaac18f`，`BOOT.BIN` SHA-256 `261550e613ddb111a847455a114047b7e454ad24ce3f5624455648f03beb890d`），启动参数与 Boot 57 **逐字完全一致**（`piano-wifi-l6pre=447 piano-wifi-l6rxsel=2`），唯一变量为新 KC（`hwcc=0` 安全默认 + Kiwi REO QDESC 修复）。刷前核验 `macos_esp` 与 `../muyu-build/boot57/esp.img` 一致，仅刷 `macos_esp` 并临时启动，安全回退 Android `_a` 并复核 `macos_esp` 哈希一致，提取 `boot58a-xnu.log`（236,474 B）与 `boot58a-wifi.log`（93,928 B）：

1. **新 KC `hwcc=0` 与全部基线配置按预期生效**：
   - `DP phase 1 planned (10579968 B; 73922560 of 117440512 used); shadow 36 cmem valid 1 (0x113000, 20480 B) hwcc 0; blocks 0-10`。
   - `DP phase 2 before WMI_INIT: blocks 13/13 programmed 1 hwcc 0 (reo0=0 reo1=0x111700 wbm0=0 wbm1=0 wbm2=0x40 wbm3=0x1d4 conv=0)`（Stage B REO 配置完整保留，HWCC 寄存器完全绕过）。
   - `WMI_INIT resource W43 0x40000600 W53 0 W54 0 W56 0 W68 0x32 (ext 0) TX/RX masks 0x3/0x3`；`rings announced 7 of 7`；`HTT RX selection mode 2 (kiwi-112B), sent 2 of 2`；`refill: 16383 buffer(s) given, the firmware's tail at 8222`。
2. **在 Level 6 被动扫描阶段（stage 613）提前命中逐字相同的 Q6 ROM 断言**：
   - 被动扫描依次驻留 `5180`（`+2 ms`）→ `2412`（`+80 ms`，收 8 条信标 / 5 BSS）→ `2462`（`+375 ms`，收 8 条信标 / 7 BSS，合计 16 管理帧 / 12 BSS）→ `2437`（`+730 ms`）；`ring snap 6`（`+700 ms`）BHI `dbg2/3` 仍为 `cafecace/cafecace`，**`ring snap 7`（`+800 ms`）即跳变为 `014fbff9/000004d8`**。
   - 完整 RDDM 抓包：`Q6-SFR.bin` 仍为 `"cmnos_thread_patch.c:1240:0x400Asserted in:0x1c01bfc:0x1cbbedc, line#845"`（`q6 err params: 01c01bfc 0000034d 00000000`），`SMMU sGFSR 00000000`、`bank 69 fsr 00000400`（**零 SMMU 故障**），`refill tail` 维持 `8222`（未耗尽），`mac heads 0/0, err heads 0/0, status tails 0/0, REO/EXC/REL = 0/0/0`。
3. **Boot 58A 的决定性排除结论**：
   - **明确排除 `hwcc=1`（未填充 `dp.sptVa`）为 `0x1c01bfc:0x1cbbedc, line#845` 的单独根因**：关闭 HWCC 后依然命中同一条 `wal_rx` ROM 断言。
   - **再次实证根因位于 Level 5/6 共享初始化/RX 路径，而非 Level 7 专属命令**：本次尚未进入 Level 7、`PEER_CREATE`、REO QDESC、`VDEV_START` 或 `WMI 0x5021`，即在纯被动扫描活跃接收期复现同一断言（与 Boot 44/45/48/55 一致，但本次 `refill tail = 8222` 未抽干）。REO QDESC 修复（`type=10 / 0x600 / retry=1`）仍作为已确认的 Level 7 数据面硬件修复保留在 KC 中，待通过 Level 6 后接受验证。
   - **下一步首选单变量实验**：保持当前 KC（`34c5fb9c...`）不变，优先验证尚未测试的 A 类 Level 5/6 共享差异——**Boot 58B（`piano-wifi-l6pre=959`，首次同场验证原厂 `RBM=6 + 7/7 环 + l6rxsel=2 + 16384 refill`）** 与 **Boot 58C（`piano-wifi-wmiinit-ext` 验证原厂 `WMI_INIT` `W43/W56=50/W68`）**。

<a id="boot-58b-受控单变量实机验证l6pre959rbm6-77-环-l6rxsel2-hwcc02026-12-12device-verified"></a>
### Boot 58B 受控单变量实机验证（`l6pre=959`：`RBM=6 + 7/7 环 + l6rxsel=2 + hwcc=0`，2026-12-12，`device-verified`）

沿用同一归档持久 KC `34c5fb9c4b0bc787da52005665467103d81d503da0baca4e96cff193fcc42743` 打包 `../muyu-build/boot58b/`（`esp.img` SHA-256 `3a9273a112a3751b8b2f6eea8fbcbc2b291c67a94d1898c9eaa2125c1f8dbff4`，`BOOT.BIN` SHA-256 `b5059ca41cf96c22d4ac48516ad776f539b8bda62b203c6239a489b89320d1ec`），相对 Boot 58A **仅改唯一启动参数** `piano-wifi-l6pre=447 → 959`（`0x3bf`，启用 `kPreRbmSw1` 即 `RBM=6`）。刷前核验 `macos_esp` 与 `../muyu-build/boot58a/esp.img` 一致，仅刷 `macos_esp` 并临时启动，安全回退 Android `_a` 并复核 `macos_esp` 哈希一致，提取 `boot58b-xnu.log`（247,569 B）与 `boot58b-wifi.log`（93,457 B）：

1. **原厂 `RBM=6 + 7/7 环 + l6rxsel=2 + 16384 refill + hwcc=0` 组合按预期生效**：
   - `the receive rings: ... 16383 buffers of 2048 bytes ... 2 radio buffer rings of 4096, 2 error rings of 1024, 2 status rings of 1023 buffers, SRNG thresholds stock; the buffers return to software ring 1`；`piano-wifi-l6pre=0x3bf`。
   - `DP phase 2 before WMI_INIT: blocks 13/13 programmed 1 hwcc 0 (reo0=0 reo1=0x111700 wbm0=0 wbm1=0 wbm2=0x40 wbm3=0x1d4 conv=0)`；`rings announced 7 of 7`；`2/2` Kiwi 112 B `HTT 0x0c`；`refill tail = 8222`。
2. **仍在 Level 6 被动扫描切 ch 6 时命中逐字相同的 Q6 ROM 断言（`stage 613`）**：
   - 扫描 `5180`（`+2 ms`）→ `2412`（`+79 ms`，8 条信标）→ `2462`（`+374 ms`，5 条信标，合计 9 BSS / 13 管理帧）→ `2437`（`+727 ms`）；`ring snap 6`（`+700 ms`）为 `cafecace/cafecace`，**`ring snap 7`（`+800 ms`）跳变为 `014fbff9/000004d8`**。
   - 完整 RDDM：`Q6-SFR.bin` 仍为 `"cmnos_thread_patch.c:1240:0x400Asserted in:0x1c01bfc:0x1cbbedc, line#845"`（`q6 err params: 01c01bfc 0000034d 00000000`），`SMMU sGFSR 00000000`、`bank 69 fsr 00000400`（**零 SMMU 故障**），`refill tail = 8222`，`mac/err/status/REO = 0/0/0`。
3. **Boot 58B 排除结论**：
   - **明确排除原厂 `RBM=6 + 7/7 环 + l6rxsel=2 + 16384 refill` 组合（及 `hwcc=0`）为 `0x1c01bfc:0x1cbbedc, line#845` 的单独根因**。
   - **下一项低成本单变量实验**：沿用同一 KC `34c5fb9c...` 直接验证已内置的 **Boot 58C（`piano-wifi-wmiinit-ext=14`，同步启用原厂 `WMI_INIT` `W43=0x84180000`、`W56=50`、`W68|=0x6049`）**；若 58C 仍在 Level 6 命中同断言，则全部本轮假设均已实机排除，应立即转回纯离线深查 `amss20.bin`（`0x14cb064` / `0x14fbfc5` / `0x1850d64` 调用链）及剩余 Level 5/6 差异（`shadow_reg_v3_cfg`、`PDEV_SET_HW_MODE` / `PDEV_SET_PARAM`、QMI `host_cap`/`wlan_cfg` 等）。

<a id="boot-58c-受控单变量实机验证wmiinit-ext14原厂-w43w5650w682026-12-12device-verified"></a>
### Boot 58C 受控单变量实机验证（`wmiinit-ext=14`：原厂 `W43/W56=50/W68`，2026-12-12，`device-verified`）

沿用同一归档持久 KC `34c5fb9c4b0bc787da52005665467103d81d503da0baca4e96cff193fcc42743` 打包 `../muyu-build/boot58c/`（`esp.img` SHA-256 `fd879a62bb6116e357b57271a7cf93c09078c35b03ea750b1e380cda67b9e4f4`，`BOOT.BIN` SHA-256 `4d069e3a90af10dc2cada5f74f489c216df97bd477721d447c9b83746134b185`），相对 Boot 58B **仅追加唯一启动参数** `piano-wifi-wmiinit-ext=14`。刷前核验 `macos_esp` 与 `../muyu-build/boot58b/esp.img` 一致并刷写 `macos_esp`（首次临时启动未写新 NVRAM 日志，未重刷即重试一次 `fastboot boot` 成功），安全回退 Android `_a` 并复核 `macos_esp` 哈希一致，提取 `boot58c-retry1-xnu.log`（220,005 B）与 `boot58c-retry1-wifi.log`（92,969 B）：

1. **`WMI_INIT` 扩展字段实机生效并获固件接受**：
   - `Kiwi PDEV ID service 99 yes, WMI_INIT resource W43 0xc4180600 W53 0 W54 0 W56 50 W68 0x607b (ext 0xe) TX/RX masks 0x3/0x3`（`WMI_INIT tail +138: 0000607b ...`）；`WMI_READY` 正常返回（`status 0, 16 peer(s)`），`RBM=6`、`hwcc=0`、`7/7` 环、`2/2` Kiwi `0x0c`、`refill tail = 8222` 均正常。
2. **连续第三次在 Level 6 被动扫描切 ch 6（+733..+801 ms）触发逐字相同断言（`stage 613`）**：
   - 扫描 `5180`（`+2 ms`）→ `2412`（`+79 ms`，8 条信标）→ `2462`（`+375 ms`，1 条信标，合计 6 BSS / 9 管理帧）→ `2437`（`+733 ms`）；`ring snap 6`（`+701 ms`）为 `cafecace/cafecace`，**`ring snap 7`（`+801 ms`）跳变为 `014fbff9/000004d8`**。
   - 完整 RDDM：`Q6-SFR.bin` 仍为 `"cmnos_thread_patch.c:1240:0x400Asserted in:0x1c01bfc:0x1cbbedc, line#845"`（`q6 err params: 01c01bfc 0000034d 00000000`），`SMMU sGFSR 00000000`、`bank 69 fsr 00000400`（**零 SMMU 故障**），`refill tail = 8222`，`mac/err/status/REO = 0/0/0`。
3. **Boot 58A/58B/58C 联合总结与转向决策**：
   - **本轮 KC 内置的 3 项 Level 6 差异已全部实机排除**：`hwcc=0`（58A）、原厂 `RBM=6 + 7/7 环 + l6rxsel=2 + 16384 refill`（58B）、`WMI_INIT W43/W56=50/W68`（58C）。
   - **暂停继续真机试错，立即转回 100% 纯离线深度逆向**：优先聚焦（1）**反汇编/剖析 `amss20.bin` 中 `0x14cb064` / `0x14fbfc5` / `0x1850d64` / `0x1850f30` 与 `q6 hit#0..#3` 字段**，直接读懂 ROM line#845 究竟在断言什么条件；（2）**系统核对尚未覆盖的 Level 5/6 A 类差异**：`shadow_reg_v3_cfg`（38 项 vs `v2` 36 项）、`WMI_PDEV_SET_HW_MODE` / `WMI_PDEV_SET_PARAM`（当前日志为 `hardware mode not sent, 0 of 6 parameter(s)`）、`HTT 0x0b` 各环寄存器/指针/标志细节、QMI `host_cap`/`wlan_cfg` 及 PCIe/MSI/CE 配置。

<a id="boot-58c-后-100-纯离线深度逆向结论q6-rom-断言-level-56-差异核查2026-12-13host-verified"></a>
### Boot 58C 后 100% 纯离线深度逆向结论（Q6 ROM 断言 + Level 5/6 差异核查，2026-12-13，`host-verified`）

本轮严格保持 **100% 纯离线**（零 ADB/Fastboot、零构建/刷写、未改动任何驱动源码），综合复盘 `boot53-retry1` / `boot57` / `boot58a` / `boot58b` / `boot58c-retry1` 五次实机 RDDM 日志，使用 Hexagon 反汇编（`llvm-mc --triple=hexagon`）与 ARM64 反汇编（`llvm-objdump`）深度核查 `amss20.bin`、`qca_cld3_kiwi_v2.ko`、`cnss2.ko`、`WCNSS_qcom_cfg.ini` 与 `PianoWifi` 源码，得到以下分级证据与排序候选。

<a id="1-五次实机矩阵与关键不变量host-verified"></a>
#### 1. 五次实机矩阵与关键不变量（`host-verified`）

| 实机日志 | `hwcc`（`conv` / `wbm3`） | `RBM` / 环数 / `0x0c` | `refill` / `tail` | `WMI_INIT ext` | 崩溃阶段与窗口 | `Q6-SFR.bin` 与硬件状态 |
| --- | --- | --- | --- | --- | --- | --- |
| `boot53-retry1` | `1`（`0x13a`） | `4` / 4/6 / 无 | `8191` / `4640` | `0` | 扫描过 → `VDEV +12 ms` | `0x1c01bfc:0x1cbbedc, line#845`，零 SMMU 故障 |
| `boot57` | `1`（`0x1ba` / `0x201d4`） | `4` / 7/7 / mode 2 | `16383` / `8222` | `0` | 扫描过 → `VDEV +6 ms` | 同断言，零 SMMU 故障，`REO/EXC/REL=0/0/0` |
| `boot58a` | **`0`（`0` / `0x1d4`）** | `4` / 7/7 / mode 2 | `16383` / `8222` | `0` | **扫描切 ch 6（`+730..+800 ms`, stage 613）** | 同断言，零 SMMU 故障，`REO/EXC/REL=0/0/0` |
| `boot58b` | `0`（`0` / `0x1d4`） | **`6`** / 7/7 / mode 2 | `16383` / `8222` | `0` | 扫描切 ch 6（`+727..+800 ms`, stage 613） | 同断言，零 SMMU 故障，`REO/EXC/REL=0/0/0` |
| `boot58c-retry1` | `0`（`0` / `0x1d4`） | `6` / 7/7 / mode 2 | `16383` / `8222` | **`0xe`**（`W43/W56=50/W68`） | 扫描切 ch 6（`+733..+801 ms`, stage 613） | 同断言，零 SMMU 故障，`REO/EXC/REL=0/0/0` |

- **关键硬件不变量**：五次崩溃均零 SMMU 故障、零 PCIe AER 错误、MSI sink 正常写入；`WBM_IDLE_LINK` 处于工作状态（`misc=0x000000c3 hp=0x0000fffe tp=0x000001d0`，WBM 已消费 232 条空闲链描述符）。
- **指针观测**。Boot 57、58A/B/C 的采样中，refill tail 到达 8222 后未观测到推进。Boot 53 为 4640。8222 恰好等于 `4095 × 2 + 32`，但各 MAC 实际分配和预取数量未知。仅凭该等式无法确认两组环都已工作。
- **崩溃窗口**。Boot 57 与 Boot 58A 的启动参数相同，KC 不同。除 HWCC 默认值外，后者还含 REO QDESC 等改动。触发时间从 `VDEV_START +6 ms` 提前到 Level 6 扫描，不能将差异单独归因于 HWCC。

<a id="2-amss20bin-离线反汇编q6-rom-断言上下文定位host-verified"></a>
#### 2. `amss20.bin` 离线反汇编：Q6 ROM 断言上下文定位（`host-verified`）

- **已证实事实（`amss20.bin` Hexagon 指令与常量实证）**：
  1. **通用断言封装层（`cmnos_thread_patch.c:1240`）**：`0x014fbff9` = `"cmnos_thread_patch.c"`，`0x014fbfc6` = `"Asserted in:0x%x:0x%x, line#%d"`，`0x014cb064` 为 `ERR_FATAL` 常量结构（编码行号 `0x04d8` = `1240` 与文件名指针 `0x014fbff9`，正是 RDDM `q6 hit#1..#3` 直接引用的地址）。`0x01c01bfc` 是位于 Q6 ROM 地址段（`0x01c00000..0x01ffffff`，不在 `amss20.bin` 镜像内）的断言 PC；调用方 `0x01cbbedc = 0x01cbbdb0 + 0x12c`，其中 `0x01cbbdb0` 对应 CMNOS API 表 `0x0141d740[+0xa4]`（`cmnos_thread` 调度域）。
  2. **与 RX 环相关的邻近地址**：`0x01c01bfc` 紧邻 ROM `0x01c01c0c`（距仅 16 字节，RAM 中由 `0x018510b8` / `0x01851208` 调用）以及 ROM `0x01c01d20` / `0x01c01d2c`（由 `wal_rx_ring_setup` 定时器 `0x01851318`、消息 `0x3f` 处理函数 `0x0191a938` 与 RAM 补丁 `0x01853748` 调用）。
  3. **`wal_rx_ring` RAM 补丁中的邻近断言**：
     - `wal_rx_init`（`0x0191a640`）在 `rx_ctxt+0x2c8` 处按 `0x78` 步长初始化 7 个 `wal_rx_ring_t`（`ring[2]` 位于 `rx_ctxt+0x3b8`）。
     - `wal_rx_ring_setup`（`0x0189be7c`）将 `ring->dma_cb (+0x60)` 设为 RAM 补丁 `0x01853748`，清零 `field_6a`/`field_6c`，检查 `field_6e` 并投递线程消息 `0x3f`。
     - `wal_rx_refill_ring_setup`（`0x01936a94`）设置 `rx_ctxt+0x426`（即 `ring[2]->field_6e`）`|= (1 << refill_ring_id)`，并将 refill `dma_cb` 设为 ROM `0x01c4c5e4`。
     - RAM 补丁 `0x01853748`（`wal_rx_ring_dma_cb`）对 `ring_type != 2` 检查 `flags_3c & 4`（失败则断言 `line = 837 = 0x345`）；对 `ring_type == 2` 先检查 `field_6e`，非零则返回，随后在 `field_6c != 1` 时触发 `line = 846 = 0x34e` 的断言。
- **推断边界**。`amss20.bin` 不含 `0x01c00000..0x01ffffff` 的 ROM 指令。地址邻近和行号相差 1 提示可以先查 RX 环回调，无法确认 `0x01c01bfc` 的源文件或具体分支，也不能从机器码推定源码增加了几行。

<a id="3-level-56-原厂二进制逐项核查结果host-verified"></a>
#### 3. Level 5/6 原厂二进制逐项核查结果（`host-verified`）

- **修正此前文档对 `shadow_reg_v3` TLV 编号的误判，并发现真实 SRNG 表越位 Bug**：
  - 解码 `amss20.bin` 内 `wlfw_wlan_cfg_req_msg_v01`（`0x0023`）QMI IDL（`0x1a3989c`、`0x1a4a140`、`p_types[0x15]`）与 `cnss2.ko`（`0x29cb8..0x29da4`）证实：TLV `0x13` = `shadow_reg`（v1，+0x238，上限 24）、TLV `0x14` = `shadow_reg_v2`（+0x2a0，上限 36）、TLV `0x15` = `rfa_test_cfg`、TLV `0x16` = `msi_cfg`、**TLV `0x17` = `shadow_reg_v3`**（+0x37c，`uint32_t[]`，IDL 上限 60、`cnss2.ko` 上限 38）。因此 `WifiWlfw.h:449` 发送 TLV `0x17` **本身就是 `v3`**。
  - **真实 Bug（`WifiWlfw.h:151-152`）**：反汇编 `hw_srng_table_kiwi`（`0x10df0`）、`hal_construct_srng_shadow_regs`（`0x3d55e8`）、`hal_set_one_shadow_config`（`0x3d543c`）与 `ce_prepare_shadow_register_v3_cfg_srng`（`0x3d9234`）证实，Kiwi 硬件中 `HAL_TCL_CMD`（`[6]`）与 `HAL_TCL_STATUS`（`[7]`）的 `max_rings = 0`，原厂仅构造 **27 项**非 CE 条目（`REO2SW×8`、`REO_EXC×1`、`SW2REO×1`、`REO_CMD×1`、`REO_STATUS×1`、`TCL_DATA×5`、`WBM_IDLE_LINK×1`、`WBM_SW_RELEASE×1`、`WBM2SW×8`）加 CE 条目（总计 `<= 38`）。而 `WifiWlfw.h:151-152` 多插入了 `kUnitTcl + kTclRingHp`（`0x00a46028`）与 `kUnitTcl + kTclStatusHp + 4`（`0x00a4604c`），导致所有 WBM 与 CE 影子寄存器槽位整体偏移 +2。
- **双 MAC 宣告与默认模式之间可能存在错配（`WifiWmi.h:497-505`、`WifiLink.h:654-671`）**：
  - `WMI_SERVICE_READY` 的默认模式为 `defMode = 0`。`WMI_SERVICE_READY_EXT` 提供 `hwModeRow[0] id=0 phyMap=0x1`（单 MAC），另有 `hwModeRow[1] id=5 phyMap=0x3`（2-MAC DBS）与 `hwModeRow[2] id=8 phyMap=0x3`（SBS）及 `bandToMac[0..1]`（`pdev=1` 2312..7125、`pdev=2` 4900..7125）。
  - 原厂虽同样在多模式 EXT 下的 `WMI_INIT` 中省略 `0x203`/`0x24b`（`preferred_hw_mode == 11`），但原厂模块包含运行时 **`WMI_PDEV_SET_HW_MODE`（`0x0401e`，`wma_send_pdev_set_hw_mode_cmd` `0x39eaa8`）** 与 **`WMI_PDEV_SET_DUAL_MAC_CONFIG`（`0x0401f`，`wma_send_pdev_set_dual_mac_config` `0x39ec88` / `send_pdev_set_dual_mac_config_cmd_tlv` `0x56c968`）** 发送路径。是否在此场景执行仍缺原厂命令日志。
  - `PianoWifi` 因 `caps.ext2Parsed == true` 同时使 `wmiInitIncludesMode` 返回 `false` 且 `wmiSkipLegacyPdevSetup` 返回 `true`，结果**既省略 `WMI_INIT` 模式 TLV，又跳过 `0x0401e`、`0x0401f`（日志 `WMI MAC config: advertised=1 submitted=0`）和 `WMI_PDEV_SET_PARAM`（`0 of 6`）**。主机宣告了共享 refill 和两组 MAC 环（共 7 条 `0x0b`），还发了两条 `0x0c`。`wmiParseServiceReadyExt` 按优先级选择的能力行与默认模式字段都不能证明运行时的活跃 MAC 数。
- **已验证一致（排除误判）的子系统**：`amss20.bin` 内 HTT `0x0b`（`0x0192b978..0x0192bd00`）与 `0x0c`（`0x0192c5b0..`）解析逻辑、`htt_srng_setup`（`0x4730..0x4d94`）、`dp_soc_attach_target_wifi3`（`0x16cb8..0x16f34`）、`dp_htt_setup_rxdma_err_dst_ring`（`0x3c456c`）、`hal_reo_setup_generic_be` / `hal_reo_config_kiwi` / `hal_cookie_conversion_reg_cfg_generic_be` / `hal_srng_dst/src_hw_init_kiwi` 均与 `WifiHtt.h` / `WifiDp.h` 逐字段对齐（另注：原厂 `WCNSS_qcom_cfg.ini` 开启 `dp_rx_fisa_enable=1`、`dp_rx_fst_in_cmem=1`、`dp_reo_dst_ring=6144`、`dp_reo_rings_map=0x3F`、`enable_sbs=1`、`mlo_support_link_num=2`、`gSetTxChainmask1x1=1`、`gSetRxChainmask1x1=1`）。

<a id="4-单变量候选p0-a-已完成实机对照"></a>
#### 4. 单变量候选（P0-a 已完成实机对照）

| 优先级 | 候选修复项 | 关键代码入口 | 验证目标与判据 |
| --- | --- | --- | --- |
| **P0** | P0-a 只向 `pdev=1` 宣告每 MAC 的环。P0-b 是有条件的 `0x401e` 独立诊断，未同时发送 `0x401f` | `WifiLink.h`、`WifiWmi.h`、`PianoWifi.cpp` | 在同一 KC 比较扫描及启动后的断言窗口，见下节 |
| **P1（高）** | **填充 `dp.sptVa`（128 页）并实测原厂组合 `hwcc=1 + 有效 SPT + RBM=6`**：按 `(ppt_idx << 9) \| entry_idx` 向 `dp.sptVa` 写入合法非零 64 位 SW 描述符 cookie/指针，再在 `hwcc=1` + `RBM=6`（`l6pre=959`）下复测（`boot57` vs `boot58a` 观察到崩溃窗口不同，而 `hwcc=1 + 有效 SPT + RBM=6` 尚未测过） | `WifiDp.h:300, 494-514`、`PianoWifi.cpp` | 验证原厂唯一运行的 `hwcc=1 + valid SPT + RBM=6` 组合是否恢复 `REO/WBM` 完成帧回流与 `refill tail` 推进 |
| **P2（中）** | **清理 `shadow_reg_v3`（TLV `0x17`）多余 TCL 槽位**：移除 `WifiWlfw.h:151-152` 中 Kiwi 不存在的 `kTclRingHp`（`0x00a46028`）与 `kTclStatusHp`（`0x00a4604c`），恢复与 `hw_srng_table_kiwi` 一致的 27 项非 CE + CE 影子表（总计 `<= 38`） | `WifiWlfw.h:144-165` | 消除 WBM/CE 影子索引 +2 偏移；核对 `WBM_IDLE_LINK` / `REO` / `WBM2SW` 影子写入是否恢复精确映射 |
| **P3（后续）** | **Level 6 稳定通过后的 Level 7 跟进项**：依次验证 KC `34c5fb9c...` 中已落地的 REO QDESC 修复（`type=10 / 0x600 / retry=1`）、`WMI 0x5021`（`kStaFlagNssChainParams`）与 `WMI_PDEV_SET_PARAM` | `WifiSta.h`、`WifiAssoc.h`、`WifiWmi.h` | 在无 Q6 ROM 断言前提下确认 `VDEV_START` 后首个认证帧收发 |

<a id="p0-a-单-mac-对照"></a>
## P0-a 单 MAC 对照

2026-12-13，以下为实机前的离线准备（`host-verified`）。检验在相同 WMI 初始化下，去掉 `pdev=2` 的 HTT 环与选择消息是否改变 Q6 断言窗口。两组均沿用 Boot 58C 的 `piano-wifi=7`、`l6pre=959`、`l6rxsel=2`、`wmiinit-ext=14`、默认 `hwcc=0`、RBM 6、扫描顺序和目标匹配。

| `piano-wifi-htt1mac` | 共享 refill | 每 MAC 的 `0x0b` | Kiwi 112 B `0x0c` | 含版本请求的 HTT 总数 |
| --- | --- | --- | --- | --- |
| `0` 或未指定 | `pdev=0` | `pdev=1,2` 各有 buf、err、status | 2 | 10 |
| `1` | `pdev=0` | 仅 `pdev=1` 的 buf、err、status | 1 | 6 |

- **实现**。`PianoWifi.cpp::level6` 只对值 1 启用诊断。保留 `httPlan` 和 `httFill` 的双 MAC 内存布局。`WifiLink.h` 用 `LinkOptions::httRadios()` 限制发送、等待完成与 Level 8 补发。按实际应发数打印分母。若另开 `kPreNoMonStatus`，两组分别发 5 或 3 条 SRNG。`srngSent` 是包含跳过槽位的索引，`HttRx::announced` 才是成功发送数。未宣告的环不参与 `httTurn` 的回收。
- **回放**。`testKiwiSingleMacHtt` 复用合成的 0/5/8 模式 EXT 与 EXT2，并保留两个 band-to-MAC 条目。修改前该测试捕获了多余的第二组消息。修改后两组均完成模拟扫描接管，WMI 命令编号序列和 376 B INIT 一致。把对照组的 `pdev=2` 消息过滤后，剩余 6 条 HTT 与单 MAC 组逐字节一致，含 DMA 地址。`testLevel6RxSelectionReplay` 覆盖 2 种 MAC 数 × 2 种状态环设置 × 4 种选择模式，并检查 CE 暂时无发送缓冲区时的重试。Level 8 补发随 KC 编译，未做实机验证。
- **离线结果**。原厂模块哈希、227 个函数和 230 项调用检查通过。14 组主机测试、WMI/STA/DP/BA 四组 ASan/UBSan 通过。持久 KC 有 78 个条目和 321 个私有段，所需组件齐全，PianoWifi 与 PianoWifiEthernet 均链接成功，虚表检查无问题槽位。
- **归档**。`../muyu-build/kiwi-p0a-offline.JpyEE3Rq/` 下的 KC SHA-256 为 `491c3586d9c5e3774889526d7bd9afa5f0fe9da3daaf1c56c43e390d26d0ccce`。`control-dual` 和 `test-single` 分别显式设置 0、1。`BOOT.BIN` 中除了打包时各自生成的 ADT `random-seed`（256 B），仅开关值相差一个字节（偏移 `0x6b64b9e`）。两组的启动加载镜像、数据种子和信任缓存与 Boot 58C 一致。FAT 回读、稀疏镜像展开哈希及 Boot 58C 归档校验通过，详见 `verify-pair.log` 与各目录 `SHA256SUMS`。

<a id="本次实机测试采用的判断与停止条件"></a>
### 本次实机测试采用的判断与停止条件

1. 先核对设备、槽位、备份并验证 `macos_esp`。以同一新 KC 的双 MAC 组为对照。每轮先检查启动标记、哈希、环数和选择数。如对照组未复现，先记录环境差异，不能据单次成功归因。
2. 比较切入 2437 MHz 前后 BHI、扫描帧、refill tail 的变化及 REO/EXC/REL。不要把 `4095 + 32` 当作单 MAC 的必达值。若同样命中 `line#845`，说明去掉第二组宣告仍不足以避免该断言。若只延后到启动阶段，记录时序变化，仍视为未解决。
3. 只有扫描稳定且命中原授权目标时，才观察 `VDEV_START`、目标帧及首个认证帧是否被传输层接受。BHI 出现 `014fbff9/000004d8` 或发生 SMMU 故障时立即停止关联并保存诊断。保留原槽位和 Android 启动分区，按备份恢复 `macos_esp` 并核验哈希。关联与联网另行验证。

<a id="boot-59ab-实机结果"></a>
## Boot 59A/B 实机结果

2026-12-13，`device-verified`。两轮均使用上节的同一持久 KC，临时启动一次即获得新日志。唯一实验参数为 `piano-wifi-htt1mac=0/1`。两组都记录了 `l6pre=0x3bf`、软件环 1（RBM 6）、`hwcc=0`、`W43/W53/W54/W56/W68=0xc4180600/0/0/50/0x607b`、省略 INIT 模式、`advertised=1 submitted=0`、HTT 3.129 与 272 B 偏移。

| 实机观测 | Boot 59A 双 MAC | Boot 59B 单 MAC |
| --- | --- | --- |
| HTT 消息 / SRNG / Kiwi RX 选择 | 10 / 7/7 / 2/2 | 6 / 4/4 / 1/1 |
| refill tail，12 个快照 | 8222（+100 至 +8000 ms） | 4127（+101 至 +8002 ms） |
| 2412 / 2462 / 2437 MHz 事件（ms） | +79 / +375 / +733 | +80 / +374 / +730 |
| 上述频率管理帧数，合计 BSS | 5 / 4 / 0，8 BSS | 8 / 8 / 0，11 BSS |
| 最后正常 / 首次异常 BHI（ms） | +701 / +801 | +700 / +800 |
| 终止阶段 | 613，未进入 Level 7 | 613，未进入 Level 7 |

**能确定的结论**。59B 日志第 1389 行明确记录单 MAC 标记。减少一组 MAC 的 HTT 消息后，初始消耗减少 4095 个条目，符合一个 4096 深度环预留一格的差值。两组所有采样的 MAC 头、错误头和状态尾均为 0/0，WBM idle 的 hp/tp 均为 `0xfffe/0x1d0`，SMMU 全局与 bank 69 均未报告故障。只去掉 `pdev=2` 的环和接收选择仍不足以避免本次故障。

**时间与转储**。两个窗口都包含信道 6 事件。100 ms 采样无法确定发生先后，无法据此认定信道切换触发崩溃。两次 BHI 都在主机强制请求 RDDM **之前**从 `cafecace/cafecace` 变为 `014fbff9/000004d8`。转储中的 Q6-SFR 文本均为 `cmnos_thread_patch.c:1240:0x400Asserted in:0x1c01bfc:0x1cbbedc, line#845`，参数均为 `01c01bfc 0000034d 00000000`。部分 SRAM 上下文字不同。没有验证固件实际 MAC 模式、ROM 断言条件、认证或联网。

**回退与复核**。测试前读取 1 GiB `macos_esp`，与 Boot 58C 归档逐字节核对。两轮只写 `macos_esp`，临时启动，没有刷写 Android 启动分区或切槽。设备在 59A、59B 和恢复后均返回 Android `_a` 且启动完成。每次分区读回 SHA-256 均与对应原始镜像一致，最终恢复到 `fd879a62bb6116e357b57271a7cf93c09078c35b03ea750b1e380cda67b9e4f4`。本机备份与校验记录在 `../muyu-build/boot59-p0a/`。运行 `python3 ../muyu-build/boot59-p0a/check_logs.py` 可复核记录和 `../muyu-private-dump/boot59{a,b}-wifi.log`。重点见 59A 第 1888–1937、1961–1994、2025–2045 行及 59B 第 1908–1959、1964–1993、2024–2044 行。

<a id="p0-b-运行时-dbs-核对"></a>
## P0-b 运行时 DBS 核对

2026-12-13，`host-verified`。本轮没有重启平板、切换 Wi-Fi 或写入设备。只读筛选了 Android 已有的内核日志，没有找到服务位 304 的取值。Boot 59A/B 的 WMI 日志也没有保留这一位。下列结论来自本机固定哈希的 `qca_cld3_kiwi_v2.ko` 和主机回放。现有证据不能证明 Boot 59 的运行时模式，也不能证明切换模式能消除 Q6 断言。

<a id="原厂命令和能力位"></a>
### 原厂命令和能力位

- **DBS 的命令值为 5**。本机 EXT 的 `hwModeRow[1]` 是 `id=5, phyMap=3, cfg=5`，两个对应的 MAC_PHY 行首字均为 5。原厂 `extract_mac_phy_cap_service_ready_ext_tlv` 从 TLV 的 +4 把该字复制到主机记录首字（`.text+0x13eb18..0x13eb20`）。记录基址为 `+0x28 + 0x3e0 = +0x408`，步长 256 B。`policy_mgr_update_hw_mode_list` 在 `0x15e604` 读取首字，`0x15e7ac..0x15e7d0` 将低 3 位写入能力表。`policy_mgr_get_matching_hw_mode_index` 用 `x5` 遍历，匹配后返回记录的低 3 位（`0x1533f4、0x15343c`）。本例 `5 & 7 = 5`。表的行号是 1。该分析仅覆盖本机 DBS 路径，不适用于 ID 8 的 SBS。
- **是否由主机切换取决于服务位 304**。`sme_start` 注册回调，`policy_mgr_register_sme_cb` 在 `0x178458..0x178464` 根据 `policy_mgr_is_hwmode_offload_enabled` 的返回值决定是否写入 `+0x1a8`。服务开启时跳过主机切换回调。内部服务号 `0x100` 在 `wmi_tlv_attach` 的 `+0x400` 槽映射为线值 `0x130 = 304`（`0x147d3c、0x147d44、0x147d60`）。该位位于 `SERVICE_AVAILABLE` 的扩展 uint32 数组第 2 个字的 bit 16。未收到该字时状态为未知。
- **两条命令相互独立**。匹配值通过策略管理器、SME、CSR、LIM 和 WMA 传到 `send_pdev_set_hw_mode_cmd_tlv`（`0x131708`）。`hdd_start_adapter` 在 `0x231988..0x231b28` 另行检查 DBS 能力、是否已提交和策略配置，再调用 `sme_soc_set_dual_mac_config`。未发现支持在 READY 后固定连发两条命令的依据。不能从固件公布的 scan/fw 两个配置字直接推断原厂发送值。

| 命令 | 固定 TLV（含头） | 应答 | 应答字段 |
| --- | --- | --- | --- |
| `0x401e` 硬件模式 | `0x203`，16 B | `0x4010`，`0x206`，20 B | TLV +8 状态，+12 已配置模式，+16 映射数，后接可变映射数组 |
| `0x401f` 双 MAC 策略 | `0x204`，16 B | `0x4012`，`0x209`，12 B | TLV +8 状态，成功后原厂更新 scan/fw 策略 |

`tools/wifi/firmware/wifi-flow-audit.py::check_kiwi_runtime_mode` 核对指令、重定位、服务映射和原厂 `cmd_attr_list`、`evt_attr_list`。两个模块合计 250 个函数、249 项调用检查通过。静态审计仅覆盖指定分支，不能推断某次启动是否经过该分支。

<a id="诊断范围与读法"></a>
### 诊断范围与读法

默认不改变 Boot 59A 的双 MAC 发送行为。每轮都记录 `HW mode offload 304 yes/no/unknown`。仅 `piano-wifi-kiwi-dbs=1` 请求在 READY 后、信道表及 HTT 环宣告前单独发送 `0x401e`。这个时点是诊断选择。保留 WMI_INIT、原有 EXT2 对旧 PDEV 设置的限制、HWCC、RBM、双 MAC 环及目标匹配，未增加 `0x401f`。旧路径的 `kWmiHwModeDbs=1` 保持原样。

1. 仅当 READY 成功、EXT/EXT2 完整、服务 304 明确为 `no`、选择的能力行和双 PDEV 拓扑匹配、启用硬件模式及接收环且 HTT 就绪时才发送。与单 MAC 开关互斥。若服务位为 `yes` 或 `unknown`，或提交前又收到能力通知，停止诊断。无需为这两种情况反复重启。
2. 检查 `Kiwi DBS sent`、`valid reply`、`status`、`configured` 和 `error`。只有按期收到有效的 `0x4010`、状态 0、模式 5 才继续。本次尚无 VDEV，保守要求 SoC pdev 0、映射数 0 且数组为空或缺省。错序或重复应答不改变已确认状态。错误 `-11` 表示模式条件或应答不匹配，`-3` 表示报文无效，`-8` 表示超时。不能把未发送、拒绝或无应答归为扫描失败。
3. 在确有必要的下一次实机启动中，若确认切换成功，再与 Boot 59A 比较 7/7 环、2/2 选择、refill、2437 MHz 事件、BHI 及 `VDEV_START` 后首帧。出现已知异常立即停止关联。若 304 为 `yes`，转向固件自主模式切换事件和接收路径，勿强发。仅为读取能力位无需单独重启。

`testKiwiRuntimeDbs` 用合成能力及响应覆盖 18 种情况，包括默认对照、成功、拒绝、异常响应、超时、单 MAC 冲突、卸载位开启或未知、CE 等待时能力通知重复。成功路径保持 376 B INIT、10 条 HTT 消息逐字节一致，WMI 命令编号序列只增加一次 `0x401e`。14 组普通测试及 WMI/STA/DP/BA 四组 ASan/UBSan 通过。

本机离线归档 `../muyu-build/kiwi-p0b-offline.0K9BLGML/`。持久 KC 的 SHA-256 为 `17e265897229e52131c000981b16de44dc10c248b9e5081d2f18f61d033851c7`，78 个条目和 321 个私有段，所需组件均在。只打包一份受条件限制的诊断镜像，沿用 Boot 59A 的参数并追加 `piano-wifi-kiwi-dbs=1`。`test-dbs/esp.img` SHA-256 为 `5e1f834d44e9ae60705573b8680987583c7b243459096a7fdb61d733cb8c8f45`。FAT 回读、稀疏镜像展开、加载镜像、数据种子和信任缓存均已校验。未写入设备。

<a id="boot-4459b-跨启动对照hwcc-混淆"></a>
## Boot 44–59B 跨启动对照：HWCC 混淆

2026-12-13，`host-verified`，只读私有日志，未重启平板。`python3 tools/wifi/boot/wifi-boot-matrix.py --check` 把每份 `bootNN*-wifi.log` 归约为 HWCC 状态、HTT 环数、refill 与固件尾指针、Level 6 扫描结果和首次异常 BHI 时刻，`--check` 只在有日志无法解析时返回非零，不对因果下结论（Boot 60 之后该结论已被修正）。

| 分组（refill 未抽干，Boot 49 起） | 运行数 | Level 6 扫描内断言 |
| --- | ---: | ---: |
| `hwcc=1`（Boot 49–54、56、57 及 51/53 的重试） | 17 | 0 |
| `hwcc=0`（Boot 58A、58B、58C、59A、59B） | 5 | 5 |

- **事实**。Boot 57 与 58A 的启动参数逐字相同，两份日志在 Level 5/6 的差异只有 HWCC 的 DP phase 日志（`hwcc 1`、`reo1=0x1d1310 wbm2=0x4b wbm3=0x201d4 conv=0x1ba` 对 `hwcc 0`、`reo1=0x111700 wbm2=0x40 wbm3=0x1d4 conv=0`）和新增的 `W56/W68` 打印。Boot 57 的扫描完成并收到 16 帧，`VDEV_START` 后 +6 ms 才断言。58A 起五次都在 +800 ms 内于 2437 MHz 事件附近断言，从未进入 Level 7。Boot 55 因 refill 抽干另有原因，Boot 44、45、48 是更早的 Level 6 代码，均不与上表混算。
- **含义（Boot 60 之后需修正，见后文“Boot 60 实机结果”）**。Boot 58A–59B 的所有变量（`RBM=6`、`wmiinit-ext=14`、单 MAC、环数）都建立在 `hwcc=0` 背景上，而这个背景本身让断言从 `VDEV_START` 后提前到扫描期。此前“排除某变量为单因”的结论仍然成立（该变量改变后同一断言仍在），但“断言早于 Level 7，与 Level 7 命令无关”不能由 58A–59B 推出。这几轮也没有检验 REO QDESC 修复、`0x5021` 和 SPT 之外的 Level 7 项，因为从未走到那里。
- **未知（Boot 60、61 之后仍成立）**。哪一个寄存器位对固件可见尚未确定。HWCC 块写 `0xa38050/54`（REO）、`0xa34040/44/90/94`、`0xa3407c |= 0x20000`（WBM），原厂 `hal_cookie_conversion_reg_cfg_generic_be`（`0x3e2a34`）逐一对应。固件是否读取这些寄存器、WBM 释放路径是否依赖它们，没有证据。Q6 ROM 不在 `amss20.bin` 内，无法直接读断言条件。
- **处置**。`piano-wifi-hwcc` 默认值回到 1（与原厂一致，也是唯一走到 Level 7 的背景）。`=0` 仍可作为对照。SPT 仍为全零，原厂在分配 RX 描述符时填写。此项单独评估，不与默认值同时改。
- **下一次实机的首选**。沿用 Boot 59A 参数，只在 `hwcc=1` 默认下运行。预期扫描完成，`VDEV_START` 后才断言。这时 REO QDESC 修复、`0x5021`（`piano-wifi-l7` 位 11）、单 MAC 和 `piano-wifi-kiwi-dbs=1` 才第一次在可到达 Level 7 的背景上比较。服务位 304 的读取也在这一轮完成。不要再用 `hwcc=0` 做 Level 6 单变量。

**一项观察，未定论**。`RX by frequency` 取的是 WMI 上报的频率（`WifiLink.h` 1328 行）。顺序 2412/2462/2437 的运行里，2437 从 Boot 49c 起的 21 份日志都是 0，而 Boot 49b 顺序为 2412/2437/2462，2437 得 8 帧、2462 为 0。第三次访问始终没有帧，与频率无关，且第三次访问在扫描开始后约 +730 ms。每个信道至多 8 帧，更像固件对同一 BSS 只报一次，而不是主机上限。尚未排除这是现场空口（49b 的环境未记录）。CE 管道 2 没有缺缓冲：Boot 59A 失败时它的目标环已投 62 项（`hp=0x58`、`tp=0x5c`，环 64 项），所以不是主机收包缓冲耗尽。再往下需要同一地点、同一时段的对照，不值得为此单独上机。

<a id="hwcc-的-spt-与转换描述符"></a>
## HWCC 的 SPT 与转换描述符

2026-12-13，`host-verified`，未上机。`hwcc=1` 时硬件按 cookie 查 PPT（CMEM）再查 SPT（主机内存），把结果写进环条目。此前移植版写了 PPT，SPT 全为 0，TX 完成环和接收释放环仍按未转换格式解析。下列原厂证据来自 `qca_cld3_kiwi_v2.ko`，`tools/wifi/firmware/wifi-flow-audit.py::check_kiwi_cookie_conversion` 逐条核对偏移。

| 对象 | 原厂行为 | 偏移 |
| --- | --- | --- |
| SPT 槽 | 每槽 8 字节，存描述符地址。cookie 为 `(页号 << 9) \| 槽号`，槽号到 512 回绕 | `dp_rx_desc_pool_init_be` 0x3be4f8、0x3be50c、0x3be524 |
| CMEM 字 | 第 i 个字写 SPT 页 i 的地址右移 12 位 | `dp_hw_cookie_conversion_init` 0x3b9238（移植版 `kDpBlockReoSetup` 已一致） |
| TX 完成环 | word2 位 30 置位：word0/1 是 64 位 SPT 值。否则由驱动自己按 cookie 查 | `dp_tx_comp_get_params_from_hal_desc_be` 0x3bfd40..0x3bfd48 |
| 接收释放环 | word2 位 16 置位：word0/1 是 64 位 SPT 值。否则同上 | `dp_rx_wbm_err_reap_desc_be` 0x3bea38、0x3bea64..0x3bea6c |
| REO 目的环 | word7 位 2:1（push 原因）非零时才读 word5/6 的转换值，为 0 时回落到 word1 的 cookie | `dp_rx_process_be` 0x3bc9ac..0x3bc9c0、0x3bcb20.. |

**移植版的做法**。SPT 第 i 槽写 `0x50495746 << 32 | i`（`kDpSptVaTag`），不放内核指针。64 位值只用来还原 cookie。线上 cookie 编码、RBM、环布局和 HWCC 寄存器值不变。`WifiDp.h` 新增三处解析：TX 完成环（置位时按 SPT 值取 cookie，不再比较地址）、接收释放环（置位时用 `claimRxCookie` 以该 cookie 对应的缓冲地址认领，`-1` 表示条目不带 RBM）、REO 目的环（只做核对计数，交付仍以 word1 的 cookie 为准）。无法识别的 SPT 值计入 `txBadCookie` 或 `relCcBadVa`，不重投、不释放。

**日志**。DP phase 1 行末尾加 `spt 65536`。Level 7 有 `level 7 CC ...` 一行，Level 8 有 `cookie conversion:` 一行，包含 REO 转换值 match/zero/mismatch、接收释放转换数（及坏值数）和 TX 转换数。下次实机若 `mismatch` 非零，说明硬件给出的值不是主机写的槽内容，需要重新核对 SPT 寻址。

**主机回放**（`tests/dp_host.cpp::testCookieConversion`）：SPT 内容与按 CMEM 页字模拟的硬件查表一致；REO 三种转换值（匹配、零、指向别的 cookie）都正常交付重投并分别计数，无 push 原因则不计；接收释放环的转换条目被认领并交付、坏 VA 不重投；TX 完成环的转换条目释放缓冲，坏 VA、超范围 cookie 和已释放缓冲的重复完成都不改变状态。

**未证实**。固件是否读取 SPT，断言是否因此改变，都没有证据。原厂 HWCC 寄存器值此前已逐位对齐，Boot 57 与 58A 的差别只在这些寄存器，仍未知哪一位对固件可见。这一项只让主机一侧与原厂一致，不预期单独修复断言。

<a id="boot-60-实机结果hwcc1-加-spt-仍在扫描期断言"></a>
## Boot 60 实机结果：hwcc=1 加 SPT 仍在扫描期断言

2026-12-13，`device-verified`。镜像 `../muyu-build/boot60-spt/image/`，`esp.img` SHA-256 `292a932e79636e8cf0db7fa22c39c5e7b928d1a44baa6d570bfc7a3b727b0b6c`，KC `98dd03be8e2c711f497d8a4a6859f68b1c2f013cdf9716d14c1ce10921f0de51`，启动参数与 Boot 59A 逐字相同（含 `htt1mac=0`、`l6pre=959`、`l6rxsel=2`、`wmiinit-ext=14`）。相对 59A 只有 KC 变化：`hwcc` 默认 1，SPT 已填充，CC 解析与新日志。刷写前设备 `macos_esp` 为 `fd879a62…`，启动一次即得新日志，随后刷回 Boot 58C，设备哈希复核一致，Android `_a` 启动完成。

| 观测 | Boot 60 |
| --- | --- |
| 配置确认 | `hwcc 1 spt 65536`，`reo1=0x1d1310 wbm2=0x4b wbm3=0x201d4 conv=0x1ba`，`W43 0xc4180600 W56 50 W68 0x607b`，7/7 环，2/2 选择，tail 8222 |
| 服务位 | `HW mode offload 304 yes`（首次读到），`173 yes`，`292 no` |
| 扫描 | 5180 +2、2412 +80、2462 +374、2437 +734 ms，12 帧 10 网络，`RX by frequency 2412=8 2437=0 2462=4` |
| 断言 | BHI 在 +700 ms 仍正常，+800 ms 变为 `014fbff9/000004d8`，阶段 613，未进入 Level 7 |
| 转储 | `Q6-SFR`：`0x1c01bfc:0x1cbbedc, line#845`，参数 `01c01bfc 0000034d 00000000`，sGFSR 0，bank 69 fsr `00000400` |
| `level 7 CC` | 未到达，没有计数 |

**结论（情形：Level 6 仍断言）**。
- **“扫描存活跟随 HWCC”不成立。** `hwcc=1` 的运行共 18 次，其中 Boot 60 一次在 Level 6 断言。工具原先的结论文字已改写为如实描述，旧文字在上一版文档中保留为错误记录。
- **之前比较的两组并不只差 HWCC。** Boot 57 与 58A 参数相同，只差 KC，所以 58A 说明 KC 里的某项改动让扫描断言。但 Boot 60 同样使用新 KC 与 `hwcc=1`，参数却是 58B/58C/59 的（`l6pre=959` 即 RBM 6，`wmiinit-ext=14`）。尚未在新 KC 上用 Boot 57 的参数（`l6pre=447`、无 `ext`、无 `htt1mac`）加 `hwcc=1` 运行，因此 RBM 6、`ext=14` 与 KC 其他改动都还没有被分开。
- **没有被新证据排除的候选**：新 KC 中除 HWCC 外的 Level 6 可见改动（REO QDESC 只影响 Level 7，未到达）；RBM 6 或 `wmiinit-ext=14` 与 `hwcc=1` 的组合；以及 Boot 57 的扫描存活本身带有偶然成分（Boot 45、48 也曾在 hwcc=1 下断言）。
- **新信息**：固件报告服务位 304 为 yes，即硬件模式由固件自己管理。按 P0-b 的规则不能发 `0x401e`，`piano-wifi-kiwi-dbs=1` 的诊断可以放弃。SPT 填充对该断言没有影响。

<a id="boot-61-实机结果新-kc-加-boot-57-参数"></a>
## Boot 61 实机结果：新 KC 加 Boot 57 参数

2026-12-13，`device-verified`。镜像 `../muyu-build/boot61-k57args/image/`，`esp.img` SHA-256 `cc11ad69e83c3f3afbb5f30551f0ce83dec00bf65d976c736b0b4925ce237433`，KC 与 Boot 60 相同（`98dd03be…`，`hwcc=1`，SPT 已填充）。启动参数逐字等于 Boot 57（`l6pre=447`，无 `wmiinit-ext`，无 `htt1mac`，无 `hwcc`）。测试后 `macos_esp` 刷回 Boot 58C，设备哈希 `fd879a62…` 复核一致，Android `_a` 启动完成。

| 观测 | Boot 61 |
| --- | --- |
| 配置 | `hwcc 1 spt 65536`，`l6pre=0x1bf`，缓冲归还给固件自己的管理器（RBM 4），`W43 0x40000600 W56 0 W68 0x32`，7/7 环，2/2 选择，tail 8222，服务位 304 yes |
| Level 6 扫描 | 完成：5180 +2、2412 +79、2462 +374、2437 +728 ms，+1070 ms 报告结束（原因 0），14 帧，`RX by frequency 2412=6 2437=0 2462=8` |
| Level 7 | 目标匹配，对端创建并映射，17 个 REO 队列，`VDEV_START` 37 ms 返回状态 0 |
| 断言 | `VDEV +2 ms` BHI 正常，`+7 ms` 变为 `014fbff9/000004d8`；认证未排队；阶段 718 |
| 转储 | `Q6-SFR`：`0x1c01bfc:0x1cbbedc, line#845`，参数 `01c01bfc 0000034d 00000000`，sGFSR 0，bank 69 fsr `00000400` |
| `level 7 CC` | 全程为 0：REO 转换值 0/0/0，接收释放转换 0（坏值 0），TX 转换 0；`REO/EXC/REL 0/0/0`，DP 条目 0，polls 782 |

**情形 A**：与 Boot 57 的结果一致。
- **新 KC 本身不破坏扫描。** Boot 60 的 Level 6 断言因此来自该次参数中的 RBM 6（`l6pre=959`）与 `wmiinit-ext=14`，或两者与 `hwcc=1` 的组合。
- **`hwcc=0` 同样让扫描断言，没有被推翻。** Boot 58A 与 57 参数相同，只在 `hwcc` 上不同，仍断言。对这套配置而言，扫描存活需要 `hwcc=1`、RBM 4、无 `ext=14` 这一组条件，其中哪一项单独必要尚未分开。
- **Level 7 的断言与 DP 无关。** 断言前后 REO、异常、释放三个环的条目都是 0，转换计数也为 0。SPT 与 CC 解析在真机上没有被触发，主机回放之外无证据。该断言仍是 `VDEV_START` 响应后 +2..+7 ms 内的同一条 Q6 ROM 断言，与 Boot 51–57 一致。
- REO QDESC 修复（`type=10 / 0x600 / retry=1`）已随这次运行到达固件，17 个队列设置后没有改变断言时刻。

<a id="boot-62-固件-wal_rx-环转储"></a>
## Boot 62 固件 wal_rx 环转储

2026-12-13，`device-verified`。镜像 `../muyu-build/boot62-q6rings/image/`，`esp.img` SHA-256 `29d348f1981d1557c239b553d27291987af8877831c6bfd273a07ae78d22a804`，KC `a36dfa3b5384673d5076415088676de370a4bb0bae709a01a565646c0fe1118a`（Boot 61 的 KC 加 RDDM 后的 Q6-SRAM 环转储，其余不变），参数与 Boot 57 逐字相同。一次临时启动得到日志，`macos_esp` 刷回 Boot 58C，设备哈希 `fd879a62…` 复核一致，Android `_a` 正常。原始转储行在私有目录 `boot62-q6rings.txt`（66 行）。

**固件布局证据**（`tools/wifi/firmware/wifi-q6-layout.py` 对 `amss20.bin` 逐条核对，含反例测试）：`wal_rx_ring_setup`（0x0189be7c）的环 = `rx_ctxt + 0x2c8 + 0x78 × i`，`[环+0]` = rx_ctxt，`[环+0x60]` = 0x01853748（回调），`[环+0x64]` = 环自身地址。`wal_rx_refill_ring_setup`（0x01936a94）的项 = `[[[0x015423b0]+0xfc]+4] + 0xc0 × id`，id 0..4。

**复现**：配置与 Boot 61 相同（`hwcc 1 spt 65536`，`l6pre=0x1bf`）。扫描完成，`VDEV +2 ms` BHI 正常，`+7 ms` 异常，`Q6-SFR` 仍是 `0x1c01bfc:0x1cbbedc, line#845`，参数 `01c01bfc 0000034d 00000000`。

**转储结果（事实，不含推断）**：按特征找到 10 个 wal_rx 环，分属两个 rx_ctxt：

| rx_ctxt | 环 idx | 环地址 | +0x10 起的基址/字 | 规模字(+0x18) | 备注 |
| --- | ---: | --- | --- | --- | --- |
| `0162d8a0` | 0,1,3 | `0162db68`、`0162dbe0`、`0162dcd0` | SRAM 内部地址 `0148xxxx` | `0x20` | +0x30 为 `0x400`、`0x01400350`、`0x80` |
| `0162d8a0` | 2 | `0162dc58` | 主机地址 `0x99840000`，头/尾指针 `0x9981fdc8` | `0x1000` | `+0x68..+0x6e`：`0x00090000`，计数 `0x1242`、`0x1242`、`0x1a77` |
| `0162d8a0` | 4 | `0162dd48` | 主机地址 `0x99850000` | `0x400` | 计数 `0x123a` |
| `0162efd8` | 0,1,3 | `0162f2a0`、`0162f318`、`0162f408` | 同上结构 | `0x20` | 同上 |
| `0162efd8` | 2 | `0162f390` | 主机地址 `0x99858000`，指针 `0x9981fde0` | `0x1000` | 计数 `0x1244`、`0x1243`、`0x1244` |
| `0162efd8` | 4 | `0162f480` | 主机地址 `0x99868000` | `0x400` | 计数 `0x1241` |

- 两个 rx_ctxt 各有 idx 0..4 五个环，idx 5、6 没有回调，即未建立。idx 2 的 `+0x6e` 都是 `0x0009`（refill id 0 和 3 的位）。
- refill 表基址 `015bbd78`。id 3 项：`+0x0 = 3`，基址 `0x99820000`（我们的共享 refill 环），头/尾指针 `0x9981fdc0/0x9981fdc4`，规模字 `0x8000`，`+0x58 = 0162dc58`、`+0x68 = 0162f390`，即两个 MAC 的 idx 2 环。id 0 项：基址 `0x9931f5c0`，指针在 SRAM（`0148d6f8`），`+0x58` 和 `+0x68` 均为 0，即没有挂接任何 rx 环。id 1、2、4 项全零。
- 栈指针 `01575ce8/01575cf0` 附近出现 `0121dbfc`、`0121c5b4`、`0000034d`，与 Boot 59 的 hit 窗口一致。

**未解释**：id 0 项描述的是哪个主机环（基址 `0x9931f5c0`，+0x10 处 `0148d6f8/0148d700` 是 SRAM 指针）、为什么两个 MAC 的挂接都是空，以及它与 line#845 的关系。这些是下一轮离线分析的输入，本轮没有推断。

<a id="影子表mon_status-修复与-q6-栈回溯boot-63-就绪"></a>
## 影子表、mon_status 修复与 Q6 栈回溯（Boot 63 就绪）

2026-12-13，`host-verified`，未上机（平板当前未连接 USB）。对照原厂 `qca_cld3_kiwi_v2.ko`、`cnss2.ko` 与 `amss20.bin` 完成数据面 HAL/CE/影子表与 Q6 断言上下文复核：

1. **已核对与原厂逐位一致项（无缺陷）**：
   - 7 个 HWCC 寄存器（`hal_cookie_conversion_reg_cfg_generic_be` @ `0x3e2a34`）、CMEM PPT 写入（`hal_cmem_write_kiwi` @ `0x3e24c8`）、REO 配置（`hal_reo_config_kiwi` / `hal_reo_set_err_dst_remap_kiwi` / `hal_reo_enable_pn_in_dest_kiwi`）、SRNG `RING_MISC`（`WBM_IDLE_LINK=0x43`，其余 SRC=`0x42`，DST=`0x40`）。
   - CE 目标管线配置 `kCePipes` 与 `target_ce_config_wlan_kiwi`（`.data+0x43f0`，9 项 × 24 B）完全一致；服务映射 `kCeServices` 与 `target_service_to_ce_map_kiwi`（`.data+0x41ec`，15 项有效 + 1 终止项）完全一致。
   - `wmiBuildVdevCreate` 尾部已带空 MLO `ARRAY_STRUCT` TLV（`0x00120000`），与 `vdev_create_add_mlo_params` 一致。
   - `httBuildRxSelectionKiwi` `W5 = 0x00200000`（`data_filter = 0x8001`）与 `wifi-flow-audit.py` 静态证明一致。
2. **确认并修复的两项驱动缺陷**：
   - **QMI 影子寄存器表错位（`WifiWlfw.h`）**：原厂 `hw_srng_table_kiwi`（`.data+0x10df0`，28 项 × 36 B）中 `TCL_CMD`（type 6，`0xa46028`）与 `TCL_STATUS`（type 7，`0xa46048`）的 `max_rings = 0`，故 `hal_construct_srng_shadow_regs`（`0x3d55e8`）仅生成 **34** 个影子寄存器（27 DP + 7 CE）。移植版旧代码多包含该两项（36 个），导致 `WBM_IDLE_LINK`（槽 17→19）及后续所有 WBM/CE 影子槽位整体偏移 +2。已移除两项并设 `kShadowRingsPlannedTotal = 34`（主机回归：`qmi_host.cpp::testShadowList`、`wmi_host.cpp` CE shadow 绑定测试）。
   - **`mon_status` 环 RBM / 缓冲大小 / Cookie 越界（`WifiHw.h`、`WifiHtt.h`、`WifiDp.h`）**：原厂 Kiwi `mon_status`（HAL 17，`dp_mon_ht2_rx_ring_cfg` @ `0x495e58`）使用 `RBM = SW3 (8)`、`buf_size = 0x580 (1408 B)` 与有效 SPT cookie；移植版旧代码写 `rx.rbm`（4/6）、2048 B 与 `0x80000 | radio<<12 | i`（超出 65,536 槽 SPT）。已修复为 `kRxBufRbmSw3 = 8`、`kRxMonStatusBufferBytes = 1408`（128 B 对齐，同时节省 ~1.31 MiB DMA arena）与 SPT 内合法 cookie `16384..18431`（主机回归：`wmi_host.cpp`、`dp_host.cpp`）。
3. **Q6 崩溃上下文与完整调用栈诊断增强（`WifiRddm.h`、`PianoWifi.cpp`）**：
   - 核查 Boot 62 日志发现 `q6 ptr 01575cf0` 恰在 `0x01575d0f` 截断，距离 Hexagon 下一帧 `FP = 0x01575d10` 仅差 2 字；且 `R25 = rx_ctxt0 + 0xaf4` 位于 `0x1850f30`/`0x18510dc` 定时器状态区。
   - 新增经主机测试验证的 Hexagon 帧链回溯 `rddmWalkQ6Frames`（`bringup_host.cpp` 覆盖正常 3 帧链、环路、超大步长、未对齐与越界防护），并在 `PianoWifi.cpp` 崩溃转储中追加最多 16 帧 `crash: q6 bt`、`SP` 起 256 B 原始栈 `crash: q6 sp`，以及每个 `rx_ctxt + 0xae0..0xb5f` 窗口 `crash: q6 rx_ctxt`。
4. **主机验证与 Boot 63 归档**：
   - 14 组主机测试 + 4 组 ASan/UBSan（`wmi/sta/dp/ba`）+ `tools/wifi/firmware/wifi-flow-audit.py` + `tools/wifi/firmware/wifi-q6-layout.py` + `tools/wifi/boot/wifi-boot-matrix.py --check` 全部通过。
   - 持久 KC 归档于 `../muyu-build/boot63-shadow-mon-offline/kernelcollection-persistent.bin`（SHA-256 `3460547ceeac4f3f860c1d46c6c46ba058547b86e6ee2b9409382a81ec72b63d`，78 entries / 321 private segments）。
   - Boot 63 镜像已沿用 Boot 57/61/62 启动参数（`piano-wifi=7 piano-wifi-l6pre=447 piano-wifi-l6rxsel=2 piano-reset-after=300`）打包验证于 `../muyu-build/boot63-shadow-mon/image/`：`esp.img` `4c464f7e4f6cadcbe915f442a1471e00379ad656783c5e6577b489c9fc550647`、`esp.simg` `11e76025c93b9d94e9696908e3a2aed422ce90a361cec79a008804850e826e37`、`BOOT.BIN` `789799f99f1dfbeba65fcc8e9a3f1801d54179e19622a487316f89fa02507ad3`、`boot-esp-persistent.img` `32b43a7cadbe4fca4b308732e2961f79672b8f1d324995479e58b2bc48910899`（未变）。
   - **下一步实机判据**：接入平板后执行 `../muyu-build/boot63-shadow-mon/run.zsh boot63`（测后 `run.zsh restore` 回退 Boot 58C），观察 `VDEV_START` 后是否越过 `+7 ms` 断言进入首个认证帧；若断言复现，从 `crash: q6 bt`、`crash: q6 sp` 与 `crash: q6 rx_ctxt` 直接定位 `0x01c01bfc` line#845 的上层 Q6 调用者。
5. **Boot 63 实机结果（2026-12-13，`device-verified`）**：
   - 使用上列 KC `3460547c...` 与 `../muyu-build/boot63-shadow-mon/image/`（`esp.img` `4c464f7e4f6cadcbe915f442a1471e00379ad656783c5e6577b489c9fc550647`，`piano-wifi-l6pre=447 piano-wifi-l6rxsel=2`），在设备端实测验证 34 个影子寄存器、`mon_status` RBM=`SW3 (8)` / 1408 B / SPT 内合法 cookie `16384..18431`、7/7 HTT SRNG、2/2 Kiwi 112 B `HTT 0x0c`、refill tail `8222` 与服务位 304=`yes`。
   - 于 Level 6 被动扫描切换至 2437 MHz 期间（`+730..+800 ms`，`stage 613`，16 帧 / 13 BSS，`2412=8 2437=0 2462=8`）命中 `cmnos_thread_patch.c:1240:0x400Asserted in:0x1c01bfc:0x1cbbedc, line#845`（`q6 err params 01c01bfc 0000034d 00000000`，零 SMMU 故障）。
   - 捕获完整 12 帧 Hexagon 回溯（`q6 bt #0..#11`: lr `0121dc58, 01cbbc24, 01c01bfc, 01cbbedc, 0127a694, 01d1a560, 01279dd4, 01cbbfc4, 0127a108, 01279e48, 018c5a44, 01293864`）、256 B `SP` 原始栈（`sp+0x80..+0x9f` 指向 mac 0 `rx_ctxt 0162d8a0` / `rx_ring[1] 0162dbe0` / `rx_ring[1].hw 01518b28`）及 `rx_ctxt +0xae0..+0xb5f` 状态；测后 `macos_esp` 恢复 Boot 58C（`fd879a62bb6116e357b57271a7cf93c09078c35b03ea750b1e380cda67b9e4f4`）并启动 Android `_a`。

<a id="boot-64-原厂对齐-d1d5-与-q6-rxdma-转储实机结果"></a>
## Boot 64 原厂对齐 D1–D5 与 Q6 RXDMA 转储实机结果

2026-12-13，`host-verified` + `device-verified`。归档 `../muyu-build/boot64-stock-align-offline/` 与 `../muyu-build/boot64-stock-align/`（KC `87ec321415d4c80ff0e496c14f45cd7b9a45c5a583c578a267f13ba271a3a3e9`，`esp.img` `ebb4a405f169d8298ae12b6672ba5f36e72ee54979799dffe23b9f67ceeeabd4`，`piano-wifi-l6pre=959 piano-wifi-l6rxsel=2 piano-wifi-compare=4 piano-wifi-authdelay=1`）。

1. **D1–D5 原厂对齐修复（全数在设备端确认生效）**：
   - D1：默认关闭 `QMI_WLFW_INI_REQ`（`0x002f`），日志无 `0x1d011` 初始化诊断突发。
   - D2：清除 `REO1_MISC_CTL` `bar_dest_ring`。
   - D3：发送 `mon_status` `HTT 0x0c`（112 B，`buf_size=0x580`，2/2 成功）。
   - D4：`kPreDefault=959` 使 `SW2RXDMA` 默认使用 `RBM=6`（`software ring 1`）。
   - D5：Host CE Pipe 7 与 36 个影子槽位生效（6 pipes / 36 shadows / 102 reg writes）。
2. **实机流程与零驻留信标 / line#845 机制定位**：
   - Level 6 被动扫描完成（13 帧，`2412=8 2437=0 2462=5`，10 BSS，refill tail `8222`）；Level 7 匹配目标并映射 Peer + 17 条 REO 队列，`VDEV_START` 返回状态 0（34 ms）后 `+2 ms` BHI 仍为 `cafecace/cafecace`，`+7 ms` 翻转为 `014fbff9/000004d8`（0 认证帧，REO/EXC/REL `0/0/0`），触发逐字相同的 `line#845` 与 12 帧 Q6 回溯。
   - Q6 SRAM 转储与多轮日志关联证实：**350 ms 驻留窗内从不产生中断唤醒 Q6 排空信标/WMI 事件**，Q6 仅在切信道刷新或 `VDEV_START` 时批量排空 `dst_ring[0]`（从而解释第 3 扫描信道 2437 MHz 0 帧及 `VDEV_START` 后突发）；崩溃时 mac 0 `rx_ring[1].hw`（`@01518b28`）`+0x3c = 003e003e`（`hp = reap_hp = 0x3e`，`cached_tp = 0`），而 `dst_ring[0].hw`（`@01519250`）`cur_tp = cached_hp = 0xd8`（已消费 27 条）：`rx_ring[1]` 消费者尾指针从未更新，导致第 20 帧回补触发 `wal_rx_ring.c` `hp == reap_hp == 0x3e`（`line#845`）。
   - 测后 `macos_esp` 恢复 Boot 58C `fd879a62...` 并核对哈希，Android `_a` 正常启动。

<a id="主机回放与诊断"></a>
## 主机回放与诊断

`tests/wmi_host.cpp::testStationDp` 在模拟设备上走完扫描接管。在同一轮处理成功响应、普通接收、跨环重复条目、直接缓冲区异常和 WBM 释放，检查三次重投跨过 refill 末尾。环满时保留待还缓冲区，尾指针更新后空闲轮次补投。65 个地址无效的条目按 64 和 1 两轮消费，均不回填。另测 Level 8 不被抢收、未宣告或未编程时拒绝绑定、停止和重置解除绑定。模型不能判断固件会在何时产生这些条目。

`tests/dp_host.cpp::testReoDestinations` 在直接寄存器和影子寄存器模式下分别回放。旧版漏掉第四环单独到达的两帧，修正后两种模式都能跨环末尾交付并更新相应尾指针。四环各积压 32 条时连续两轮各处理 64 条，每环每轮 16 条。另一轮注入 63 条普通接收和一条跨环重复记录，此时累计处理 194 条，交付和重投均为 193 次。随后让待归还队列跨末尾，模拟五个缓冲区分 2、1、2 个位置依次重投。跨轮插入两条仍在等待的重复记录，验证不会再次交付，最后一批由空闲轮询补投。两种模式各累计交付和重投 198 次，拦下 3 次重复。此测试没有为重新投放后的旧完成条目引入代际判断。

`stationDpReport` 仅用于诊断，在接管、启动提交前、收到响应、检测到异常和退出时记录计数。响应回调发生在本轮数据环轮询之前。`polls/entries/discarded` 为接管后的轮询数、处理条目数和丢弃的可交付帧数。`REO/EXC/REL` 包含扫描阶段，`posted` 包含初始投放，应比较相邻快照的差值。`held` 是待归还数，`extra pending` 是另外三个环的瞬时积压。未记录载荷。芯片已判死时跳过快照。

<a id="再做实机测试前"></a>
## 再做实机测试前

1. **优先级 1–4 离线静态审计与首轮基线实机验证已完成**：
   - 离线静态审计（`tools/wifi/firmware/wifi-flow-audit.py`，247 函数 / 249 调用）与独立主机回放（14 组测试 + WMI/STA/DP/BA ASan/UBSan）持续通过。
   - **实验 0（Boot 52，已完成）**：确认全部离线修复在实机正常运行（`EXT/EXT2`、`4 B` HTT `3.129`、`service 99=yes`、`173=yes`、`292=no`、`W53=0`、`W54=0`、持续 `dpPoll`），但 `+7 ms` 仍触发相同 BHI 标记。
   - **Level 7 预认证 RDDM（Boot 53-retry1，已完成）**：抓到完整 `Q6-SFR.bin`，证实 Level 7 预认证断言与历史 Level 6 扫描崩溃（Boot 44/45/48）为**同一条 `0x1c01bfc:0x1cbbedc, line#845`**、零 SMMU 故障，从而将根因锁定在 **Level 5/6 初始化与 RX 路径差异**。
2. **单变量排障进展（Boot 54–58C 已完成）与下一轮纯离线深查重点**：
   - **已通过实机排除的差异**：
     - `WMI_INIT` `W53=1` + `W54=7`（Boot 54：固件生效、`MAC ID raw 1`，仍 +5 ms 同断言）。
     - 旧 `8192` refill 下单发 Kiwi 112 B `HTT 0x0c`（Boot 55：抽干至 `8191` 并提前在 Level 6 扫描断言）。
     - 单纯切换 `RBM=6`（Boot 56：`l6pre=0x7bf` 且未发 `0x0c`、未开 7/7 环，仍 +12 ms 同断言）。
     - **Stage A + Stage B 全套组合（Boot 57，`l6pre=447` + `l6rxsel=2`，KC `1f497b2a...`）**：128 MiB DMA 窗口、`htt/dp 1/1` 堆分配、7/7 RXDMA 环、16384 refill（`tail=8222` 彻底解决 Boot 55 抽干与扫描崩溃）、原厂 `W11/W12`、Kiwi 112 B `0x0c` 及 Stage B REO/HWCC 全部实机跑通；但 `VDEV_START` 后 `+6 ms` 仍命中逐字相同的 `0x1c01bfc:0x1cbbedc, line#845`（`RBM=4`、`REO/EXC/REL=0/0/0`、零 SMMU 故障）。
     - **Boot 58A（P0/P1 KC `34c5fb9c...`，`hwcc=0` + REO QDESC 修复，`l6pre=447` + `l6rxsel=2`）**：`hwcc=0` 生效（`conv=0`），在 Level 6 被动扫描切 ch 6（+730..+800 ms，`stage 613`）命中同断言 → **排除 `hwcc=1` 单因**。
     - **Boot 58B（同 KC，`l6pre=959`，原厂 `RBM=6 + 7/7 环 + l6rxsel=2 + 16384 refill + hwcc=0`）**：`software ring 1` 生效，仍于 Level 6 被动扫描切 ch 6（+727..+800 ms，`stage 613`）命中同断言 → **排除原厂 `RBM=6 + 7/7 环 + 0x0c` 组合单因**。
     - **Boot 58C（`boot58c-retry1`，同 KC，`piano-wifi-wmiinit-ext=14`）**：原厂 `WMI_INIT` `W43 0xc4180600 W56 50 W68 0x607b` 生效并获固件接受，仍于 Level 6 被动扫描切 ch 6（+733..+801 ms，`stage 613`）命中同断言 → **排除 `WMI_INIT W43/W56=50/W68` 缺失为单因**。
   - [P0-a 已完成](WIFI-MUYU-FLOW.md#boot-59ab-实机结果)。[P0-b 已通过离线核对](WIFI-MUYU-FLOW.md#p0-b-运行时-dbs-核对)。后续优先利用已有启动机会核实服务位 304。有效 SPT 与 HWCC、影子表修正分开评估。Level 6 稳定通过后再验证 Level 7 的 REO QDESC 与 `0x5021`。
3. 每轮变更驱动代码前先补主机回归测试并归档本地内核集合；每次实机仅改唯一变量，发现已知 BHI 标记立即停止关联、不放宽 AP 匹配、不触碰 Android 分区。

<a id="离线复核"></a>
## 离线复核

在项目根目录运行 `python3 tools/wifi/firmware/wifi-flow-audit.py`。默认私有目录是相邻的 `muyu-private-dump`，可通过 `--dump` 指定。工具优先使用 PATH 中的 `llvm-objdump`，也可用 `--objdump` 指定。脚本校验两个模块哈希、250 个函数（`cnss2.ko` 4 个 + `qca_cld3_kiwi_v2.ko` 243 个）、249 项调用关系（7 + 242）、运行时模式编号、服务位 304 及命令与应答 TLV、BE 回调槽、配置表和初始值、HTT 消息分派、SRNG 参数/阈值覆盖范围与 HAL 标志位 3..5、Kiwi `monitor_ops_1_0` / `feature_ops_1_0` 与穷举载荷存储范围、`dp_soc_attach_target_wifi3` 调用顺序与 `rxdma1_enable`/IPA 条件、Kiwi REO `arch_id=1`/`cfg+0x224=0`/IPA `REO2SW4`/选择值 7 `REO2SW5`/HAL REO 寄存器序列、原厂 0 代际位 RX cookie 与 `in_use` 校验、全模块穷举扫描 `tif_ops(+0x1678)=NULL`/`preferred_hw_mode=11`/`W54=7`、`SET_CURRENT_COUNTRY` `0xff → +0xe28 → 0` 与 WMA `PDEV_SET_PARAM` `flag=0 → +0xe00`、RBM 与 REO 路由、INIT 时序和资源字段、VDEV 前置命令、启动响应、服务映射、MAC/PHY 链掩码、分频段配置、同步计时器、诊断与管理帧分发、三处长度到 HIF 的关键指令及三份复测日志。若有 Boot 46 日志，还会对照扫描阶段的诊断摘要。不调用 ADB 或 Fastboot。换模块后需要重新核对符号和偏移。脚本通过仅说明这些证据可重现。

<a id="boot-65-openbsd-qwz-b-组实机结果"></a>
## Boot 65 OpenBSD qwz B 组实机结果

2026-12-13，`device-verified`。仅临时启动 [B 组](WIFI-QWZ.md) 一次。与 Boot 64 使用相同目标和信道（2462 MHz）。本次没有运行同 KC 的 A 组，表中 Boot 64 是历史参照。B 组启动参数相对 Boot 64 只增加 `piano-wifi-qwz=1`，KC 也已换为实验版本。

| 观测 | Boot 64 | Boot 65 |
| --- | --- | --- |
| VDEV 启动时 Peer / REO 队列 | 已映射 / 17 | 未创建 / 0 |
| 成功响应耗时 | 34 ms | 35 ms |
| 响应后 +2 ms → +7 ms 的 BHI | `cafecace/cafecace` → `014fbff9/000004d8` | 相同 |
| 同步管理帧 / 目标匹配 | 8 / 0 | 8 / 0 |
| REO / EXC / REL 条目，认证帧入队 | 0 / 0 / 0，0 | 0 / 0 / 0，0 |
| 停止时的 STA 步骤 | 718 等待同步 | 705 发送 Peer 前的等待 |

`../muyu-private-dump/boot65-wifi.log` 的原始行号 1636、1710、1717–1742 显示 B 组启用、热点匹配、708 → 705 和断言采样。1773–1775、1786 确认 Peer 未创建、Peer Map 为零、认证帧未构建。末尾 2133 的 `FAILED at stage 718` 是 `PianoWifi.cpp` 对 Level 7 失败的统一标记，实际停止步骤见 1773。+7 ms 为首次检测时刻，异常发生在 (+2, +7] ms。主机随后才强制获取 RDDM（1802）。

1946、1949 记录 `0x1c01bfc:0x1cbbedc, line#845` 和 `01c01bfc 0000034d 00000000`。2066–2077 的 12 个 Q6 返回地址与 Boot 63 扫描断言、Boot 64 启动后断言逐项一致。预先创建 Peer 和配置其队列并非本次异常的必要条件。相同回溯尚不足以证明是同一个上游触发因素。下一步对照三次转储的 RXDMA、HTT 环映射和 refill 挂接关系。

本机归档 `../muyu-build/boot65-qwz/`，运行 `python3 ../muyu-build/boot65-qwz/verify.py` 可离线复核日志和设备回读记录。设备测试时 ESP 哈希与 B 组一致。测试前新备份与 Boot 58C 逐字节一致，回退后设备 SHA-256 为 `fd879a62bb6116e357b57271a7cf93c09078c35b03ea750b1e380cda67b9e4f4`，与备份一致。Android `_a` 启动完成。

<a id="boot-65-后的-rxdma-离线核查与-p0p2-离线落地"></a>
## Boot 65 后的 RXDMA 离线核查与 P0–P2 离线落地

[完整对照与回放方法](WIFI-QWZ-RXDMA.md) 覆盖初始化、HTT、描述符、REO/WBM 和回收。Boot 63–65 的共享 refill[3] 分别连到两个 idx2，refill[0] 位于 QMI 区域。三次 Q6 栈都含有第一个上下文的 idx1 环对象及同一对描述符字，Boot 64/65 在该内置环的采样槽 7 可精确匹配。缺少正常运行时的对应采样，不能证明该槽出错。本轮没有启动设备。

在 `experiment/openbsd-qwz` 上进一步完成 P0–P2 离线核对与代码落地（未改默认行为、未上机）：
- **P0-1（`0x1d010` 触发条件与离线实现）**：[wifi-flow-audit.py](../../../tools/wifi/firmware/wifi-flow-audit.py) 核实 `qca_cld3_kiwi_v2.ko` 中 `cfg_parse` 编译默认 `dp_rx_hash=1`、`LROEnable=0`、`GROEnable=0`，出厂 `WCNSS_qcom_cfg.ini` 设 `GROEnable=1`，共同启用 `dp_vdev_attach_wifi3` 单次触发的 WMI `0x1d010`（TLV `0x1aa` / 80 B，经 `convert_host_pdev_id_to_target_pdev_id` 转换 `pdev_id`）。在 [WifiAssoc.h](../../../drivers/soc/wifi/PianoWifi/WifiAssoc.h)（`assocBuildLroConfig`）、[WifiLink.h](../../../drivers/soc/wifi/PianoWifi/WifiLink.h)（`kLinkRxHash=632`，仅在启用时于 `VDEV_CREATE` 前发送）与 [PianoWifi.cpp](../../../drivers/soc/wifi/PianoWifi/PianoWifi.cpp)（默认关闭的 `piano-wifi-rxhash`、`piano-wifi-rxhash-pdev`）实现并完成主机验证，与 OpenBSD 编译输出逐字节一致；尚无实机 Android WMI 抓包。
- **P0-2（Q6 `idx1` 与回调验证）**：[wifi-q6-layout.py](../../../tools/wifi/firmware/wifi-q6-layout.py) 与 [wifi-qwz-rxdma.py](../../../tools/wifi/qwz/wifi-qwz-rxdma.py) 核实 `wal_rx_ring_setup` 硬件表 `0x15189f8 + 0x130*idx`、3 个调用者（含 `0x189cb50` 包装函数对 `idx1`/`idx3`/`dst_ring[0]` 的初始化及其唯一两处调用 `0x18b6d70`/`0x189c8a4`）、`+0x60` 回调 `0x1853748` 与 `bt #10`（`0x18c5a44`），并在 Boot 64/65 转储中核对 `idx1` 12 缓冲 `0x3c0` 步长回绕、`rx_ctxt+0xcb4=0x000c000c` 与 `dst_ring[0]`（`ctx0+0x610`）。`0x1c01d20/0x1c01d2c/0x1c01bfc/0x1cbbedc` 均不在 AMSS 文件映射段内。
- **P1-1（独立 OpenBSD 68 B / 400 B 模式）**：[WifiHw.h](../../../drivers/soc/wifi/PianoWifi/WifiHw.h)、[WifiDp.h](../../../drivers/soc/wifi/PianoWifi/WifiDp.h) 与 [PianoWifi.cpp](../../../drivers/soc/wifi/PianoWifi/PianoWifi.cpp) 新增 `HttRxSelMode::Qwz68`（`piano-wifi-l6rxsel=4`，68 B `0x0c` 配 `RxLayout::Port` 400 B 解包，不发 `MON_STATUS` 选择），与 OpenBSD `0x0c` 报文逐字节一致（`diff == []`）。
- **P1-2（REO/WBM 回收与过滤修复）**：[WifiDp.h](../../../drivers/soc/wifi/PianoWifi/WifiDp.h) 补齐 REO `push_reason != 1` 过滤、REO 异常 MSDU link 描述符按 `SW2WBM` 空位背压与槽 RBM 归还（`PUT_IN_IDLE` / 异源 RBM `REL_MSDU`），以及 `WBM2SW3` 认领前的描述符类型（`REL_MSDU`）、来源（`RXDMA`/`REO`）与 RBM（`rx->rbm`/`SW3`，含 HWCC 位 `12:9`）校验。
- **P2（PPDU 统计与 PDEV 初始化对照）**：核实 Kiwi `dp_htt_ppdu_stats_attach`（`0x800` B 环）、`send_dfs_phyerr_offload_en_cmd_tlv`（WMI `0xa005` / TLV `0x250`）与 `send_pdev_param_cmd_tlv`（WMI `0x4003` / TLV `0x52`），并在 [WifiHtt.h](../../../drivers/soc/wifi/PianoWifi/WifiHtt.h) 新增纯离线构造 `httBuildPpduStatsCfg`（`0x0e670211/0x0e670411` 与 OpenBSD 逐字节一致，未接入默认启动路径）。

<a id="boot-66-socreset0-与-umac-rxdma-bar0sram-回读实机结果"></a>
## Boot 66 socreset=0 与 UMAC RXDMA BAR0/SRAM 回读实机结果

2026-12-13，`host-verified` + `device-verified`。归档 `../muyu-build/boot66-socreset0-rxdma-diag-offline/` 与 `../muyu-build/boot66-socreset0-rxdma-diag/`（KC `c6cf3c3a9c4cdc6f8a0c17d8c215d989257d0a491345d87fc90a4f4f09975506`，78 entries / 321 private segments；`esp.img` `020d77f3e789d4ae261420b24e5a847cb5899f1fc9bb7dec91d022bd15db86cb`），在 Boot 64 基线参数上仅改 `piano-wifi-socreset=0`，并新增 UMAC RXDMA BAR0（`0x00942168..0x00945540`）及 Q6 SRAM 指针（`rx1_tp @0147f318`、`dst0_hp @0147f320`）回读。

1. **`piano-wifi-socreset=0` 验证与断言复现**：
   - Level 4 校准第一遍与正式运行第二遍均正确跳过芯片复位（`7 receive vector words cleared (no chip reset: piano-wifi-socreset=0)`），分别于 476 ms 与 474 ms 进入 AMSS 任务模式（28 次 QMI 请求，36 影子）。
   - Level 6 扫描完成（13 帧，`2412=5 2437=0 2462=8`，13 BSS，refill tail `8222`，REO/EXC/REL `0/0/0`）；Level 7 匹配目标并映射 peer 2 / hw peer 58（17 条 REO 队列），`VDEV_START` 状态 0（34 ms），`+2/+5 ms` 为 `cafecace/cafecace`，`+11 ms` 变为 `014fbff9/000004d8`（0 认证帧），命中逐字相同的 `line#845` 与 12 帧 Q6 回溯。**排除 `socreset=1` 为 `line#845` 诱因**。
2. **UMAC RXDMA BAR0 与 Q6 SRAM 回读证据**：
   - `rxdma rx1 hw`：`r2 hp=0000003e tp=00000000`、`int=00000010/deadc0de`、`msi=deadc0de/00040000`；`q6 rxdma ptrs rx1_tp[@0147f318]=00000000`；证明 `rx1` 硬件 `R2_TP` 寄存器本身停在 `0x00000000`（而非仅仅写回 SRAM 的通道故障）。*（2026-12-13 离线复核注记：`boot73b`/`boot74a`/`boot74b-retry1` 中已消费 48 帧的 `rx0` 同样出现 `BAR0 R2_TP=0` 但 `Q6 SRAM rx0_tp[@0147f30c]=0x30` 的矛盾，说明固件内部 `rx` ring 的 `BAR0 R2` 读数不能直接等同于固件实际写入的硬件寄存器状态；详见文末“Boot 62–74 RXDMA 时间线复核（离线）”。）*
   - `rxdma dst0 hw`：`r2 hp=000000c8 tp=000000c8`、`int=deadc0de`、`msi=deadc0de/00400000`、`dst0_hp[@0147f320]=000000c8`（`dst0` 已真实推进 25 条、`0xc8` 字）。
   - `rxdma ctl`：`4000=00000800 401c=00000800 4058=00000240 5500=00000350 5534=00000080 5538=00000002 553c=09249249 5540=01249249`（与 `amss20.bin` 配置一致）。
   - 另实机观测 `DP state`：`REO1_GEN_ENABLE=807bff0d`、`REO1_MISC_CTL=0c000008`（`level6DpPhase1()` 在 `WMI_INIT` 之前写入的值已被 `WMI_INIT` 覆盖）。
3. **回退验证**：测后 `macos_esp` 恢复 Boot 58C `fd879a62bb6116e357b57271a7cf93c09078c35b03ea750b1e380cda67b9e4f4`（预/后 SHA-256 核对一致），Android `_a` 正常启动（`sys.boot_completed=1`）。

<a id="android-实机冷启动基线抓包与可选开关落地"></a>
## Android 实机冷启动基线抓包与可选开关落地

2026-12-13，`device-verified`（Android 原厂只读与动态插桩抓包）+ `host-verified`（`PianoWifi` 纯可选对照开关，未改默认参数、未刷机）。完整字段与二进制报文对比见 [RXDMA 与基线对照第 7 节](WIFI-QWZ-RXDMA.md#7-android-实机冷启动基线抓包对照与新增可选开关)。

1. **原厂 Android 冷启动抓包（`con_mode 0→4→0`，原始日志仅存仓库外 `../muyu-private-dump/android-baseline-20261213/`）**：
   - INI 运行值确认 `dp_rx_hash=1`、`LROEnable=0`、`GROEnable=1`、`dp_rxdma_refill_ring=16384`、`dp_rxdma_buf_ring=4096`、`dp_rxdma_err_dst_ring=1024`、`dp_rxdma_monitor_status_ring=1024`、`dp_rxdma_monitor_buf_ring=4096`、`dp_rxdma_monitor_dst_ring=2048`、`mon_drop_thresh=32`、`full_mon_mode=0`、`delay_mon_replenish=1`。
   - 实机发出 10 条 `HTT 0x0b`（多出 `refill[1]` `rid=6`、`TX_MON_BUF` `rid=9`、`TX_MON_DST` `rid=10` × 2，且 `RXDMA_ERR_DST` 仅在 `pdev=1` 发 1 条）与仅 2 条 `HTT 0x0c`（`112 B`，`w7=0x110`、`w11=0x20`，Mission 初始化零 `MON_STATUS 0x0c`），并发 `0x12`/`0x15`/`0x25`（无 `0x11`）。
   - WMI 差异确认：`WMI 0x1` 后发 `0xa005`；首次 `VDEV_CREATE` 后紧随 `0x1d010`（`len=80, w0=0x1aa004c, w1=0x1, w2=0x1ee10, pdev=0`）；`VDEV_START` 前发 `0x5021` + 2×`0x5019`（AMPDU `0x400` / AMSDU `0`+`0x4`）。
2. **`PianoWifi` 纯可选对照落地（默认路径完全不变）**：
   - 在 [WifiHw.h](../../../drivers/soc/wifi/PianoWifi/WifiHw.h)、[WifiAssoc.h](../../../drivers/soc/wifi/PianoWifi/WifiAssoc.h)、[WifiHtt.h](../../../drivers/soc/wifi/PianoWifi/WifiHtt.h)、[WifiLink.h](../../../drivers/soc/wifi/PianoWifi/WifiLink.h)、[WifiSta.h](../../../drivers/soc/wifi/PianoWifi/WifiSta.h) 与 [PianoWifi.cpp](../../../drivers/soc/wifi/PianoWifi/PianoWifi.cpp) 新增 `kPreSingleErrDst`（`1<<12`）、`kPreNoMonStatusRxSel`（`1<<13`）、`kPreStockExtraHtt`（`1<<14`）、`kPreDfsPhyerrOffload`（`1<<15`）、`piano-wifi-rxhash-postvdev=1` 与 `kStaFlagCustomAggrSize`（`1<<12`），并在 [wmi_host.cpp](../../../drivers/soc/wifi/PianoWifi/tests/wmi_host.cpp) 与 [sta_host.cpp](../../../drivers/soc/wifi/PianoWifi/tests/sta_host.cpp) 通过主机与 ASan/UBSan 验证。

<a id="boot-67-android-基线组合实机结果"></a>
## Boot 67 Android 基线组合实机结果

2026-12-13，`device-verified`。归档 `../muyu-build/boot67-android-combo-offline/` 与 `../muyu-build/boot67-android-combo/`（KC `9928c68bdb7c154b59b668186cba41f9b944eb89afc5f37c855548813fac48dc`，`esp.img` `4e39da931c09e365aabd717cbf1611c7932b0798a0d2b31b4c352de83b6d11d2`），在 Boot 57 基线参数上将 `piano-wifi-l6pre` 改为 `62399`（`0xf3bf = kPreDefault(959) | kPreSingleErrDst | kPreNoMonStatusRxSel | kPreStockExtraHtt | kPreDfsPhyerrOffload`），并启用 `piano-wifi-rxhash=2 piano-wifi-rxhash-postvdev=1 piano-wifi-l7=7999`（`0x1f3f = kStaFlagsDefault | kStaFlagNssChainParams | kStaFlagCustomAggrSize`）。

1. **组合开关实机生效情况**：
   - `WMI 0xa005`（`step 633`）、10 条 `HTT 0x0b`（`rings announced 10 of 10`，Q6 SRAM `q6 refill[2]` `base=0x998a0000` 证实第二条共享 refill 环已挂接）、2 条 Kiwi 112 B `HTT 0x0c`（`mon 0 of 0`，总数 `13 message(s) out`）与首次 `VDEV_CREATE` 后发出的 `WMI 0x1d010`（`kiwi-gro, pdev 0, post-vdev 1, sent 1`）均顺利发出且未被固件拒绝；收到未识别事件 `0x16005 x1, 0xb00b x1, 0x1d021 x1`。
2. **断言行为与单变量排除结论**：
   - 于 Level 6 被动扫描批次 1（`2412/2462/2437`，`stage 613`，16 帧 / 13 BSS，`2412=8 2437=0 2462=8`，refill tail `8222`）在 `+701..+801 ms` 切信道至 `2437 MHz`（`scan event 3: +731 ms`）时，`BHI dbg2/3` 翻转为 `014fbff9/000004d8`，命中逐字相同的 `cmnos_thread_patch.c:1240:0x400Asserted in:0x1c01bfc:0x1cbbedc, line#845` 与 12 帧 Q6 回溯。
   - `rxdma rx1 hw` `r2 hp=0000003e tp=00000000`、`q6 rxdma ptrs rx1_tp[@0147f318]=00000000`，`dst0` 已推进至 `hp=tp=000000c0`（24 条、`0xc0` 字）。由于在 `stage 613` 即触发断言，未进入 Level 7（`0x5021` / `0x5019` 未运行）。
   - **直接排除结论**：`WMI 0xa005`、10 条 `HTT 0x0b`（`refill1` + `TX_MON_BUF`/`TX_MON_DST` + 单条 `RXDMA_ERR_DST`）、Mission 期零 `MON_STATUS 0x0c` 与 `VDEV_CREATE` 后 `WMI 0x1d010`（`kiwi-gro`）组合均不足以消除 `line#845` / `rx1 R2_TP=0` 断言。
3. **回退验证**：测后 `macos_esp` 恢复 Boot 58C `fd879a62bb6116e357b57271a7cf93c09078c35b03ea750b1e380cda67b9e4f4`（预/后 SHA-256 核对一致），Android `_a` 正常启动（`sys.boot_completed=1`）。

<a id="boot-68-原厂实时-wmi_init-qmi-基线组合实机结果"></a>
## Boot 68 原厂实时 `WMI_INIT` + `QMI` 基线组合实机结果

2026-12-13，`host-verified` + `device-verified`。归档 `../muyu-build/boot68-stock-wmiinit-qmi-offline/` 与 `../muyu-build/boot68-stock-wmiinit-qmi/`（KC `0d3ed929a9157a3b5173b9d0784654b5c23daa64633a95501ac1dd218e82551e`，`esp.img` `7b20372aa7e06eebcbee93684112e6c0deec132d6cda340f4daffa5c87a71143`），在 Boot 67 组合上额外开启 `piano-wifi-wmiinit-ext=16`（原厂实时 83 字 `WMI_INIT` 资源配置）与 `piano-wifi-qmi-stock=1`（原厂 `QMI HOST_CAP feat=0x6`、`mlo_chip_info[0]={0,2,1,1,1,1}` 及 `"5.2.1.91G"`），并保持 `piano-reset-after=300`。

1. **前置抓取与实机生效确认**：
   - 先行在原厂 Android 抓取 `kprobe_wmi_init_full.txt`（仅存仓库外 `../muyu-private-dump/android-baseline-20261213/`）确认 `hal_reo_config_kiwi` `gen=0x807bff01 misc_b10=0x0`（即 `0x807bff0d`/`0x0c000008`，与本地一致），以及全部 83 字 `WMI_INIT`（`W13=0`、`W43=0x80080600`、`W53=1`、`W54=7`、`W55=0x10`、`W56=50`、`W61=0xffffffff`、`W63=5`、`W67=0x40e0`、`W68=0x407b`、`W72=8`、`W73=1`）。
   - Boot 68 实机确认：`stock_qmi=1`（`feat=0x6`）与 `WMI_INIT resource W43 0x80080600 W53 1 W54 0x7 W56 50 W68 0x407b (ext 0x10)` 在校准遍和正式遍均获固件接受，随后 `step 633`（`0xa005`）、`10/10 HTT 0x0b`、`2/2 HTT 0x0c` 与 `VDEV_CREATE` 后 `0x1d010` 全部成功发出。
2. **断言与排除结论**：
   - 在 Level 6 被动扫描批次 1（`2412=4 2437=0 2462=8`，`12` 帧 / `12` BSS，`stage 613`）切往 `2437 MHz` 期间（`+701..+802 ms`），`BHI dbg2/3` 仍翻转为 `014fbff9/000004d8`，命中逐字相同的 `line#845` 与 12 帧 Q6 回溯；`rxdma rx1 hw` `r2 hp=0000003e tp=00000000`（`rx1_tp[@0147f318]=00000000`），`dst0` 已推进 `hp=tp=000000b0`（22 条）。
   - **排除结论**：原厂 83 字 `WMI_INIT` + 原厂 `QMI HOST_CAP/WLAN_CFG` + `0xa005` + `10/10 HTT 0x0b` + `2/2 HTT 0x0c` + 后置 `0x1d010` 仍未消除 `rx1 R2_TP=0` / `line#845`。
3. **回退验证**：测后 `macos_esp` 恢复 Boot 58C `fd879a62bb6116e357b57271a7cf93c09078c35b03ea750b1e380cda67b9e4f4`（预/后 SHA-256 核对一致），Android `_a` 正常启动（`sys.boot_completed=1`）。

<a id="boot-69-原厂扫前-pdevhtt-参数与-rxdmaq6-扩展诊断实机结果"></a>
## Boot 69 原厂扫前 PDEV/HTT 参数与 RXDMA/Q6 扩展诊断实机结果

2026-12-13，`host-verified` + `device-verified`（未进入扫描，跳过原计划 Boot 70）。归档 `../muyu-build/boot69-stock-prescan-offline/` 与 `../muyu-build/boot69-stock-prescan/`（KC `40455a065e9bd71947d6d27d295c4aa6f3562677329250ae17d8386956776a80`，`esp.img` `b28d228e091fd01adf9ed40a03704dba3d3933b7dd82c132b72b4c80c7252ec0`，`boot-args`: Boot 68 组合 + `kPreStockPreScan` 即 `piano-wifi-l6pre=127935` `0x1f3bf`，保持 `piano-reset-after=300`）。

1. **新增开关与诊断范围**：
   - 新增默认关闭的 `kPreStockPreScan`（`1 << 16`，[WifiHw.h](../../../drivers/soc/wifi/PianoWifi/WifiHw.h)、[WifiHtt.h](../../../drivers/soc/wifi/PianoWifi/WifiHtt.h)、[WifiWmi.h](../../../drivers/soc/wifi/PianoWifi/WifiWmi.h)、[WifiLink.h](../../../drivers/soc/wifi/PianoWifi/WifiLink.h)）：在 `0xa005`（`step 633`）之后、信道表之前发送 11 条原厂扫前 PDEV/MAC 命令（5× `0x1d01f`、5× `0x4003`、1× `0x401f` `0xf8000000 / 0xb8000000`），并在 `HTT 0x0c` 后、`VDEV_CREATE` 前追加 `HTT 0x12`（56 B `dp_htt_rx_flow_fst_setup`，`CMEM 0x114000`）与 `HTT 0x15`（12 B `dp_htt_rx_fisa_config`）。
   - 在 [PianoWifi.cpp](../../../drivers/soc/wifi/PianoWifi/PianoWifi.cpp) 增补 `rxdma src r2`（`rx0`/`rx_b`/`rx_c`/`rx1`/`rx3`）、`rxdma rx0/rx3 r0`，以及 RDDM `q6 rx_ring[0/3].hw+20`、完整 64 字 `q6 rx_ring[1].ring` 和 `q6 dst_ring[0].ring`。
2. **实机现象（`step 632` 前卡死，未进入扫描 / 未命中 `line#845`）**：
   - `stock pre-scan sent 11 WMI cmd(s), 2 HTT extra cmd(s), macConfig 1` 均成功发往固件，固件于 `step 606..632` 间多返回 1 条 `WMI 0x4012`（`0x401f` 响应），随后 **`step 607`（`VDEV_CREATE`）后于 `step 632`（`0x1d010`）前耗尽 WMI 信用并超时**（`WMI credits left 0`, `14 credit reports`, `15` 条 pipe 3 WMI 已取走、`4341 credit waits`，未能在 `VDEV_CREATE` 之后发出 `0x1d010` 及 `START_SCAN`）。
   - 固件此时仍在 `MHISTATUS 00000201 EE AMSS`，但主机发出 `SOC_RESET_REQ` 前 `fail state`（`boot69-wifi.log` 第 1829 行）已出现 `BHI dbg2/3 = 014fbff9 / 000004d8`（`cmnos_thread_patch.c:1240`），表明 `0x1e24b60:0x1e24ab0, line#456` 为真实 Q6 轮询超时自发断言（非主机强制 RDDM 所致）。
   - 新诊断读数证实 MAC1 / 数据环停在半初始化状态：`refill tail = 545`（非 `8222`），`rxdma ctl 401c=00000000`（MAC1 未启动，`4000=00000800`），`rxdma src r2: rx0=(00000402 00000000) rx_b=(00000000 00000000) rx_c=(deadc0de deadc0de) rx1=(00000018 00000000) rx3=(00000018 00000000)`，`rx_ring[1].ring` 仅填入前 12 槽、`dst_ring[0]` 为全 0、`hp=tp=0`。
   - **关键线索**：在 `Boot 69` 下，`15` 条 WMI 中有一条（或 `HTT 0x12` CMEM `0x114000` 与 `DP` CMEM PPT 重叠，或 `0x1d01f`/`0x401f` 某参数）导致 WMI/HTT 处理流停止推进、`refill tail` 停在 `545` 且末条 WMI 未归还信用；由于未走到 `START_SCAN`，按计划跳过 Boot 70，须在计划阶段拆分验证 `0x401f` / `0x1d01f+0x4003` / `HTT 0x12+0x15` 并核对 CMEM `0x114000` 地址分配。
3. **回退验证**：测后 `macos_esp` 恢复 Boot 58C `fd879a62bb6116e357b57271a7cf93c09078c35b03ea750b1e380cda67b9e4f4`（预/后 SHA-256 核对一致），Android `_a` 正常启动（`sys.boot_completed=1`）。

<a id="boot-70-拆离-0x401f-与-fst-密钥端序修正实机结果"></a>
## Boot 70 拆离 0x401f 与 FST 密钥端序修正实机结果

2026-12-13，`host-verified`（14 组主机 + 4 组 ASan/UBSan + Python 审计）+ `device-verified`。归档 `../muyu-build/boot70-stock-prescan-split-offline/` 与 `../muyu-build/boot70-stock-prescan-split/`（KC `7abe99be574bd98b44afdd9830b6b72c77f1a8c660ac36adbed186348371a161`，`esp.img` `c0e63ffbdc7723d9eb5d8a4a35b5ff094946b46be06af48e1baf30b947f8e093`，`boot-args`: Boot 68 参数叠加 `kPreStockPreScan | kPreStockFstFisa` 即 `piano-wifi-l6pre=259007` `0x3f3bf`，去除扫前 `0x401f` 并修正 `kHttDefaultFstKey` 为小端线序，保留 `piano-reset-after=300`）。

1. **拆分与诊断改动**：
   - 将原 `kPreStockPreScan` 拆为 `kPreStockPreScan`（`1 << 16`，10 条扫前 PDEV 命令 `0x1d01f`/`0x4003`，不含 `0x401f`）、`kPreStockFstFisa`（`1 << 17`，`HTT 0x12/0x15`）与 `kPreStockDualMacCfg`（`1 << 18`，后置到 `VDEV_CREATE` + `0x1d010` 之后）。
   - 修正 `kHttDefaultFstKey` 为原厂抓取小端线序，并在 `PianoWifi.cpp` 新增 `rxdma rx1 pf` BAR0 预取/状态寄存器回读（`0x009421a0..d8`）。
2. **实机现象（复现同 `line#456` 断言，排除 `0x401f` 与 FST 端序）**：
   - `stock pre-scan sent 10 WMI cmd(s), 2 HTT extra cmd(s), macConfig 0` 全数发出（10 条 WMI + `step 623` 信道表 + `HTT 0x00` 版本 `3.129` + 10 条 `HTT 0x0b` + 2 条 `HTT 0x0c` + `step 635` `HTT 0x12/0x15`），无 `0x4012` 响应；但仍于 `step 607`（`VDEV_CREATE`）后在 `step 632`（`0x1d010`）前耗尽 WMI 信用并超时（`WMI credits left 0`，13 次信用报告对应 14 条 pipe 3 发送、`4161 credit waits`，未进入 `START_SCAN` / 未命中 `line#845`）。
   - 主机调用 `SOC_RESET_REQ` 前的 `fail state`（`boot70-wifi.log` 第 1874 行）已读出 `MHISTATUS 00000201 EE AMSS`、`BHI dbg2/3 = 014fbff9 / 000004d8`（`cmnos_thread_patch.c:1240`），确认 `0x1e24b60:0x1e24ab0, line#456` 为 Q6 自发超时断言（16 帧 Hexagon 回溯，栈上含 `0x2710` 轮询超时及 BAR0 `0xe0b50200`/`0xe0b51070`/`0xe0b6810f`），且原厂冷启动 MMIO 抓取证实 Android 仅向 `CMEM 0x113000..0x113dfc` 写入 224 次，而 `HTT 0x12` 将 FST 指到 `0x114000`。
   - 环与 RXDMA 回读与 Boot 69 一致：`refill tail = 545`，`rxdma ctl 401c=00000000`，`rxdma src r2: rx0=(00000402 00000000) rx1=(00000018 00000000) rx3=(00000018 00000000)`，`rxdma rx1 pf: cint_st=00040000 empty=00000000 pf_tmr=00000001 pf_st=00000000 tmr_thr=00000000 b4=00000000 b8=00000000 d8=00000000`，`dst0 hw` 与 `dst_ring[0].ring` 全 0。
3. **回退验证**：测后 `macos_esp` 恢复 Boot 58C `fd879a62bb6116e357b57271a7cf93c09078c35b03ea750b1e380cda67b9e4f4`（预/后 SHA-256 核对一致），Android `_a` 正常启动（`sys.boot_completed=1`）。

<a id="boot-71-与-boot-71b-二分隔离实机结果kprestockprescan-vs-kprestockfstfisa"></a>
## Boot 71 与 Boot 71b 二分隔离实机结果（`kPreStockPreScan` vs `kPreStockFstFisa`）

2026-12-13，`device-verified`。直接复用 Boot 70 已验证 KC `7abe99be574bd98b44afdd9830b6b72c77f1a8c660ac36adbed186348371a161`，无代码修改重编，通过启动参数对 `kPreStockPreScan`（`1 << 16`）与 `kPreStockFstFisa`（`1 << 17`）做单开关二分实测（均保持 `piano-reset-after=300`）。

1. **Boot 71 仅开 `kPreStockPreScan`（`../muyu-build/boot71-prescan-only/`，`piano-wifi-l6pre=127935` = `0x1f3bf`，`esp.img` `eb1b5305f823f5008dccda159c60de841726b8779528fe20c91fdac674083c4a`）**：
   - 首轮 `boot71` 在校准通过后的 Mission Mode 遍于 Level 5 `stage 501` / `504` 超时（MHI 通道 20 启动 2000 ms 无完成，`msi sink = 0x4d40`，未进入 Level 6；已于 `tools/wifi/boot/wifi-boot-matrix.py` 记为 `L5 fail`）。
   - 复测 `boot71-retry1` 进入 Level 6 并准确发出 `stock pre-scan sent 10 WMI cmd(s), 0 HTT extra cmd(s), macConfig 0`（零 `HTT 0x12/0x15`、零 `0x401f`），**仍完整复现与 Boot 69/70 完全一致的阻塞与断言**：`WMI credits left 0`（13 次信用报告 / 14 条 pipe 3 发送、`4183 credit waits`）、`step 632` 超时、`refill tail = 545`、触发 `SOC_RESET_REQ` 前 `fail state BHI dbg2/3 = 014fbff9 / 000004d8`、`Q6-SFR.bin` 断言 `"cmnos_thread_patch.c:1240:0x400Asserted in:0x1e24b60:0x1e24ab0, line#456"`、`rxdma ctl 401c=00000000`、`rxdma src r2: rx0=(00000402 00000000) rx1=(00000018 00000000) rx3=(00000018 00000000)`、`rxdma rx1 pf: cint_st=00040000 empty=00000000 pf_tmr=00000001 pf_st=00000000 tmr_thr=00000000`、`dst0=0`。
   - **定位结论**：Boot 69–71 的 `line#456` / `refill 545` / WMI 信用耗尽完全由 **`kPreStockPreScan`（扫前 10 条 `0x1d01f`/`0x4003` 命令）独立引发**，与 `0x401f` 及 `HTT 0x12/0x15` 无关。

2. **Boot 71b 仅开 `kPreStockFstFisa`（`../muyu-build/boot71b-fstfisa-only/`，`piano-wifi-l6pre=193471` = `0x2f3bf`，`esp.img` `46f7247b9353f8994c873c7a90c70f6e83d1bb1921ae11731328701e819e0422`）**：
   - 首轮 `boot71b` 88 秒返回 Android `_a` 但未写入新 `DBGC` NVRAM 数据（退出码 3）；先恢复 Boot 58C 后复测 `boot71b-retry1` 完整采集 `120819 B` Wi-Fi 日志。
   - `boot71b-retry1` 发出 `stock pre-scan sent 0 WMI cmd(s), 2 HTT extra cmd(s), macConfig 0` 后，**零 `line#456`、零 WMI 信用阻塞**，`refill tail = 8222`（`WMI credits left 1`），无断言跑通 3 信道 Level 6 被动扫描（`ring snap 0..8 cafecace/cafecace`），随后进入 Level 7 创建并映射 Peer（17 个 REO 队列）且发出 `VDEV_START`，于 `VDEV +5 ms`（`+5285 ms`，`VDEV +3 ms` 仍为 `cafecace/cafecace`）命中原 `line#845`（`0x1c01bfc:0x1cbbedc`）。
   - 新增 BAR0 / Q6 转储证实 `line#845` 现场与前一致并补充关键 RXDMA 状态：
     * `rxdma ctl`: `4000=00000800 401c=00000800 4058=00000240 5500=00000350 5534=00000080 5538=00000002`；
     * `rxdma rx1 hw`: `hp=0000003e tp=00000000`（`rx1_tp[@0147f318]=00000000`），`rxdma rx1 pf: cint_st=00040000 empty=00000000 pf_tmr=00000001 pf_st=00000000 tmr_thr=00000000 b4=00000000 b8=00000000 d8=00000000`；
     * `rxdma src r2`: `rx0=(00001ffe 00000000) rx_b=(00001ffe 00000000) rx_c=(deadc0de deadc0de) rx1=(0000003e 00000000) rx3=(00000018 00000000)`；`rxdma rx0 r0: base=99860000/00200000 st=00201fde misc=000080c2; rx3 r0: base=01484cc0/00004010 st=003e0000 misc=000080c0`；
     * `dst0`: `hp=tp=000000d8`，`dst_ring[0].ring` 已写入有效条目（`014a9880 e1880410 ...`）；`q6 rx_ring[2]` 为 `000011e4/000011e6`，而 `rx_ring[1].ring` 在 12 槽位循环写入 31 条（第 7 号槽仍为 `01496f70 e0f70410`）且 `tp` 始终未前移。

3. **回退验证**：`boot71`、`boot71-retry1`、`boot71b`、`boot71b-retry1` 每次测试后均立即恢复 `macos_esp` 至 Boot 58C `fd879a62bb6116e357b57271a7cf93c09078c35b03ea750b1e380cda67b9e4f4`（预/后 SHA-256 核对一致），Android `_a` 正常启动（`sys.boot_completed=1`）。

<a id="boot-72-后置-0x401f-与-fstfisa-组合实机结果"></a>
## Boot 72 后置 0x401f 与 FST/FISA 组合实机结果

2026-12-13，`device-verified`。继续复用 Boot 70 已验证 KC `7abe99be574bd98b44afdd9830b6b72c77f1a8c660ac36adbed186348371a161`，无代码修改重编，归档 `../muyu-build/boot72-dualmac-postvdev/`（`esp.img` `7864556b12eb35f6fc37dab97101c9befaeae1a162d7735457fd21e90bf85277`，`boot-args`: Boot 68 参数叠加 `kPreStockFstFisa | kPreStockDualMacCfg` 即 `piano-wifi-l6pre=455615` `0x6f3bf`，关闭 `kPreStockPreScan`，保留 `piano-reset-after=300`）。

1. **实机生效与扫描/Level 7 表现**：
   - 首轮一次性采集 `121238 B` 日志：`stock pre-scan sent 0 WMI cmd(s), 2 HTT extra cmd(s), macConfig 1`、`WMI MAC config: advertised=1 submitted=1 scan=0xf8000000 default-fw=0xbc000000`，并正常收到 `WMI 0x4012 x1` 响应事件。
   - **零 `line#456`、零 WMI 信用耗尽**（`WMI credits left 1`、`refill tail = 8222`），完整跑通 3 信道 Level 6 被动扫描（`ring snap 0..8 cafecace/cafecace`），随后进入 Level 7 创建并映射 Peer（17 个 REO 队列）与发出 `VDEV_START`；在 `VDEV +2 ms` 与 `VDEV +5 ms` 仍保持 `cafecace/cafecace`，于 `VDEV +11 ms`（`+5168 ms`，跳过认证）命中原 `line#845`（`0x1c01bfc:0x1cbbedc`）。
2. **BAR0 / Q6 转储与排除结论**：
   - `rxdma ctl`：`4000=00000800 401c=00000800 4058=00000240 5500=00000350 5534=00000080 5538=00000002`；
   - `rxdma rx1 hw`：`hp=0000003e tp=00000000`（`rx1_tp[@0147f318]=00000000`），`rxdma rx1 pf: cint_st=00040000 empty=00000000 pf_tmr=00000001 pf_st=00000000 tmr_thr=00000000 b4=00000000 b8=00000000 d8=00000000`；
   - `rxdma src r2`：`rx0=(00001ffe 00000000) rx_b=(00001ffe 00000000) rx_c=(deadc0de deadc0de) rx1=(0000003e 00000000) rx3=(00000018 00000000)`；
   - `dst0`：`hp=tp=000000d0`（`dst_ring[0].ring` 写入有效条目），`q6 rx_ring[2]` 为 `0000119e/0000119f`，`rx_ring[1].ring` 仍循环写入第 7 号槽 `01496f70 e0f70410`。
   - **排除结论**：在已对齐原厂 `WMI_INIT`、`QMI`、`0xa005`、10× `HTT 0x0b`、2× `HTT 0x0c`、后置 `0x1d010`、`HTT 0x12/0x15` 的基础上再补齐后置 `WMI 0x401f`（`0xf8000000 / 0xbc000000`）仍未消除 Level 7 `rx1 R2_TP=0` / `line#845`。
3. **回退验证**：测后 `macos_esp` 恢复 Boot 58C `fd879a62bb6116e357b57271a7cf93c09078c35b03ea750b1e380cda67b9e4f4`（预/后 SHA-256 核对一致），Android `_a` 正常启动（`sys.boot_completed=1`）。

<a id="boot-73-与-boot-73b-56-b-htt-0x0b-msihtt-0x25原厂-dp-mmio-与-kprestockposthttparams-实机结果"></a>
## Boot 73 与 Boot 73b 56 B `HTT 0x0b` MSI、`HTT 0x25`、原厂 DP MMIO 与 `kPreStockPostHttParams` 实机结果

2026-12-13，`host-verified`（14 组主机 + 4 组 ASan/UBSan + Python 审计）+ `device-verified`。归档 `../muyu-build/boot73-stock-split-offline/`（KC `3bcb29cd97ae849a9a0b23641be053c42c40b4bf722bf921d3a3395cb5279749`）、`../muyu-build/boot73-stock-split/` 与 `../muyu-build/boot73b-htt56-dpmmio/`（复用同份 KC，均保持 `piano-reset-after=300`）。

1. **Boot 73（`../muyu-build/boot73-stock-split/`，`esp.img` `0ef65cc25af5fdf257b57271a7cf93c09078c35b03ea750b1e380cda67b9e4f4`，`piano-wifi-l6pre=4125631` `0x3ef3bf`）**：
   - 开关组合为 `preWmi=0 postWmi=4 httExtra=2 htt56Msi=1 htt25=0 macConfig=0 dpStockMmio=1`（开启 `kPreStockPostHttParams | kPreStockHtt56Msi | kPreStockDpMmio`；未置 bit 16 `kPreStockPreScan`）。
   - `10/10 HTT 0x0b`（56 B + `ERR_DST`/`TX_MON_DST`/`MON_STATUS` MSI `0x1b`/`0x1c`）、`HTT 0x0c` 与 `HTT 0x12/0x15` 顺利完成（`refill tail = 8222`），随后 `step 637` 在信道表前后发出 4 条后置 PDEV 命令（`postHTT 0` `0x1d01f {0xa4,0xa5,0xc1,0xc2}`、`postHTT 1` `0x4003 0x2c=1`、`postHTT 2` `0x4003 0x9a=5`、`WMI_SCAN_CHAN_LIST` `0x3003`、`postHTT 3` `0x4003 0x9b=1`）后耗尽信用（`WMI credits left 0`），命中 `cmnos_thread_patch.c:1240:0x400Asserted in:0x1e24b60:0x1e24ab0, line#456`（栈含 `0xe0b50200`/`0xe0b51070`/`0xe0b6810f`）。
   - 崩溃读数：`rx1` `hp=00000020 tp=0 st=00360008 misc=000080c0`，`rx3` `hp=00000020 tp=0`，`rx0` `hp=00000018 tp=0`，`dst0` `hp=tp=00000020`；Q6 SRAM `rx1_tp[@0147f318]=00000000`、`dst0_hp[@0147f320]=00000020`、`rx0_tp[@0147f30c]=00000008`、`rx3_tp[@0147f31c]=00000000`、`rx3_r0=e09424b0`。**结论**：`kPreStockPostHttParams`（后置 `0x1d01f`/`0x4003` 子集）单独即触发 `line#456`。

2. **Boot 73b（`../muyu-build/boot73b-htt56-dpmmio/`，`esp.img` `b14908186128b82200776c9cfa0a8e75c5c433bd4f3098f131c3747bd64f666c`，`piano-wifi-l6pre=3601343` `0x36f3bf`）**：
   - 关闭 `kPreStockPostHttParams` 后为 `preWmi=0 postWmi=0 httExtra=3 htt56Msi=1 htt25=1 macConfig=1 dpStockMmio=1`：零 `line#456` 跑通 `refill tail = 8222`、`WMI 0x4012 x1`、3 信道 Level 6 被动扫描（14 帧）以及 `VDEV_CREATE` + `0x1d010` + `0x401f` + `HTT 0x25` + `VDEV_START`。
   - **首次采得扫描后、Level 7 前健康窗口 `rxdma snap after-scan`**：在 `VDEV_START` 之前，`rx1` 已经停在 `hp=00000038 tp=00000000 st=003e0000 misc=00008040`（`misc` bit 7 已清零）、`rx3=(hp=00000038 tp=00000000)`、`rx0=(hp=00000030 tp=00000000)`、`dst0=(hp=000000c0 tp=00000080 st=00b80040)`、`rx1 r0_extra (after-scan): 7c=deadc0de 80=deadc0de tp_addr=0147f318/00000010 8c=deadc0de 90=deadc0de 94=deadc0de cint=00040000/00000008`。
   - 随后于 `VDEV +10 ms`（`events 49`、8 条 post-start `0x7001`）命中原 `line#845`（`rx1 hp=0x3e tp=0`、`rx3=(0000003e 00000000)`、`dst0 hp=tp=0xc0`）。Q6 SRAM 指针对比表明 **`rx0_tp[@0147f30c]=00000030` 正常推进**，而 `rx1_tp[@0147f318]=00000000` 与 `rx3_tp[@0147f31c]=00000000` 始终停在 0（`dst0_hp[@0147f320]=000000c0`、`rx3_r0=e09424b0`）。
   - **结论**：56 B `HTT 0x0b` + MSI（`0x1b`/`0x1c`）、`HTT 0x25` 与原厂 DP MMIO（`0xa440a4`、`0xa446c0`、`0xa38004/0c/10`）均获固件接受并排除为 `line#845` 单因；问题已收敛至为何 `rx0` 能更新 `tp_addr` 而 `rx1`/`rx3` 在 Level 6 结束前即停止推进。

3. **回退验证**：`boot73` 与 `boot73b` 测后 `macos_esp` 均已恢复 Boot 58C `fd879a62bb6116e357b57271a7cf93c09078c35b03ea750b1e380cda67b9e4f4`（预/后 SHA-256 核对一致），Android `_a` 正常启动（`sys.boot_completed=1`）。

<a id="boot-74a-74b-prewmi4-单项隔离reo-后置编程与-rx0rx1rx3-38-字硬件状态对照实机结果"></a>
## Boot 74a / 74b `preWmi=4` 单项隔离、REO 后置编程与 `rx0`/`rx1`/`rx3` 38 字硬件状态对照实机结果

2026-12-13，`host-verified`（14 组主机 + 4 组 ASan/UBSan + Python 审计）+ `device-verified`（所有测试保持 `piano-reset-after=300`）。

1. **Boot 74a 仅开 `preWmi=4`（`../muyu-build/boot74a-prewmi-only/`，零重编复用 Boot 73 KC `3bcb29cd97ae849a9a0b23641be053c42c40b4bf722bf921d3a3395cb5279749`，`esp.img` `c4f55afe4636a9e8b2283f446aa3b6b48bdeacea935cb411f506218929d3e91c`，`piano-wifi-l6pre=3666879` `0x37f3bf`）**：
   - 打开 `kPreStockPreScan`（`preWmi=4`，`step 634` 发送双 `0x1d01f` + `0x4003 0xca=1/0xcf=0`）、关闭 `kPreStockPostHttParams`（`postWmi=0`）。
   - **零 `line#456` 断言**，`refill tail = 8222`、`WMI 0x4012 x1`，完整跑通 3 信道 Level 6 被动扫描（`15` BSS，`rxdma snap after-scan`: `rx1=(0x38, 0, st=003e0000, misc=0x8040)`, `rx3=(0x38, 0)`, `rx0=(0x30, 0)`, `dst0=(0xc0, 0x80)`），进入 Level 7 `VDEV_START` 后于 `+11 ms` 命中 `line#845`（`rx1 hp=0x3e tp=0`、`dst0 hp=tp=0xc0`、`rx0_tp[@0147f30c]=0x30`、`rx1_tp=0`、`rx3_tp=0`）。
   - **隔离结论**：`preWmi=4` 本身不触发 `line#456`（确认 `line#456` 仅由 `kPreStockPostHttParams`/`postWmi=4` 触发），也不消除 Level 7 `line#845`。

2. **Boot 74b（`../muyu-build/boot74b-rxdma-diag-offline/` KC `8c56c97cf3be5414ff9a75c693f936eafc8e794350c84263e55d821cb22a70cc`，`../muyu-build/boot74b-rxdma-diag/`，`esp.img` `4d0ac08e07da93823b56370ce64906e49412df21b723f62a69e1c10805d43243`，`piano-wifi-l6pre=16184255` `0xf6f3bf`）**：
   - 在 `0x36f3bf` 上新增 `kPreStockPostWmiReo`（`1 << 22`，`VDEV` 前补写 11 个原厂后置 REO 寄存器）与 `kPreStockSrngReset`（`1 << 23`，编程 DP SRNG 前写 `kRingMiscReset`），并扩展 `rxdma cmp`、`rxdma rx0/rx3/rx4 hw/pf`、`DP post-check` 与 Q6 `rx_ring[0/1/3].hw` 全 38 字（`+0x00..+0x94`）转储。
   - **首次 `boot74b`**：`DP pre-postWmiReo`（`+3433 ms`）实测 `gen=807bff0d ix0=66543211 ix2=21987321 ix3=73219873 pn=1 misc=0c000008 tcl=(00000c04 00fac688)`，证实 `WMI_INIT` 未覆盖原厂 DP MMIO；扫描后 `rxdma cmp` 显示正常推进的 `rx0`（`0x10->0x34`）与停滞的 `rx1`/`rx3`（`0x18->0x3c`）在扫描前后具有**完全一致的 `st=003e0000 misc=00008040 cint_st=00040000`**（排除 `misc=0x8040` 为 `rx1` 独有故障）。该次 3 信道扫描（`2437=0`）未捕获目标 AP 信标（`no matching AP in scan`，`stage 701/718` 退出，未触发 `VDEV_START`）。
   - **复测 `boot74b-retry1`（同 KC/ESP）**：`before-scan` 时 `dst0=(0,0,st=00f80000)` 且 `rx0/rx1/rx3` 均尚为 `misc=000080c0`，至 `after-scan` 时三环同步转为 `misc=00008040`（`rx0 0x30`, `rx1/rx3 0x38`, `dst0 0xc0/0x80`）；在 `2462 MHz` 匹配目标 AP（`14` BSS），`VDEV_START` 后于 `+12 ms` 仍命中 `line#845`。
   - **关键 `rx0` vs `rx1` vs `rx3` BAR0 + 38 字 `.hw` 对照（`boot74b-retry1` 故障现场）**：
     * `rxdma rx0 hw/pf`：`r2 hp=00000000 tp=00000000`（`empty=1 pf_tmr=1`，`rx0_tp[@0147f30c]=00000030`），`q6 rx_ring[0].hw` `[+34]=00000001 [+38]=00000001 [+3c]=0000003e [+40]=00000030 [+70]=00040000 [+94]=00000010`。
     * `rxdma rx1 hw/pf`：`r2 hp=0000003e tp=00000000`（`empty=0 pf_tmr=1`，`rx1_tp[@0147f318]=00000000`），`q6 rx_ring[1].hw` `[+34]=00000000 [+38]=00000000 [+3c]=003e003e [+40]=00000000 [+70]=00080000 [+94]=00000040`。
     * `rxdma rx3 hw/pf`：`r2 hp=0000003e tp=00000000`（`empty=0 pf_tmr=3`，`rx3_tp[@0147f31c]=00000000`），`q6 rx_ring[3].hw` `[+34]=00000000 [+38]=00000001 [+3c]=003e003e [+40]=00000000 [+70]=00080000 [+94]=00000040`。
     * `rxdma rx4 hw`：`r2 hp=000007fe tp=00000000 st=002007de misc=000080c2`；`DP post-check` 保持 `ix0=66543211 ix2=21987321 ix3=73219873 remap=0/0 pn=1 tclA4=0xc04 tcl6C0=0xfac688`。排除 `kPreStockPostWmiReo` 与 `kPreStockSrngReset` 消除 `line#845`，并将硬件差异锁定到 `rx0` 与 `rx1`/`rx3` 的 `.hw[+34/+38/+70/+94]`。

3. **回退验证**：`boot74a`、`boot74b` 与 `boot74b-retry1` 每次测试后均已恢复 `macos_esp` 至 Boot 58C `fd879a62bb6116e357b57271a7cf93c09078c35b03ea750b1e380cda67b9e4f4`（预/后 SHA-256 核对一致），Android `_a` 正常启动（`sys.boot_completed=1`）。

<a id="boot-6274-rxdma-时间线复核离线"></a>
## Boot 62–74 RXDMA 时间线复核（离线）

由 [`tools/wifi/rxdma/wifi-rxdma-timeline.py`](../../../tools/wifi/rxdma/wifi-rxdma-timeline.py)（`python3 tools/wifi/rxdma/wifi-rxdma-timeline.py --check`，解析 Boot 62–74b-retry1 共 18 份日志，零未解析项）复核得到以下事实与推断：

1. **BAR0 R2 与 Q6 SRAM 矛盾（已证实）**：
   - `boot73b` 与 `boot74a` 中，`rx0` 在 `BAR0 R2` 读回 `hp=0x30 tp=0x0`，但同一时刻 `Q6 SRAM rx0_tp[@0147f30c]=0x30`。
   - `boot74b-retry1` 中，`rx0` 在 `BAR0 R2` 读回 `hp=0x0 tp=0x0`，而 `Q6 SRAM rx0_tp[@0147f30c]=0x30`。
   - 这证明对固件内部维护的 `rx0`/`rx1`/`rx3` ring 而言，`BAR0 R2` 读回为 `0` 并不能证明硬件 `R2_TP` 寄存器本身停留在 `0x00000000`；此前 Boot 66 据 `BAR0 R2_TP=0` 作出的硬件寄存器结论不可靠（仅 `Q6 SRAM tp_addr` 确实停在 `0`）。
2. **`line#845` 断言前帧数规律（已证实）**：
   - 所有含 `dst0` 统计的 `line#845` 日志都在 **22–27 帧**（`dst0_hp / 8`：`boot64` 27、`boot65` 27、`boot66` 25、`boot67` 24、`boot68` 22、`boot71b-retry1` 27、`boot72` 26、`boot73b` 24、`boot74a` 24、`boot74b-retry1` 24）时触发 `rx1` 的 `line#845` 断言。
   - 相反，开启 `postWmi=4` 的 `boot69`/`boot70`/`boot71-retry1`（0 帧）与 `boot73`（4 帧，`rx0_tp=8`）均未走到 `line#845`，而是提前停在 `line#456`。
   - **推断**：32 槽位的 `rx1` 初始挂接 12 个 buffer（`hp=0x18`），随着收包再补充 ~20 帧使写指针与旧未消费位置追尾（`003e003e`）后触发 `line#845`。
3. **`rx1.hw` `+0x38` 与 `+0x94` 状态变化（事实 + 推断）**：
   - **已证实**：在 `line#456` 停机的 `boot69`/`boot70`/`boot71-retry1`/`boot73` 中，`rx1.hw` 的 `+0x38` 均为 `1`、`+0x3c` 分别为 `00180016` / `0020001e`、`+0x94` 分别为 `0x18` / `0x20`；而在所有采得 `38-word` 的 `line#845` 日志（`boot64..68`/`boot71b-retry1`/`boot72`/`boot73b`/`boot74a`/`boot74b-retry1`）中，`rx1.hw` 均变为 `+0x38=0`、`+0x3c=003e003e`、`+0x94=0x40`。
   - **已证实**：`boot74b-retry1` 三环同屏对比中，`rx0`（已消费 `tp=0x30`）为 `+0x38=1, +0x3c=0000003e, +0x40=0x30, +0x74=00040000, +94=0x10`，而 `rx1`/`rx3`（`tp=0`）为 `+0x74=00080000, +94=0x40`（其中 `+0x74` 已由 `amss20.bin` 逆向确认为四分之一 ring 阈值，而非此前误读的 `[+70]` 中断掩码；详见 [`docs/wifi/WIFI-QWZ-RXDMA.md`](WIFI-QWZ-RXDMA.md#8-rx_ring-hw-字段与-idx0idx1-分叉离线)）。
   - **推断**：`+0x94` 数值恒等于各环已投递但未消费的字数 `hp_posted - tp`（`0x18 - 0`、`0x20 - 0`、`0x40 - 0`、`0x40 - 0x30 = 0x10`）。

<a id="boot-75-rddm-q6-sram-定点转储与-android-hram-对照实机结果"></a>
## Boot 75 RDDM Q6-SRAM 定点转储与 Android HRAM 对照（实机结果）

1. **构建与单变量设计**：
   - 新增默认关闭的 `piano-wifi-q6dump=<mask>`（[`WifiRddm.h::rddmDumpSramRows`](../../../drivers/soc/wifi/PianoWifi/WifiRddm.h) + [`PianoWifi.cpp::dumpQ6SramCrash`](../../../drivers/soc/wifi/PianoWifi/PianoWifi.cpp) + `noteDrain()` 节流），14 组主机测试（含 `testRddmSramRows()`）+ 4 组 ASan/UBSan + 7 项离线 Python 审计全过。
   - 持久内核集合归档 `../muyu-build/boot75-q6dump-offline/`：`kernelcollection-persistent.bin` SHA-256 `2903fbcf17697eb1fe52c3cf007de9a210b0300593fcb0df756093360a5ae65c`（`78 entries and 321 private segments`、`0 problem slots`）。
   - Boot 75 镜像归档 `../muyu-build/boot75-q6dump/`：`esp.img` `11eb678cc901962f391ed1989d016901e18b8f67315aeef5d5e045914d27c8fb`、`esp.simg` `7982ea70...`、`BOOT.BIN` `5c9df3e9...`、`boot-esp-persistent.img` `32b43a7c...`；启动参数沿用 Boot 74b（`piano-wifi=7 l6pre=16184255 l6rxsel=2 rxhash=2 rxhash-postvdev=1 l7=7999 wmiinit-ext=16 qmi-stock=1 piano-reset-after=300`），唯一新增 `piano-wifi-q6dump=7`（开启 `hram`/`rxhw`/`region`/`allow`）。
   - 私有日志：`../muyu-private-dump/boot75-xnu.log`（`318583 B`，SHA-256 `d97caf1346fcec6b219e09032da09c963e711dc5a8ea9aa344dd8657eaf16354`）与 `boot75-wifi.log`（`176018 B`，SHA-256 `55b7fd5032e5446ddc70a1a9a0784a252294434957476d71adde51f4329b32c8`）。

2. **实机现象与 `q6dump` 采集完整性（已证实）**：
   - Level 6 扫描于 `+800 ms`（`ring snap 7`、`stage 613`、`refill tail 8222`）触发原 `line#845` 断言（`cmnos_thread_patch.c:1240:0x400Asserted in:0x1c01bfc:0x1cbbedc, line#845`），`dst0 hp=tp=0xa8`（21 帧）；`rx0` 再次复现 `BAR0 R2 hp=0x3a tp=0x0` vs `Q6 SRAM rx0_tp[@0147f30c]=0x2a`（[`tools/wifi/rxdma/wifi-rxdma-timeline.py`](../../../tools/wifi/rxdma/wifi-rxdma-timeline.py) `--check` 零未解析项），`rx1_tp[@0147f318]=0`、`rx3_tp[@0147f31c]=0`。
   - 四段 `q6dump` 全部 **零丢行（`dropped 0`）**：
     - `hram`（`0x0147f000..0x0148e000`）：`355 rows, 1565 zero rows skipped, dropped 0`
     - `rxhw`（`0x015189e0..0x01519840`）：`115 rows, 0 zero rows skipped, dropped 0`
     - `region`（`0x01561800..0x01561e00`）：`48 rows, 0 zero rows skipped, dropped 0`
     - `allow`（`0x01533940..0x01533a40`）：`8 rows, 0 zero rows skipped, dropped 0`

3. **与 Android Phase A HRAM 对照结果（[`tools/wifi/firmware/wifi-q6dump-compare.py`](../../../tools/wifi/firmware/wifi-q6dump-compare.py)，已证实）**：
   - **HRAM 环指针区（`0x0147f2c0..0x0147f340`）**：
     - macOS 仅 `0x0147f308=0x14`、`0x0147f30c (rx0.m0)=0x2a`、`0x0147f320 (dst0_hp)=0xa8` 非零；
     - Android 上非零且活跃推进的 `0x0147f318 (rx1.m0: 0x06→0x14)`、`0x0147f31c (rx3.m0: 0x14→0x22)`、**`0x0147f338 (rx2.m0: 0x0a6e→0x0ac2)`**、MAC1 诸环（`rx0.m1` `0x314=0x22`、`rx1.m1` `0x324=0x10`、`rx3.m1` `0x328=0x10`、`rx2.m1` `0x33c=0x12`）及 `0x0147f2cc..0x0147f300` 在 macOS 上全部为 `0`。
   - **静态差异（Android `t0 == post != macOS` 共 `1970` 字）亮点**：
     - `0x0147f000`（`0` vs `0x01439148`）、`0x0147f508`（`0x01000401` vs `0x01070401`）、`0x0147f58c`（`0x500` vs `0x600`）、`0x0147fca4`（`0` vs `1`）、`0x0147fdc0`（`0x107` vs `0x10107`）；
     - `0x0147fe24..0x0147fee8` 与 `0x0148035c..0x014803ec`（Android 有 4 组 `0x01276b6c` + `1` + `0xffff0000` 项）在 macOS 全为 `0`；`0x0148013c..0x014801d4` 4 组结构/回调指针与 Android 不同。
   - **完整双 MAC `rx_ring`/`dst_ring` `.hw` 表（`0x015189f8` / `0x01519250`）**：
     - `rx0.m0` (`+20=0147f30c, +38=1, +3c=003a0038, +40=2a, +74=00040000, +94=10`)、`rx0.m1` (`+20=0147f314, +3c=00100000, +40=0, +94=10`)；
     - `rx1.m0` (`+20=0147f318, +38=0, +3c=003e003e, +40=0, +74=00080000, +94=40`)、`rx1.m1` (`+20=0147f324, +38=1, +3c=00180016, +94=18`)；
     - `rx2.m0/m1`（`+20=0147f338/33c, +3c=1ffe0402, +40=0, +70=00400000, +74=04000000, +90=2000, +94=2000`）；
     - `rx3.m0` (`+20=0147f31c, +38=1, +3c=003e003e, +40=0, +94=40`)、`rx3.m1` (`+20=0147f328, +3c=00180000, +94=2`)；
     - `rx4.m0/m1`（`+20=9982ee1c/9982ee34, +90=800, +94=0`）；`dst0.m0`（`+70=a8, +90=100, +94=40`）、`dst0.m1`、`dst2.m0`。
   - **区段表（`0x01561820`）与白名单（`0x01533950`）实机核验**：静态表中的 12 个定址项全部 `MATCH`，并实测补全 `CMEM` 大小 `0xd000`、`HWIO` 大小 `0x04000000`、动态 `AMSS`（`0x01457750/0x7800`）与 `SRAM_CLADE`（`0x01748000/0x7000`）；`allow` 呈现 `init=0, enable=0`（16 项全 0，符合未收到 `athdiag` QMI 调用前的未初始化状态）。
   - **推断**：`0x0147f338`（`rx2.m0`）与 `0x0147f318/31c`（`rx1/rx3`）同时停在 `0` 以及 HRAM 静态区（如 `0x0147f508`/`0x0147fe24..`/`0x0148013c..`/`0x0148035c..`）多处为 `0`，提示不仅是 `rx1`/`rx3`，Q6 侧某类 RX 消费/状态路径（或某个主机初始化状态位）在断言前尚未进入 Android 同等的激活态，值得先离线逆向上述具体 HRAM 偏移的读写者再决定下一轮修复。

4. **回退验证**：实机测试后已执行 `run.zsh restore`，`macos_esp` 已恢复至 Boot 58C `fd879a62bb6116e357b57271a7cf93c09078c35b03ea750b1e380cda67b9e4f4`（完整 SHA-256 核对一致），Android `_a` 正常启动（`sys.boot_completed=1`）。

<a id="boot-76-rxdma-88-字控制块ring_misc-阶段时序与-rx3bufhalmac-转储实机结果"></a>
## Boot 76 RXDMA 88 字控制块、RING_MISC 阶段时序与 rx3buf/halmac 转储（实机结果）

1. **单次受控诊断设计与构建（零写入、默认关闭）**：
   - 在 [`WifiDp.h`](../../../drivers/soc/wifi/PianoWifi/WifiDp.h) 与 [`PianoWifi.cpp`](../../../drivers/soc/wifi/PianoWifi/PianoWifi.cpp) 新增默认关闭的纯只读诊断开关 `piano-wifi-rxdmadiag=1`（`dpReadRxdmaCtl88` 避开 7 个 `0xdeadc0de` 空洞共 81 次 BAR0 读回；`dpReadRxdmaStageSnap` 15 次只读采样）及 `piano-wifi-q6dump` bit 3（`8u`，新增 `rx3buf` `0x014a9880..0x014aa900` 132 行 + `halmac` `0x015345e0..0x01534620` 2 行 + 解引用 `halmac0`/`halmac1` 各 1 行）；[`tests/dp_host.cpp`](../../../drivers/soc/wifi/PianoWifi/tests/dp_host.cpp) 补充空洞跳过与零写入单元测试。
   - 持久内核集合归档 `../muyu-build/boot76-rxdmadiag-offline/`：`kernelcollection-persistent.bin` SHA-256 `d9387ab9804f55958e8baa89b9ec0f50e52132a1cdb3bf27edc515259110c625`（`78 entries and 321 private segments`、`0 problem slots`）。
   - Boot 76 镜像归档 `../muyu-build/boot76-rxdmadiag/image/`：`esp.img` `d52d4de0a65d7ad6a00ae4e3557f664bf88e568ade52a7ba79cc196d87ee3fd5`、`BOOT.BIN` `5a18fdbc...`；启动参数沿用 Boot 74b，仅增加 `piano-wifi-q6dump=11 piano-wifi-rxdmadiag=1`（`boot-args.txt` `31975b68...`）。
   - 私有日志：`../muyu-private-dump/boot76-xnu.log`（`330,759 B`，SHA-256 `07a35769...`）与 `boot76-wifi.log`（`208,073 B`，SHA-256 `c783a485...`）；所有 `q6dump`（`hram` 368 行、`rxhw` 115 行、`rx3buf` 132 行、`halmac` 2 行、`halmac0` 1 行、`halmac1` 1 行）全部 **`dropped = 0`**，[`tools/wifi/rxdma/wifi-rxdma-boot76-compare.py`](../../../tools/wifi/rxdma/wifi-rxdma-boot76-compare.py) `--check` 全部通过。

2. **实机核心证实项（已证实）**：
   - **88 字 RXDMA 控制块 87/88 逐位一致，唯一持久差异为 `0x00944090` bit 16**：
     - `post-wmi-ready`（`+2462 ms`，发 `HTT 0x0b/0x0c` 之前）：**76/88** 字已与 Android 基准一致（含全部 11 个硬件复位/早期 ROM 初值字及全部 14 个 `0x0007ffff/0x0000ffff` 35 位掩码）；仅 12 字不同（11 个由主机 `HTT 0x0b/0x0c` 写入的字 + `0x00944090 = 0x00060a3f`）。
     - `post-htt-rxsel`（`+2545 ms`）、`before-scan`（`+2865 ms`）与 `fail-state`（`+5942 ms`）：**87/88 字与原厂 Android 100% 逐位一致**，**唯一差异仅 `0x00944090`：`0x00060a3f`（macOS，bit 16 = 0）vs `0x00070a3f`（Android，bit 16 = 1）**。
     - `after-scan`（`+4041 ms`）`0x00944078` 短暂读为 `0x00000001`（bit 5 = 0），至 `fail-state` 恢复 `0x00000021`（bit 5 = 1），实证 `4078` bit 5 为动态只读硬件状态位。
   - **7 阶段 `RING_MISC` bit 7（`SRNG_IS_IDLE`）与 `SRNG_STATUS` 时序**：
     - `post-wmi-ready`（`step=633, dst0_hp=0`）：`rx0/rx1/rx3/dst0/m1_rx1` 全为 `0x000080c0`（`IDLE`），`st(rx0=002e0010, rx1=00260018, rx3=00260018)`（等待 `4078` bit 0 置 1）。
     - `post-htt-srng`（`step=631, dst0_hp=0`）与 `post-htt-rxsel`（`step=635, dst0_hp=0`）：`4078: 0x20→0x21`，初始条目被预取（`st → 0x003e0000`，与 Android `h_r0_rx0/1/3m0.bin` 一致），`rx2/rx4 → 0x80c2`，但 **`rx0/rx1/rx3` 仍保持 `0x000080c0`（`IDLE`）**——排除 `HTT 0x0b/0x0c` 导致 `!IDLE`。
     - `before-scan`（`step=607, dst0_hp=0x10` = 已收 2 帧）起至 `first-non-idle`（`dst0_hp=0x20`）、`after-scan` / `fail-state`（`dst0_hp=0xd8` = 27 帧）：**首帧空口到达 MAC0 后** `rx0/rx1/rx3` 同步跌至 `0x00008040`（`!IDLE`），而 `dst0`（`0x004080c0`）、`rx2/rx4`（`0x000080c2`）及零帧的 `m1_rx1`（`0x000080c0`）始终保持 bit 7 = 1。
   - **同机 `rx3.m0` vs `rx3.m1` 实证硬件消费了全部 27 帧 `rx1`/`rx3`，仅缺 `rx1_tp`/`rx3_tp` 写回**：
     - `dst0_hp[@0147f320]=0xd8`（27 帧）与 `rx0_tp[@0147f30c]=0x36`（27 帧）1:1 相等，且 `dst0.m0` 全部 `frame[0..26]` 严格按 `i % 12` 轮转引用 `rx3.m0` 12 个缓冲（`2.25` 圈，`frame[27..31]` 全 0）。
     - 12/12 个 `rx3.m0` 128 B 缓冲（`0x014a9880..0x014a9e00`）均携带硬件写入的 `hdr[3]=0x00010000`、精确匹配 `rx1.m0[0..11]` 的缓冲低 16 位 + `W1` cookie 与非零帧长标志（被 Q6 回收器 `0x01e5416c` 仅复写 `+0x22` 高半字为 `0x1234`），而同机 0 帧的 `rx3.m1`（`0x014aa300..0x014aa880`）12/12 仍保持未触碰初值 `hdr[3]=0`、`s0=(12340000,0,0,0)`、`s1=12340000`。
     - 因 `rx1_tp[@0147f318]=0`、`rx3_tp[@0147f31c]=0`，Q6 仅能重投 19 次（`12+19=31` 槽 `hp=0x3e`，`slot[31]=0`），于 Level 7 `VDEV_START +6 ms` 在 `hal_srng[2]`（`rx1.m0`）持锁状态（`+0x38=0`）触发 `line#845`。
   - **`halmac0/1` 实机读数闭环 `0x00944090` bit 16**：`[0x015345f8]=0x01569f50`、`[0x015345fc]=0x0156a068`，两者 `word[1]` 均为 `0x00480001`（`byte_06=0x48`，bits `[2:1]=0`），与 `whalReset`（`0x017a2490`）每次切信道调 `0x01369bd8(hal_mac, (byte_06>>1)&3)` 将 `0xe0944090` 维持在 `0x00060a3f` 完全一致（详见 [`docs/wifi/WIFI-QWZ-RXDMA.md` 第 19 节](WIFI-QWZ-RXDMA.md#19-boot-76-macos-vs-android-88-字-rxdma-控制块实机对平与唯一差异-0x00944090-bit-16device-verified)）。

3. **回退验证**：单次 Boot 76 采样后已立即执行 `run.zsh restore`，`macos_esp` 已恢复至 Boot 58C `fd879a62bb6116e357b57271a7cf93c09078c35b03ea750b1e380cda67b9e4f4`（完整 SHA-256 核对一致），平板已安全停在 Android `_a`（`sys.boot_completed=1`）。

<a id="boot-77-umac-h2h30xe09091929395实机只读采样与-9-处精确差集实机结果"></a>
## Boot 77 UMAC H2+H3（0xe090/91/92/93/95）实机只读采样与 9 处精确差集（实机结果）

1. **单次受控构建与镜像归档**：
   - 持久内核集合归档 `../muyu-build/boot77-umac-h2h3-offline/`：`kernelcollection-persistent.bin` SHA-256 `ddd9af0eb30e3d5c938beb500c93ece77a2c0742ad00e389e2443c126e150678`（`90 entries and 369 private segments`、`0 problem slots`、`com.unixnu.driver.PianoWifi: linked`）。
   - Boot 77 镜像归档 `../muyu-build/boot77-umac-h2h3/image/`：`esp.img` `9983a840fea50ffe4d38a599606b8543cb994514b846f7f143b2a770b568fd21`、`BOOT.BIN` `88caa057...`；在 Boot 74b 启动参数基础上仅追加 `piano-wifi-q6dump=27 piano-wifi-rxdmadiag=3`（`boot-args.txt` `b7bf5f8d...`）。
   - 私有日志：`../muyu-private-dump/boot77-xnu.log`（`252,174 B`，SHA-256 `bee11e68...`）与 `boot77-wifi.log`（`106,382 B`，SHA-256 `4bb6e7b0...`）；[`tools/wifi/boot/wifi-boot77-umac-compare.py`](../../../tools/wifi/boot/wifi-boot77-umac-compare.py) `--selftest --check --log ../muyu-private-dump/boot77-wifi.log` 全项通过。

2. **实机核心证实项（已证实）**：
   - **266/275 个安全 UMAC/RXOLE 字在扫前即与 Android H2+H3 逐位一致**：`before-scan` 阶段（`dst0_hp=0`）完整采得全部 `47` 行 / `376` 字，全部 `101` 个硬件洞均按 `0xdeadc0de` 安全跳过；**`0x009030a4` 已读为 `0x0000003f`（`bit0 = 1`，与 Android 完全一致）**，且 **`0xe093` 与 `0xe095` 域 100% 一致（0 差异）**。
   - **全部精确 9 处差异收敛**：仅 `u_3080+04`（`0x00903084`: `0x00007fff` vs `0x00000000`，关联 `0x013643e4` 掩码检查）、`u_c000+0c`（`0x0090c00c`: `0` vs `0x00004000`，关联 `0x018d3fbc` `setbit(#14)`）、`u_f000+08`（`0x0090f008`: `0` vs `0x00000008`，关联 `0x018d3fb8` `= 8`）、`r91_e000+0c`（`0x0091e00c`: `0x000be008` vs `0x000be009`）、`r91_f000+14`（`0x0091f014`: `0x000000d4` vs `0x00000000`）、`r92_1000+00` 与 `r92_4000+00`（`0x00921000`/`0x00924000`: `0x00231080` vs `0x00231020`，关联 `0x01888798..8828`）、`r92_1080+08`（`0x00921088`: `0x00000fff` vs `0x00000aaa`）和 `r92_1200+3c`（`0x0092123c`: `0x00610073` [`r1==2`] vs `0x00610070` [`r1==0` at `0x01888798`]）。
   - **扫描完成与写回缺失复现**：Level 6 扫描正常结束（`13` 个 BSS，`after-scan` `dst0_hp=0x000000c0 / tp=0x00000080` 共 24 帧，`rx1_tp=rx3_tp=0` 仍恒 0）；因环境未匹配到目标测试 AP（`step 701` 等待配置超时 `10016 ms`），未触发 `VDEV_START` / RDDM，因此 `fail-state` 0 行且未产出 `q6dump clkvote`/`clkobj`（详见 [`docs/wifi/WIFI-QWZ-RXDMA.md` 第 30 节](WIFI-QWZ-RXDMA.md#30-boot-77-实机只读采样umac-h2h3-266275-一致与-9-处精确差集device-verified2026-12-14)）。

3. **回退验证**：单次 Boot 77 采样后已立即执行 `run.zsh restore`，`macos_esp` 已恢复至原 `bt-stage3-l4` 镜像（完整 SHA-256 `4936e8e93a21b593a3203064536305805ebb158a65c2ea9b882b6bfa54c22431` 实机核对一致），平板已安全停在 Android `_a`（`sys.boot_completed=1`）。

<a id="boot-78-h4wmacrxpcu-wbm-0xe090-剩余-4-块与-799bb82-实机采样结果"></a>
## Boot 78 H4（WMAC/RXPCU + WBM + 0xe090 剩余 4 块）与 `799bb82` 实机采样结果

1. **单次受控构建与镜像**：
   - 持久 KC 归档 `../muyu-build/boot78-h4-rxpcu-offline/`：`kernelcollection-persistent.bin` SHA-256 `411d2dd5d582d3595dab8330ad6dfbada5c3fb9aa1fab9dd43e4cee58497673a`（含 `799bb82` 主机修复与 `rxdmadiag` bit 2，基于纯净 `HEAD` 工作树构建，`78 entries and 321 private segments`、`0 problem slots`）。
   - Boot 78 镜像包归档 `../muyu-build/boot78-h4-rxpcu/image/`：`esp.img` `8052cca339e4677f29db5d15f4312519f5f9f5832fff749c7ecf580113ac53fd`、`BOOT.BIN` `5ec1b555...`（Boot 74b 参数 + `piano-wifi-q6dump=27 piano-wifi-rxdmadiag=7`）。
   - 私有日志：`../muyu-private-dump/boot78-xnu.log`（`254,360 B`, `30c10808...`）与 `boot78-wifi.log`（`112,535 B`, `a0cc60d2...`）。

2. **实机核心证实项（[`docs/wifi/WIFI-QWZ-RXDMA.md` 第 41 节](WIFI-QWZ-RXDMA.md#41-boot-78-实机采样结果h2-剩余--wbm--wmac-rxpcu-17-块与-799bb82-对平device-verified2026-12-14)）**：
   - **`799bb82` 生效**：[`tools/wifi/boot/wifi-boot77-umac-compare.py`](../../../tools/wifi/boot/wifi-boot77-umac-compare.py) 实测 H2+H3 `before-scan` 从 `266/275`（9 差）收敛为 **`267/275`（8 差）**，`0x0092123c` 已变为 Android 同值 **`0x00610073`**。
   - **H4 17 块实机对齐与精确差集**：[`tools/wifi/boot/wifi-boot78-h4-compare.py`](../../../tools/wifi/boot/wifi-boot78-h4-compare.py) 实测 `before-scan` `37` 行 / `296` 字 / `9` 洞全齐，**`257/287`** 一致、`30` 差集（MAC0 `+c384=0x3200`, `+c5a0=[-1×4,1]`, `+ca5c=0x5d0c245e [bit31=0]`, `+cdd0=0x0703402d`, `+cdd4=0` 与 Android 一致；新发现 **`903000=0x20/903038=0`、`a3_00f0=0x21/a3_011c=0x1a1a0101/a3_4074=4/a3_8030=3`、双 MAC `c388=0x1000`、`m0_c4f4=0x333/c4fc=9`** 及 MAC1 未建 VDEV 态 `ca5c=0x8d000000`）。
   - **扫描态与回退**：Level 6 扫描完成（`14` BSS，`after-scan` `dst0=0xc0/0x80` 共 24 帧，`rx1_tp=rx3_tp=0`），`step 701` 无 AP 退出未进 RDDM；已执行 `run.zsh restore`，`macos_esp` 恢复为原镜像 `1928c8dca66a1eb0d6ac1bc9255853a36d8764220919cfc6de54d0f7a3342840` 并干净停在 Android `_a`（`sys.boot_completed=1`）。

<a id="boot-79-piano-wifi-q6peek1qmi-0x0030-q6-r2tp_area实机采样结果"></a>
## Boot 79 `piano-wifi-q6peek=1`（`QMI 0x0030` Q6 `R2`/`tp_area`）实机采样结果

1. **单次受控构建与镜像**：
   - 持久 KC 归档 `../muyu-build/boot79-q6peek-dp23-offline/`：`kernelcollection-persistent.bin` SHA-256 `c2e89c50ed9857c791f4cfe032e35c5d542dcb5e45a24ad581ab3f26c5a083a7`（基于 `1ecb6fb` 纯净分离工作树构建，`78 entries and 321 private segments`、`0 problem slots`）。
   - Boot 79 镜像包归档 `../muyu-build/boot79-q6peek-dp23/image/`：`esp.img` `a1b80dde0304a2d57a5975256f1a59d146433e0e816410878673589fb0f82693`、`BOOT.BIN` `ade29878...`（Boot 74b 参数 + `piano-wifi-q6dump=27 piano-wifi-rxdmadiag=7 piano-wifi-q6peek=1`，`dp-full23=0`）。
   - 私有日志：`../muyu-private-dump/boot79-xnu.log`（`258,134 B`, `9f56081a...`）与 `boot79-wifi.log`（`114,545 B`, `c498f02a...`）。

2. **实机核心证实项（[`docs/wifi/WIFI-QWZ-RXDMA.md` 第 45 节](WIFI-QWZ-RXDMA.md#45-boot-79-q6peek-qmi-0x0030-实机采样结果与新关键反常device-verified2026-12-14)）**：
   - **`QMI 0x0030` 实机 2 ms 取回完整 Q6 `0xe0943000` 与 `0x0147f300`**：Level 6 `before-scan`（`13 BSS / 24 帧`前）与 `after-scan`（`step 629` 扫描完成、`step 701` 无 AP 退出且无 RDDM）均在 `2 ms` 内以 `rc=0` 采回 `128 B` `r2` 与 `64 B` `tp`。
   - **扫描后实时 `tp_area`（无 RDDM 获取）**：`0x0147f308=0x14`、`rx0_tp(@0147f30c)=0x20`（`16` 帧）、`rx1_tp(@0147f318)=0`、`rx3_tp(@0147f31c)=0`、`dst0_hp(@0147f320)=0xc0`（`24` 帧）。
   - **新关键反常——连已工作且写入 `rx0_tp=0x20` 的 `rx0`，其 Q6 HWIO `R2.tp`（`0xe094302c`）亦读 `0`**：`after-scan` 经 `QMI 0x0030 mem_type=0x0c` 在 Q6 侧直读 `0xe0943000..7f` 时，`dst0` 可读 `hp=0xc0 / tp=0x80`，`rx0/rx1/rx3` `R2.hp` 分别推进为 `0x30/0x38/0x38`，但 **`0xe094301c(rx1)`、`0xe094302c(rx0)`、`0xe0943054(rx3)` 全部读为 `0x00000000`**（对比 Android `h_r2_b.bin` 上三者分别为 `0x3c/0x34/0x14`）。[`tools/wifi/boot/wifi-boot79-q6peek-compare.py`](../../../tools/wifi/boot/wifi-boot79-q6peek-compare.py) 与 [`tools/wifi/boot/wifi-boot-matrix.py`](../../../tools/wifi/boot/wifi-boot-matrix.py) 全通过。
   - **回退验证**：已立即执行 `run.zsh restore`，`macos_esp` 恢复为测前 `usb-stage6-ir12-fix` 镜像（完整 SHA-256 `1ace86fd9f290fe048f29134af7585a052f0a8d84e7c04eb80e38afd78cf18c7` 实机核对一致），平板干净停在 Android `_a`（`sys.boot_completed=1`）。

<a id="boot-79bpiano-wifi-q6peek1-piano-wifi-dp-full231实机采样结果"></a>
## Boot 79b（`piano-wifi-q6peek=1 piano-wifi-dp-full23=1`）实机采样结果

1. **单次受控镜像与日志**：
   - 复用同份持久 KC `c2e89c50ed9857c791f4cfe032e35c5d542dcb5e45a24ad581ab3f26c5a083a7`，Boot 79b 镜像包归档 `../muyu-build/boot79b-dp-full23/image/`：`esp.img` `09ac6ee883167419e64dfbee2504e29c18261aa64d54c93686eca529170bcbc8`、`BOOT.BIN` `ab92068f...`（Boot 79 参数仅追加 `piano-wifi-dp-full23=1`）。
   - 私有日志：`../muyu-private-dump/boot79b-xnu.log`（`263,193 B`, `c07c1371...`）与 `boot79b-wifi.log`（`114,662 B`, `847fdfda...`）。

2. **实机核心证实项（[`docs/wifi/WIFI-QWZ-RXDMA.md` 第 47 节](WIFI-QWZ-RXDMA.md#47-boot-79b-dp-full231--q6peek1-实机采样结果device-verified2026-12-14)）**：
   - **`dp-full23=1` 与 `CE4=256` 完整实机生效**：`6 pipes: ... ce4=256`（Boot 79 为 `32`）、`DP phase 1 done: 11/13 blocks, 508 writes`（Boot 79 为 `485` 写，新增 `TCL4` `0xa44a68..9c` 与 `WBM2SW5` `0xa35060..84`）、`DP phase 2` 扩展 `REO2SW1-8`（`0xa384e4..8850`），`full23 1` 全程零 SMMU/MHI/WMI 异常。
   - **扫描态、UMAC/H4 与 `q6peek` 对照**：`before-scan` H2+H3（`47/47` 零新增差异）与 H4（`257/287`，`30` 差）；被动扫描（`13 BSS / 24 帧`，`step 701` 无 AP 退出）`after-scan` `q6peek`（`3 ms`/`2 ms` `rc=0`）仍返回 `0x0147f308=0x14, rx0_tp=0x20, rx1_tp=0, rx3_tp=0, dst0_hp=0xc0`，`r2 @e0943000` 亦与 Boot 79 逐字一致——**正式排除“主机 DP 17 环 vs 23 环 / `CE4_SRC` `32` vs `256`”为 `rx1_tp=rx3_tp=0` 根因**。[`tools/wifi/boot/wifi-boot79-q6peek-compare.py`](../../../tools/wifi/boot/wifi-boot79-q6peek-compare.py) 与 [`tools/wifi/boot/wifi-boot-matrix.py`](../../../tools/wifi/boot/wifi-boot-matrix.py) 全通过。
   - **回退验证**：已立即执行 `run.zsh restore`，`macos_esp` 恢复为测前 `usb-stage6-ir12-fix` 镜像（完整 SHA-256 `1ace86fd9f290fe048f29134af7585a052f0a8d84e7c04eb80e38afd78cf18c7` 实机核对一致），平板干净停在 Android `_a`（`sys.boot_completed=1`）。

<a id="boot-81bpiano-wifi-fwlog3sendini1-q6-0x1d011-diag-捕获q6peek1实机采样结果"></a>
## Boot 81b（`piano-wifi-fwlog=3`：`sendIni=1` + Q6 `0x1d011` diag 捕获、`q6peek=1`）实机采样结果

1. **单次受控测试、备份与恢复**：
   - 同份 KC `354404f4b4150d3d109d03822e91b039bceb6fa668007088f923d061936c85eb` 下刷入 `../muyu-build/boot81b-fwlog/image/esp.simg`（`esp.img` `f170159b20049fb23a21a43714640c1fb363f0b4f55c39e619dbb22e189b0fb4`，仅新增 `piano-wifi-fwlog=3`）。
   - 私有日志：`../muyu-private-dump/boot81b-xnu.log`（`259,437 B`, `561c665f2640407d2c81c2fd21a3b827d2c536583321090306e2ae6c335804dc`）与 `boot81b-wifi.log`（`119,492 B`, `781c4a2e858322af2df51099cae7c64c5962dbe4a9201afb7dcf6ff964d05da0`）。
   - 测后已立即执行 `run.zsh restore`，将 `macos_esp` 恢复至原 SHA-256 `f5cb9e74416b4d135eec522af346eb37df640c0205a0099e1024ddb7273ecf6a`，平板回到 Android `_a`（`sys.boot_completed=1`）。

2. **实机核心证实项（[`docs/wifi/WIFI-QWZ-RXDMA.md` 第 62 节](WIFI-QWZ-RXDMA.md#62-boot-81b-实机结果piano-wifi-fwlog3sendini1--q6-0x1d011-diag-有界捕获与-q6peek1device-verified2026-12-14)）**：
   - **QMI `0x002f` INI 与 `0x1d011` diag 首次实机闭环**：Run 2 QMI 记录 `step 515: answer to 0x002f (transaction 27) after 2 ms: result 0 error 0 (accepted)`（`29 req / 29 rsp / 0 unexpected`）；扫描期间 `fwlog` 捕获 `29` 条 `0x1d011`（`42,716 B`，`range 5..29`，`tlv=0x11` 二进制 diag 载荷，`0` 条 `0x1d003`）。
   - **`rx1_tp = rx3_tp = 0` 仍复现，排除 `sendIni=0` 单因**：被动扫描收 `14` 帧（`8 BSSs`）后 `after-scan` `q6peek`（`2–3 ms rc=0`）仍测得 `r2(rx1=0x34/0 rx0=0x2c/0 rx3=0x34/0 dst0=0x90/0x70)` 与 `tp(rx0=0x1c rx1=0 rx3=0 dst0_hp=0x90)`（本轮无匹配 AP 于 `step 701` 退出，[`tools/wifi/boot/wifi-boot-matrix.py`](../../../tools/wifi/boot/wifi-boot-matrix.py) 解析 `scan ok`）。

<a id="boot-81ac19c4c0-mlo-tlv-0x26-修正-q6peek1fwlog0实机采样结果"></a>
## Boot 81a（`c19c4c0` MLO TLV `0x26` 修正 + `q6peek=1`、`fwlog=0`）实机采样结果

1. **单次受控测试、备份与恢复**：
   - 先将平板当前 `macos_esp`（`full-interactive` `1,073,741,824 B`，SHA-256 `f5cb9e74416b4d135eec522af346eb37df640c0205a0099e1024ddb7273ecf6a`）克隆备份至 `../muyu-build/boot81a-mlo-fix/backup-orig`，再刷入 `../muyu-build/boot81a-mlo-fix/image/esp.simg`（`esp.img` `7cb10b2efddd51018f7c77b0243cce33e9195f7bbffa7a90a48bed52a85723eb`，KC `354404f4b4150d3d109d03822e91b039bceb6fa668007088f923d061936c85eb`），启动单变量测试 `c19c4c0` 修复后 MLO TLV `0x26` + `piano-wifi-qmi-stock=1`（`piano-wifi-fwlog` 默认 `0`）。
   - 私有日志：`../muyu-private-dump/boot81a-xnu.log`（`263,841 B`, `a8dbcd3fd6fa399fe83790a6153c99860708560d5dc1ebce28a9b88dba3ab439`）与 `boot81a-wifi.log`（`113,923 B`, `823ad6a43fb732fb820f958aaa205b3545d6da30ce330839449880cee5cea5b2`）。
   - 测后已立即执行 `run.zsh restore`，将 `macos_esp` 恢复至原 SHA-256 `f5cb9e74416b4d135eec522af346eb37df640c0205a0099e1024ddb7273ecf6a`，平板停在 Android `_a`（`sys.boot_completed=1`）。

2. **实机核心证实项（[`docs/wifi/WIFI-QWZ-RXDMA.md` 第 61 节](WIFI-QWZ-RXDMA.md#61-boot-81a-实机结果c19c4c0-mlo-tlv-0x26-修正首发--piano-wifi-fwlog0q6peek1device-verified2026-12-14)）**：
   - **QMI `stock_qmi=1` 修复后 MLO 正常完成，但 `rx1_tp = rx3_tp = 0` 仍复现**：Run 2 QMI 达 `28 requests, 28 responses, 3 indications, 36 shadow registers, 0 unexpected messages`（`mlo=1 feat=0x6 cal_done=1 stock_qmi=1`）；被动扫描 `3` 信道收 `12` 帧（`8 BSSs`），`after-scan`（`+6116 ms`）`q6peek` 回读 `r2(rx1=0x30/0 rx0=0x28/0 rx3=0x30/0 dst0=0x90/0x60)` 与 `tp(rx0=0x18 rx1=0 rx3=0 dst0_hp=0x90)`（`rx0_tp == (rx0_hw_hp - 0x10) mod 0x40`），证实 **MLO TLV `0x26` 修正不解锁 `rx1_tp`/`rx3_tp`**。本轮因无匹配 AP 在 `step 701` 超时退出（`scan ok`）。[`tools/wifi/boot/wifi-boot-matrix.py`](../../../tools/wifi/boot/wifi-boot-matrix.py) 解析通过。

<a id="boot-80piano-wifi-q6peek3-h5-15-块与-rx013-r0-0x300x4c实机采样结果"></a>
## Boot 80（`piano-wifi-q6peek=3` H5 15 块与 `rx0/1/3 R0 +0x30..+0x4c`）实机采样结果

1. **单次受控构建、备份与恢复**：
   - 先备份平板原 `macos_esp`（`../muyu-build/boot80-q6peek-h5/backup-orig/esp.img`，`1,073,741,824 B`，SHA-256 `07a4224c30de3d8bc3a5a8c8a61381aef3023ca6a01b72701e01d58bfe0849c6`），再以纯净持久 KC `d8023d68d09c326003bf346ef157604428e5c56c8c246e9a9ae6f6217056e7b0` 打包 `../muyu-build/boot80-q6peek-h5/image/esp.img`（`c85300474ea6cbfff069256cf241c1493b23dcf6afaca27e6a9bffbb825e64d9`，`BOOT.BIN` `96b4360b...`），参数设 `piano-wifi-q6dump=27 piano-wifi-rxdmadiag=7 piano-wifi-q6peek=3`（`dp-full23=0`、`ce4=32`）。
   - 私有日志：`../muyu-private-dump/boot80-xnu.log`（`402,055 B`, `0674956193e0c6fa8275044543d5cb28146267c4bb76eeac7ed62f7a74b37223`）与 `boot80-wifi.log`（`244,595 B`, `ab8c2b992bec0f7163b997761cd181efa95651c2cbb92a9c80df06db8992afba`）。
   - 测后已立即执行 `run.zsh restore`，将 `macos_esp` 恢复至原 SHA-256 `07a4224c30de3d8bc3a5a8c8a61381aef3023ca6a01b72701e01d58bfe0849c6`，平板干净停在 Android `_a`（`sys.boot_completed=1`）。

2. **实机核心证实项（[`docs/wifi/WIFI-QWZ-RXDMA.md` 第 51 节](WIFI-QWZ-RXDMA.md#51-boot-80piano-wifi-q6peek3实机采样结果q6-侧-rx013-r0-0x300x4c-与-h5-15-块对平device-verified2026-12-14)）**：
   - **Q6 运行期 `rx0/1/3 R0 +0x30..+0x4c` 与 Android H5 逐字一致**：`before-scan` 与 `after-scan` 两次各 `15/15` 块（`1,540 B`）均以 `rc=0` 在 `2–3 ms` 内返回，`r0_rx0_30`、`r0_rx1_30`、`r0_rx3_30` 全部 `8/8` 与 Android 逐位相等（`cint_st=0x40000`, `hw_state=1/1/3`, `+44..+4c=0`），**排除运行期 Q6 侧 `R0 +0x30..+0x4c` 为 `rx1_tp=rx3_tp=0` 门槛**。
   - **H5 `10/15` 块全等，余 `5/15` 块集中在 PMM/休眠域**：`u14_0000`（`16/16`）、`u14_0200`（`32/32`）、`u14_0600`（`32/32`）、`u14_4020`（`25/25`）、`wcss_b6_0000`（`32/32`）、`dmac_94b000`（`32/32`）、`dmac_900000`（`32/32`）两阶段全与 Android `100%` 一致（`before-scan` `357/385`、`after-scan` `353/385`）；剩余 `5` 块差集为 `s_pmm_r2`（`15/32`，冷启无 WoW）、`wcss_b5_0200`（`25/32`→`23/32`）、`wcss_b5_0000`（`31/32`）、`wcss_b4_0000`（`31/32`→`29/32`）与 `wcss_ba_0000`（`30/32`）。
   - **扫描、Level 7 pre-TX Assert 与 RDDM**：`before-scan` H2+H3 `267/275`（`8` 差不变）、H4 `252/287`（`35` 差）；被动扫描 `after-scan` 见 `dst0_hp=0xd0 (tp=0x90)`、`rx0_tp=0x24`（滞后 `8` 帧），进 Level 7 后已建 `peer 2 / hw_peer 58`、`17` 队列，于 **`VDEV +12 ms` pre-TX** 触发 Q6 断言 `Q6-SFR.bin`: `"cmnos_thread_patch.c:1240:0x400Asserted in:0x1c01bfc:0x1cbbedc, line#845"`（`BHI 014fbff9/000004d8`）；`fail-state` 阶段因此仅完成 `10/15` 次读取且均因 QMI 断链返回 `rc=-11/-8`，随后 RDDM `q6dump` 显示 `rx0_tp=0x34` 追平 `dst0_hp=0xd0`、`rx1_tp=rx3_tp=0`。[`tools/wifi/boot/wifi-boot80-q6peek-h5-compare.py`](../../../tools/wifi/boot/wifi-boot80-q6peek-h5-compare.py)、[`tools/wifi/boot/wifi-boot79-q6peek-compare.py`](../../../tools/wifi/boot/wifi-boot79-q6peek-compare.py)、[`tools/wifi/boot/wifi-boot78-h4-compare.py`](../../../tools/wifi/boot/wifi-boot78-h4-compare.py) 与 [`tools/wifi/boot/wifi-boot-matrix.py`](../../../tools/wifi/boot/wifi-boot-matrix.py) 验证通过。
