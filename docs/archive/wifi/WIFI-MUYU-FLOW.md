<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 小米平板 7 Pro 的 WCN7850 驱动流程核查

本文记录 WCN7850 驱动流程分析，以及 Boot 44–81 阶段对 Q6 RXDMA 断言的排查过程。Boot 65 是该轮调查的历史节点，不代表项目当前 Wi-Fi 状态；最新实机通网、Boot 87/88 离线交付和验证边界见 [Wi-Fi 操作与交接](../../wifi/README.md)。`PianoWifi/README.md` 描述的是来源项目的 WCN7860，不能据此推定本机的硬件行为。

Level 7 接管后继续回收数据环缓冲区。Level 6 可通过 `piano-wifi-l6rxsel` 在 VDEV 创建前发送接收选择配置。Level 8 如需补发，沿用同一组 HTT radio。下表保留 Boot 51 系列的历史观测。

## 如何看证据

- **原厂静态证据**来自本机 `cnss2.ko` 与 `qca_cld3_kiwi_v2.ko` 的符号、调用重定位、分支和函数表。下文十六进制位置是相应模块 `.text` 内的偏移。静态分支存在，不代表这台机器每次都经过它。
- **移植版代码**以 `drivers/soc/wifi/PianoWifi/` 为基准。可选路径要同时看启动参数、固件能力和调用条件。
- **早期实机证据**使用 `boot51-retry1`、`boot51b-retry1`、`boot51c-retry1` 的 XNU 日志。专项日志每行开头是原始行号。没有原厂同场景的完整运行时命令流，也没有带符号的固件内部调用栈。

## 从上电到退出

| 阶段 | 原厂模块的可核查入口 | 移植版行为和实际证据 | 尚缺的验证 |
| --- | --- | --- | --- |
| 供电、PCIe、MHI | `cnss2` 的 `cnss_pci_dev_powerup` 分支调用 `cnss_power_on_device`、`cnss_resume_pci_link` 和 `cnss_pci_start_mhi` | `PianoWifi.cpp` 的 `level4`、`WifiMhi.h`。Boot 51 第 1195、1284 行记录 Gen2 x2 和 AMSS | 进入 AMSS 只证明引导完成。发生后续异常时 MHI 仍可能显示 AMSS |
| WLFW、内存、板级文件和校准 | `cnss_wlfw_request_mem_ind_cb`、`fw_mem_ready`、`fw_ready` 和 `cal_done` 回调投递事件。`cnss_wlan_enable` 的普通配置路径先 CFG 后 MODE | `WifiWlfw.h` 步骤 502 至 521，`PianoWifi.cpp` 先冷校准、复位再进入工作模式。Boot 51 第 1107、1369 行 | 比对工作模式的资源表、CE 管线和 shadow 地址。成功校准不能证明数据面完整 |
| HTC、WMI 能力与 INIT | `hif_enable`、`htc_start`、`wma_rx_service_ready_event`、`wma_rx_service_ready_ext_event`、`wma_rx_service_ready_ext2_event`、`init_cmd_send_tlv`、`wma_rx_ready_event` 是核查入口 | `WifiLink.h` 连接 HTT 与 WMI，`linkBeforeInit` 完成数据面第二阶段。Boot 51 第 1520 行显示 13/13 块已写。第 1619、1786 行显示跳过旧硬件模式及 6 个参数，MAC 配置已公布但未提交 | `afterReady` 和 `afterPre` 以 EXT2 等条件跳过配置。要按原厂能力分支核实，不能仅凭 `submitted=0` 判断必须补发 |
| 接收环和选择配置 | `dp_soc_attach_target_wifi3` 内的 HTT 版本请求、SRNG 建立、错误环、BE 接收选择回调和 `dp_reo_frag_dst_set`，详见下节 | `WifiLink.h` 627、628。Boot 51 第 1630 行显示 HTT 3.129、发出 5 条、宣告 4/6 个环。`0x5bf` 跳过两条监控状态环。版本请求和四次 SRNG 已解释这五条消息 | 核对两条 radio 环、错误环数量、buffer manager、过滤字段与完成后的回收责任 |
| 信道表、VDEV 创建、扫描 | `send_scan_chan_list_cmd_tlv`、`send_vdev_create_cmd_tlv`、`send_scan_start_cmd_tlv` | `WifiLink.h` 先提交 CN 信道表，再创建站点并扫描。Boot 51 系列用 1、11、6 顺序，完成后保留 VDEV。51c 首次未命中，复测才命中 | 按帧报告的频率、所属请求、完成前后和最后信道分别统计。扫描完成不能证明每个信道都交付了帧 |
| 入网准备、Peer 与 VDEV_START | `lim_send_switch_chnl_params` 分支进入 `wma_pre_chan_switch_setup` 和 `vdev_mgr_start_send`。`wma_pre_vdev_start_setup` 包含建 Peer 的分支 | `WifiSta.h` 704 至 708 配置站点、创建 Peer、等映射、可选路由和 17 个 REO 队列、启动。`WifiAssoc.h` 组装 184 字节启动命令 | 核实原厂 STA 实际走的前置分支、NSS/链配置、聚合策略、Peer 与首帧的相对时序。51b 同时关闭路由和队列，仍然创建了 Peer |
| 启动响应、同步、认证 | `wma_vdev_start_resp_handler` 有状态机分派。Beacon 和 Probe Response 都有进入 `lim_check_and_announce_join_success` 的路径 | Boot 51 系列收到成功响应后安排认证，三次均在构造认证帧前发现异常。离线版本为指定 AP 的 Level 7 诊断增加了同步阶段 718 | 仍需确认固件是否在启动后通过 WMI 交付目标帧，以及与异常标记的相对顺序 |
| 关联、授权和数据收发 | `lim_process_mlm_req_messages` 有认证和关联分支，`lim_sta_send_add_bss` 可调用 `wma_send_peer_assoc_req`，`target_if_vdev_mgr_up_send` 调用 `wmi_unified_vdev_up_send` | `WifiSta.h` 710 至 714，`PianoWifi.cpp::level8Follow`、`level8Requests`、`level8Transmit`。WPA2 下关联完成和端口授权分开 | 本机未验证关联、四次握手、密钥安装、DHCP 和双向数据。不得把主机模型结果当作实机结果 |
| 停止、回收和重新启动 | `wma_remove_peer`、`wma_vdev_stop_resp_handler`、`send_vdev_delete_cmd_tlv`、`cnss_wlan_disable` | `WifiSta.h` 715、`linkStopRequest`、`linkTeardown`、`safeOff`。三次都出现 VDEV 删除超时 | 必须区分命令未排入、已排入、CE 已消费、固件已应答。`deleted` 在提交时置位，不能单凭它认定设备确认删除 |

## 接收路径的证据

### 原厂函数表

`dp_soc_attach_wifi3` 在 `0x15a6c` 调用 `dp_configure_arch_ops`。BE 分支在 `0x3fcc` 以 `soc + 0x4e0` 作为函数表基址。`dp_initialize_arch_ops_be` 在 `0x3b974c` 引用 `.text+0x3ba564`，在 `0x3b975c` 写入表内 `+0x70`。目标是 `dp_rxdma_ring_sel_cfg_be`。

`dp_soc_attach_target_wifi3` (`0x16cb8..0x17330`) 的完整静态调用顺序、条件与移植版对照如下：

| 顺序 | 原厂偏移与入口 | 条件与环/消息细节 | 移植版对照 |
| --- | --- | --- | --- |
| 1 | `0x16d00` `htt_soc_attach_target` | 必调；发送 `0x00` 版本请求（4 B，W0=0） | Level 6/7 发 4 B；Level 8 发 8 B（含 TCL v2） |
| 2 | `0x16d38` `htt_srng_setup(mac=0, soc+0x50, HAL 14)` | `dp_soc_cfg_attach_be` (`0x3ba93c..0x3ba958`) 设 `soc+0x4679=1`，仅初始化 refill 0（`0xb8`，HTT 5） | `kHttRefill`（HTT 5，radio 0，kind 2） |
| 3 | `0x16d50` `htt_srng_setup(mac=0, pdev+0x20, HAL 14)` | 仅 `[pdev+0x20] != NULL` 时调用（`0xba`，HTT 6）。`dp_pdev_attach_wifi3` (`0x188fc..0x18918`) 受 `cfg+0x218` 门控，`wlan_cfg_soc_attach` (`0x3d9df4..0x3d9e44`) 由 `ipa_get_pld_enable && (get_ipa_config & 1)` 写入，非 IPA 跳过 | 未建立（非 IPA 路径一致） |
| 4 | `0x16d58` `dp_ol_if_ops+0x28` | `.data+0xf100` 指向 `policy_mgr_is_dp_hw_dbs_capable`，决定逐 MAC 循环次数（1 或 2） | 固定按双 radio（1、2）循环 |
| 5 | `0x16e94` `htt_srng_setup(mac, pdev+0x78+0x58*i, HAL 14)` | 逐 MAC 建立 MAC buffer 环（`0xb9+15*n`，HTT 0，线上 `mac_id=1, 2`） | `kHttMacBuf0/1`（HTT 0，radio 1/2，kind 1） |
| 6 | `0x16eac` `dp_htt_setup_rxdma_err_dst_ring` | `[soc+0x158+0x58*lmac] != NULL` 时发 HAL 15（HTT 7，`hw_srng_table_kiwi[15].max_rings=1`） | `kHttErrDst`（HTT 7，radio 1，kind 0） |
| 7 | `0x16ec0..0x16f28` 监控槽 `+0xd0` / `+0xd8` | Kiwi 走 `monitor_ops_1_0`：`+0xd0` (`dp_mon_htt_srng_setup_1_0`) 先调 `dp_mon_htt_dest_srng_setup`，因 `dp_soc_cfg_attach` (`0x3c7c58`) 对 `{31,34,37}` 清零 `cfg+0x271` (`rxdma1_enable=0`) 跳过 HAL 16/18/19，再在 `0x48a96c` 对非空 `soc+0x368+0x58*lmac` 建立 **HAL 17** (`RXDMA_MONITOR_STATUS`，HTT 1，`cfg+0x313=2`)；HAL 27 表项全零；`+0xd8` (`dp_mon_pdev_htt_srng_setup_2_0`) 仅在 `tx_mon` 环非空时调用 | `kPreNoMonStatus` (`l6pre=0x5bf`) 跳过两条 HAL 17；清除该位时发送两条 HTT 1 |
| 8 | `0x17084..0x170a4` `soc+0x550` (`dp_rxdma_ring_sel_cfg_be`) | 立即对双 MAC 调用 `htt_h2t_rx_ring_cfg` (`0x0c`)，**早于 `VDEV_CREATE`/扫描/`VDEV_START`** | `PianoWifi.cpp` 仅在 `gArgs.level >= 8` 的 `level8Turn()` 中调用 `level8Selection()`，故 **Level 7（Boot 51/51b/51c）全程未发 `0x0c`**（仅记作行为差异，未证实因果） |

### 三种消息的长度

