<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 小米平板 7 Pro Wi-Fi 操作与交接

更新时间：2026-12-13。目标设备为 `muyu`，SM8635，WCN7850 `kiwi_v2`，PCI `17cb:1107`。本机源码在 `/Users/yujiale/xiaomipad7pro-macos`。下文命令都从项目根目录执行。

## 方向调整（2026-12-13，规划 + 离线结果）

经讨论确认，暂停频繁重启平板实机试错，先集中完成**离线逆向与主机回归**再决定下一轮最小实机采样：

1. **机理与当前判断**：
   - **BAR0 R2 读回不可靠（已证实）**：[`tools/wifi-rxdma-timeline.py`](tools/wifi-rxdma-timeline.py) 复核 Boot 62–74b-retry1 共 18 份日志后发现，`boot73b`/`boot74a`（`rx0 R2 hp=0x30 tp=0x0` vs `Q6 SRAM rx0_tp[@0147f30c]=0x30`）与 `boot74b-retry1`（`rx0 R2 hp=0x0 tp=0x0` vs `rx0_tp=0x30`）中已消费 48 帧的 `rx0` 在 `BAR0 R2_TP` 同样读回 `0`。因此此前 Boot 66 仅凭 `BAR0 R2_TP=0` 作出的“硬件寄存器本身停在 0”结论不可靠，**已证实停住的是 `Q6 SRAM tp_addr`**（详见 [Boot 62–74 RXDMA 时间线复核（离线）](docs/WIFI-MUYU-FLOW.md#boot-6274-rxdma-时间线复核离线) 与 [Boot 66 复核注记](docs/WIFI-MUYU-FLOW.md#L888)）。
   - **断言前帧数规律（已证实）**：全部含 `dst0` 统计的 `line#845` 日志均在 **22–27 帧**（`dst0_hp / 8`）时触发 `rx1` 的 `line#845` 断言，而 `postWmi=4` 的 `boot69`/`70`/`71-retry1`（0 帧）与 `boot73`（4 帧）均提前停在 `line#456`。同时 `rx1.hw` 在 `line#456` 时为 `+0x38=1, +0x94=0x18/0x20`，到 `line#845` 时变为 `+0x38=0, +0x3c=003e003e, +0x94=0x40`。
   - **`rx_ring.hw` 结构与偏移修正（已证实 / 推断 / 不在镜像内）**：[`tools/wifi-q6-rxring-xref.py`](tools/wifi-q6-rxring-xref.py) 对 `amss20.bin` 7 个可执行 `PT_LOAD` 段反汇编确认表基址 `0x015189f8 + idx * 0x130 + mac * 0x98`（38 字，平行表 `dst_ring.hw` 为 `0x01519250 + ...`）；并**更正此前 Boot 74b 笔误**——`rx0/1/3` `+0x30=1`、`+0x34=0`、`+0x70=00040000`（`+0x72=4` 或 `HTT 0x0b` W11 定时器，非中断掩码），真正不同的字段是 **`+0x74`**（`+0x76` 四分之一环深阈值：`rx0` 显式覆写为 `4`，`rx1/rx3` `32>>2=8` 得 `00080000`，亦非中断位）；`+0x94` 在 RAM 初始化清零，实机值恒等于 `hp_posted - tp`（**推断**为 ROM 维护的未消费字数）。
   - **建环分叉（已证实 / 不在镜像内）**：`idx0` 由 `wal_rx_init` 与消息 `#0x74` 建立；内部 `idx1`/`idx3`/`dst0` 由 `0x018c31c0 → 0x018b4cb0 → 0x018b6c7c → 0x0189cb50` 与 `HTT 0x0b`（`#0x37` `htt_rx_ring_setup`）建立；消息 `#0x3f` 仅对 `idx==2` 或 `flags&0x70` 投递；`rx_ring.hw +0x34/+0x38/+0x40/+0x60` 回调及 `tp_addr` 写回均位于 ROM（`0x01c01d20` / `0x01c01d2c` / `0x01c94858` / `0x01c9488c` / `0x01f2c444`，**不在镜像内**）。详见 [`docs/WIFI-QWZ-RXDMA.md` 第 8 节](docs/WIFI-QWZ-RXDMA.md#8-rx_ring-hw-字段与-idx0idx1-分叉离线)。
   - **`athdiag` / QMI `0x0030` 核查（已证实 + 实机更正）**：`24 位 offset` 限制仅存在于 `qca_cld3_kiwi_v2.ko` 的 `/proc/cldkiwi_v2/athdiagpfs`；`cnss_wlfw_athdiag_read_send_sync` 与 `amss20.bin` 服务表（`0x01a398d0`）支持完整 `u32 offset`、`data_len ≤ 6144`（请求 21 B，响应最大 `0x180c`）。进一步逆向 `0x18c3b00` 及调用点 `0x1857874..` 与 Android 实机采样**证实并更正**：`procfs` 高 8 位是区段表 `0x01561820` 的区段索引（`idx=0` `HRAM` `0x0147f000/0xf000`、`idx=1` `HCRAM` `0x0148e000/0x1f000`，此前“推断 `mem_type=1 → 0x01000000`”已证伪）；`0x015189f8`（`rx_ring.hw`）、`0x01533950` 与 `0x01561820` 不在任何具名区段内，需通过 QMI `mem_type=0x25`（全 32 位 `offset` 透传）或 RDDM `Q6-SRAM.bin` 获取。详见 [`docs/WIFI-QWZ-RXDMA.md` 第 9–10 节](docs/WIFI-QWZ-RXDMA.md#9-原厂-athdiag--qmi-0x0030-离线核查)。已在 [`WifiWlfw.h`](drivers/soc/wifi/PianoWifi/WifiWlfw.h) 新增纯编解码辅助 [`wlfwBuildAthdiagRead`](drivers/soc/wifi/PianoWifi/WifiWlfw.h) / `wlfwParseAthdiagReadResp` 与 [`tests/qmi_host.cpp`](drivers/soc/wifi/PianoWifi/tests/qmi_host.cpp) 单元测试，未接入实机启动流。

2. **假设与路线图**：
   - **H1**：`rx1`/`rx3` 是由 Q6 ROM/WLAN 内部驱动或特定 host/WMI/HTT 时序唤醒的内部 RX 环，`Line#845` 时 `rx1` 从未推进 `tp_addr` 并在补充至第 22–27 帧后追尾。
   - **H2（已由 Phase A 实机回答）**：原厂 Android 运行态通过 `/proc/cldkiwi_v2/athdiagpfs`（HRAM `idx=0`）实测证实 `rx0`/`rx1`/`rx3` 三环 `tp` 全部非零且随流量按模 `0x40` 持续推进（`rx1`/`rx3` 恒差 `0x0e` 同步推进），排除“原厂本就不推进 `rx1`/`rx3`”。
   - **H3（范围已修正）**：RDDM 仅包含 4 MiB `Q6-SRAM.bin`（`0x01400000..0x01800000`，覆盖 `0x0147f30c`/`0x015189f8`/`0x01533950`/`0x01561820`）以及 `WLAON`/`ETB`/`M3`，**不含 `0x01c00000+` Q6 ROM**；因此定点保留 RDDM SRAM 的价值在于获取断言瞬间的运行期 BSS 与环状态，而非反汇编 ROM。
   - **推进路线**：离线逆向与主机验证（已完成）→ Phase A 原厂 Android 只读采样（已完成，确认 H2）→ Phase B 规划单次 macOS 实机（`q6peek` + 定点 RDDM SRAM 保留）→ 设计针对性驱动修复。

3. **授权项进度（用户已授权，按风险分阶段推进）**：
   1. **已完成（Phase A，零重启、`device-verified`）**：Android（`root`）下通过 `/proc/cldkiwi_v2/athdiagpfs`（HRAM `idx=0`）采得 `tp_area`（空闲 + ping 5 帧 + 事后）及全 60 KiB HRAM 前后快照（[`tools/wifi-athdiag-decode.py`](tools/wifi-athdiag-decode.py)），证实原厂 `rx0`/`rx1`/`rx3` 全部持续推进且零 SSR。
   2. **已延后（`piano-wifi-q6peek`）**：在 `kWlfwStepDone` 之后发起带内同步 QMI 事务会改动 `wlfwReceive` 的接收状态机（当前将该阶段响应记为 unexpected），而所需断言态 SRAM 已由 Phase B `piano-wifi-q6dump=7` 零丢行采齐，因此暂不接入 `PianoWifi.cpp`。
   3. **已完成（Phase B，Boot 75 单次实机、`device-verified`）**：通过默认关闭的 `piano-wifi-q6dump=7` 在 RDDM `Q6-SRAM.bin` 中零丢行（`dropped=0`）采得完整 `hram`（355 非零行）、`rxhw`（115 行）、`region`（48 行）与 `allow`（8 行），并用 [`tools/wifi-q6dump-compare.py`](tools/wifi-q6dump-compare.py) 与 Android HRAM 完成逐字对照。
   4. **已完成（离线 HRAM 对象与 `athdiag` 扩展路径逆向，[`docs/WIFI-QWZ-RXDMA.md` 第 11 节](docs/WIFI-QWZ-RXDMA.md#11-hram-对象差异环身份与激活路径离线)）**：[`tools/wifi-hram-objects.py`](tools/wifi-hram-objects.py) 确认 `BAR0 = Q6_HWIO - 0xe0000000`、`rx2` 为每 MAC 4096 项主机缓冲环（HAL 14）、Cluster `#14`（`0x01276b6c`）属 `wmi_fwlog` 日志差异，且全 RAM 镜像对 `0x1c01d2c`/`0x1c01d20` 的调用仅针对 `rx_ring[2]`（`idx1`/`idx3` 消费在 ROM）。
   5. **已完成（方案 A，零重启、`device-verified`，[`docs/WIFI-QWZ-RXDMA.md` 第 12 节](docs/WIFI-QWZ-RXDMA.md#12-android-已连接-vs-纯扫描态对照device-verified2026-12-13)）**：通过无损限制自动重连（`start/stop-restricting-auto-join-to-subscription-id`）与只读 `athdiag`（实机证实 `op_type=1, mem_type=0x25` 扩展路径及 `0x01533958=0`，零 SSR，已恢复原 AP 重连且 `macos_esp` 未变）完成 `C1`（已连）/`S`（纯扫描）/`C2`（重连）三态采样与 [`tools/wifi-athdiag-states.py`](tools/wifi-athdiag-states.py) 对照。**核心裁定**：原厂纯扫描态下双 MAC `rx0`/`rx1`/`rx3`/`dst0` **持续推进**（排除 Boot 75 `rx1`/`rx3` 停 0 属“未关联状态差异”），而 `rx2.m0`（`0x0147f338`）在纯扫描窗静止（`0x6c8`）、`C2` 重连后推进（`0x73a`）；`rx_ring`/`dst_ring` `.hw` 与 `rx_ctxt` 静态建环配置与 Boot 75 **100% 逐位一致**，非 IOVA 稳定差异仅集中在 `rx1.m0 +0x38`（`0` vs `1`）、`rx1/rx3/dst0 +0x94`（饱和 `0x40` vs 稳态 `0x18`）、`rx_ctxt` MAC0 `+0xaf8` / MAC1 定时武装态，以及 1,305 个跨状态稳定 HRAM 字（`#08`/`#25`/`#27`/`#28` 保留，`#29` 已排除，`#15` 证实为 4 槽轮转队列）。
   6. **已完成（纯离线 `#0x41` 与 `rx_ctxt` 状态位逆向，`host-verified`，[`docs/WIFI-QWZ-RXDMA.md` 第 13 节](docs/WIFI-QWZ-RXDMA.md#13-线程消息-0x41-rx-暂停恢复与-rx_ctxt-状态位离线)）**：[`tools/wifi-q6-rxpause-xref.py`](tools/wifi-q6-rxpause-xref.py) 证实 `rx_ctxt_tail +0x44..50` 即 `rx_ctxt +0xc04..c10`（线程消息 `#0x41` `0x0184fd2c` 的暂停/恢复计数与时间戳），唯一 RAM 投递点在 `0x0190f52c`（`offloadif_wow_resume_sequence`，通过 `0x127a9c0` 投递），且 Android `C1→S` 的 `+14` 增量与 `dmesg` `wow=14` 精确 1:1 吻合——因此 `#0x41` 属 Android 运行期 PM/WoW 休眠周期（macOS 冷启动不发 WoW 命令故全 0 属预期，且恢复分支 `0x01c01d2c` 仅作用于 `rx_ring[2]`，未见与 `rx1`/`rx3` 停滞的静态因果）。全 16 份历史 Boot 63–75 日志核对（[`tools/wifi-rxdma-timeline.py`](tools/wifi-rxdma-timeline.py)）证实 **12/12 `line#845`** 在 MAC0 独现 `+0xaf8 = 8`（bit3，RAM 无写点、位于 Q6 ROM）且 MAC1 `+0xafc = 2`（`0x136fa90` 仅在 `r18==2` 时武装 `+0xb40` 1 s 定时器 `0x017b8dfc` 并置 `2→3`），而 4/4 `line#456` 与 Android `C1`/`S` 均无 bit3；HRAM `#08`/`#25`/`#28` 在 RAM 镜像均无字面量引用。
   7. **已完成（Q6 ROM 受控只读采集与离线分析，`device-verified` + 离线，[`docs/WIFI-QWZ-RXDMA.md` 第 14 节](docs/WIFI-QWZ-RXDMA.md#14-q6-rom-受控只读采集与-line845--rx1rx3-消费逻辑device-verified--离线)）**：在已 root Android 上经 `op_type=1, mem_type=0x25` 完成 19 次只读 ROM 窗口采集（约 47 KiB，零 SSR、Wi-Fi 未断开、已清理 `/data/local/tmp/athdiag` 且 `macos_esp` 不变），[`tools/wifi-q6rom-disasm.py`](tools/wifi-q6rom-disasm.py) `--check` 验证 **11/11** 条 Boot 75 Q6 回溯 LR 一致性。**完整还原**：`0x01c017cc` 是 `rx_ring[1]`（`rx_ctxt+0x340`）回补函数，调用 `0x01e553b8`（`hal_srng_access_start`，读 `*0x0147f318` 存 `+0x40`、清 `+0x38=0`、设 `+0x3c=hp`）和 `0x01e55414 → 0x01e54f7c`（算 `free = cached_tp - hp + 0x40 - 2` 并更新峰值高水位 `+0x94`）；因 `*0x0147f318==0` 且 `hp=0x3e` 致 `free=0` 返回 `0`，于 `0x01c01a5c` 触发 `line#845`（`#0x34d`），并因未走到 `0x01e55570` 与 `0x01c01b94` 而同时留下 `+0x38=0`、`+0x94=0x40` 与 `rx_ctxt +0xaf8=0x8`（bits `[6:3]` 待回补队列计数=1，属副产物）。`0x01c01d2c` 仅服务 `rx_ring[2]`、`0x01c01d20` 仅写日志、`#15` 属 `[0x01566cb8]` 周期统计队列、`0x01f2c444 → 0x014c602c → 0x01f2c348` 经 `0x01d1abfc` 翻译 `tp_addr` 写 `R0 +0x1c/+0x20` 并置 `RING_MISC` bit15。
   8. **已完成（方案 A 纯离线 RXDMA 硬件寄存器、池归属与 `TP` 写回逆向，`host-verified`，[`docs/WIFI-QWZ-RXDMA.md` 第 15 节](docs/WIFI-QWZ-RXDMA.md#15-rxdma-已消费-rx1rx3-但未写回-tp离线)）**：[`tools/wifi-rxdma-hwcfg.py`](tools/wifi-rxdma-hwcfg.py) `--check` 核查 Boot 66–75 日志、Android `C1`/`S` HRAM/`rxhw`、`amss20.bin` 与 ROM 窗口并实现关键转折——**已证实** Boot 74b-r1/75 的 `dst_ring[0].ring` 前 8 条目的 `W0` **8/8 全部来自 `rx3.m0` 缓冲池**（`0x014a9880..0x014a9e00`），且**强推断** `rx1.m0` 亦已被 RXDMA 消费（12 缓冲池发生 19 次乱序回收重投）。问题正式从“硬件未消费”收窄为 **“RXDMA 已消费 `rx1`/`rx3` 却未将 `TP` 写回 `0x0147f318`/`0x0147f31c`”**（同期 `rx0_tp 0x0147f30c` 与 `dst0_hp 0x0147f320` 均正常写回）。同时**已证实排除**：`R2 TP=0` 与 `RING_MISC` bit7（`rx0` 同现，非区分项）、`wal_rx_ring_setup` 环映射（`0x18d6cc8` 仅依 `idx`/`mac` 生成 `0x09249249`/`0x01249249`）、`[0x0141d000]=0x01e54c98` / `0x01c9488c` / `+0x1c=8`（三环路径一致且 Boot 75 与 Android SRAM 输入 100% 相同）以及主机侧 BAR0/shadow 干扰（`PianoWifi` 对 `0x94xxxx` 零写入、`kShadowRingsPlanned` 不含 RXDMA R2）。
   9. **已完成（候选 C：Android RXDMA HWIO/HCRAM 受控只读对照，`device-verified`，[`docs/WIFI-QWZ-RXDMA.md` 第 16 节](docs/WIFI-QWZ-RXDMA.md#16-android-rxdma-hwiohcram-受控只读对照device-verified2026-12-13)）**：在已 root Android 上经 `athdiag`（`mem_type=0x25` + `mem_type=0x0c` HWIO）完成 29 次只读读取（15,584 B，零硬/软告警、零 SSR、Wi-Fi 持续连接、已清理 `/data/local/tmp/athdiag` 且 `macos_esp` 不变），[`tools/wifi-rxdma-hwio-compare.py`](tools/wifi-rxdma-hwio-compare.py) `--check` 验证通过。**核心结论**：(1) **正式升级为已证实**：Android `dst0.m0`/`m1` 32/32 条 `W0` 均落入 `rx3` 池，且 `rx3.m0`/`m1` 全部 **24/24** 缓冲体在 `+0x20/+0x24` 以 `0x1234xxxx` + 精确 `W1` cookie 一一引用 `rx1` 缓冲；(2) **静态 `R0` 与已读 8 项 `ctl` 100% 逐位一致**：Android 与 Boot 74b-r1/75 在 `rx0`/`rx1`/`rx3` 全部静态 `R0` 字段（`base`/`id`/`tp_addr`/`cint`）及 `4000/401c/4058/5500/5534/5538/553c/5540` 上零差异（`673c=0x24924924`/`6740=0x04924924` 与离线仿真逐位一致）；(3) **差异与新基准**：Android 上 `rx0`/`rx1`/`rx3` `RING_MISC` 为 `0x80c0`（bit7=1）而 Boot 75 扫后崩溃时为 `0x8040`（bit7=0）；Android Q6 HWIO `R2 TP` 真实非零且推进（澄清 macOS BAR0 读 `R2 TP=0` 属主机 BAR0 读路径特性）；同时采得 macOS 尚未读过的 `0xe0944060..9c` 与 `0xe0945508..74` 基准。
   10. **已完成（候选 D1：纯离线 RXDMA 88 字控制块、`RING_MISC` bit7 与 HAL 虚表逆向，`host-verified`，[`docs/WIFI-QWZ-RXDMA.md` 第 17 节](docs/WIFI-QWZ-RXDMA.md#17-rxdma-新采控制块0xe09440009c--55007c--67005cring_misc-bit7-与-hal-虚表离线逆向离线)）**：[`tools/wifi-rxdma-ctl-xref.py`](tools/wifi-rxdma-ctl-xref.py) `--selftest` / `--check` 零接触设备完成全量 88 字归类（**77/88 离线闭环**：7 空洞 + 25 零 + 13 已对平/MAC1 镜像 + 16 RAM/数据段精确证实 + 14 统一 `0x7ffff/0xffff` 掩码 + 2 QDSS 跟踪；仅 **11/88** 落入未采 ROM/硬件默认）。**核心证实**：(1) `5508/0c/10`（`0x01480128/0x01100008/0x88`）由 `wal_rx_ring_setup` 经 `0x01e54bf4` 读 `amss20.bin` 硬编码表 `0x01401a70` (`[0,0x80,0x108,0x120,0x140]+8`) 生成，纯内部零主机依赖；`4008/0c/10` 精确匹配 `PianoWifi` `HTT 0x0c` 272 B 布局；`4064/6c=0x000c00db` 由 `0x0189c310..340` 5 条 Hexagon VLIW 非 `.new` 包掩码精确复现；`5548/6748=7` 由 `0x018d3328` 无条件写入；(2) `0x014c61d0..278` 证实 `RING_MISC` bit7（`0x80`）为硬件只读 `SRNG_IS_IDLE` 状态位（启用前断言 `0xbc`，禁用后轮询 80 µs 超时断言 `0xb6`），macOS 在 `dst0`/`rx4` 可读 bit7=1 而 `rx0/1/3` 扫前扫后均为 `0x8040`（bit7=0）说明三个内部源环状态机持续非空闲；(3) 88 槽 RXDMA HAL 虚表（`0x0141a1c0..31c`：12 RAM + 16 已采 ROM + 1 NULL + 59 未采 ROM）已于下条第 11 项（候选 D2）补齐。
   11. **已完成（候选 D2：Q6 RXDMA HAL 虚表全量 88/88 只读 ROM 补采与离线闭环，`device-verified` + 离线，[`docs/WIFI-QWZ-RXDMA.md` 第 18 节](docs/WIFI-QWZ-RXDMA.md#18-q6-rxdma-hal-虚表全量8888只读-rom-补采与离线闭环device-verified--离线)）**：在已 root Android `_a` 经 `mem_type=0x25` 完成 8 次只读 Q6 ROM 采集（`23,168 B`，零硬/软告警、零 SSR、Wi-Fi 持续连接、已清理 `/data/local/tmp/athdiag` 且 `macos_esp` 不变），[`tools/wifi-rxdma-rom-xref.py`](tools/wifi-rxdma-rom-xref.py) `--selftest` / `--check` 证实 **`0x0141a1c0..31c` 88/88（100%）覆盖**（`12 RAM + 16 ROM_R1 + 59 ROM_D2 + 1 NULL`，`MISSING=0`；75 个 ROM 槽含 67 个 12 B 跳板 + 3 个 `w_1c1f400` 直接叶函数 + 5 个相邻直接操作表项 `0x0141a30c..31c`）。**核心结论与更正**：(1) **更正**：`0x0191a32c` 实为 FST/FSE（`HTT 0x12`，`'wal_rx_fse_msg_handler'` → `0x01e5440c`/`0x01e542d0` 仅写 RXOLE `0xe091e058..`/`0xe09270d4`），真正的 `HTT 0x0c` 入口为 `0x0189c800`（`'wal_rx_ring_setup_msg_handler'` → `0x01288438` → RAM 覆写 `0x013665d8` 及 `0x0136fa90`）；(2) **闭环 `rx3` `0x1234` 标记**：`wal_rx_ring_setup`（`0x0189c79c`）经 `[0x0141a288]=0x01e54c40 → [0x0141a1fc]=0x01e5416c(buf, 0x80)` 向每个 `rx3` 缓冲 `+0x22..+0x72` 写入 `0x1234`（匹配 Android 24/24 实测），`[0x0141a204]=0x01e5426c` 清零 `0xe0944054` bit0，`[0x0141a1c0]=0x01e53898` 仅写每 MAC WMAC（`0xe0500000`/`0xe0800000`）`+0xc064/+0xc068`；(3) **全窗口 `0xe094xxxx` 穷举**：88/88 整个 RXDMA HAL 虚表、全 `amss20.bin` 与原厂主机驱动均不写剩余 10 字、`4078` bit5 与 14 个 35 位掩码（属硬件复位/芯片早期固定初值，非主机 WMI/HTT 可配），11 字中唯一由 WLAN 运行期切换的位即 **`0xe0944090` bit16**（`0x017a48c8`/`0x01369bd8`）。
   12. **已完成（候选 B：Boot 76 单次只读诊断实机与 88 字 RXDMA 控制块 / `rx3buf` / `halmac` 对平，`device-verified`，[`docs/WIFI-QWZ-RXDMA.md` 第 19 节](docs/WIFI-QWZ-RXDMA.md#19-boot-76-macos-vs-android-88-字-rxdma-控制块实机对平与唯一差异-0x00944090-bit-16device-verified)）**：通过默认关闭的纯只读开关 `piano-wifi-rxdmadiag=1` + `piano-wifi-q6dump=11` 完成单次 Boot 76 实机采样（全部 6 段 `q6dump` `dropped=0`，测试后已立即恢复 `macos_esp` 至 Boot 58C `fd879a62...` 并回退 Android `_a`），[`tools/wifi-rxdma-boot76-compare.py`](tools/wifi-rxdma-boot76-compare.py) `--selftest` / `--check` 全部通过。**核心证实**：(1) **87/88 控制字逐位一致，唯一差异为 `0x00944090` bit 16**：`post-htt-rxsel`/`before-scan`/`fail-state` 仅 `0x00944090` 不同（macOS `0x00060a3f` bit16=0 vs Android `0x00070a3f` bit16=1），`after-scan` `4078` bit5 短暂清 0 并于 `fail-state` 恢复（只读硬件状态位）；(2) **`halmac0`/`halmac1` 实机读数**：`0x01569f50`/`0x0156a068` `word[1]=0x00480001`（`byte_06=0x48`，bits `[2:1]=0`），导致 `whalReset`（`0x017a2490`）每次切信道调 `0x01369bd8(hal_mac, 0)` 维持 `0x00060a3f` 且置 `wmac+0xca5c` bit31=1；(3) **7 阶段 `RING_MISC` 时序**：`post-wmi-ready`/`post-htt-srng`/`post-htt-rxsel` 下 `rx0/1/3` 均保持 `0x80c0`（`IDLE`），仅在 MAC0 收到首帧空口包（`dst0_hp: 0→0x10`）时同步转 `0x8040`（`!IDLE`），同期 0 帧的 `m1_rx1` 始终 `0x80c0`；(4) **同机 `rx3.m0` vs `rx3.m1` 终结消费争议**：27 帧 `dst0_hp=0xd8` == `rx0_tp=0x36`，12/12 `rx3.m0` 缓冲携带硬件写入的 `rx1.m0` 精确地址/cookie 与真实帧长标志（被 `0x01e5416c` 仅复写 `+0x22` 为 `0x1234`），而同机 0 帧 `rx3.m1` 12/12 仍为空白 `12340000`——彻底证实硬件已消费全部 27 帧 `rx1`/`rx3`，唯一故障点是未回写 `rx1_tp`/`rx3_tp`。
   13. **已完成（方案 E：`0xe0944090` bit 16 / `halmac0-1` / `[0x01534928-2c]` 离线全表追踪与零重启 Android 只读实测，`device-verified`，[`docs/WIFI-QWZ-RXDMA.md` 第 20 节](docs/WIFI-QWZ-RXDMA.md#20-方案-e0xe0944090-bit-16--halmac0-1--0x01534928-2c-离线全表追踪与-android-只读实测device-verified)）**：在已 root Android `_a` 经 `athdiag` 完成 14 次只读读取（`5,924 B`，零重启、零硬/软告警、`wifi_ok=True`、已清理 `/data/local/tmp/athdiag` 且 `macos_esp` 保持 `fd879a62...` 不变），[`tools/wifi-halmac-4090-xref.py`](tools/wifi-halmac-4090-xref.py) `--selftest` / `--check` 全部通过。**核心证实与更正**：(1) **直接因果链闭环**：Android 实测 `0xe0944090 = 0x00070a3f`（bit 16 = 1）且同堆址 `halmac0`/`halmac1`（`0x01569f50`/`0x0156a068`）均为 **`byte_06 = 0x4a`（`bits[2:1] = 1`）**、计数器 `[0x01534928/2c] = 171 / 169`（证实 `0x01369bd8` 高频活跃），对比 Boot 76 `byte_06 = 0x48`（`bits[2:1] = 0`）直接解释了 `0xe0944090` bit 16 差异；(2) **两项更正**：`[0x01422bc8] = 0x01a2a288` / `0x01a2a4c8` 实为 TLMM GPIO `0x39`（`0xe2139000`）而非 `wal_pdev + 0xe8`，且 `[0x014055f8/fc]` 为 WHAL/RXDMA per-MAC 上下文而非 `wal_pdev`；(3) **新缺口收敛**：`amss20.bin` 全 24 段对 `0x017a48c8`/`0x01369bd8` 指针数均为 `0`（RAM 仅存 3 处单测调用），且 `whalReset` ROM 被调窗口 `w_1c21100`/`w_1e50e80` 均不碰 `0xe0944090`/`wmac+0xca5c`/`byte_06`——因此 Android 将双 MAC `byte_06` 置为 `0x4a` 的写点位于尚未采集的 Q6 ROM 路径，下一步优先离线收敛该 ROM 写点与上游 WMI/QMI 触发源（候选 F1）。

**Boot 76 实机（2026-12-13，`device-verified`）** [Boot 76 RXDMA 88 字控制块、RING_MISC 阶段时序与 rx3buf/halmac 转储（实机结果）](docs/WIFI-MUYU-FLOW.md#boot-76-rxdma-88-字控制块ring_misc-阶段时序与-rx3bufhalmac-转储实机结果)：新 KC `d9387ab9...`（新增默认关闭的只读 `piano-wifi-rxdmadiag=1` 与 `q6dump` bit 3；14 组主机测试 + 4 组 ASan/UBSan + 离线审计全过），在 Boot 74b 参数上仅加 `piano-wifi-q6dump=11 piano-wifi-rxdmadiag=1`（`esp.img` `d52d4de0...`），单次实机于 Level 7 `VDEV +6 ms` 命中原 `line#845`，全部 6 段 `q6dump`（`hram`/`rxhw`/`rx3buf`/`halmac`/`halmac0`/`halmac1`）均 **`dropped=0`**；[`tools/wifi-rxdma-boot76-compare.py`](tools/wifi-rxdma-boot76-compare.py) 对平证实 **87/88** RXDMA 控制字与 Android 逐位一致，唯一差异为 **`0x00944090` bit 16**（`0x00060a3f` vs `0x00070a3f`，对应 `halmac0/1 byte_06=0x48`），`rx0/1/3` 仅在首帧空口包到达后跌出 `IDLE`（`0x80c0→0x8040`），且 `rx3.m0`（12/12 硬件实写 + 2.25 圈 27 帧）vs `rx3.m1`（12/12 空白 `12340000`）彻底证实硬件已消费 `rx1`/`rx3` 仅缺 `TP` 回写。测试后 `macos_esp` 已立即恢复 Boot 58C `fd879a62...` 并核对完整哈希，平板停在 Android `_a`（`sys.boot_completed=1`）。

**Boot 75 实机（2026-12-13，`device-verified`）** [Boot 75 RDDM Q6-SRAM 定点转储与 Android HRAM 对照（实机结果）](docs/WIFI-MUYU-FLOW.md#boot-75-rddm-q6-sram-定点转储与-android-hram-对照实机结果)：新 KC `2903fbcf...`（14 组主机含 `testRddmSramRows` + 4 组 ASan/UBSan + 7 项离线审计通过），在 Boot 74b 参数基础上仅加 `piano-wifi-q6dump=7`（`esp.img` `11eb678c...`），单次实机于 Level 6 `+800 ms` 命中原 `line#845`（`dst0=0xa8` 21 帧、`rx0 R2 3a/0` vs `SRAM 0x2a`、`rx1=rx3=0`），四段 `q6dump` 全部 **`dropped=0`**；与 Android HRAM 对照证实 `rx1.m0`(`0x318`)、`rx3.m0`(`0x31c`) 与 **`rx2.m0`(`0x338`：macOS `0` vs Android `0x0a6e→0x0ac2`)** 及 1970 个静态 HRAM 字存在显著差异（如 `0x0147f508`、`0x0147fe24..`、`0x0148013c..`、`0x0148035c..`），12 个静态区段表项实机全匹配。测试后 `macos_esp` 已恢复 Boot 58C `fd879a62...` 并核对完整哈希，Android `_a` 启动完成。

**Boot 74a / 74b 实机（2026-12-13，`device-verified`）** [Boot 74a / 74b 实机结果](docs/WIFI-MUYU-FLOW.md#boot-74a--74b-prewmi4-单项隔离reo-后置编程与-rx0rx1rx3-38-字硬件状态对照实机结果)：`boot74a`（复用 Boot 73 KC `3bcb29cd...`，`esp.img` `c4f55afe...`，`piano-wifi-l6pre=3666879` `0x37f3bf`，`preWmi=4 postWmi=0`）零 `line#456` 跑通扫描并于 `VDEV +11 ms` 命中 `line#845`，证实 `line#456` 仅由 `postWmi=4` 引发且 `preWmi=4` 不修复 `line#845`。新 KC `8c56c97c...`（14 组主机 + 4 组 ASan/UBSan + Python 审计通过）叠加 `kPreStockPostWmiReo | kPreStockSrngReset`（`0xf6f3bf`，`esp.img` `4d0ac08e...`）：`boot74b` 证实 `WMI_INIT` 未覆盖 DP MMIO，且正常 `rx0` 与停滞 `rx1`/`rx3` 在扫前/扫后同为 `st=003e0000 misc=00008040 cint_st=00040000`（该次 `2437=0` 未匹配 AP）；复测 `boot74b-retry1` 匹配 AP 后于 `VDEV +12 ms` 复现 `line#845`，首次采齐 `rx0`/`rx1`/`rx3` 38 字 `.hw`（`rx0` `[+34]=1 [+38]=1 [+70]=0x40000 [+94]=0x10` vs `rx1/rx3` `[+34]=0 [+70]=0x80000 [+94]=0x40` 及 `rx0_tp=0x30` vs `rx1_tp=rx3_tp=0`）。全部测试后 `macos_esp` 均已恢复 Boot 58C `fd879a62...`，Android `_a` 启动完成。

**Boot 73 / 73b 实机（2026-12-13，`device-verified`）** [Boot 73 与 Boot 73b 实机结果](docs/WIFI-MUYU-FLOW.md#boot-73-与-boot-73b-56-b-htt-0x0b-msihtt-0x25原厂-dp-mmio-与-kprestockposthttparams-实机结果)：新 KC `3bcb29cd...`（14 组主机 + 4 组 ASan/UBSan + Python 审计通过）分别实测 `boot73`（`piano-wifi-l6pre=4125631` `0x3ef3bf`，`esp.img` `0ef65cc2...`）与 `boot73b`（`3601343` `0x36f3bf`，`esp.img` `b1490818...`）。`boot73` 证实新增 `kPreStockPostHttParams`（`postWmi=4`，`step 637` 发 `0x1d01f`/`0x4003` + `0x3003`）单独即会耗尽 WMI 信用并命中 `line#456`（`rx1_tp=0`、`rx3_tp=0`、`rx0_tp[@0147f30c]=0x8`）。`boot73b` 关闭该位并同时启用 56 B `HTT 0x0b`+MSI（`0x1b`/`0x1c`）、`HTT 0x25` 与原厂 DP MMIO（`0xa440a4`/`0xa446c0`/`0xa38004/0c/10`）后，零 `line#456` 完成 Level 6 扫描并首次采得 `rxdma snap after-scan`——证实在 `VDEV_START` 前 `rx1` 已呈 `hp=0x38 tp=0 misc=0x8040`，随后于 `VDEV +10 ms` 仍命中 `line#845`，但 Q6 SRAM 证实 `rx0_tp[@0147f30c]=0x30` 正常推进而 `rx1_tp`/`rx3_tp` 恒 0（排除 56 B MSI、`HTT 0x25` 与 DP MMIO 单因）。全部测试后 `macos_esp` 均已恢复 Boot 58C `fd879a62...` 并核对完整哈希，Android `_a` 启动完成。

**Boot 72 实机（2026-12-13，`device-verified`）** [Boot 72 后置 `0x401f` 与 `FST/FISA` 组合实机结果](docs/WIFI-MUYU-FLOW.md#boot-72-后置-0x401f-与-fstfisa-组合实机结果)：复用 Boot 70 KC `7abe99be...`，叠加 `kPreStockFstFisa | kPreStockDualMacCfg`（`piano-wifi-l6pre=455615` `0x6f3bf`，`esp.img` `7864556b...`，关闭 `kPreStockPreScan`）实测：首轮完整跑通 `0 WMI + 2 HTT extra + macConfig 1`（收到 `0x4012 x1`）、`refill tail 8222` 与 Level 6 扫描，进入 Level 7 `VDEV_START` 后于 `+11 ms` 仍命中原 `line#845`（`rxdma ctl 401c=00000800`, `rx1 hw hp=0x3e tp=0`, `dst0 hp=tp=0xd0`），排除后置 `WMI 0x401f` + `HTT 0x12/0x15` 缺失为单因。`macos_esp` 已恢复 Boot 58C `fd879a62...` 并核对完整哈希，Android `_a` 启动完成。

**Boot 71 / 71b 实机（2026-12-13，`device-verified`）** [Boot 71 与 Boot 71b 二分隔离实机结果](docs/WIFI-MUYU-FLOW.md#boot-71-与-boot-71b-二分隔离实机结果kprestockprescan-vs-kprestockfstfisa)：直接复用 Boot 70 KC `7abe99be...` 对两开关二分实测：`boot71`（`l6pre=127935`，仅 `kPreStockPreScan`）首轮 L5 `stage 501` 超时后，`boot71-retry1` 在零 `HTT 0x12/0x15` 下依然于 `step 632` 耗尽信用并复现 `line#456`（`refill tail 545`, `rxdma ctl 401c=0`, `dst0=0`），**实证 `line#456` 由扫前 10 条 `0x1d01f`/`0x4003` 命令独立引发**；`boot71b`（`l6pre=193471`，仅 `kPreStockFstFisa`）首轮未刷出 `DBGC` 后，`boot71b-retry1` 零 `line#456` 跑通完整 Level 6 扫描（`refill tail 8222`, `rxdma ctl 401c=00000800`）并进入 Level 7 `VDEV_START` 后 `+5 ms` 才命中原 `line#845`，同时首获 `line#845` 下的 `rxdma rx1 pf`（`cint_st=00040000 empty=0 pf_tmr=1 pf_st=0 tmr_thr=0`）、`rxdma src r2`（`rx0=1ffe/0 rx_b=1ffe/0 rx1=3e/0 rx3=18/0`）与 `dst0 hp=tp=0xd8` 完整读数；排除 `HTT 0x12/0x15` 独自消除 `line#845` 的可能。全部测试后 `macos_esp` 均已恢复 Boot 58C `fd879a62...` 并核对完整哈希，Android `_a` 启动完成。

**Boot 70 实机（2026-12-13，`device-verified`）** [Boot 70 拆离 0x401f 与 FST 密钥端序修正实机结果](docs/WIFI-MUYU-FLOW.md#boot-70-拆离-0x401f-与-fst-密钥端序修正实机结果)：实测将 `kPreStockPreScan`（`1<<16`，10 条 WMI）与 `kPreStockFstFisa`（`1<<17`，`HTT 0x12/0x15`）拆分并去掉扫前 `0x401f`、修正 `kHttDefaultFstKey` 为小端线序（`piano-wifi-l6pre=259007`，KC `7abe99be...`、`esp.img` `c0e63ffb...`，保留 `piano-reset-after=300`）；`10 WMI + 2 HTT + macConfig 0` 全数发出，但仍在 `step 607`→`step 632` 间耗尽信用（`WMI credits left 0`, `refill tail 545`, `rxdma ctl 401c=0`, `rxdma rx1 pf: cint_st=00040000 empty=0 pf_tmr=1 pf_st=0`），且实证 `SOC_RESET_REQ` 前 `BHI dbg2/3` 已为 `014fbff9/000004d8`（`0x1e24b60:0x1e24ab0, line#456` 为 Q6 真实超时自发断言，Boot 69 同），直接复用 Boot 70 KC 二分拆分 `kPreStockPreScan` 与 `kPreStockFstFisa`。`macos_esp` 已恢复 Boot 58C `fd879a62...` 并核对完整哈希，Android `_a` 启动完成。

**Boot 69 实机（2026-12-13，`device-verified`）** [Boot 69 原厂扫前 PDEV/HTT 参数与 RXDMA/Q6 扩展诊断实机结果](docs/WIFI-MUYU-FLOW.md#boot-69-原厂扫前-pdevhtt-参数与-rxdmaq6-扩展诊断实机结果)：实测可选组合开关 `kPreStockPreScan`（`1<<16`，`piano-wifi-l6pre=127935`，KC `40455a06...`、`esp.img` `b28d228e...`，叠加 Boot 68 参数及 `piano-reset-after=300`），成功发出 11 条扫前 WMI（`0x1d01f`/`0x4003`/`0x401f`）与 `HTT 0x12`/`0x15`，固件多返回 `0x4012` 后在 `step 607`→`step 632`（`0x1d010`）间耗尽 WMI 信用（`WMI credits left 0`, `14 credit reports` / `15` WMI，`4341 credit waits`）并发停于 `refill tail 545`（`rxdma ctl 401c=0`、`rx1 hp=0x18`、`dst0=0`，未进入 `START_SCAN`、未触发 `line#845`，跳过 Boot 70）。`macos_esp` 已恢复 Boot 58C `fd879a62...` 并核对完整哈希，Android `_a` 启动完成。

**Boot 68 实机（2026-12-13，`device-verified`）** [Boot 68 原厂实时 `WMI_INIT` + `QMI` 基线组合实机结果](docs/WIFI-MUYU-FLOW.md#boot-68-原厂实时-wmi_init--qmi-基线组合实机结果)：实测补齐原厂 83 字 `WMI_INIT`（`piano-wifi-wmiinit-ext=16`：`W13=0, W43=0x80080600, W53=1, W54=7, W56=50, W67=0x40e0, W68=0x407b, W72=8, W73=1`）与原厂 `QMI HOST_CAP/WLAN_CFG`（`piano-wifi-qmi-stock=1`：`feat=0x6`, `"5.2.1.91G"`）（KC `0d3ed929...`、`esp.img` `7b20372a...`，叠加 `l6pre=62399 rxhash=2 rxhash-postvdev=1 l7=7999 reset-after=300`）；两项均获固件接受，但 Level 6 被动扫描（`2412=4 2437=0 2462=8`）仍于 `+802 ms` 命中同 `line#845`、`12` 帧回溯及 `rx1 R2_TP=0`（`dst0 hp=tp=0xb0`），排除上述 `WMI_INIT`/`QMI` 差异为单因；另由 Android 实机 `hal_reo_config_kiwi`（`gen=0x807bff01, misc_b10=0` → `0x807bff0d / 0x0c000008`）排除 REO 寄存器差异。`macos_esp` 已恢复 Boot 58C `fd879a62...` 并核对完整哈希，Android `_a` 启动完成。

**Boot 67 实机（2026-12-13，`device-verified`）** [Boot 67 Android 基线组合实机结果](docs/WIFI-MUYU-FLOW.md#boot-67-android-基线组合实机结果)：实测 Android 冷启动基线组合开关（KC `9928c68b...`、`esp.img` `4e39da93...`，`l6pre=62399 l6rxsel=2 rxhash=2 rxhash-postvdev=1 l7=7999`）；实机确认 `WMI 0xa005`、10/10 `HTT 0x0b`（含 `q6 refill[2]` `0x998a0000` 与单条 `RXDMA_ERR_DST`）、2/2 `HTT 0x0c`（零 `MON_STATUS 0x0c`）与首次 `VDEV_CREATE` 后 `WMI 0x1d010` 全数发出，但于 Level 6 被动扫描切 `2437 MHz`（`+701..+801 ms`，`stage 613`）仍命中同 `line#845`、`12` 帧回溯及 `rx1 R2_TP=0`（`dst0 hp=tp=0xc0`），排除该组开关单独缺失为根因。`macos_esp` 已恢复 Boot 58C `fd879a62...` 并核对完整哈希，Android `_a` 启动完成。

**Android 实机冷启动基线对照与可选开关落地（2026-12-13，`device-verified` 抓包 + `host-verified` 代码）** [Android 基线对照第 7 节](docs/WIFI-QWZ-RXDMA.md#7-android-实机冷启动基线抓包对照与新增可选开关)：在原厂已 root Android 采集冷态 Mission 初始化（`con_mode 0→4→0`），实证 `dp_rx_hash=1`/`GROEnable=1`、10 条 `HTT 0x0b`（单条 `RXDMA_ERR_DST` + `refill[1]` + `TX_MON_BUF`/`TX_MON_DST`）、2 条 `HTT 0x0c`（零 `MON_STATUS 0x0c`）、`WMI 0xa005`、首次 `VDEV_CREATE` 后的 `WMI 0x1d010`（`w2=0x1ee10`），以及 `VDEV_START` 前 `0x5021` + 2×`0x5019`；全部差异已在 `PianoWifi` 作为默认关闭的可选开关落地并通过主机与 ASan/UBSan 回归，默认启动行为保持不变。

**Boot 66 实机（2026-12-13，`device-verified`）** [Boot 66 `socreset=0` 与 UMAC RXDMA 回读](docs/WIFI-MUYU-FLOW.md#boot-66-socreset0-与-umac-rxdma-bar0sram-回读实机结果)：单变量测试 `piano-wifi-socreset=0`（KC `c6cf3c3a...`、`esp.img` `020d77f3...`），两次启动均干净跳过芯片复位；Level 6 扫描完成、`VDEV_START` 后 `+11 ms` 仍复现同 `line#845` 与 12 帧回溯（排除 `socreset=1`）。新增 UMAC RXDMA BAR0/SRAM 回读证实 `rx1` HW `R2_TP` 与 SRAM `*0147f318` 均停在 `0x00000000`（`hp=0x3e`），同时 `dst0` 已消费 25 帧（`hp=tp=0xc8`）。`macos_esp` 已恢复 Boot 58C `fd879a62...` 并核对完整哈希，Android `_a` 启动完成。

**Boot 65 后离线核查与 P0–P2 离线落地（2026-12-13，`host-verified`，未上机）** [OpenBSD、原厂 Kiwi 和本地 RXDMA 对照](docs/WIFI-QWZ-RXDMA.md) 及 P0–P2 离线修复/对照实现已完成：核实原厂 `0x1d010` 触发条件（编译默认 `dp_rx_hash=1` + 出厂 `GROEnable=1`）并实现默认关闭的 `piano-wifi-rxhash` / `piano-wifi-rxhash-pdev`；深化 Q6 `idx1` 12 缓冲池回绕与 `+0x60` 回调核查；新增默认关闭的 OpenBSD 68 B / 400 B 模式（`piano-wifi-l6rxsel=4`）；修复 REO `push_reason` 过滤、REO 异常 `SW2WBM` 链接归还与 `WBM2SW3` 类型/来源/RBM 校验；新增纯离线 `HTT 0x11` PPDU 统计构造与原厂 `dp_htt_ppdu_stats_attach`/`0xa005`/`0x4003` 核查。默认启动路径未变，此次没有操作设备，仍缺实机 Android `0x1d010` 抓包与健康 `idx1` 基线。

**Boot 65 实机（2026-12-13）** [OpenBSD qwz B 组](docs/WIFI-QWZ.md) 先启动 VDEV，成功响应后 +2 ms 正常、+7 ms 再次采到断言。Peer 未创建，REO 队列 0，认证帧 0。Boot 63–65 的 Q6 回溯中 12 个返回地址相同。[实机证据](docs/WIFI-MUYU-FLOW.md#boot-65-openbsd-qwz-b-组实机结果) 已归档。平板回到 Android `_a`，`macos_esp` 恢复 Boot 58C 并核对完整哈希。本轮仅启动 B 组。

**Boot 64 实机（2026-12-13，`device-verified`）** [D1–D5 原厂对齐与 RXDMA 转储](docs/WIFI-MUYU-FLOW.md#boot-64-原厂对齐-d1d5-与-q6-rxdma-转储实机结果)：KC `87ec3214...`、`esp.img` `ebb4a405...`（`l6pre=959 l6rxsel=2 compare=4 authdelay=1`）确认 D1–D5 全数生效；Level 6 扫描完成、`VDEV_START` 后 `+7 ms` 仍复现 `line#845` 与 12 帧回溯。结合 `rx_ring[1].hw @01518b28`（`+0x3c=003e003e`）与 `dst_ring[0].hw @01519250`（`hp=tp=0xd8`）确认：驻留窗内从不唤醒 Q6，仅在切信道或 `VDEV_START` 批量排空，且 `rx_ring[1]` 消费者尾指针未更新，在第 20 帧回补时命中 `hp == reap_hp`。`macos_esp` 已恢复 Boot 58C。

**Boot 63 实机（2026-12-13，`device-verified`）** KC `3460547c...`、`esp.img` `4c464f7e...`（`l6pre=447 l6rxsel=2`）实测确认 34 影子槽位与 `mon_status` RBM=8 / 1408 B / SPT 内 cookie 生效；于 Level 6 扫描切 2437 MHz（`+730..+800 ms`，16 帧）命中 `line#845`，首次捕获完整 12 帧 Q6 Hexagon 回溯与 `rx_ctxt` 定时器区。[实机证据](docs/WIFI-MUYU-FLOW.md#影子表mon_status-修复与-q6-栈回溯boot-63-就绪) 已归档，`macos_esp` 已恢复 Boot 58C。

**Boot 59A/B 实机已完成，单独去掉第二组 HTT 接收环仍触发 Q6 断言。** 两组都在 Level 6 被动扫描期间止于 stage 613，未进入首次认证。单 MAC 组的 refill tail 从 8222 降为 4127，差值恰好为 4095。两组在信道 6 事件附近均出现 `0x1c01bfc:0x1cbbedc, line#845`。[实机证据与判断](docs/WIFI-MUYU-FLOW.md#boot-59ab-实机结果) 已归档。测试后平板回到 Android `_a`，`macos_esp` 已恢复到测试前 Boot 58C，完整哈希与备份一致。

## 当前进度与下次判断

**Boot 63 离线修复与镜像已就绪（2026-12-13，`host-verified`，未上机，平板当前未接入 USB）：**
- **原厂对照发现两项确认缺陷并已修复**：
  1. **影子寄存器表错位（`WifiWlfw.h`）**：原厂 `hw_srng_table_kiwi` 中 `TCL_CMD`（`0xa46028`）与 `TCL_STATUS`（`0xa46048`）的 `max_rings=0`，因此 `hal_construct_srng_shadow_regs` 仅生成 **34** 项（27 DP + 7 CE）。移植版旧表多放了这两项（36 项），导致 `WBM_IDLE_LINK`、`SW2WBM`、`WBM2SW0..7` 与 `CE0..CE4` 全部影子槽位在 QMI `shadow_reg_v2_cfg` 中后移 +2。已删去两项并更新 `kShadowRingsPlannedTotal = 34`。
  2. **`mon_status` 环参数越界（`WifiHw.h` / `WifiHtt.h`）**：原厂 Kiwi `mon_status`（HAL 17）使用 `RBM = SW3 (8)`、`buf_size = 0x580 (1408 B)` 与 65,536 槽 SPT 内合法 cookie。移植版旧代码误用 `rx.rbm`（4/6）、2048 B 缓冲与越界 cookie `0x80000 | ...`（超出 SPT 上限 65535）。已改为 `kRxBufRbmSw3 = 8`、`kRxMonStatusBufferBytes = 1408`（128 B 对齐）与合法 SPT cookie `16384..18431`。
- **原厂对照确认无误项**：7 个 HWCC 寄存器、CMEM PPT 写入、`REO_GEN_ENABLE`/`REO_MISC_CTRL`/老化/remap/PN、SRNG `RING_MISC`（`0x43/0x42/0x40`）、`kCePipes`/`kCeServices`（`target_ce_config_wlan_kiwi` 与 `target_service_to_ce_map_kiwi`）、`wmiBuildVdevCreate` 尾部空 MLO 数组、以及 `httBuildRxSelectionKiwi` W5=`0x00200000` 均与原厂逐位一致。
- **Q6 RDDM 诊断增强（`WifiRddm.h` / `PianoWifi.cpp`）**：新增 Hexagon 帧指针回溯 `rddmWalkQ6Frames`（从 `regs[1]` 即 `FP` 沿 `[fp]`/`[fp+4]` 最多 16 帧）、`SP` 起 256 B 原始栈转储，以及每个 `rx_ctxt + 0xae0..0xb5f` 定时器/状态区转储（覆盖 `R25 = rx_ctxt + 0xaf4`、`+0xaf8`、`+0xb00`、`+0xb20`）。
- **离线验证与归档**：14 组主机测试 + 4 组 ASan/UBSan + `wifi-flow-audit.py` + `wifi-q6-layout.py` + `wifi-boot-matrix.py --check` 全通过；持久 KC 归档 `../muyu-build/boot63-shadow-mon-offline/`（SHA-256 `3460547ceeac4f3f860c1d46c6c46ba058547b86e6ee2b9409382a81ec72b63d`，78 entries / 321 private segments），Boot 63 镜像已按 Boot 57/61/62 参数打包于 `../muyu-build/boot63-shadow-mon/image/`（`esp.img` `4c464f7e4f6c...`、`BOOT.BIN` `789799f99f1d...`、`boot-esp-persistent.img` 与 Boot 58C 一致）。详见 [影子表、mon_status 修复与 Q6 栈回溯](docs/WIFI-MUYU-FLOW.md#影子表mon_status-修复与-q6-栈回溯boot-63-就绪)。

**Boot 62 实机（2026-12-13）：同 Boot 61 配置，驱动在 RDDM 后新增固件 `wal_rx` 环转储，断言复现（`VDEV +7 ms`）。** 找到两个 rx_ctxt 各 5 个环、refill 表的 id 0 项（基址 `0x9931f5c0`）两个 MAC 都没挂接 rx 环，id 3 项挂接两个 idx 2 环。原始行在私有 `boot62-q6rings.txt`，解读待下一轮离线分析。`macos_esp` 已恢复 Boot 58C。详见 [Boot 62 固件 wal_rx 环转储](docs/WIFI-MUYU-FLOW.md#boot-62-固件-wal_rx-环转储)。新增 `tools/wifi-q6-layout.py` 核对固件偏移。

**Boot 61 实机（2026-12-13）：新 KC（`hwcc=1`，SPT 已填充）加 Boot 57 的参数，Level 6 扫描完成（14 帧），Level 7 与 Boot 57 相同，`VDEV_START` 后 +7 ms 同一条 Q6 断言。** 断言前后 REO/异常/释放环条目为 0，`level 7 CC` 全为 0，REO QDESC 修复已到达固件但不改变断言。Boot 60 的 Level 6 断言因此来自 RBM 6 或 `wmiinit-ext=14`（与 `hwcc=1` 的组合），Boot 58A 说明 `hwcc=0` 也会让扫描断言。服务位 304 为 yes，不要发 `0x401e`。`macos_esp` 已恢复 Boot 58C `fd879a62…`。详见 [Boot 61 实机结果](docs/WIFI-MUYU-FLOW.md#boot-61-实机结果新-kc-加-boot-57-参数)。

**Boot 60 实机（2026-12-13）：`hwcc=1` 加 SPT 填充后，Level 6 扫描仍在 +800 ms 断言（同一 `0x1c01bfc:0x1cbbedc, line#845`）。** 因此下面“扫描存活跟随 HWCC”的结论不成立，`wifi-boot-matrix.py` 的结论文字已改为如实描述，`--check` 只检查日志是否都能解析。Boot 60 与 59A 只差 KC，与 Boot 57 的差别还包括参数（`l6pre=959`、`wmiinit-ext=14`），这几项尚未分开。服务位 304 为 yes（固件自管硬件模式，不要发 `0x401e`）。测试后 `macos_esp` 已恢复 Boot 58C `fd879a62…`，Android `_a` 正常。详见 [Boot 60 实机结果](docs/WIFI-MUYU-FLOW.md#boot-60-实机结果hwcc1-加-spt-仍在扫描期断言)。**下一步首选**：新 KC，Boot 57 参数加默认 `hwcc=1`，一次运行即可把 KC 其他改动与 RBM 6、`ext=14` 分开。

**（已被上条修正）2026-12-13 离线复核：Boot 58A–59B 全部运行在 `hwcc=0` 上。** `python3 tools/wifi-boot-matrix.py` 复算日志：Boot 49 起 refill 未抽干且 `hwcc=1` 的 17 次运行没有一次在 Level 6 扫描内断言，`hwcc=0` 的 5 次（58A/B/C、59A/B）全部断言。Boot 57 与 58A 的启动参数相同，Level 5/6 日志只差 HWCC 寄存器。因此 58A–59B 的变量只在“已经更早失败”的背景下被排除，REO QDESC 修复与 `0x5021` 从未走到。`piano-wifi-hwcc` 默认值已改回 1（原厂行为），`=0` 保留作对照。新持久 KC 归档 `../muyu-build/kiwi-hwcc1-offline/`，SHA-256 `73aa0cbb424727fdb588469b1938194cf16c1d4caaf3ba5e6a2b24dedce54081`；14 组主机测试、四组 ASan/UBSan、原厂审计通过，未打包启动镜像。

**同日补充：SPT 与转换描述符。** SPT 已按原厂布局填充（槽 i 存带标签的 cookie），TX 完成环与接收释放环按“转换位”解析，REO 目的环核对转换值，见 [HWCC 的 SPT 与转换描述符](docs/WIFI-MUYU-FLOW.md#hwcc-的-spt-与转换描述符)。新持久 KC 归档 `../muyu-build/kiwi-spt-cc-offline/`，SHA-256 `98dd03be8e2c711f497d8a4a6859f68b1c2f013cdf9716d14c1ce10921f0de51`，取代上一份 `kiwi-hwcc1-offline`。14 组主机测试（含新增 `testCookieConversion`）、四组 ASan/UBSan、审计（4/7 与 246/242）通过。下一次实机先看 `level 7 CC` 行：`mismatch` 非零说明硬件写出的值与主机 SPT 不符。未打包启动镜像，未上机。详见 [HWCC 混淆](docs/WIFI-MUYU-FLOW.md#boot-4459b-跨启动对照hwcc-混淆)。**下一次实机，若确需启动，沿用 Boot 59A 参数，仅用新默认 `hwcc=1`，并顺带读取服务位 304。** 没有为这次复核重启平板。

**[P0-b 运行时 DBS 核对](docs/WIFI-MUYU-FLOW.md#p0-b-运行时-dbs-核对) 已完成离线验证，未实机启动。** 本机 DBS 命令值为 5。原厂服务位 304 决定主机能否请求切换。Boot 59 日志没有保留该位。新驱动默认只增加能力日志，不改双 MAC 发送行为。没有为本次核对重启平板。

- 本机构建归档为 `../muyu-build/kiwi-p0b-offline.0K9BLGML/`，持久 KC SHA-256 为 `17e265897229e52131c000981b16de44dc10c248b9e5081d2f18f61d033851c7`。离线诊断镜像在 `test-dbs/`，`esp.img` 前缀 `5e1f834d44e9`。以 Boot 59A 参数为基础，仅增加 `piano-wifi-kiwi-dbs=1`，KC 已更新。
- 避免反复重启。下一次确需启动时看 `HW mode offload 304`。只有显示 `no` 且双 MAC 拓扑等条件满足时才允许发 `0x401e`。若显示 `yes` 或 `unknown`，不要强发或为此重复启动。只有 `valid reply 1, status 0, configured 5` 才进入后续扫描。保留 `0x401f`、SPT、影子表为独立研究项。

## Boot 59 实机对照归档

| 本机归档 `../muyu-build/kiwi-p0a-offline.JpyEE3Rq/` | 开关值 | 实机 VDEV 前发送 | `esp.img` SHA-256 前缀 |
| --- | --- | --- | --- |
| 59A `control-dual/` | `0` | 7/7 环，2/2 选择，10 条 HTT | `9a4fed9a3ac6` |
| 59B `test-single/` | `1` | 4/4 环，1/1 选择，6 条 HTT | `8b4807b424a4` |

两份镜像同用持久 KC `491c3586d9c5e3774889526d7bd9afa5f0fe9da3daaf1c56c43e390d26d0ccce`。每个目录内有 `SHA256SUMS`。备份、设备哈希和复核脚本在 `../muyu-build/boot59-p0a/`，本机可运行 `python3 ../muyu-build/boot59-p0a/check_logs.py` 离线复核。P0-b、P1、P2 保持独立，未纳入本次构建。

建议先看 [驱动全流程](docs/WIFI-MUYU-FLOW.md#从上电到退出)、[接收路径](docs/WIFI-MUYU-FLOW.md#接收路径的证据) 和 [复测与判断](docs/WIFI-MUYU-FLOW.md#复测与判断)。[进度台账](porting.toml) 从 `wifi_wcn7850_p0b_runtime_dbs` 往前查。早期台账描述的是当时版本。`drivers/soc/wifi/PianoWifi/README.md` 主要来自 WCN7860 项目，板级事实请对照 [muyu 板级配置](boards/muyu/board.toml) 和本机原厂模块。

## 实机基线

Boot 51–54、56、57 均在 2462 MHz 匹配授权目标，`VDEV_START` 返回状态 0（36–37 ms），响应后 `+2..+5 ms` BHI `DBG2/3` 仍为 `cafecace/cafecace`，`+5..+12 ms` 变为 `014fbff9/000004d8`（认证帧 0）。Boot 53-retry1、54、55、56、57 均抓到完整 RDDM，五次 `Q6-SFR.bin` 逐字一致且 SMMU 零故障；Boot 57 的 Stage A+B 补丁彻底修复了 Boot 55 在 Level 6 扫描期间的 refill 抽干（`8191 → 8222 < 16383`）与扫描崩溃，但 `VDEV_START` 后仍复现同一断言。

| 有效日志 | PHY | Peer 路由 / 队列 | 关键观测与实机证实项 |
| --- | --- | --- | --- |
| `boot51-retry1-wifi.log` | legacy | 开 / 17 | WMI 89 / 末条 `0x1d011`，+7 ms 断言 |
| `boot51b-retry1-wifi.log` | legacy | 关 / 0，仍有 Peer 映射 | WMI 78 / 末条 `0x7001`，+7 ms 断言 |
| `boot51c-retry1-wifi.log` | HT20 | 开 / 17 | WMI 92 / 末条 `0x1d011`，+7 ms 断言 |
| `boot52-wifi.log` | legacy | 开 / 17 | **实验 0 基线**：实机证实 `EXT/EXT2`、`4 B` HTT `3.129`、`service 99=yes`、`173=yes`、`292=no`、`W53=0`/`W54=0`、`HAL 17` 关（`l6pre=0x5bf`）、持续 `dpPoll`；仍 +7 ms 断言 |
| `boot53-retry1-wifi.log` | legacy | 开 / 17 | **Level 7 预认证 RDDM**：+12 ms 断言；`Q6-SFR.bin` 为 `cmnos_thread_patch.c:1240:0x400Asserted in:0x1c01bfc:0x1cbbedc, line#845`（`err params 01c01bfc 0000034d 00000000`），SMMU 零故障，与 Boot 44/45/48 Level 6 扫描崩溃逐字一致 |
| `boot54-wifi.log` | legacy | 开 / 17 | **单变量 `W53=1, W54=7`**：固件生效（`VDEV_START_RESP` `MAC ID raw 1`），`refill tail 4640`，仍 +5 ms 触发逐字相同断言与零 SMMU 故障 → **排除 `W53/W54`** |
| `boot55-wifi.log` | —（Level 6 终止） | — | **单变量 `l6rxsel=2`（Kiwi 112 B `HTT 0x0c`）**：`VDEV_CREATE` 前发出 2/2 条 `0x0c` 后 **`refill tail` 立即由 `4640` 跳至 `8191`（全环耗尽）**，被动扫描 `+728..+801 ms` 提前触发逐字相同断言（零 SMMU 故障、`REO/EXC/REL=0/0/0`） |
| `boot56-wifi.log` | legacy | 开 / 17 | **单变量 `l6pre=0x7bf`（`kPreRbmSw1` / `RBM=6`）**：`posted RBM 6`，`refill tail 4640`，仍 +12 ms 触发逐字相同断言与零 SMMU 故障 → **排除单纯 `RBM=4` vs `6`** |
| `boot57-wifi.log` | legacy | 开 / 17 | **Stage A+B（`l6pre=447` + `l6rxsel=2`）**：128 MiB SMMU、`htt/dp 1/1`、7/7 环、16384 refill、原厂 `W11/W12`、Kiwi 112 B `0x0c`、Stage B REO/HWCC（`wbm2=0x4b wbm3=0x201d4 conv=0x1ba`）全通；**`refill tail` 稳定 `8222` 彻底解决 Boot 55 抽干与扫描崩溃**（12 BSS / 16 帧）；但 `VDEV_START` 后 +6 ms 仍命中逐字相同断言（`RBM=4`、`REO/EXC/REL=0/0/0`、零 SMMU 故障） |
| `boot58a-wifi.log` | —（Level 6 终止） | — | **单变量 KC 切换（P0/P1 KC `34c5fb9c...`：`hwcc=0` + REO QDESC；`l6pre=447` + `l6rxsel=2`）**：`hwcc=0`（`conv=0`）、Stage B REO、`7/7` 环、`2/2` Kiwi `0x0c`、`refill tail=8222` 正常；但被动扫描 ch 1/11（12 BSS / 16 帧）后切 ch 6（2437 MHz，+730..+800 ms）即命中逐字相同 `0x1c01bfc:0x1cbbedc, line#845` 与零 SMMU 故障（`stage 613`）→ **排除 `hwcc=1` 单因，确认早于 Level 7** |
| `boot58b-wifi.log` | —（Level 6 终止） | — | **单变量 `l6pre=959`（同 KC `34c5fb9c...`：`RBM=6 + 7/7 环 + l6rxsel=2 + 16384 refill + hwcc=0`）**：`software ring 1`（`RBM=6`）生效、`refill tail=8222`，仍于被动扫描 ch 1/11（9 BSS / 13 帧）后切 ch 6（2437 MHz，+727..+800 ms）命中逐字相同 `0x1c01bfc:0x1cbbedc, line#845` 与零 SMMU 故障（`stage 613`）→ **排除原厂 `RBM=6 + 7/7 环 + l6rxsel=2` 组合为单因** |
| `boot58c-retry1-wifi.log` | —（Level 6 终止） | — | **单变量 `wmiinit-ext=14`（同 KC `34c5fb9c...`）**：原厂 `WMI_INIT` `W43 0xc4180600 W56 50 W68 0x607b` 生效并获固件接受，仍于被动扫描 ch 1/11（6 BSS / 9 帧）后切 ch 6（2437 MHz，+733..+801 ms）命中逐字相同 `0x1c01bfc:0x1cbbedc, line#845` 与零 SMMU 故障（`stage 613`）→ **排除 `WMI_INIT W43/W56=50/W68` 缺失为单因** |
| `boot59a-wifi.log` | —（Level 6 终止） | — | 同 KC 双 MAC 对照，7/7 环，2/2 选择，tail 8222。信道 6 事件 +733 ms，BHI 异常窗口 (701, 801] ms，8 BSS / 9 帧，stage 613 |
| `boot59b-wifi.log` | —（Level 6 终止） | — | 单 MAC 实验，4/4 环，1/1 选择，tail 4127。信道 6 事件 +730 ms，BHI 异常窗口 (700, 800] ms，11 BSS / 16 帧，仍为 stage 613 和同一断言 |

不要再单独重复切换 legacy/HT、开关 17 个队列、延迟认证、`W53/W54`、`l6rxsel=2`（单发）、单改 `RBM=6`、Stage A+B（`RBM=4`）、`hwcc=0 + l6pre=447`（Boot 58A）、`hwcc=0 + l6pre=959`（Boot 58B）或 `wmiinit-ext=14`（Boot 58C）。当前平板 `macos_esp` 为 Boot 58C 归档（`fd879a62...`）并已回退至 Android `_a`。比较日志时仍需核对本轮标记、目标命中及镜像哈希。

## 离线操作

### 1. 核对原厂和历史日志

本机使用 Python 3.11 以上、LLVM `llvm-objdump`。脚本先检查 `PATH`，再找 `/opt/homebrew/opt/llvm/bin/llvm-objdump`。默认读取相邻的 `../muyu-private-dump/`。两个原厂模块在其 `os4040/modules/wifi-ref/` 下，文件名为 `cnss2.ko`、`qca_cld3_kiwi_v2.ko`。上表三份日志直接放在私有目录根部，`boot46-wifi.log` 为可选对照。

```sh
python3 tools/wifi-flow-audit.py
```

交接时预期两个模块 SHA-256 均通过，分别为 4 个函数 / 7 项调用、246 个函数 / 242 项调用，最后三行复现 Boot 51 系列基线。可用 `--dump` 指定私有目录根部，`--objdump` 指定 LLVM 工具。模块哈希不一致时先核实版本，重新定位函数和表项。没有私有输入仍可跑第 2 步，报告中写明缺少哪项原厂复核。

比较两次实机前先跑 `python3 tools/wifi-boot-matrix.py`。它把每份 `bootNN*-wifi.log` 归约为 HWCC、环数、refill 与固件尾指针、扫描结果和首次异常时刻，`--check` 只在有日志无法解析时返回非零，不对因果下结论。只有除被测变量外各列都一致的两次运行才能互相排除变量。

### 2. 运行 14 组主机测试

以下整段在 macOS 的 zsh 中执行，需要 `clang`、`clang++`、Python 和 `rg`（若本机未安装 `rg`，可将第 128 行改为 `grep -qE 'all (checks )?passed' "$T/$name.out"`）。脚本每次新建外部目录，打印路径，遇错即停。可从任意工作区的源码根目录运行，不依赖平板、私有转储或 Docker。

```zsh
zsh -eu -o pipefail <<'WIFI_TESTS'
# ASan 对主机模拟设备的栈空间需求较高，仅调整本测试子进程。
ulimit -s 65520
W=drivers/soc/wifi/PianoWifi
mkdir -p ../muyu-build
T=$(mktemp -d ../muyu-build/wifi-host.XXXXXXXX)
print -r -- "测试输出 $T"
python3 drivers/soc/wifi/board-header.py boards/muyu/board.toml "$T/MuyuWifiBoard.h"
includes=(-I"$T" -I"$W" -I"$W/../include" -Idrivers/include)
clang -std=c11 -Wall -Wextra "${includes[@]}" -c "$W/WifiQrtr.c" -o "$T/WifiQrtr.o"
for src in "$W"/tests/*_host.cpp; do
  name=${src:t:r}
  clang++ -std=c++20 -Wall -Wextra "${includes[@]}" "$src" "$T/WifiQrtr.o" -o "$T/$name"
  "$T/$name" | tee "$T/$name.out"
  rg -q 'all (checks )?passed' "$T/$name.out"
done
for suite in wmi sta dp ba; do
  clang++ -std=c++20 -g -fsanitize=address,undefined -fno-omit-frame-pointer \
    "${includes[@]}" "$W/tests/${suite}_host.cpp" "$T/WifiQrtr.o" -o "$T/$suite-sanitized"
  UBSAN_OPTIONS=halt_on_error=1 "$T/$suite-sanitized"
done
WIFI_TESTS
```

预期 14 组普通测试和 WMI、STA、DP、BA 四组 ASan/UBSan 测试通过。优先看 `wmi_host.cpp` 的 `testVersionWait`、`testSrngLimitsAndRetry`、`testHttTargetAttachSequence`、`testLevel6RxSelectionReplay`、`testKiwiSingleMacHtt`、`testKiwiRuntimeDbs`、`testKiwiInitReplay`、`testKiwiInitW54AndPdevRoutes`、`testStationDp`，`dp_host.cpp` 的 `testKiwiRx`、`testRxSelectionAndLayoutPairing`、`testRepostBoundary`、`testKiwiReoGeometryAndPostRepostScope`，以及 `sta_host.cpp` 的 `testStartResponseWindow`、`testTargetSync`。

### 3. 修改驱动后构建内核集合

本机已有 Docker、`../muyu-inputs` 和 `../muyu-build` 缓存。构建会更新共享输出目录，请先确认没有其他 agent 同时构建。仅改文档时无需重建。以下操作只生成本地内核集合，不制作启动镜像或写入平板。

```sh
python3 tools/build collection --output ../muyu-build --inputs ../muyu-inputs --persistent-data
rg 'PianoWifi' ../muyu-build/collection-persistent.log
shasum -a 256 ../muyu-build/kernelcollection-persistent.bin
```

先检查构建退出码为 0。交接基线为 `78 entries and 321 private segments`、`all requested bundles present`，`PianoWifi` 和 `PianoWifiEthernet` 均已链接，虚表检查为 `0 problem slots`。旧文件可能仍在输出目录，不能只看文件是否存在。每轮另建目录保存构建日志、测试结果、集合及哈希，保留之前的基线。

Boot 58A/B/C 已实机验证的 **P0/P1 持久内核集合**（含 Kiwi REO QDESC 修复、`hwcc=0` 默认值、`piano-wifi-wmiinit-ext` 与 `WMI 0x5021` 开关）归档为 `../muyu-build/kiwi-p0-reodsc-wmi-offline/`（`kernelcollection-persistent.bin` SHA-256 `34c5fb9c4b0bc787da52005665467103d81d503da0baca4e96cff193fcc42743`），对应 Boot 58A 归档 `../muyu-build/boot58a/`（`esp.img` `2eb2d112...`、`BOOT.BIN` `261550e6...`）、Boot 58B 归档 `../muyu-build/boot58b/`（`esp.img` `3a9273a1...`、`BOOT.BIN` `b5059ca4...`）与 Boot 58C 归档 `../muyu-build/boot58c/`（`esp.img` `fd879a62...`、`BOOT.BIN` `4d069e3a...`，亦为当前平板 `macos_esp` 所刷镜像）。此前最近一份 **Stage A+B 持久内核集合**归档为 `../muyu-build/kiwi-rxdma-stageab-offline/`（SHA-256 `1f497b2a60431cd419346a509d71a2c9799f6cf7a29f24dc8accacb32550570a`），对应 Boot 57 归档 `../muyu-build/boot57/`（`esp.img` `8dac8acb...`、`BOOT.BIN` `9da898c6...`）。更早 Boot 54–56 实机使用的旧归档为 `../muyu-build/kiwi-w53-rxsel-offline/`（`75799dcf55f105d2c856a07329fa220baa1bb256d3420ac1d9694a5b1b2db53a`），对应 `../muyu-build/boot54/`（`esp.img` `b1c0b74a...`）、`../muyu-build/boot55/`（`esp.img` `33da7bc4...`）与 `../muyu-build/boot56/`（`esp.img` `59fb2c0b...`）。此值用于核对归档，修改源码后不要求得到相同哈希。

## 代码与下一步

下列文件均位于 [PianoWifi](drivers/soc/wifi/PianoWifi/) 下。每一步把原厂静态证据、移植代码、主机模拟和实机结果分开记录。

| 优先级 | 源码入口 | 要回答的问题与完成条件 |
| --- | --- | --- |
| 1 | `WifiHtt.h::httBuildSrngSetup`、`WifiLink.h::sendPending` | **已完成静态核对**：原厂 `0x0b` 仅写 W0..W12（W13 未写），HAL 14/15/17 无运行时 INI 阈值覆盖（HAL 17 `512/1/128` -> W11 `0x00400002`、W12 `0x100`），HAL 字节序交换标志 bit 3..5 恒为 0；`rxdma1_enable=0` 下跳过 HAL 16/18/19 但每 MAC 配 HAL 17（`HTT 1`）。**待定**：固件是否要求 HAL 17 或 56 B 长度，以及与 Boot 51 异常的关系均未在实机证实。 |
| 2 | `WifiDp.h::httBuildRxSelection`、`rxFrame`、`PianoWifi.cpp::level8Selection` | **已完成静态核对与主机回放**：Kiwi 走 `monitor_ops_1_0`（非 `2_0`），`dp_mon_register_feature_ops_1_0` 将可选回调置空，因此 `0x0c` 仅写 W0..W11、W16=0、W20=0，W12..W15、W17..W19 及 W21..W27（`+0x54..+0x6f`）在 Kiwi 上均未写；原厂在 `VDEV_CREATE`/`VDEV_START` 之前发 `0x0c`，移植版 Level 7 未发；272/400 B 构造与解析成对回放已过。**待定**：未知尾部不靠补零推断，是否需在 Level 7 发送 `0x0c` 或切换布局需单变量验证。 |
| 3 | `WifiLink.h::linkPump`、`WifiDp.h::dpPoll`、`WifiHtt.h::httRefillFlush` | **已完成静态核对与主机回放**：PCI `0x1107` 走 `arch_id=1`，`cfg+0x224=0`（恒取 `dp_reo_dest_rings=8`、分片目的 0），IPA 占 `REO2SW4`（选择值 4、`0x44444444`），`~0x88` 掩码排除索引 3/7，因此**选择值 7 = `REO2SW5`（SRNG 5，R0 `0xa386c4`）**；原厂 20 位 cookie 含 0 位代际，仅凭 `in_use` 防重投前重复。移植版保留 `REO2SW1..4`、`IX2/IX3=0x11111111` 与 cookie 编码不变（`testKiwiReoGeometryAndPostRepostScope` 已验）。 |
| 4 | `WifiWmi.h`、`WifiSta.h`、`PianoWifi.cpp::stationStartReport` | **已完成静态核对与主机回放**：全模块扫描证实 `tif_ops(+0x1678)` 恒 `NULL`（四个可选回调全跳过），多模式 EXT 下 `preferred_hw_mode` 保持 11，`W54` 在 `wma_rx_service_ready_event` 无条件写 **7**（移植版发 0）；`SET_CURRENT_COUNTRY`（`0xff→+0xe28→0`）与 WMA `PDEV_SET_PARAM`（`flag=0→+0xe00→0`）线值均为 0，与移植版一致；`0x5021`/`0x5019` 门控与编译默认值已核（`testKiwiInitW54AndPdevRoutes` 已验）。**待定**：`W54=7` 与 Level 7 `0x0c`/HAL 17 纳入单变量解耦实验矩阵。 |

原厂核对入口在 [wifi-flow-audit.py](tools/wifi-flow-audit.py) 的 `check_srng_params`、`check_kiwi_selection`、`check_kiwi_monitor_and_target_attach`、`check_kiwi_reo_and_repost`、`check_kiwi_init_and_pdev_closure`、`check_lengths` 和 `check_pre_start`。先加能复现旧行为的测试，再改代码。主机测试只能证明给定输入下的行为。

上表记录早期静态核查与历史待测项。Boot 54–59B 的测试结果见上方实机基线。未单独验证的运行时 MAC 配置、SPT 和影子表候选见流程核查。

## 真机边界与交付

- 当前交接任务默认离线。用户曾针对 Boot 45 允许备份校验后更新 `macos_esp` 并临时启动，曾允许在指定同名 2.4 GHz 热点上验证 802.11 关联。保留原授权的范围，交接文档本身不扩大授权。不要刷 Android 启动分区、切槽或改动其他分区。
- 只有离线证据无法区分具体假设时再安排真机。先记下待验证假设、对照版本、唯一变量、预期观测、停止条件和回退办法。需更新 `macos_esp` 时先备份并校验。出现已知 BHI 标记就停止关联。不要放宽目标匹配或索取密码。
- 私有模块、原始日志、设备身份和校准数据留在本机外部目录。共享交接材料只放源码、脚本、脱敏摘要和证据路径。
- 回报时说明改了什么、哪些测试通过、哪些仍未证实。更新 [流程核查](docs/WIFI-MUYU-FLOW.md) 和 [进度台账](porting.toml)，新条目注明 `host-verified` 或 `device-verified`。下次实机的首个判据是异常窗口是否仍出现、目标帧是否到达、首个认证帧是否被传输层接受。关联和联网分别验证。