| HTT 消息 | 原厂构造函数的 `skb_put` 参数 | 移植版构造长度 | 待核实内容 |
| --- | ---: | ---: | --- |
| `0x00` 版本 | `htt_soc_attach_target`，`0x66dc`，4 B | `WifiHtt.h::httBuildVersionReq`，Level 6/7 为 4 B，Level 8 及以上为 8 B | 数据发送路径保留 TCL metadata v2 选项。旧日志来自 8 B 请求 |
| `0x0b` 环建立 | `htt_srng_setup`，`0x4a34`，56 B | `WifiHtt.h::httBuildSrngSetup`，52 B | 穷举载荷存储证实仅写 W0..W12（`+0x00..+0x30`），W13 (`+0x34`) 在驱动中从未写入。HAL 14/15/17 无 INI 覆盖，swap 标志位 3..5 恒为 0 |
| `0x0c` 接收选择 | `htt_h2t_rx_ring_cfg`，`0x5144`，112 B | `WifiDp.h::httBuildRxSelection`，72 B，Level 7 未发送 | Kiwi 实际走 `monitor_ops_1_0`，仅写 W0..W11、W16 (`+0x40=0`)、W20 (`+0x50=0`)；W12..W15、W17..W19、W21..W27 均未写入，不能补零猜测 |

### 从 HTT 载荷到 HIF 提交

三个构造函数在 `skb_put` 后分别于 `0x66f0`、`0x4a48`、`0x515c` 调用 `skb_push(0)`。在线性缓冲区分支，附加长度为零。`0x6740`、`0x4cf0`、`0x5e84` 读取 `skb + 0x70` 的长度，加上附加长度后写到分配对象的 `+0x3c`。传给 `htc_send_pkt` 的包指针位于对象 `+0x10`，所以包内长度偏移为 `0x2c`。

`htc_send_pkt` 在 `0x6eee4` 前推 8 字节，在 `0x6ef10` 至 `0x6ef20` 把长度放到头字高 16 位，随后调用 `htc_try_send`。普通单包路径在 `0x70d2c` 取长度，`0x70d40` 加 8，`0x70d48` 调用 `hif_send_head`。后者按片段剩余长度限制每次交给 `ce_sendlist_buf_add` 的字节数，再调用 `ce_sendlist_send`。

由此推算，原厂普通线性单包的版本、环建立、接收选择提交长度依次为 **12、64、120 B**。移植版 `htcPrepare → ceSend` 的版本请求在 Level 6/7 为 12 B，Level 8 及以上为 16 B。环建立和接收选择分别为 60、80 B，最后一条在 Level 7 不发送。未抓取原厂运行时包。

### HTT 版本和 PPDU 编号格式

原厂在 `0x66f8` 写入一个全零字。`dp_soc_attach_target_wifi3` 调用版本请求后直接准备接收环，当前移植版保留有界等待。`testVersionWait` 复现了旧实现的 4 项失败。请求因发送缓冲区耗尽而排队时，旧响应曾提前结束等待。现在从传输接受请求起计时，只在阶段 627 接受首个窗口内的版本响应。截止时刻收到的 3.129 有效，逾期 1 ms 的响应和重复响应均不改变记录。超时仍沿用继续建立接收环的策略。

`dp_htt_t2h_msg_handler` 按 `.rodata+0x17939c` 的半字跳转表分派。类型 0 进入 `0x6d70`，`0x7164` 和 `0x7184` 分别将主、次版本与 3 和 134 比较。三份 Boot 51 日志均为 3.129，主版本相同，次版本不同的路径记录兼容性提示。

类型 `0x30` 进入 `0x706c` 并调用 `dp_htt_ppdu_id_fmt_handler`。W2 位 16 表示链路字段有效，位 17 至 21 表示宽度，位 22 至 26 表示偏移。旧日志只记录类型，不能恢复字段内容。新版仅在长度至少 12 字节且有效位置位时更新最近一次有效值，另计完整、短包和有效次数。该消息不确认 SRNG，也不推进版本等待。主机回放同时检查了无效、截断和全 1 样本。

### 接收环编号和大小

原厂 `dp_soc_attach_target_wifi3` 的三个环建立调用点传入 HAL 类型 14，`dp_htt_setup_rxdma_err_dst_ring` 在指针非空时传入 15。`htt_srng_setup` 使用 `.rodata+0x179388` 的跳转表，前两个字节 `03 0e` 分别指向 `0x48f8`、`0x4924`。下表中 `n` 是比较时的 `w25`，可由配置重映射。不能把它直接当作 HTT 消息的 radio 字段。

| HAL 类型 | 硬件环号条件 | HTT ID / kind | 移植版用途 |
| --- | --- | --- | --- |
| 14 | `0xb8 + 15*n` | 5 / 2 | refill，radio 0 |
| 14 | `0xb9 + 15*n` | 0 / 1 | 两个 MAC buffer，radio 1 和 2 |
| 14 | `0xba + 15*n` | 6 / 2 | 未建立；原厂仅在 `cfg+0x218` (IPA) 非零时分配，非 IPA 路径跳过 |
| 15 | 直接进入 `0x4924` | 7 / 0 | 错误环，radio 1（`hw_srng_table_kiwi[15].max_rings=1`） |
| 17 | `dp_mon_htt_srng_setup_1_0` (`0x48a96c`) | 1 / 1 | 监控状态环；`rxdma1_enable=0` 跳过 HAL 16/18/19，原厂对 `cfg+0x313=2` 建双环；移植版默认被 `kPreNoMonStatus` 跳过 |

`hal_srng_get_entrysize` 给出字节数，`0x4af4` 右移两位转成字数，`0x4b30` 移入字 3 的高半部，`0x4b3c` 按条目数相乘得到低半部。`0x4bb4` 至 `0x4bbc` 按分支设置位 25。移植版四个环的头字分别为 `0205000b / 0100010b / 0100020b / 0007010b`，大小和标志字分别为 `00024000 / 02022000 / 02022000 / 00082000`。这些是主机测试固定的当前编码。原厂 radio 重映射、可选标志、实际条目数和末字仍需独立核对。

### SRNG 参数和阈值

`hal_get_srng_params` 输出的 `+0x30` 是 HAL 标志。`htt_srng_setup` 从栈 `+0x18` 开始放置参数，因此读取 `+0x48`。HAL 位 3、4、5 分别进入 W3 位 27、28、29。位 25 由环类型分支决定。接收选择函数将同一结构放在栈 `+0x28`，读取 `+0x58` 的位 3，写入接收选择 W0 位 24。两种消息对同一标志的编码位置不同。

环建立日志按 HP、TP 顺序传参。`0x49e8` 将原 `x7` 保存至栈 `+8`，原 `x27` 保存在栈顶。默认分支把前者经 `x12` 写到 W4、W5，后者经 `x22` 写到 W6、W7。与移植版头、尾指针的排列相符。

`dp_soc_attach_wifi3` 将 `soc+0x44e8` 交给 `wlan_set_srng_cfg`。`dp_srng_configure_interrupt_thresholds` (`0xc73c..0xc7e4`) 仅对 `ring_type == 0`（`REO_DST`）与 `ring_type == 13`（`WBM2SW_RELEASE`）读取 INI 覆盖；**HAL 14、15、17 均无运行时 INI 覆盖**，直接以 HAL 类型乘 12 从静态表 `g_wlan_srng_cfg` 读取计时、批量和低阈值。此外，`dp_srng_init_idx`、`dp_srng_msi_setup`、`dp_srng_configure_interrupt_thresholds` 与 `hal_srng_setup_idx` 均不置位 HAL 标志位 3/4/5（swap 位），因此 `htt_srng_setup` W3 位 27..29 和 `htt_h2t_rx_ring_cfg` W0 位 24 在 Kiwi 上恒为 0。W11 高半字取计时右移 3 位，低半字取批量乘每项字数；低阈值非零时置 HAL 位 16，源环经 HAL 乘每项字数写入 W12。

| HAL 类型 | 静态表符号与初值（计时、批量、低阈值） | 每项字数 | W11 | W12 |
| --- | --- | ---: | --- | --- |
| 14，接收缓冲环 | `wlan_srng_rxdma_buf_cfg`：512、0、512 | 2 | `0x00400000` | `0x00000400` |
| 15，错误环 | `wlan_srng_default_cfg`：8、1、0 | 8 | `0x00010008` | `0x00000000` |
| 17，监控状态环 | `wlan_srng_rxdma_monitor_status_cfg`：512、1、128 | 2 | `0x00400002` | `0x00000100` |

移植版使用轮询，继续将 W8 至 W12 清零，未改 MSI、环大小、RBM 或 REO 路由。穷举 `htt_srng_setup` 对载荷指针 `x25` 的全部存储指令证实：**W0..W12 全部有写入点，W13 (`+0x34`) 在函数内从未写入**（保留分配后的未初始化 skb 尾字）。

### Kiwi 的接收选择与帧起点

对 `kiwi_v2` 的普通 BE 接收分支，`0x0c` 的长度差异之外还有两处会影响收包的字段。下表按从零开始的 32 位字编号列出静态还原值。原厂运行时的 `cds_get_conparam()` 返回值尚未采到。

| 消息字 | 原厂回调不等于 4 或缺失 | 原厂回调等于 4 | 移植版 Level 8 默认编码 |
| --- | --- | --- | --- |
| W2、W3 管理帧过滤 | 0、0 | 0、0 | 0、0 |
| W4 控制帧过滤 | `01000000` | `01000000` | `01000000` |
| W5 数据帧过滤 | `00200000` | `00200000` | `01240000` |
| W6 TLV | `0000000d` | `0000000d` | `0000000d` |
| W7 包头偏移与数据起点 | `00000110` | `00000190` | `01100190` |
| W8 MPDU 起点在高半字 | `00900000` | `00900000` | `00900000` |
| W9、W10 | 0、0 | 0、0 | 0、0 |

**模式来源。** `cds_open` 在 `0x1dc338` 引用 `.data+0xf0d8` 的 `dp_ol_if_ops`。`wlan_dp_txrx_soc_attach` 将表指针放在参数块 `+0x18`，`dp_soc_attach_wifi3` 把它存入 `soc+8`。表内 `+0xc8` 对应 `.data+0xf1a0`，其重定位指向 `cds_get_conparam`。`dp_rxdma_ring_sel_cfg_be` 在 `0x3ba634` 调用，`0x3ba638` 与 4 比较。没有运行日志时保留两种分支。

**偏移来源。** `hal_kiwi_attach` 在 `+0x490` 安装 `hal_rx_get_tlv_size_generic_be`，它把 272 写入第一个输出 `soc+0x4da`，把 400 写入第二个输出 `soc+0x4d8`。BE 根据上述模式选一个写入过滤参数 `+0x18`，`+0x1a` 清零，两个半字组成 W7。`+0x3c8` 和 `+0x3b0` 的 HAL 回调分别返回 144 和 0。若固件采用 272 而主机按 400 读取，主机会从帧内偏后 128 字节的位置解析。这仅推导出一种收包错误，不能据此解释启动后的固件异常。

**过滤来源。** `+0x728` 的 `hal_rx_en_mcast_fp_data_filter_kiwi` 返回 0，`0x3ba5f0` 因此选 `0x8001`。在输入标志 `0x400d` 的分支，`0x5a38` 至 `0x5a6c` 把输入的位 14、15、3 分别放在 W5 的位 18、21、24。只有位 21 置位。不能由此推断其他接收路径都不会收到组播帧。

**配置来源。** `cfg_ini_item_handler` 按 40 字节遍历 `.rodata+0x16e190` 的配置表。`cfg_parse` 和 `cfg_psoc_get_values` 均使用配置存储对象 `+0x1c` 作为值区起点。下表区分值区和 `wlan_cfg_soc_attach` 复制后的 SOC 配置对象，两边的 `+0x290` 含义不同。尚未找到本机运行时覆盖值。

| 名称 | 值区偏移 | SOC 配置偏移 | 模块内置默认值 | 对接收选择的影响 |
| --- | --- | --- | ---: | --- |
| `dp_pdev_lmac_ring` | `0x150` | `0x20` | 0 | W0 默认用传入 radio 加一。非零分支改读映射值 |
| `mon_drop_thresh` | `0x210` | `0x290` | 32 | 非零时设置 W0 位 27，数值写入 W11 的低位 |
| `dp_rx_buffer_size` | `0x290` | `0x84` | 2048 | W1 低 16 位。配置表允许 1536 至 4096，`wlan_cfg_rx_buffer_size` 对小于 2048 的值走异常分支 |

`0xd98` 到 `0xdbc` 把 64 位值 `0x2000` 写入 `+0x14c`，高 32 位即 `+0x150` 为零。`0xe50`、`0xe6c` 最终在 `+0x210` 写入低 32 位 32，`0xf48`、`0xf74` 在 `+0x290` 写入 2048。`0x5c8c` 将 W11 清零，`soc+0x5d8` 对应 BE 函数表 `+0xf8` 的 `dp_rx_word_mask_subscribe_be`，该模块中的实现直接返回。`0x5cc8` 合入阈值。

在使用上述默认值、HAL 环标志位 3 为零、BE 过滤参数未改动、两个 MAC buffer 环都存在的条件下，推算两个 W0 为 `0c00010c / 0c00020c`，W1 为 `00000800`，W11 为 `00000020`。移植版对应 `1400010c / 1400020c`、`00000800` 和 `00000000`。其中 W0 的位 24 受 HAL 标志控制，位 26 表示偏移有效，位 27 由阈值控制，位 28 在原厂监控 2.0 回调中取决于已清零的过滤参数。当前 Level 7 未下发这条消息。

**Kiwi 监控操作表更正与未写入尾字。** 进一步核对 `hal_attach` 与 `dp_mon_ops_register` 证实：**Kiwi 实际使用 `monitor_ops_1_0` + `dp_mon_register_feature_ops_1_0`，而非 `monitor_ops_2_0`**。`hal_attach` (`0x3d5e00..0x3d5e2c`) 通过掩码 `0x2480000000` (`target_type <= 0x25`) 将 `hal_kiwi_attach` 匹配到 `target_type ∈ {31, 34, 37}`（Kiwi/Mango/Peach）；`dp_mon_ops_register` (`0x494640..0x4947a4`) 的 `mask1 = 0x76ffb00000` 覆盖全部 `{31, 34, 37}` 并安装 `monitor_ops_1_0`，而 `mask2 = 0x8900000000`（`monitor_ops_2_0`）仅匹配 `{32, 35, 39}`。随后 `dp_mon_soc_attach` (`0x494ea8..0x494ecc`) 经 `monitor_ops_1_0+0x370` (`.data+0x4d090 -> .text+0x48afac`) 调用 `dp_mon_register_feature_ops_1_0`，后者在 `0x48b014..0x48b088` 将 `+0x330`、`+0x340`、`+0x348`、`+0x350`、`+0x358`、`+0x360` 全部显式清零，并把 `+0x3e8` 设为直接返回的 `dp_mon_mac_filter_set` (`0x48b600: ret`)；`dp_mon_ops_register` 仅将 `+0x338` 设为 `dp_rx_mon_hdr_length_set`（读取已被 BE 调用方在 `0x3ba594` 清零的 `filter_cfg+0x36`，对 W1 仅或入 0）。因此：

- 此前分析的 `dp_rx_mon_enable_fpmo` 清零 `+0x54` 仅发生在 `monitor_ops_2_0` 目标 `{32, 35, 39}`；在 Kiwi 路径上 `+0x360` 为 NULL，**`+0x54` (W21) 并未被驱动清零**。
- 穷举 `htt_h2t_rx_ring_cfg` 在 HTC 封包（`0x5e30`）前对载荷的全部存储指令证实：Kiwi 路径仅写入 W0..W11、W16 (`+0x40=0`) 与 W20 (`+0x50=0`)，**W12..W15 (`+0x30..+0x3f`)、W17..W19 (`+0x44..+0x4f`)、W21..W27 (`+0x54..+0x6f`) 均未被驱动写入**。
- `__qdf_nbuf_alloc` 在 `0x81134..0x8113c` 只清零 `skb->cb` 控制区，不传 `__GFP_ZERO`，不能推断载荷尾字已被清零。移植版继续禁止用补零猜测 Kiwi 整包。

**SRNG 边界、时序与重试。** `htt_srng_setup` 在 `0x4b0c`、`0x4b40` 分别比较条目字节数与 `0x400`、全环字数与 `0x10000`。`0x4c5c` 写入 W11 并清零 W12，`0x4c7c` 按标志覆盖 W12，W13 (`+0x34`) 在函数内无写入点。移植版保留 52 字节构造器，先验证字段可编码，再写入缓冲区。`tests/wmi_host.cpp::testSrngLimitsAndRetry` 检查边界与 CE 额度耗尽重试；新增 `testHttTargetAttachSequence` 独立回放两种配置：（A）`kPreNoMonStatus` + 4 B 版本请求（对照 Boot 51 Level 7），精确发出 5 条 HTT（1 版本 + 4 SRNG：5/0/0/7，全部早于 `VDEV_CREATE`，0 条 `0x0c`）；（B）开启监控状态 + 8 B 版本请求（对照原厂 HAL 17 双环与 Level 8），精确发出 7 条 HTT（额外两条 HTT 1，radio 1/2）。

**主机回放。** `WifiHw.h::RxLayout` 区分原有布局及 Kiwi 的两种布局。`WifiDp.h::rxFrame` 统一普通接收与 WBM 释放记录的长度检查和帧地址。`tests/dp_host.cpp::testKiwiRx` 覆盖两种布局 32 个边界样本；新增 `testRxSelectionAndLayoutPairing` 校验 `RxLayout::Port` 双 radio（1/2）的 72 B 逐字编码、确认 `httBuildRxSelection` 在双 radio 上均拒绝 `RxLayout::Kiwi` / `RxLayout::KiwiMode4`（返回 0 且缓冲区未改动），并用 1776 B（`2048 - 272`）跨布局边界样本证明 272 B 布局接受而 400 B 布局按 `rxTooLong` 拒绝。设备侧仍沿用原配置。

### 谁在回收缓冲区

| 运行阶段 | 控制环与 HTT | 数据环 | 接收选择 |
| --- | --- | --- | --- |
| Level 6 扫描中 | `linkRun → linkPump → cePoll / cePostRx / httTurn` | `PianoWifi.cpp` 第 3749 行在 `programmed` 时调用 `dpPoll`，丢弃上层载荷 | 此路径没有 `level8Selection` |
| Level 7 截至 Boot 51c | `linkRun` 在 `kLinkHandOff` 仍先执行 `linkPump` | `level6()` 已返回，`level8Turn()` 受 `level >= 8` 限制，原有 `dpPoll` 不再执行 | `level8Begin` 和 `level8Turn` 均未进入 |
| Level 7 本轮主机验证 | 处理完 CE 和 HTT 后继续服务数据环 | `linkAttachStationDp` 仅绑定已编程、共享同一 HTT 且已宣告 refill 的数据环。`linkPump` 调用 `dpPoll` 回收并丢弃载荷 | 没有新增任何下发命令 |
| Level 8 可用路径 | 沿用同一传输层 | `level8Turn` 调用 `dpPoll` 并处理数据交付、端口和发送 | 受 `gL8.on` 与 `kL8RxSelection` 控制。默认还改变 buffer manager、发送及其他行为 |

`WifiHtt.h::httTurn` 会读取 refill 尾指针、处理监控状态和错误环、记录 MAC 环指针。`WifiDp.h::dpPoll` 另行处理 REO、WBM、回收和重投。两者职责不同。Boot 51 的 `4640` 是采样时的尾指针位置，两条 MAC 环的 `0` 是当时的指针读数，都不足以证明耗尽或空环。当前离线版本同时检查 `dp.reo` 与 `reoExtra[3]`，实际硬件是否曾向后三个环投递数据仍待确认。

### 接收缓冲区的返回管理器与 REO 路由

原厂 BE 接收池初始化分支可追到 **RBM 6**。`dp_soc_attach_be` 在 `0x3b992c` 至 `0x3b995c` 将 5 写入 `soc+0x4644`。`dp_rx_pdev_desc_pool_init` 在 `0x2be70` 读取，`0x2be84` 加一，`0x2be90` 写至池对象 `+0x48`。`__dp_rx_buffers_replenish` 在 `0x27640` 从这里取出第四个参数，经过 HAL 槽 `+0x590` 调用 `hal_rxdma_buff_addr_info_set_be`。第二个字的位 0 至 7 是地址高位，位 8 至 11 是 RBM，位 12 至 31 是 cookie。

原厂 `dp_rx_desc_sanity` 在 `0x27094` 通过 HAL 槽 `+0x570` 读取 RBM，在相应分支接受基值加一或加三，即 6 或 8。此检查只说明该分支允许哪些值。Boot 51、51b 和 51c 复测日志都明确记录 `the firmware's own manager`，`l6pre=0x5bf`，对应移植版的 RBM 4。原厂模块的静态值和移植版的日志不能直接证明这个差异触发了异常。

REO 的目的地选择独立于 RBM。`dp_reo_remap_config` 在栈上填入 1、2、3、7 等选择值，由 HAL 槽 `+0x410` 分派至 `hal_compute_reo_remap_ix2_ix3_kiwi`。**仅当传入目的地数为 4 时**，`0x3e2114` 分支将前四个值重复两遍，IX2 和 IX3 均得到 `0x73217321`。通用 `hal_reo_ring_remap_value_get_be` 读取 `.data+0xffcc` 的 `reo_dest_ring_remap`，索引 0 至 7 给出 1、2、3、4、7、8、9、10。两处的第四个选择值不同，不能假设选择值 7 会送到第四个已编程环。移植版保留 IX2 和 IX3 的 `0x11111111`。

`hal_kiwi_attach` 在 `0x3dccb0` 引用 `.data+0x10df0` 的 `hw_srng_table_kiwi`。首行给出起始 ID 1、上限 8、每项 8 个字、R0 基址 `0xa384e4` 和步长 `0x78`、R2 基址 `0xa3b048` 和步长 8。上限仅描述硬件能力。移植版当前已规划和编程 ID 1 至 4。`dpTrafficPending` 检查这四个环，`dpPoll` 每轮各读取一次生产者指针，共享 64 条普通接收预算。空闲环剩余额度分给仍有积压的环。每个有进展的环只发布一次自己的尾指针，全部完成后统一回填。异常环和释放环保持独立预算。`rxByRing` 统计处理过的条目，包含丢弃和重复条目。

主机回放在回填环满时模拟同一缓冲区先后出现在 REO 和 WBM 完成环，旧代码重复交付。现在 `WifiDp.h::claimRxBuffer` 先核对 cookie 和总线地址，已在待回填队列中的缓冲区不会再次交付，轮询末尾统一重投。此检查仅覆盖等待回填的时间段，不能识别已重投后才出现的旧完成条目。诊断日志统计首次认领的 RBM 4、6、8、其他值和重复计数，不记录载荷。`testStationDp` 用 4、6 两种投放配置分别回放，并验证收到 RBM 8 后仍按原配置回填。模拟器主动注入完成条目，无法证明真实硬件在 RBM 4 下也会产生这些条目。

### REO 环数量、选择值和寄存器

原厂 PCI `0x1107` 经 `cdp_get_arch_type_from_devid` (`0x3ecc`) 与 `dp_soc_attach_wifi3` (`0x15758..0x15a44`) 将 `arch_id = 1`（`CDP_ARCH_TYPE_BE`）写入 `soc+0x4648`，并把 `.rodata+0x1dbeb8[1] = 16384` 存入 `soc+0x464c`。`dp_reo_dest_rings` 的配置项在 `.rodata+0x16ed48`，范围为 4 至 8；`cfg_parse` 将编译默认值 8 写入配置 `+0x110`，`wlan_cfg_soc_attach` 复制到 `+0x24`。**静态闭环证实 `cfg+0x224` 恒为 0**：`dp_soc_cfg_attach` (`0x3c7c98..0x3c7ca0`) 无条件调用 `wlan_cfg_set_dp_soc_nss_cfg(cfg, 0)` (`0x3da9ac`)，因此后续 `0x3c7ca8..0x3c7d10` 始终取 `cfg+0x24`（从不走 `+0x28` 的 NSS 环数），`dp_reo_frag_dst_set` (`0x3c3ae0`，跳转表 `.rodata+0x1d39e3[0]`) 也始终写入 `0`。同模块内置默认值还有 `dp_rx_hash = 1`（`0x160 → cfg+0x20c`）和 `dp_reo_rings_map = 0x7`（`0x21c → cfg+0x2c8`），本地转储中未见覆盖 INI。

**选择值 7 的硬件去向已静态闭环为 `REO2SW5`（SRNG ID 5），而非 `REO2SW4`。** `dp_soc_srng_init` (`0x3c6c30`) 以 `soc+0x1450` 为起点、步长 `0x58` 初始化 `soc->reo_dest_ring[0..N-1]`，经 `hal_srng_setup_idx` (`0x3d6798`) 将起始 ID 1 与索引相加得到 SRNG ID `i+1`。其中：

- `dp_ipa_ring_resource_setup` (`0x41f4ec`) 固定占用 `soc+0x1558`（即 `0x1450 + 3*0x58 = reo_dest_ring[3]`，SRNG ID 4，`REO2SW4`）作为 IPA REO 目的环；`dp_ipa_enable_autonomy` (`0x41ff1c`) 将 8 字节 `{4,4,4,4,4,4,4,4}` 经 `hal_ops+0x50`（`hal_gen_reo_remap_val_generic_be`，`0x3d38d4`）打包为 `0x44444444`（选择值 4 = `REO2SW4`）。
- `dp_get_num_rx_contexts` (`0x21658..0x21678`) 在 `soc+0x4648 == 1` 分支用 `~0x88`（`mov w8, #-0x89`）屏蔽 `cfg+0x2c8`（`dp_reo_rings_map`），显式排除索引 `3`（`REO2SW4`，选择值 4）和索引 `7`（`REO2SW8`，选择值 10）。
- 因此主机普通 RX 使用的物理环依次为索引 `0..2, 4..6` → SRNG ID `1..3, 5..7` → 选择值 `1, 2, 3, 7, 8, 9`；选择值 7 对应索引 4、**SRNG ID 5（`REO2SW5`，R0 `0xa386c4`，R2 `0xa3b068`）**。
- `dp_soc_attach_target_wifi3` (`0x17140..0x172d4`) 的 REO 编程顺序：`dp_reo_remap_config_be`（`arch_id = 1` 传 `num-2 = 6` → `IX2 = 0x21987321`、`IX3 = 0x73219873`）→ `dp_reo_frag_dst_set(0)` → `hal_ops+0x20`（`hal_reo_setup_generic_be` `0x3d2304`：调 `hal_ops+0x300` `hal_reo_config_kiwi` 写 `0xa38000 |= 0xc` 与 `0xa38b7c` 位 17..20、写老化计时 `0x186a0`/`0x9c40` 及 `0xa3800c`/`0xa38010`）→ `hal_ops+0x38`（`hal_reo_set_err_dst_remap_kiwi` 写 `0xa38028/2c = 0`）→ `hal_ops+0x40`（`hal_reo_enable_pn_in_dest_kiwi` 写 `0xa3804c = 1`）。

移植版当前只编程 `REO2SW1..4`（SRNG ID 1..4），若在未编程 `REO2SW5` 的情况下改成选择值 7 会把帧路由到未配置环。移植版继续保留 `IX2 = IX3 = 0x11111111` 与既有 RBM；`tests/dp_host.cpp::testKiwiReoGeometryAndPostRepostScope` 独立验证 `REO2SW1..4` 寄存器布局与 `REO2SW5`（`0xa386c4`/`0xa3b068`）未被触碰。

`dp_reo_remap_config` 构造的输入为 `1,2,3,7,8,9,0,0`。当 `soc+0x4648` 的半字为 1 时传入环数减 2，为零时按 `ipa_config_is_vlan_enabled` 的结果减 2 或减 1。`replay_reo_pack` 用本地模块的加载、移位、合并及分支指令回放，不写设备。函数参数和输出如下。

| 传入数量 | IX2 | IX3 | 触发条件举例 |
| ---: | --- | --- | --- |
| 4 | `73217321` | `73217321` | 6 减 2 |
| 6 | `21987321` | `73219873` | 8 减 2 |
| 7 | `21321321` | `13213213` | 8 减 1，落到只用前三个值的分支 |
| 8 | `00987321` | `00987321` | 直接回放编码器，不代表上述调用方会传 8 |

### 重投前已经可见的完成记录

一轮普通接收最多处理 64 条。若第 1 条和第 65 条指向同一缓冲区，两条在第一轮开始时都已可见。轮末重投清除了 `held`，旧代码下一轮会再次交付第 65 条。此时固件已经可以使用该缓冲区。

`WifiDp.h::RxPostHistory` 对四个 REO 目的环、异常环和 WBM 释放环分别记录累计消费位置和本轮可见的末尾位置。只对实际重投的 cookie 更新轮次。处理记录时，若它的位置不晚于上次重投时已观察到的末尾，就跳过载荷读取、交付和再次回填。链接描述符内的多个缓冲区共享该描述符的位置。诊断的 `before repost` 记录这类重复，`already held` 仍统计待回填期间的重复。

历史保留 256 轮。WBM 最多积压 16383 条，每轮处理至多 64 条。REO 每个有积压的目的环至少分到 16 条或处理完该环，异常环单独处理至多 64 条。历史占用 77880 字节的固定主机内存，不增加 DMA 分配，不改 cookie 编码。**重投之后才首次可见的记录**仍按新记录处理。仅靠相同地址和 cookie 无法区分迟到的旧记录和新一轮正常接收。

`testRepostBoundary` 在旧实现上有 3 项检查失败。回放覆盖 REO 物理绕回、异常环和释放环跨轮重复、相同地址重新使用、WBM 最大积压和历史槽复用。WBM 最后一轮同时出现重投前的旧条目和之后的新条目，只有新条目进入回填。Boot 51 没有记录这些环的完成顺序，尚无法把此问题与当时的固件断言联系起来。

**原厂重投后旧记录核对结论（无代际位）。** 静态审查证实原厂同样没有在 20 位 cookie 中编码代际位：`dp_rx_desc_cookie_2_va_be` (`0x3be6f4..0x3be70c`) 与 `dp_rx_wbm_err_reap_desc_be` (`0x3bea3c..0x3bea60`) 仅将 20 位 cookie 拆为 11 位页号与 9 位页内索引（0 位代际）。`dp_rx_process_be` (`0x3bca60..0x3bcac8`) 与 `dp_rx_wbm_err_reap_desc_be` (`0x3bea74..0x3beda4`) 只检查描述符 `in_use`（`[x20, #0x1e]` 位 0），发现为 0（尚未重投的重复完成）时递增 `soc+0x3518`/`soc+0x351c` 并调用 `dp_rx_dump_info_and_assert`；`__dp_rx_buffers_replenish` (`0x275fc..0x2760c`) 在重投时检查 `in_use == 0` 并置位 0；`dp_rx_wbm_desc_nbuf_sanity_check` (`0x3cbf60`) 在本模块为空操作（`mov w0, wzr; ret`）。因此移植版 `RxPostHistory` 已完整覆盖重投前重复，不改动线上 cookie 编码；`tests/dp_host.cpp::testKiwiReoGeometryAndPostRepostScope` 进一步校验重投前拦截与重投后同地址/同 cookie 正常接收的边界。

## 入网路径的证据

`lim_send_switch_chnl_params` 在 `0x2c71d4` 调用 `wma_pre_chan_switch_setup`，该函数有进入 `wma_vdev_pre_start` 的路径。准备成功后，调用方在 `0x2c71f0` 提交启动。另一路 `lim_mlm_add_bss` 在 `0x2a3144` 调用 `wma_pre_vdev_start_setup`，后续有 `wma_vdev_pre_start` 和 `vdev_mgr_start_send`。不能将后者的 Peer 创建分支视作前者的必经步骤。

| 原厂准备阶段 | 条件与编码 | 移植版对照 |
| --- | --- | --- |
| NSS 与射频链 | `0x38509c` 检查上下文字节 `+0x103f`，为零时跳过。`tlv_ops+0x98` 指向 `send_vdev_nss_chain_params_cmd_tlv`。命令 `0x5021`，TLV 标签 `0x2fb`，含 TLV 头共 76 字节 | `WifiSta.h::postParam` 设置 `VDEV_PARAM_NSS`，没有发送这条独立命令 |
| 收发聚合 | `0x385164` 调用 `wma_set_tx_rx_aggr_size`，另有带条件的第二次调用和按 AC 配置。命令 `0x5019`，标签 `0x20e`，含 TLV 头共 20 字节。服务 `0xf6` 控制标志 `0x40`，类型 1 设置 `0x4` | 未确认本机服务位和配置值，未插入命令 |

两条命令的长度都不含 WMI 命令头。`wmi_service_enabled` 在 `0x121cd4` 至 `0x121cd8` 通过服务表将内部编号转成固件位图编号。`wmi_tlv_attach` 在 `0x147a70` 写入索引 `0xa0` 对应的 173，在 `0x147d20` 写入索引 `0xf6` 对应的 292。两项的作用不同。

- **位 173** 位于 `SERVICE_AVAILABLE` 的第一段位图第 2 个字的位 13。`wma_rx_service_ready_event` 在 `0x398b28` 查询服务 `0xa0`，在 `0x398b38` 写入 `0x103d + 2`，刚好是 `wma_vdev_pre_start` 检查的 `0x103f`。`hdd_store_nss_chains_cfg_in_vdev` 调用 `sme_populate_nss_chain_params` 和 `sme_store_nss_chains_cfg_in_vdev`。后者与启动前配置都通过 `mlme_get_ini_vdev_config` 访问 VDEV 扩展对象 `+0x40`。还需核对首次入网时实际使用的逐频段链参数。
- **位 292** 位于扩展数组第 2 个字的位 4。它控制 `0x5019` 的 `0x40` 标志，不能用于判断整条命令是否应发送。`WifiWmi.h` 对两项都区分支持、缺失和位图不足以判断三种状态。Boot 51 系列旧日志仅报告其他能力，不能补推这两位。新增诊断只读，未启用新命令。

`mlme_cfg_on_psoc_enable` 将配置值区 `+0x20c8` 和 `+0x20dc` 的 `gTxAggregationSize`、`gRxAggregationSize` 分别写入 `+0xb3c` 和 `+0xb50`。内置默认值为 1024 和 256。`wma_vdev_pre_start` 在 `0x38515c` 和 `0x385160` 取出两者，类型 0 的命令构造器把它们写入 TLV `+8` 和 `+12`。发送值只接受 0 至 64、512 或 1024。类型 1 的可选分支通过 `wlan_mlme_get_max_amsdu_num` 读取 `gMaxAmsduNum`，内置默认值为 0。仍需区分这些编译默认值和目标设备实际运行值。

原厂 `sta_mlme_vdev_start_send → lim_sta_mlme_vdev_start_send → lim_process_mlm_join_req → lim_send_switch_chnl_params`。后者含有信道准备和 `vdev_mgr_start_send → tgt_vdev_mgr_start_send` 分支。通过接口分派进入的 `target_if_vdev_mgr_start_send` 会先启动响应计时器，再调用 `wmi_unified_vdev_start_send`。尚未逐个还原这里的间接调用和每种漫游分支。

原厂 `lim_process_beacon_frame` 与 `lim_process_probe_rsp_frame` 分别在 `0x29d3ec` 和 `0x2aa00c` 调用 `lim_check_and_announce_join_success`。从消息分派可以继续追到 `lim_process_mlm_join_cnf → lim_sta_send_add_bss_pre_assoc`，后者调用 `wma_pre_assoc_req` 和 `lim_process_sta_add_bss_rsp_pre_assoc`。后续 `lim_process_mlm_req_messages` 有认证帧发送分支。这里存在异步消息和状态条件，不能把所有静态调用串成一次无条件执行，也没有证据表明移动 Peer 创建位置即可修复问题。

### 分频段链配置

原厂 `cfg_parse` 在 `0x1ec4` 至 `0x1f24` 给八个配置字写入 `0x02492492`，每个三位分组的默认值为 2。`mlme_cfg_on_psoc_enable` 把这些字复制到 MLME 对象，两个频段的 NSS 字段在复制时调整了顺序。

| 参数 | 2.4 GHz 配置偏移 → MLME 偏移 | 5 GHz 配置偏移 → MLME 偏移 |
| --- | --- | --- |
| TX chains | `0x2064 → 0xd5c` | `0x2068 → 0xd60` |
| RX chains | `0x206c → 0xd64` | `0x2070 → 0xd68` |
| TX NSS | `0x2078 → 0xd6c` | `0x2074 → 0xd70` |
| RX NSS | `0x2080 → 0xd74` | `0x207c → 0xd78` |

`sme_populate_nss_chain_params` 用 `.rodata+0x1def50` 表按模式取移位量，按频段读取并提取三位。它还按调用参数、双流配置和 `wlan_coex_psoc_get_btc_chain_mode` 的结果限制取值。内置值不能证明两条链在本机同时启用。移植版未新增 `0x5021` 或 `0x5019` 命令。

### VDEV_CREATE 的分频段空间流数

原厂 `hdd_update_tgt_cfg` 调用 `hdd_update_vdev_nss`。上限从 1 开始，启用 2×2 且未启用低于 20 MHz 的模式时升至 2。随后两次调用 `sme_update_vdev_type_nss`，分别传入频段 0 和 1。`hdd_update_nss_in_vdev` 还存在先更新 MLME 配置再以上限 2 重新计算的路径。

| 数据流 | 2.4 GHz | 5 GHz |
| --- | --- | --- |
| MLME 接收 NSS 配置，STA 取低 3 位并限制到上限 | `+0xd74` | `+0xd78` |
| `csr_get_vdev_type_nss` 模式 0 读取 | `+0x5508` | `+0x5512` |
| MLME 对象 → 创建参数 | `+0x18 → +0xc` | `+0x19 → +0xd` |
| `send_vdev_create_cmd_tlv` 写入 TX、RX，相对首个 TLV 头 | `+0x3c / +0x40` | `+0x4c / +0x50` |

同一频段的 TX、RX 取同一个字节。移植版将 `LinkOptions::staNss` 的两项分别限制在 1 至 2 流，报告单链时两项均设为 1。保留默认 2/2，未根据特定硬件模式的链掩码推断原厂运行配置。传输层接受创建命令后，Level 7 沿用相同的两项。选中候选后按其频段设置 `VDEV_PARAM_NSS`、选择 PHY 并写入 `VDEV_START`。开启参数配置且换候选后流数变化时，只补发 NSS 参数。未新增 `0x5021`。

`testVdevStreams` 检查 92 字节命令的两种非对称组合及模拟固件收到的 1/2。站点回放中 5 GHz 候选未回应，换到 2.4 GHz 后启动流数从 2 变为 1。每条命令等待一轮发送额度时仍只更新一次 NSS，省电与功率参数没有重发。两频段同值时沿用原命令顺序。

### 固件上报的分频段链掩码

`SERVICE_READY_EXT` 的 `MAC_PHY_CAPABILITIES` 从 `init_deinit_populate_hw_mode_capability` 经 `init_deinit_populate_mac_phy_capability` 和 `tlv_ops+0xcc0` 进入 `extract_mac_phy_cap_service_ready_ext_tlv`。原厂读取的数组步长为 `0xf0` 字节，含 4 字节 TLV 头。下表字索引从值区 W0 起算，偏移由提取指令和 `wma_populate_soc_caps` 使用的日志字段名交叉核对。

| 字段 | 值区字索引 | 含头偏移 | 原厂主机结构偏移 |
| --- | --- | --- | --- |
| 2.4 GHz VHT MCS | W9 | `0x28` | `0x2c` |
| 2.4 GHz TX、RX 掩码 | W12、W13 | `0x34`、`0x38` | `0x3c`、`0x40` |
| 5 GHz TX、RX 掩码 | W20、W21 | `0x54`、`0x58` | `0x60`、`0x64` |

`wma_get_rx_chainmask` 还按频段标志分别读取主机结构 `+0x40` 和 `+0x64`。旧日志的 `ch2g` 和 `ch5g` 实际打印 W9 至 W12。因此 Boot 51、51b、51c 的模式 0 和 5 下，PHY 0 的旧 `ch5g=0xfffa/0x3` 只可恢复出 **2.4 GHz TX 掩码 `0x3`**。其余三个掩码没有记录。掩码只描述能力，不能推断入网时实际启用了几条链。

现有 `wmiHeRadioCaps` 读取 5 GHz 掩码的位置正确。修正了诊断行与它使用不同位置的问题，`mask2g` 和 `mask5g` 均按 TX、RX 输出。`words` 表示该行值区的完整字数。若字索引大于或等于 `words`，对应的零为缺失值。`testKiwiMacPhy` 用独立构造的 59 字行和 7 种短行回放，检查相邻字段、对象复用和收发链不对称时的 HE 速率限制。修正前链掩码测试失败 13 项。

### INIT 的射频链掩码

配置默认值和服务就绪后的值有两个不同写入点。下表中的 W7、W8 属于 WMI INIT 的资源 TLV。

1. `wma_open` 在 `0x394e14` 调用 `wma_set_default_tgt_config`。两次 64 位存储先把资源 `+0x20/+0x24` 设为 7。
2. `init_deinit_service_ready_event_handler` 在 `0x947ec` 传入目标对象 `+0x298`。经 `wmi_get_target_cap_from_service_ready` 的 `+0x8e0` 槽，`extract_service_ready_tlv` 将包含头的偏移 `+0x28`（值区 W9）复制至输出 `+8`，即目标对象 `+0x2a0`。
3. 基础服务回调返回后，`0x94cc8` 直接调用 `init_deinit_chainmask_config`。它按链数左移全 1 的字再取反，将结果同时写入目标对象 `+0x60/+0x64`。资源起点是 `+0x40`，因此这里覆盖了第一步的两个默认值。
4. `init_cmd_send_tlv` 在 `0x13b234..0x13b240` 将这两个字写到命令缓冲区 `+0x40/+0x44`。资源值区从 `+0x24` 起，分别为 W7 和 W8。

移植版原先收到 EXT2 就强制恢复 7。现在沿用 `chainMaskOf` 算出的掩码，1、2、3 条链对应 1、3、7。0 或大于 8 的报告沿用移植版的双链回退。新版 `WMI_INIT resource` 从已构造的命令里读取并打印 TX/RX 掩码。三份 Boot 51 复测日志均有 `rfChains 2`，按原厂这条路径会得到 3。旧版命令首尾摘要未覆盖 W7、W8，不能还原当时线上的值，也不能据此确认固件触发异常的原因。

### 启动响应及其后的分派

原厂 `target_if_vdev_mgr_wmi_event_register` 在 `0x98f80` 注册响应回调。内部事件号 7 经 `wmi_tlv_attach` 映射到 `0x5001`。`wmi_vdev_attach_tlv` 把 `extract_vdev_start_resp_tlv` 安装在操作表 `+0xa40`，与 `wmi_extract_vdev_start_resp` 的读取位置相符。该提取器访问固定 TLV 值区前 10 个字。此处只确定读取范围，不能据此断言所有固件版本的响应长度固定为 40 字节。

| 值区字索引 | 含义 | 处理依据 |
| --- | --- | --- |
| 0、1 | VDEV、请求方编号 | 保留原值。没有证据证明请求方编号能区分同一 VDEV 的多次启动 |
| 2、3 | 响应类型、状态 | 原厂解析后类型放在主机结构 `+0xc`，状态放在 `+8`。类型 0 为启动，1 为重启 |
| 4、5 | 链掩码、流模式 | 旧短响应仍按实际可用字数解析 |
| 6 | MAC 编号 | 原厂在资源配置的特定分支中先检查非零再减一。移植版只记录原始编号，不解释为地址 |
| 7、8、9 | TX 流数、RX 流数、最大发射功率原值 | `wma_vdev_start_resp_handler` 的取值指令及日志格式相互印证。未用这些值重配设备 |

`target_if_vdev_mgr_start_response_handler` 根据响应类型选择计时器，`0x99694` 停表成功才进入 `+0x3e8` 的回调。`tgt_vdev_mgr_start_response_handler` 获取对应 VDEV 的 MLME 对象，经表内 `+0x98` 进入 `vdevmgr_vdev_start_rsp_handle`，后者调用 `wma_vdev_start_resp_handler`。状态为零时有保存流数、处理 MAC 编号和复制信道信息的路径。原厂还检查信道切换状态及关联类型。`wma_sta_mlme_vdev_start_continue` 在非切换分支对关联类型作比较，小于 2 时进入 `lim_process_switch_channel_rsp`，等于 2 时进入 `lim_handle_add_bss_rsp`。这些是有条件的调用点，尚不能断言这台设备当时进入了哪条分支。

移植版只提交首次启动命令。`staSent` 在传输层接受命令后标记已发送，重新计算响应截止时间。等待发送的命令仍有独立的队列超时，取消时不会为未提交的启动补发 VDEV_STOP。仅当 VDEV 编号匹配、类型为 0、命令已提交且事件时间在发送时间至截止时间之间时，响应才能推进状态。重复、过期和重启响应不会覆盖已接受结果。同一时间窗口内同编号、同类型的旧响应仍无法仅凭这些字段排除。

`tests/sta_host.cpp::testStartResponseWindow` 在修改前复现了未提交就进入清理、发送延时占用响应等待时间以及误收重启和过期响应的问题。修正后，排队等待 450 ms 的模拟命令仍有完整的 500 ms 响应时间，在截止时刻接受正确响应，晚 1 ms 则超时。`tests/assoc_host.cpp` 覆盖 4 至 11 字的响应、非整字长度、截断输入和解析对象复用。Boot 51 系列只记录了状态 0 和 37 ms 耗时，不能据此将这些主机问题认定为固件异常的原因。

### 启动响应的 MAC 编号与命令的 PDEV 编号

原厂 `init_deinit_populate_service_bitmap` 调用 `wmi_save_service_bitmap`，经 `tlv_ops+0x8c8` 进入 `save_service_bitmap_tlv`，把 128 字节基础位图复制到 `+0x18d0` 指向的缓冲区。以下字索引均从 0 开始。

1. `wma_rx_service_ready_event` 在 `0x398a00` 查询内部服务 `0x73`。`wmi_tlv_attach` 在 `0x1479d4` 写入一对寄存器，其中 `+0x1cc` 的值为 99。`is_service_enabled_tlv` 对 128 以下的服务每 32 位只使用低 4 位。因此服务 99 在 `SERVICE_READY` 的 W24 位 3，旁边的位 2 是 11ax。服务 173、292 使用另外的 `SERVICE_AVAILABLE` 位图。
2. `0x398a2c` 把查询结果的低位写到目标对象 `+0x13c`。`lmac_get_tgt_res_cfg` 返回该对象 `+0x40`，因此 `wma_vdev_start_resp_handler` 在 `0x3809ac` 读取资源 `+0xfc` 时取到同一字段。值为零时保留响应 W6 原值，非零时先检查 W6 非零再减一。
3. `init_cmd_send_tlv` 把资源 `+0xfc` 复制到命令缓冲区 `+0xf8`。值区从 `+0x24` 开始，因此对应 INIT 资源 W53。相邻 W54 来自资源 `+0x100`，服务就绪处理在 `0x398a28` 给它写入 7。该写入点无法证明后续没有覆盖，也未确认 W54 含义。

移植版保留 W53、W54 为 0，`logWmiInitWire` 从已构造的 INIT 读取这两个字，与服务 99 同行输出。`testInitExtended` 覆盖相邻位、置位、清零、刚好覆盖 W24、截断和复用，缺字记为 `unknown`。端到端模拟在服务 99、173、292 同时置位时检查 W53、W54 均保持 0。Boot 51 旧日志只保留了部分位图和 INIT 首尾，无法恢复当时的服务 99 或这两个字。

命令使用的 PDEV 编号还取决于另一组函数。`tlv_ops` 位于 `.data+0xd948`。初始槽 `+0xe00` 对 `0xff` 返回 0，其余原样返回。槽 `+0xe28` 对主机编号 0 至 2 按 `+0x1dfc` 标志查表或加一，范围外返回 0。`wmi_tlv_pdev_id_conversion_enable` 能把 `+0xe00` 改为后一函数。尚未证实本机调用了启用函数，也没有证据表明服务 99 单独决定这些命令的取值。

| 命令 | 原厂转换槽 | 写入命令值区 | 移植版当前值 |
| --- | --- | --- | --- |
| `VDEV_CREATE` | `+0xe00` | W6，`0x12fb0c` | 0 |
| `SCAN_CHAN_LIST` | `+0xe00` | W2，`0x1341b4` | 0 |
| `SET_CURRENT_COUNTRY`，标签 `0x25f` | `+0xe28` | W0，`0x141924` | 0 |
| `PDEV_SET_PARAM` | 参数结构 `+8` 的字节为零选 `+0xe00`，否则选 `+0xe28` | W0，`0x1314d0` | 0 |

**命令的主机输入与静态闭环。** `wlan_objmgr_psoc_pdev_attach` 在首槽空闲时将 PDEV `+0x28` 置零。`vdev_mgr_create_send` 从 VDEV `+0xd0` 所指的 PDEV 读取该字节并放入参数 `+0x10`。`tgt_vdev_mgr_create_send` 经 `+0x4f8` 回调转交 `target_if_vdev_mgr_create_send`，后者通过 `wmi_unified_vdev_create_send` 的 `+0x88` 槽进入编码器。`wma_update_channel_list` 将请求清零后写入 `+4` 的信道数和 `+7` 的标志，参数首字仍为零。进一步静态闭环其余两条命令：

- **`SET_CURRENT_COUNTRY` (`0x3a001`)**：`reg_set_country` (`0xf94ac..0xf94b0`) 无条件将 `0xff`（`WMI_PDEV_ID_SOC`）写入 `cc_req.pdev_id`（`[sp, #0x13]`），随后在 `0xf960c..0xf9638` 经 `reg_get_psoc_tx_ops` (`+0x320`) 的 `+0x28` 槽（`target_if_register_regulatory_tx_ops` 在 `0x9d698..0x9d6a0` 安装于 `+0x348` 的 `tgt_if_regulatory_set_country_code`，也是全模块唯一调用 `wmi_unified_set_country_cmd_send` 的位置）进入 `send_set_country_cmd_tlv` (`0x1418b8`)。后者读 `[x1, #3]` 的 `0xff` 交给 `+0xe28`，因 `0xff > 2` 返回 **`0`** 写入线上 W0，与移植版 `kWmiPdevIdSoc = 0` 一致。
- **`PDEV_SET_PARAM` (`0x4003`)**：全模块 `wmi_unified_pdev_param_send` 的全部 WMA 调用方（如 `wma_pre_vdev_start_setup`、`wma_set_mgmt_frame_protection`、`wma_set_cts2self_for_p2p_go`、`wma_set_idle_ps_config`、`wma_enable_disable_imps`、`wma_set_vc_mode_config` 等）均将 `param+0x8`（`is_host_pdev_id`）清零，因此选择 `+0xe00` 旧转换槽并传入 `0`，线上 W0 为 **`0`**，同样与移植版一致。

**转换表启用条件。** `wma_open` 注册类型 0 的 `wmi_tlv_attach`。`wmi_unified_attach` 把参数 `+8` 的零复制至 WMI 句柄 `+0x2f4`，允许启用函数调用 `+0xf18`。全模块 `CALL26`/`JUMP26` 重定位中对 `wmi_pdev_id_conversion_enable` 和 `wmi_tlv_pdev_id_conversion_enable` 均为 0 调用。移植版保留上述四条命令的编号写法，`tests/wmi_host.cpp::testKiwiInitW54AndPdevRoutes` 独立回放校验 `SET_CURRENT_COUNTRY` 与 `PDEV_SET_PARAM` 线上 W0 均为 0。

**能力表中的目标编号。** 原厂在 `0x13eb28` 只读取含头偏移 `+8` 的一个字节，将原始编号保存在主机结构 `+0xf8`，经 `+0xe08` 转换的值放在 `+4`。可选的频段映射通过 `init_deinit_derive_band_to_mac_param` 读取 `+4`，再经 `init_cmd_send_tlv` 的 `+0xe00` 转回目标编号。移植版保留目标编号，诊断、HE 和频段映射均改取 W1 低 8 位。原先按低 16 位提取，在合成的高位非零样本上有 14 项检查失败。非 EXT2 路径的可选 `0x24b` 两项经回放确认写入 1、2。Boot 51 日志原本就显示 1、2，且移植版在 EXT2 路径省略这张表，无法据此解释该次断言。

**W54 与 INIT 可选回调静态闭环。** 对 `qca_cld3_kiwi_v2.ko` 整个 `.text` 穷举扫描 64 位/32 位存储与基址偏移指令证实：

- **`target_info+0x1678`（`tif_ops`）恒为 `NULL`**：全模块仅 `cfg_parse` (`0x2490`) 含 64 位 `STR #0x1678`，且 `target_if*/init_deinit*/wma_*/lmac_*` 中无任何向 `target_info+0x1678` 取址的 `ADD #0x1600/#0x1670/#0x1678/#0x1680`（仅 `wma_get_he_capabilities` 有一处无关 `ADD #0x1000`）。因此 `init_deinit_prepare_send_init_cmd` 的 `+0x40/+0x48/+0` 与 EXT 处理器的 `+0x60` 全部无条件跳过。移动版 CLD3 改由 `wma_open` (`0x394d38`) 经 `target_if_register_legacy_service_ready_cb` (`0x91124`) 注册 `wma_legacy_service_ready_event_handler` (`0x395a1c`)，按事件号分派 `0x00`/`0x01`/`0x3e`/`0xdb`。
- **`preferred_hw_mode`（`target_info+0x1e8`）在 Kiwi 多模式 EXT 下恒保持 `11`**：`target_if*/init_deinit*/wma_*/lmac_*` 中仅有 3 条 32 位 `STR #0x1e8`（`target_if_alloc_psoc_tgt_info` `0x91294` 置 11、`init_deinit_populate_hw_mode_capability` `0x9674c` 仅在单模式 1 时置 12 及 `0x967f8` 排名回写），且 `lmac_get_preferred_hw_mode` 零调用。Kiwi Boot 51 EXT 含 3 种模式（`0, 5, 8`），故原厂保持 `11` 并跳过 `0x203`/`0x24b` 模式 TLV。
- **W54（`target_info+0x140` = 资源 `+0x100`）在原厂 INIT 前恒为 `7`**：`target_if*/init_deinit*/wma_*/lmac_*` 中仅 `wma_rx_service_ready_event` (`0x398a28`，无条件写入 `7`) 与启动后的 `wma_vdev_pre_start` (`0x385044`) 存在 `STR32 #0x140`，且 `lmac_get_tgt_res_cfg` 仅有的 3 处调用（`wma_vdev_start_resp_handler`、`wma_add_peer`、`wma_pasn_peer_create`）均在 INIT 之后。因此原厂在 Kiwi 上发送 **`W54 = 7`**，而移植版当前发送 **`W54 = 0`**（由 `tests/wmi_host.cpp::testKiwiInitW54AndPdevRoutes` 固定记录为静态差异，尚无实机因果证据）。

### INIT 的等待条件和模式选择

原厂对扩展消息逐级判断。两处分支的日志字符串分别给出等待扩展消息和直接发送 INIT 的路径。

| 判断时机 | 内部编号 → 服务位 | 读取位置 | 置位时 | 清零时 |
| --- | --- | --- | --- | --- |
| `SERVICE_READY` 后，`0x94ee8` | 92 → 77 | 基础位图 W19 位 1 | 等 EXT | 进入 INIT 准备 |
| EXT 后，`0x95320` | 189 → 220 | `SERVICE_AVAILABLE` 第一段位图 W2 位 28 | 等 EXT2 | 进入 INIT 准备 |

移植版 `initCapabilitiesReady` 在阶段 604 检查这两个条件。声明了支持的事件需要在阶段截止时间内收到，未声明支持的分支无需等待。读不到相关位图字时保留原来的短等待，默认 500 ms。明确声明 EXT 时检查模式和监管信息能否解析出映射，缺少 HE 能力本身不会阻止初始化。EXT2 需在 EXT 后到达，固定 TLV 至少包含 8 个完整字，且外层 TLV 序列完整、固定头唯一。解析失败计入 `badMessages`，允许截止前重收。进入 INIT 后冻结能力，等待发送额度时旧消息不会改写配置。

原厂 `target_if_alloc_psoc_tgt_info` 将首选模式 `+0x1e8` 初始化为 11。`init_deinit_populate_hw_mode_capability` 遇到 11 会跳过排名。仅有一行且模式 ID 为 1、内部服务 `0x55` 未启用的分支能将首选模式改为 12。值为 12 时按 `.rodata+0x1dc938` 的优先级比较，循环结束后写回选中值。其他显式模式走编号匹配。`init_deinit_is_preferred_hw_mode_supported` 对 11 直接返回成功。

移植版仍按排名选能力行。Boot 51 系列的 0、5、8 中，5 优先级最高。旧日志的 `hwMode 5` 只说明解析选中了这行。新版区分 `rankedMode` 和实际构造的 `WMI_INIT mode`。模式 11 和 EXT2 路径省略模式与映射 TLV，未假定两者等价。旧日志三次都记录了 EXT、EXT2 和 376 字节 INIT，未保存服务位 77、220 的取值。

`testCapabilityOrder` 覆盖服务位缺字、置位和邻位、EXT 迟到、EXT2 提前或截断、截止时间边界、初始化前回调和发送缓冲区耗尽。旧时序在首组回放中失败 13 项。链掩码回放另有 5 项在修正前失败。两组修正后均通过。

EXT 处理器还会检查目标对象 `+0x1678` 指向的回调表的 `+0x60` 槽。INIT 准备函数先检查同一张表的 `+0x40`、`+0x48`，随后检查 `+0`。按模块内函数的类型标记，四个槽依次有 3、5、5、1 个匹配项且无直接 ABS64 绑定；结合上节全模块穷举扫描，已证实 `target_info+0x1678` 恒为 `NULL`，四个可选回调在 Kiwi 上均无条件跳过。移植版 W54 暂维持 0，记入单变量对照候选项。

### Boot 51 的 INIT 回放

`testKiwiInitReplay` 将 Boot 51、51b、51c 共同记录的 ABI、硬件模式 0、5、8、五行 MAC/PHY 拓扑和两个频段范围放入模拟固件。两段扩展事件分别为 1576 和 1280 字节。未记录的服务位 77、220、99、部分 HE 字段与填充使用合成值。第一段延后 501 ms 送达，驱动仍等待第二段，随后只提交一次 376 字节 INIT，模拟固件继续到创建接口和完成扫描。

三份旧日志各自保留了命令偏移 `0x000..0x03f` 和 `0x138..0x177`。脚本与主机回放均逐字检查这两段，共 32 个字。中间 248 字节没有原始记录。回放在模拟固件侧另验资源 W7、W8 为 3，W67 为 `0x4020`，W68 为 `0x32`。这些检查不能证明旧版设备收到相同的中段数据。

原厂 `extract_service_ready_ext2_tlv` 取 EXT2 固定值区 W7 的低两位，沿目标对象 `+0x28 + 0x388 + 0x28` 写到 `+0x3d8`。`init_deinit_prepare_send_init_cmd` 在 `0x93d78` 查询内部服务 `0x121`，对应服务位 365。置位时使用版本 2，否则保留上报版本。结果写在 `+0x1b1`，即资源 `+0x171`。`init_cmd_send_tlv` 在 `0x13b6d4` 插入资源 W67 的位 5 至 4。该路径与三份日志的 `peerMeta 1(eff 2)` 相符。

### 启动后的目标帧同步

`lim_process_switch_channel_rsp` 的一条路径在 `0x2a8020` 保存状态 2，`0x2a88a8` 激活计时器，随后有 `0x2a89c8` 发送 Probe Request 和 `0x2a89d0` 再次激活计时器的调用点。`lim_check_and_announce_join_success` 分别有空 SSID 检查和 Probe Response 的 SSID 比较。同步成功和 `lim_process_join_failure_timeout` 分支都处理计时器 2、18，通过消息 `0x3ed` 报告结果。`lim_process_mlm_join_cnf` 检查状态和结果，成功分支进入预关联。另有直接调用确认函数的分支，不能据此要求所有入网或漫游都必须等待新帧。

本轮只在 `staProbeTarget` 指定的可见 2.4 GHz 热点诊断中启用 `kStaJoinSync`（718）。收到已提交的 VDEV_START 成功响应后，等待当前目标的 Beacon 或发给本站的 Probe Response。检查接收状态、发送地址、BSSID、原始 SSID 字节、信道、信息元素长度和安全配置。扫描缓存和启动前处理过的帧不会触发认证。同步帧仍交给扫描列表。这里以主机收到事件的顺序为准，无法判断固件内部是否曾缓存这帧。

等待使用已有 `stepMs` 超时，设备默认 3000 ms。可选的 500 ms 观察期从启动响应算起，收到目标帧不会缩短观察期。超时或用户停止时清理 Peer 和 VDEV，诊断不会换到其他热点。BHI 采样在等待和首次认证前继续执行，时间基准为 `vdevStartedAt`。该路径只被动等待，不额外发送 Probe Request。没有新增网络名、地址或载荷日志。常规入网不增加目标帧同步阶段。各路径均检查对应阶段的命令已经提交，再接受启动、认证和关联响应。

`tests/sta_host.cpp::testTargetSync` 用模拟热点复现了旧版只有缓存和启动响应时在 500 ms 排入认证帧的行为。新用例覆盖启动前帧、外部热点、错误频率或信道、错误 SSID、截断数据、安全配置不符、CRC 错误、过早的认证响应、延迟到达的有效帧、超时、停止及常规候选切换。未验证实机是否能在固件异常前交付目标帧。

认证或关联帧构造完成后，WMI 可能连续多轮没有发送额度。旧版首次构造就增加 `tries`，此时诊断会提前停止检查 BHI。现在 `staPreAuthCheckDue` 在同步期按计划采样，首次认证到达发送时刻后一直检查到传输层接收或停止。若 MHI 失联或已判死则退出，发现已知 BHI 标记则取消待发帧并开始清理。`staSent` 从实际提交时刻算起，认证、关联分别给足一倍和两倍 `frameWaitMs`。`testTargetSync` 让两种帧分别等待两轮共 100 ms，另测等待中停止。旧实现有 5 项检查失败，修正后均通过。Boot 51 三次均没有构造认证帧，无法用这一排队问题解释当时的异常。

### 管理帧的接收和过滤

原厂 `wma_register_mgmt_frm_client` 在 `0x3a519c` 注册 `wma_mgmt_rx_process`，内部事件号 14 经 `wmi_tlv_attach` 的 `+0x38` 映射到 `0x7001`。`wmi_extract_mgmt_rx_params` 经 `tlv_ops+0xa78` 调用 `extract_mgmt_rx_params_tlv`。包含 TLV 头的偏移 `+0x04`、`+0x14`、`+0x18`、`+0x44` 分别对应信道、帧长、接收状态和频率，与 `WifiWmi.h::wmiParseMgmtRx` 使用的值区字 0、4、5、16 一致。原厂在频率为零时调用 `reg_legacy_chan_to_freq`。移植版同步检查在频率缺失时允许信道号匹配，若两个字段都在则要求两者与目标一致。

原厂存在几类不同的过滤，需按所在位置分别判断。

| 位置 | 静态证据 | 适用边界 |
| --- | --- | --- |
| 固件 Beacon 过滤配置 | `wma_pre_chan_switch_setup` 在 `0x3a9508` 和 `0x3a9518` 检查信道切换状态及 VDEV `+0x168` 标志，再决定是否调用 `wma_remove_beacon_filter`。添加、移除命令分别为 `0x12001` 和 `0x12002` | `wma_add_beacon_filter` 在 `0x38cbcc` 设置标志，命令提交在 `0x38cd00`。标志不能证明固件已经接受命令。没有证据要求首次入网无条件移除过滤器 |
| 接收回调与限流 | `wma_mgmt_rx_process` 在 `0x3a53ec` 转入 `mgmt_txrx_rx_handler`。`wlan_lmac_if_umac_rx_ops_register` 将管理帧处理函数放到表内 `+8`。处理函数有调用 `wlan_mgmt_rx_beacon_rate_limit` 的分支 | 发生在主机收到 WMI 事件之后，不能据此推断硬件未收到帧，也未证实平板当时启用了限流 |
| 会话地址表 | `lim_fill_pe_session` 调用 `lim_set_bcn_probe_filter`，相应分支按会话编号写入 6 字节地址。`pe_handle_mgmt_frame` 对子类型 8 和 5 调用 `pe_filter_bcn_probe_frame`，与帧内 `+0x10..0x15` 的 BSSID 比较。`pe_delete_session` 调用 `lim_reset_bcn_probe_filter` 清理槽位 | 这是主机内的会话表。通过后仍有积压处理、`sys_bbt_process_message_core` 和 `lim_is_pkt_candidate_for_drop` 等分支 |

移植版未增加过滤器命令。`WifiLink.h::onEvent` 在调用上层回调前统计 `0x7001`。`WifiSta.h::staOnEvent` 在阶段 718 对到达本站点状态机的每个管理事件记录一个分类。同步结束或循环提前退出时，`PianoWifi.cpp::stationSyncReport` 输出一次汇总，不记录地址、名称和帧内容。

| `level 7 sync RX` 字段 | 读法 |
| --- | --- |
| `WMI`、`STA` | 从成功启动响应进入同步到离开同步时的管理事件数。前者在回调前计数，后者只统计进入站点处理器的事件。二者差值包含被前置回调接收的事件 |
| `target addresses`、`match` | 前者只要求在等待窗口内、接收状态可用、Beacon 或 Probe Response 的发送地址与 BSSID 均符合目标。后者还要通过收件地址、信道、名称、安全配置等完整检查 |
| `first STA/target ms` | 从 VDEV 成功响应起算的主机事件时间。`-1` 表示未观察到，`0` 表示同一毫秒内到达 |
| 第二行分类 | 记录首次未通过的检查。各项拒绝计数与 `match` 之和等于 `STA`。格式错误包括 WMI 载荷不完整及帧内元素截断 |

`WMI=0` 只说明这个窗口内未在 WMI 分发入口看到管理事件。它无法区分空口未接收、固件未转发、传输未完成等情况。`tests/wmi_host.cpp::testSyncMgmtRx` 通过模拟 CE、HTC、WMI 和站点回调验证时序，启动响应前的 Beacon 不进入本轮统计。之后注入 4 个事件，前置回调取走 1 个，站点收到 3 个，分别为长度错误、状态错误和目标匹配。最后一帧同时更新扫描列表。

指定热点诊断的 `level 7 post-start` 在进入同步阶段时开始记录，离开阶段或提前退出时冻结。它保留前 8 个 WMI 事件的顺序、相对毫秒数、事件编号、载荷长度和首个可解析的 TLV 标签，另记事件总数。不复制载荷。`0 ms` 可表示同一轮 CE 轮询中的后续事件，不能用于推算固件内部动作耗时。`testSyncMgmtRx` 在同一轮注入启动前的 Beacon、成功响应、诊断事件，确认仅最后一项进入新窗口，随后检查跨回调事件、同步完成、截断 TLV、容量上限和重置。

### 诊断事件与首次认证前的观测窗口

`dbglog_init` 注册的两个事件容易混淆。内部编号 104 映射到 `0x1d011`，由 `diag_fw_handler` 处理，`is_diag_event_tlv` 也单独匹配该编号。内部编号 100 映射到 `0x1d00d`，由 `fw_diag_data_event_handler` 处理。后者的 12 字节记录布局不适用于前者。

`diag_fw_handler` 有一条初始状态分支，在长度至少 16、字节 7 和偏移 10 的半字均为零时读取偏移 12 的字，保存至 `.bss+0x1c8f30`。该字的含义未确认。另一路在 `0x40918c` 检查长度是否超过 1500，限制一条向用户空间转发的路径。该阈值不能用于判定固件异常。

`level 7 pre-auth diag` 独立于前 8 个事件的列表。它从成功响应起累计 `0x1d011`，同步结束后继续计数，直到首个认证帧被传输层接受或诊断退出。`after-sync` 是同步后的子集。`first/last ms` 是相对响应的主机时间。`arrays` 与长度范围只统计首个 TLV 为 `0x11` 的事件，`prefix` 统计符合上述长度和零值检查的数组，`over1500`、`malformed`、`other` 分别记录超长、无法解析首个 TLV 和首标签不同的次数。不保存内容或指针。BHI 采样同时列出累计诊断事件、响应后管理事件和从接管开始的数据环处理数，比较时要注意各计数起点。

Boot 46 仅扫描并完成步骤 611。它和 Boot 51、51b、51c 的**扫描阶段**均有 15 个 `0x1d011`。每次留存的最后 12 个字节数组长度序列完全相同，范围为 1452 至 1484 字节，记录的前两个字为零。这组对照说明仅凭事件编号不能判断固件断言。旧日志没有保留启动响应之后的诊断载荷，不能将扫描结果外推到该窗口。`testStartDiag` 只复用了长度序列，内容为合成数据，另测边界长度、错误标签、截断、同步结束和重置。

## 历史章节索引

## 复测与判断

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#复测与判断)。

### Boot 55 后系统离线逆向结论（Q6 `wal_rx` / RXDMA / REO / CE）

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#boot-55-后系统离线逆向结论q6-wal_rx-rxdma-reo-ce)。

### Stage A + Stage B 离线补丁、主机回放与 KC 构建（2026-12-12）

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#stage-a-stage-b-离线补丁主机回放与-kc-构建2026-12-12)。

### Stage C 受控实机验证（Boot 57，2026-12-12，`device-verified`）

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#stage-c-受控实机验证boot-572026-12-12device-verified)。

### Boot 57 后深度离线逆向核查（REO QDESC / HWCC / WMI_INIT / Pre-Start WMI，2026-12-12，`host-verified`）

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#boot-57-后深度离线逆向核查reo-qdesc-hwcc-wmi_init-pre-start-wmi2026-12-12host-verified)。

### Boot 57 后 P0/P1 离线补丁、主机回放与持久 KC 构建（2026-12-12，`host-verified`）

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#boot-57-后-p0p1-离线补丁主机回放与持久-kc-构建2026-12-12host-verified)。

### Boot 58A 受控单变量实机验证（`hwcc=0` + P0/P1 KC，2026-12-12，`device-verified`）

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#boot-58a-受控单变量实机验证hwcc0-p0p1-kc2026-12-12device-verified)。

### Boot 58B 受控单变量实机验证（`l6pre=959`：`RBM=6 + 7/7 环 + l6rxsel=2 + hwcc=0`，2026-12-12，`device-verified`）

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#boot-58b-受控单变量实机验证l6pre959rbm6-77-环-l6rxsel2-hwcc02026-12-12device-verified)。

### Boot 58C 受控单变量实机验证（`wmiinit-ext=14`：原厂 `W43/W56=50/W68`，2026-12-12，`device-verified`）

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#boot-58c-受控单变量实机验证wmiinit-ext14原厂-w43w5650w682026-12-12device-verified)。

### Boot 58C 后 100% 纯离线深度逆向结论（Q6 ROM 断言 + Level 5/6 差异核查，2026-12-13，`host-verified`）

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#boot-58c-后-100-纯离线深度逆向结论q6-rom-断言-level-56-差异核查2026-12-13host-verified)。

#### 1. 五次实机矩阵与关键不变量（`host-verified`）

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#1-五次实机矩阵与关键不变量host-verified)。

#### 2. `amss20.bin` 离线反汇编：Q6 ROM 断言上下文定位（`host-verified`）

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#2-amss20bin-离线反汇编q6-rom-断言上下文定位host-verified)。

#### 3. Level 5/6 原厂二进制逐项核查结果（`host-verified`）

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#3-level-56-原厂二进制逐项核查结果host-verified)。

#### 4. 单变量候选（P0-a 已完成实机对照）

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#4-单变量候选p0-a-已完成实机对照)。

## P0-a 单 MAC 对照

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#p0-a-单-mac-对照)。

### 本次实机测试采用的判断与停止条件

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#本次实机测试采用的判断与停止条件)。

## Boot 59A/B 实机结果

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#boot-59ab-实机结果)。

## P0-b 运行时 DBS 核对

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#p0-b-运行时-dbs-核对)。

### 原厂命令和能力位

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#原厂命令和能力位)。

### 诊断范围与读法

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#诊断范围与读法)。

## Boot 44–59B 跨启动对照：HWCC 混淆

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#boot-4459b-跨启动对照hwcc-混淆)。

## HWCC 的 SPT 与转换描述符

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#hwcc-的-spt-与转换描述符)。

## Boot 60 实机结果：hwcc=1 加 SPT 仍在扫描期断言

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#boot-60-实机结果hwcc1-加-spt-仍在扫描期断言)。

## Boot 61 实机结果：新 KC 加 Boot 57 参数

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#boot-61-实机结果新-kc-加-boot-57-参数)。

## Boot 62 固件 wal_rx 环转储

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#boot-62-固件-wal_rx-环转储)。

## 影子表、mon_status 修复与 Q6 栈回溯（Boot 63 就绪）

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#影子表mon_status-修复与-q6-栈回溯boot-63-就绪)。

## Boot 64 原厂对齐 D1–D5 与 Q6 RXDMA 转储实机结果

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#boot-64-原厂对齐-d1d5-与-q6-rxdma-转储实机结果)。

## 主机回放与诊断

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#主机回放与诊断)。

## 再做实机测试前

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#再做实机测试前)。

## 离线复核

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#离线复核)。

## Boot 65 OpenBSD qwz B 组实机结果

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#boot-65-openbsd-qwz-b-组实机结果)。

## Boot 65 后的 RXDMA 离线核查与 P0–P2 离线落地

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#boot-65-后的-rxdma-离线核查与-p0p2-离线落地)。

## Boot 66 socreset=0 与 UMAC RXDMA BAR0/SRAM 回读实机结果

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#boot-66-socreset0-与-umac-rxdma-bar0sram-回读实机结果)。

## Android 实机冷启动基线抓包与可选开关落地

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#android-实机冷启动基线抓包与可选开关落地)。

## Boot 67 Android 基线组合实机结果

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#boot-67-android-基线组合实机结果)。

## Boot 68 原厂实时 `WMI_INIT` + `QMI` 基线组合实机结果

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#boot-68-原厂实时-wmi_init-qmi-基线组合实机结果)。

## Boot 69 原厂扫前 PDEV/HTT 参数与 RXDMA/Q6 扩展诊断实机结果

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#boot-69-原厂扫前-pdevhtt-参数与-rxdmaq6-扩展诊断实机结果)。

## Boot 70 拆离 0x401f 与 FST 密钥端序修正实机结果

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#boot-70-拆离-0x401f-与-fst-密钥端序修正实机结果)。

## Boot 71 与 Boot 71b 二分隔离实机结果（`kPreStockPreScan` vs `kPreStockFstFisa`）

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#boot-71-与-boot-71b-二分隔离实机结果kprestockprescan-vs-kprestockfstfisa)。

## Boot 72 后置 0x401f 与 FST/FISA 组合实机结果

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#boot-72-后置-0x401f-与-fstfisa-组合实机结果)。

## Boot 73 与 Boot 73b 56 B `HTT 0x0b` MSI、`HTT 0x25`、原厂 DP MMIO 与 `kPreStockPostHttParams` 实机结果

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#boot-73-与-boot-73b-56-b-htt-0x0b-msihtt-0x25原厂-dp-mmio-与-kprestockposthttparams-实机结果)。

## Boot 74a / 74b `preWmi=4` 单项隔离、REO 后置编程与 `rx0`/`rx1`/`rx3` 38 字硬件状态对照实机结果

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#boot-74a-74b-prewmi4-单项隔离reo-后置编程与-rx0rx1rx3-38-字硬件状态对照实机结果)。

## Boot 62–74 RXDMA 时间线复核（离线）

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#boot-6274-rxdma-时间线复核离线)。

## Boot 75 RDDM Q6-SRAM 定点转储与 Android HRAM 对照（实机结果）

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#boot-75-rddm-q6-sram-定点转储与-android-hram-对照实机结果)。

## Boot 76 RXDMA 88 字控制块、RING_MISC 阶段时序与 rx3buf/halmac 转储（实机结果）

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#boot-76-rxdma-88-字控制块ring_misc-阶段时序与-rx3bufhalmac-转储实机结果)。

## Boot 77 UMAC H2+H3（0xe090/91/92/93/95）实机只读采样与 9 处精确差集（实机结果）

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#boot-77-umac-h2h30xe09091929395实机只读采样与-9-处精确差集实机结果)。

## Boot 78 H4（WMAC/RXPCU + WBM + 0xe090 剩余 4 块）与 `799bb82` 实机采样结果

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#boot-78-h4wmacrxpcu-wbm-0xe090-剩余-4-块与-799bb82-实机采样结果)。

## Boot 79 `piano-wifi-q6peek=1`（`QMI 0x0030` Q6 `R2`/`tp_area`）实机采样结果

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#boot-79-piano-wifi-q6peek1qmi-0x0030-q6-r2tp_area实机采样结果)。

## Boot 79b（`piano-wifi-q6peek=1 piano-wifi-dp-full23=1`）实机采样结果

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#boot-79bpiano-wifi-q6peek1-piano-wifi-dp-full231实机采样结果)。

## Boot 81b（`piano-wifi-fwlog=3`：`sendIni=1` + Q6 `0x1d011` diag 捕获、`q6peek=1`）实机采样结果

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#boot-81bpiano-wifi-fwlog3sendini1-q6-0x1d011-diag-捕获q6peek1实机采样结果)。

## Boot 81a（`c19c4c0` MLO TLV `0x26` 修正 + `q6peek=1`、`fwlog=0`）实机采样结果

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#boot-81ac19c4c0-mlo-tlv-0x26-修正-q6peek1fwlog0实机采样结果)。

## Boot 80（`piano-wifi-q6peek=3` H5 15 块与 `rx0/1/3 R0 +0x30..+0x4c`）实机采样结果

[查看历史记录](WIFI-MUYU-FLOW-HISTORY.md#boot-80piano-wifi-q6peek3-h5-15-块与-rx013-r0-0x300x4c实机采样结果)。
