# WCN7850 接收路径对照与断言定位

2026-12-13，`experiment/openbsd-qwz`。本轮只在主机上运行源码对照、模拟和旧日志回放。实机证据来自 Boot 63–65，驱动、启动参数和镜像没有改动。

**目前最值得查的初始化缺口是 RX 哈希种子。最直接的崩溃线索是 Q6 内部接收环 idx1。两者之间还没有建立因果关系。** 主机共享 refill 已经挂到两个 MAC。REO 异常回收和错误过滤确实有缺口，但 Boot 65 在首次异常采样时没有观察到相应条目。

## 证据怎么读

- 固定 [OpenBSD qwz.c 1.93](https://github.com/openbsd/src/blob/e1004a864b5a9a519eb2b0f63988b7e2184ba020/sys/dev/ic/qwz.c)、[qwzreg.h](https://github.com/openbsd/src/blob/e1004a864b5a9a519eb2b0f63988b7e2184ba020/sys/dev/ic/qwzreg.h)、[qwzvar.h](https://github.com/openbsd/src/blob/e1004a864b5a9a519eb2b0f63988b7e2184ba020/sys/dev/ic/qwzvar.h)。以下行号按此版本。OpenBSD 固件和小米固件不能假定兼容。
- [对照脚本](../tools/wifi-qwz-rxdma.py) 验证三份上游文件的 SHA-256，再临时编译结构体、实际环类型映射、HTT setup、filter、PPDU 构造及发送顺序。用 [主机模拟层](../tools/qwz-rxdma-shim.h) 提供环参数、虚拟地址、零初始化和 HTC 收集。没有执行 OpenBSD 内核、中断或真实 DMA。[本地探针](../tools/qwz-rxdma-port.cpp) 直接调用 PianoWifi 的规划、填充、编码、轮询和回收函数。
- [原厂审计](../tools/wifi-flow-audit.py) 校验本机 `qca_cld3_kiwi_v2.ko` 的指令及重定位。[固件核对](../tools/wifi-q6-layout.py) 校验当前 `amss20.bin` 的 Hexagon 指令。静态路径和编译出的报文不代表实机抓包。

## 1. 两端都有、本地漏掉的 RX 哈希配置

[OpenBSD 的 MAC 启动](https://github.com/openbsd/src/blob/e1004a864b5a9a519eb2b0f63988b7e2184ba020/sys/dev/ic/qwz.c#L21624-L21724) 在更新信道表后调用 `qwz_wmi_pdev_lro_cfg`，再创建接口。该函数在 16876 行开始，填入两组随机种子。按头文件编译得到命令 `0x1d010`、TLV tag `0x1aa`、含 TLV 头 80 B。IPv4、IPv6 种子及 PDEV ID 分别从第 12、32、76 字节开始（从 0 计）。这里使用 LRO 配置命令传递哈希种子，配置种子并不要求打开大包接收卸载。

小米原厂的条件调用链已加入 `check_rx_hash_config`。以下偏移属于该模块的 .text，表地址注明 .data。

| 环节 | 可复查依据 |
| --- | --- |
| VDEV 挂接时的判断 | `dp_vdev_attach_wifi3` 在 `0x179fc..0x17a04` 检查 pdev 单次标志 `[x25+0x155c8]`（成功返回 0 后在 `0x17c8c` 置 1），随后检查 cfg `+0x20e/+0x210/+0x20c`。`cfg_parse` 编译默认 `dp_rx_hash=1`（`+0x160`）、`LROEnable=0`（`+0x163`）、`GROEnable=0`（`+0x168`）；出厂 `WCNSS_qcom_cfg.ini` 设 `GROEnable=1` 且未覆盖前两项。当 LRO 或 GRO 打开时（`0x17a6c..0x17a90`）写入 `lro_enable=1`、`tcp_flag_word=0x1ee10`；仅开 `dp_rx_hash` 时二者保持 0 仍下发种子。仍缺实机 Android WMI 抓包。 |
| 生成种子 | BE 操作表 `0x4e0+0x198=0x678`，`0x17abc` 间接调用 `dp_get_rx_hash_key_be`。两次 `get_random_bytes` 分别为 20 和 44 B。 |
| 分派 | `.data dp_ol_if_ops 0xf0d8+0x48` 对应 `target_if_lro_hash_config`，调用点 `0x17af4`。随后经 `wmi_unified_lro_config_cmd` 和 `.data tlv_ops 0xd948+0x260`。 |
| 编码 | `send_lro_config_cmd_tlv` 从 `0x135018` 开始，TLV 头 `0x01aa004c`，经 `wmi_tlv_pdev_id_conversion_enable` 注册的 `convert_host_pdev_id_to_target_pdev_id`（`0x141a1c`）转换 `pdev_id` 写入 `+0x4c`，发送长度 80 B，命令号 `0x1d010`。 |

本地已在 [WifiAssoc.h](../drivers/soc/wifi/PianoWifi/WifiAssoc.h) 实现 `assocBuildLroConfig`（84 B WMI / 80 B TLV `0x1aa`），并在 [WifiLink.h](../drivers/soc/wifi/PianoWifi/WifiLink.h)（`kLinkRxHash=632`，`kLinkSendRxHash` 在 `VDEV_CREATE` 前发送）与 [PianoWifi.cpp](../drivers/soc/wifi/PianoWifi/PianoWifi.cpp)（`piano-wifi-rxhash=0..2`，`piano-wifi-rxhash-pdev=0..2`）接入**默认关闭**的离线/可选实验开关；与 OpenBSD 编译输出的 `0x1d010` 布局逐字节核对一致。Boot 65 在创建 Peer 前已失败，Boot 63 在扫描时已失败，因此 **Peer 默认路由位 `kDpRxHashEnable` 本身解释不了两次故障**。当前所有哈希槽又都指向 SW1，缺种子与 7 ms 断言之间的因果关系仍未建立。

## 2. 从 DMA 窗口到进入扫描

| 阶段 | OpenBSD 代码 | PianoWifi 与判断 |
| --- | --- | --- |
| 映射、指针与影子寄存器 | `qwz_hal_srng_shadow_config` 跳过 DMAC/PMAC，`qwz_hal_srng_setup` 为 LMAC 分配 RDP/WRP 指针，方向依据 SRC/DST 切换 | `WifiWlfw.h` 为 UMAC/CE 生成表，Boot 63 有 34 项，64/65 为 36 项（多 CE7 两项）。`WifiHtt.h::planRing` 给每个 LMAC 环独立 HP/TP，连续存放，偏移由 HTT 明示。没有证据要求这两组指针按 OpenBSD 的分区排列。 |
| DMA 可见性 | 为 RX mbuf 做 PREREAD、POSTREAD 同步，再卸载映射 | `PianoWifi.cpp` 使用写合并别名，`WifiHtt.h` 和 `WifiDp.h` 使用 DMA 屏障，发布目的环尾前还有完整屏障。普通主机回放无法验证真机一致性。 |
| 公共环 | `qwz_dp_alloc` 先建 WBM idle/link、CC 和公共环，再分配 RXDMA。REO DST 在 WMI INIT 前另建 | `dpPlan/dpProgramRange` 在 INIT 前分两阶段完成 13 个块。两端均有 idle、SW2WBM、REO reinject/exception/cmd/status 和四条 REO DST。两端 TX 完成用 WBM2SW0/2/4，RX release 用 3。不能因 RX RBM=6 就补配 WBM2SW1。 |
| 版本与模式 | 1 个逻辑 PDEV、2 个 RXDMA。统一 READY 后请求 DBS，再发 4 B HTT 版本请求并等回复。超时失败，大版本不匹配的 ENOTSUP 被上层放行 | Boot 65 的 EXT2 已解析，服务 304 为 yes，`wmiSkipLegacyPdevSetup` 跳过旧模式和 PDEV 参数组。先发信道表再握手。版本超时也能继续，本次实收 3.129。不能照搬 DBS 命令。 |
| 目标挂接 | `qwz_dp_rx_htt_setup` 发 4 条 0x0b，再发 2 条 0x0c。普通路径 `rxdma1_enable=false`，`qwz_dp_rx_pdev_alloc` 直接返回，默认 monitor 配置发送代码在 `#if 0` 内 | Boot 65 在 627 → 628 → 631 → 607 → 608 依次完成版本、建环、选择、创建 VDEV、扫描。共 12 条 HTT（1+7+2+2）。Boot 63 为 10 条，缺最后两个 monitor 选择。每条成功提交只表明传输层接受。 |
| MAC 启动 | `qwz_mac_op_start` 发 PMF QoS、动态带宽、ARP AC、DFS PHYERR offload、PPDU 统计、mesh multicast 等，再更新信道表及哈希种子 | 本地有四个 PDEV 参数构造，但 Boot 65 的 EXT2 路径跳过这组。原厂静态核查已验证 `dp_htt_ppdu_stats_attach`（0x800 B 环）、`send_dfs_phyerr_offload_en_cmd_tlv`（WMI `0xa005`，TLV `0x250`/8 B）和 `send_pdev_param_cmd_tlv`（WMI `0x4003`，TLV `0x52`/16 B）。[WifiHtt.h](../drivers/soc/wifi/PianoWifi/WifiHtt.h) 新增纯离线构造 `httBuildPpduStatsCfg`（`0x11`，`pdev_id` 移位 9 避开 bit 8 `SOC_STATS`），单 PDEV 0 下与 OpenBSD 输出 `0e670211/0e670411` 逐字节一致（未接入默认路径）。 |
| 管理帧 | `qwz_mgmt_rx_event` 处理 WMI 管理事件，独立于正常数据交付 | `linkPump` 先处理 CE/WMI 后做 `httTurn`，扫描阶段外层调用 `dpPoll`，交给 Level 7 后由 `linkAttachStationDp` 接管并丢弃上层数据。Level 8 才交付网络栈。收到 0x7001 无法证明 REO 数据交付正常。 |

## 3. HTT 逐字段核对

### 0x0b 环注册

两端均为 13 字、52 B。原厂 Kiwi 线性路径分配 56 B，只找到 W0–W12 写入，不能推断 W13 必须是什么。W0 包含类型、PDEV、环号、方向。W1–2 是基址，W4–7 是 HP/TP 内存地址，地址按用途比较。W8–10 在模拟的 RXDMA 路径均为 0。W3 长度以 32 位字为单位，SW→HW 设置 bit 25。W11 为计时器和批量阈值，W12 为低水位。以下数值按 OpenBSD / 本地排列。

| 环及 W0 | 槽数 | W3 | W11 | W12 |
| --- | --- | --- | --- | --- |
| 共享 refill，0205000b | 4096 / 16384 | 00022000 / 00028000 | 003e0000 / 00400000 | 400 / 400 |
| MAC 0、1，0100010b、0100020b | 2048 / 4096 | 02021000 / 02022000 | 003e0000 / 00400000 | 200 / 400 |
| 错误目的环，0007010b | 1024 / 1024 | 00082000 / 00082000 | 00200008 / 00010008 | 0 / 0 |
| 第二错误目的环，0007020b | 无 / 1024 | — / 00082000 | — / 00010008 | — / 0 |
| 状态环，0101010b、0101020b | 无 / 各 1024 | — / 02020800 | — / 00400002 | — / 100 |

W12 列用十六进制。OpenBSD 顺序为共享 → MAC0 → MAC1 → ERR0。本地遵循 Kiwi 的共享 → 每 MAC 各自 BUF、ERR、STATUS。仅关状态环仍有两条错误环；仅保留一个 MAC 会失去第二条 BUF。已有开关均不能生成 qwz 的四环组合。不要只把共享环缩到 4096，两个 2048 槽的 MAC 已需 4094 个初始槽，OpenBSD 另有 12288 个 RX 描述符的池。PianoWifi 只重投已归还的缓冲区。

### 0x0c 过滤和描述符

[上游选择配置](https://github.com/openbsd/src/blob/e1004a864b5a9a519eb2b0f63988b7e2184ba020/sys/dev/ic/qwz.c#L14061-L14110) 中的 512/472 和头文件注释中的 MPDU 216 与这版代码不符。`qwz_hw_wcn7850_get_rx_desc_size` 返回结构体大小，compact 操作为空。编译实测完整描述符 400 B，MSDU_END、MPDU_START、包头分别在 0、144、272。info5/10/11/13/14 在 50/80/84/128/132，MPDU info2 / peer ID 在 180/194，REO 条目 32 B，link 128 B。以上与本地完整布局一致。

| MAC0 报文 | 字节 | W0 | W5 | W7（头偏移 / 包偏移） | W11 |
| --- | ---: | --- | --- | --- | --- |
| qwz / Qwz68 | 68 | 0400010c | 01240000 | 01100190（272 / 400） | 0 |
| Port72 | 72 | 1400010c | 01240000 | 01100190（272 / 400） | 0 |
| Kiwi112，Boot 65 | 112 | 0c00010c | 00200000 | 00000110（0 / 272） | 20 |
| KiwiMode4 | 112 | 0c00010c | 00200000 | 00000190（0 / 400） | 20 |

W0/W5/W7/W11 为十六进制，括号内是十进制字节。MAC1 的 W0 增加 0x100。共同字段 W1=2048 B，W4=BAR，W6=0xd，W8=0x00900000，MSDU_END=0。qwz 开组播、单播和 Null Data。Boot 65 仅开单播，带有效丢弃阈值 32；另两条 MON_STATUS 选择为 1408 B，过滤全零。Port72 比 qwz 多 RXMON 位及 1 个尾字。[WifiDp.h](../drivers/soc/wifi/PianoWifi/WifiDp.h) 已新增 `HttRxSelMode::Qwz68`（`piano-wifi-l6rxsel=4`，`httBuildRxSelectionQwz` 68 B + `RxLayout::Port` 400 B 成对回放，不发送 `MON_STATUS` 选择），与 OpenBSD 编译输出逐字一致（`diff == []`）。Kiwi 的 272 来自原厂静态路径，发送端和解析端均选了 272，现有日志未包含可直接验证实际包起点的数据帧。

## 4. 接收完成与所有权回收

对照 [qwz 的 REO 异常分支](https://github.com/openbsd/src/blob/e1004a864b5a9a519eb2b0f63988b7e2184ba020/sys/dev/ic/qwz.c#L14857-L14949)、[数据交付](https://github.com/openbsd/src/blob/e1004a864b5a9a519eb2b0f63988b7e2184ba020/sys/dev/ic/qwz.c#L15807-L15939)、[PianoWifi 的 dpPoll](../drivers/soc/wifi/PianoWifi/WifiDp.h) 与 [httTurn](../drivers/soc/wifi/PianoWifi/WifiHtt.h)。

| 环节 | qwz | PianoWifi 与离线结果 |
| --- | --- | --- |
| 首投和补充 | 只填 HOST1_TO_FW，FW 填两条 MAC 环。2 KiB、RBM 6。回收后换新 mbuf；空余多时可用 free list 补充。此版 host2rxdma 中断掩码为空，不能据此假定有独立低水位中断 | 共享环投 16383 个，MAC 环初始为空。另有每 MAC 1023 个 1408 B、RBM 8 的状态缓冲区。模拟 tail=8222 时 free=8222、待归还 0、无重投。不能只凭 tail 前进就重复提交在途缓冲区。 |
| Cookie 转换 | 每页 512 项，TX、RX 分页，RX 从第 256 页起。WBM 转换请求 GLOBAL 和 SW3。转换 VA 有 magic 和 in_use 保护 | SPT 共 65536 项，存带标签的索引。RX/TX 索引可重叠，靠环区分，状态 cookie 从 16384 开始。Boot 65 WBM 转换读回 0x1ba。REO 仍以原始地址和 cookie 为主键，转换值用于核对。不能把 qwz 的 RX 起点直接放入本地 SPT。 |
| REO | 四环各 2048，IX2/3=0x43214321，老化 40/40/40/100 ms，按中断组服务；命令状态有消费者 | 四环各 2048，IX2/3=0x11111111，老化 100/100/100/40 ms，四环共享每轮 64 个名额。REO STATUS 已建，`dpPoll` 没有相应的状态处理。两端异常环 128，SW2WBM 64，REO CMD/STATUS 256/2048。 |
| REO 正常交付 | 只放行 push reason 1，先回收所有权；支持多缓冲合并 | **已修复并完成主机验证**：在回收所有权和检查 HWCC 后拦截 `push_reason != 1`（`rxPushReasonFiltered` 计数）。人工单缓冲帧 `reason=0` 仅回收不交付、`reason=1` 正常交付。多 MSDU 和跨缓冲帧仍丢弃。 |
| REO 异常 | 先看 SW2WBM 空位，按 link 和 RBM 选择释放动作，最后交还 link 描述符 | **已修复并完成主机验证**：按 `SW2WBM` 空位背压暂停（`excSw2WbmFull`），校验非零槽 RBM，自有条目按 `PUT_IN_IDLE`、异源 RBM 按 `REL_MSDU` 写回 `SW2WBM`（`excLinksReturned`、`excLinksRelMsdu`）。人工双 MSDU 异常 `repost=2` 且 `sw2wbm_head=8`，并通过多缓冲/回绕/重投防护测试。 |
| WBM2SW3 | 1024 槽。检查类型、来源、RBM 6/8，转换条目取独立 cookie 字段 | **已修复并完成主机验证**：认领前校验描述符类型（仅 `REL_MSDU=0`）、来源（仅 `RXDMA=1` / `REO=2`）与 RBM（仅 `rx->rbm` / `SW3=8`，含 HWCC 位 `12:9`）。人工 `MSDU_LINK`、TQM/FW/SW 来源及 RBM 0/1 均被拦截且 `repost=0`。 |
| RXDMA 错误环 | `qwz_dp_process_rxdma_err` 的处理体在 `#if 0` 中，不能作为已运行的回收实现 | `httTurn` 只计数并推进尾指针。空白条目模拟得到 seen=1、tail=8 字、repost=0。没有解码动作，真实条目是否附带需归还的 link 仍取决于格式。 |
| 监听环 | 该版本普通路径未启用 MON_STATUS | 当前按状态环尾指针循环复用，未验证完成 TLV。Boot 63–65 采样的 status tail 均为 0，不能从这里推断出错误回收。 |

以上行为通过合成输入或源代码确认。Boot 65 的 +7 ms 采样之前共 103 次站点轮询，REO/EXC/REL 都是 0，退出时 238 次仍为 0，HTT 错误项为 0。**这些主机消费端缺口值得修复，但没有证据显示当时执行过相关条目处理。** 计数为零也不能证明硬件没有活动。

## 5. 三次转储能定位到哪里

| 项目 | Boot 63 | Boot 64 | Boot 65 |
| --- | --- | --- | --- |
| 首次异常观察 | 扫描期 | 启动响应 +7 ms | 启动响应 +7 ms，尚无 Peer |
| 共享环 HP 地址 | 9981fdc0 | 9982edc0 | 9982edc0 |
| refill[3] 环基址 | 99820000 | 99840000 | 99840000 |
| 两个 idx2 环基址 | 99840000 / 99858000 | 99860000 / 99878000 | 同 64 |
| 两个 idx4 环基址 | 99850000 / 99868000 | 99870000 / 99888000 | 同 64 |
| idx2 / idx4 的 +0x34 低 16 位 | 2048 / 2048 | 2048 / 1408 | 2048 / 1408 |
| 采样条数 | 12 | 9 | 9 |
| 栈中两字与 idx1 比对 | 有栈，未保存环内容 | 第 7 槽 | 第 7 槽 |

1. **共享环已绑定。** 用每次转储的共享 HP 地址作为 `httPlan` 的唯一地址输入。逐项核对共享环基址、TP、规模，以及两条数据环和两条状态环的基址、HP、容量。三次 `refill[3]+0x58/+0x68` 都指向两条 idx2。HTT 环号 5、固件 refill 表索引 3、固件 RX 索引 2 属于三个编号空间。错误目的环的主机映射未在现有转储中直接验证。
2. **refill[0] 的来源可缩小。** 基址 0x9931f5c0 位于 QMI 向固件提供的 7360 KiB 内存区间 [0x99000000, 0x99730000)。它不等于主机 HTT 环基址。两个挂接槽空并不能证明少发 HTT 命令。该表项的完整用途仍未知。
3. **三次最具体的共同线索在第一个 RX 上下文的 idx1。** SP+0x88、+0x8c、+0x9c、+0xac 分别等于上下文、上下文+0xaf4、idx1 硬件对象和 idx1 环对象。SP+0xe0 的两字均为 `01496f70 e0f70410`，在 Boot 64/65 的 idx1 环 0x01484aa8 已保存的前 16 个槽中，均精确命中索引 7（从 0 计）。这条环使用固件 SRAM，32 槽，与主机 idx2、idx4 分开。栈中可能有残留值，现有样本未保存全部槽位，也没有正常对照，不能声称故障指令正在处理这个槽。
4. **固件边界与 idx1 初始化链。** `wal_rx_ring_setup`（`0x189be7c`）的硬件基址表为 `0x15189f8 + 0x130*idx`（`idx1.hw = 0x1518b28`，TP 寄存器 `0xe0943018`），共有三个直接调用者：`0x189bcec`（`idx0`）、`0x189c734`（`idx3`）和 `0x189cb74`（包装函数 `0x189cb50`，先建 `idx1`、写 `rx_ctxt+0xcb4/+0xcb6`、再建 `idx3` 和 `dst_ring[0]`）。`0x189cb50` 仅由内置路径 `0x18b6d70`（`idx1`，8 槽 / `0x350` B）与 HTT 路径 `0x189c8a4`（`refill[3]` vs `refill[0]`）调用。Boot 64/65 转储确认 `rx_ring[1].hw` `HP=TP=0x3e`（32 槽）、`rx_ring[1].ring` 前 12 个槽步长固定 `0x3c0`（960 B，RBM=4）并在第 12 槽回绕重复槽 0..3（与 `rx_ctxt+0xcb4 = 0x000c000c` 一致）、`dst_ring[0]` 位于 `ctx0+0x610`。环 `+0x40` 计时器回调 `0x1851318` 跳向 `0x1c01d2c`；环 `+0x60` 回调 `0x1853748` 检查 `+0x3b==2`、`+0x3c` bit 2（`idx!=2` 失败打线 `0x345`）和 `+0x6c==1`（`idx==2` 失败打线 `0x34e`），并通过 `ctx+0xaf4` bit 0 后跳向 `0x1c01d20`。`0x1c01d20/0x1c01d2c/0x1c01bfc/0x1cbbedc` 均不在本机 AMSS ELF 文件映射段内；`bt #10`（`0x18c5a44`）紧随调度循环 `call 0x1279e30`。三次 LR 序列一致，仍缺少正常对照与触发条件所在代码。
5. **观察盲区。** 所有 30 次扫描采样的共享 tail 为 8222，MAC HP、ERR HP、STATUS TP 均为 0。两个 MAC 预填上限合计 8190，差值 32 的去向没有逐 cookie 证据。MAC 环由固件和硬件使用，主机 HP 影子为 0 无法判定实际空满。Boot 63 的 idx4 长度与本地状态缓冲区大小不符，Boot 64/65 补发两条状态选择后已一致，仍断言。Boot 53-retry1、54、56 未开状态环也曾记录 line 845，不能把状态环当作唯一必要条件。

## 6. 排查次序与本轮离线落地

1. **已完成的 P0/P1/P2 离线工作（未改默认行为、未上机）**：
   - **P0-1（`0x1d010` 触发条件与离线实现）**：核实 `dp_rx_hash=1`（编译默认）与 `GROEnable=1`（出厂 INI）共同打开 `dp_vdev_attach_wifi3` 单次分支，并实现 `assocBuildLroConfig` + 默认关闭的 `piano-wifi-rxhash` / `piano-wifi-rxhash-pdev`。
   - **P0-2（`idx1` 与回调验证）**：在 [wifi-q6-layout.py](../tools/wifi-q6-layout.py) 与 [wifi-qwz-rxdma.py](../tools/wifi-qwz-rxdma.py) 完成 `wal_rx_ring_setup` 三调用链、`+0x60` 回调 `0x1853748`、`bt #10`、`idx1` 12 缓冲回绕与 `dst_ring[0]` 核对。
   - **P1-1（OpenBSD 68 B / 400 B 模式）**：新增 `HttRxSelMode::Qwz68`（`piano-wifi-l6rxsel=4`）与成对 400 B 回放测试（`diff == []`）。
   - **P1-2（REO/WBM 回收与过滤）**：补齐 REO push reason 过滤、REO 异常 link 描述符归还（含 SW2WBM 满背压与异源 RBM `REL_MSDU`）及 WBM2SW3 类型/来源/RBM 校验，并在 [dp_host.cpp](../drivers/soc/wifi/PianoWifi/tests/dp_host.cpp) 覆盖回绕、重复与异源用例。
   - **P2（PPDU 统计与 PDEV 参数核对）**：补充 `dp_htt_ppdu_stats_attach` / `send_dfs_phyerr_offload_en_cmd_tlv` / `send_pdev_param_cmd_tlv` 静态核对与纯离线 `httBuildPpduStatsCfg`（`0x0e670211/0x0e670411`）。
2. **尚缺的外部证据与后续单变量实验**：仍缺健康基线下的 Q6 `idx1` 状态、Android 实机 `0x1d010` 抓包，以及位于 AMSS 文件映射段之外的 `0x1c01bfc`/`0x1c01d20` 代码。后续若获准上机，应在保持默认值不变的前提下，每次仅启用一个独立开关（如单发 `piano-wifi-rxhash=1` 或 `piano-wifi-l6rxsel=4`）验证。

本机源码缓存位于 `../muyu-build/qwz-ref/e1004a864b5a9a519eb2b0f63988b7e2184ba020/`。也可用 `--src` 指定已有的该版本 OpenBSD `sys/dev/ic`。不提供 `--dump` 时只跑主机对照。测试日志保存在 `../muyu-build/qwz-audit.ylUb1kh8/`，原始转储留在仓库外。

```sh
python3 tools/wifi-qwz-rxdma.py --dump ../muyu-private-dump
python3 tools/wifi-qwz-rxdma.py --sanitize --dump ../muyu-private-dump
python3 tools/wifi-q6-layout.py
python3 tools/wifi-flow-audit.py
python3 tools/wifi-boot-matrix.py --check
```

普通和 ASan/UBSan 对照输出相同，原厂模块 252 个函数及 246 项调用检查通过。另按 README-WIFI 运行 14 组普通主机测试和 4 组 ASan/UBSan。这里的通过表示复现了记录的行为，不能代替硬件验证。

## 7. Android 实机冷启动基线抓包对照与新增可选开关

在已 root 原厂 Android（`qca_cld3_kiwi_v2.ko`，通过 `con_mode 0→4→0` 触发冷态 Mission 重建并完成连网；原始转储仅留在仓库外 `../muyu-private-dump/android-baseline-20261213/`）完成只读 INI 读取与 `wmi`/`htt`/`hal_srng`/`lro_cfg`/`htc_htt` 动态插桩抓包，实机验证结果如下：

1. **原厂运行时 INI 与数据路径配置**：
   - `dp_rx_hash 1`、`LROEnable 0`、`GROEnable 1`、`dp_rx_buffer_size 2048`、`dp_rxdma_refill_ring 16384`、`dp_rxdma_buf_ring 4096`、`dp_rxdma_err_dst_ring 1024`、`dp_rxdma_monitor_status_ring 1024`、`dp_rxdma_monitor_buf_ring 4096`、`dp_rxdma_monitor_dst_ring 2048`、`mon_drop_thresh 32`、`full_mon_mode 0`、`delay_mon_replenish 1`、`dp_rx_fisa_enable 1`、`dp_rx_fst_in_cmem 1`、`dp_rx_flow_search_table_size 256`、`gDualMacFeatureDisable 6`、`dp_pdev_lmac_ring 0`、`dp_base_hw_macid 1`、`dp_reo_dest_rings 8`、`dp_reo_rings_map 63`、`dp_reo_dst_ring 6144`。
2. **HTT H2T 消息与 10 条 `HTT 0x0b` SRNG 实际序列**：
   - 仅见 `HTT 0x0b`（10 条）、`HTT 0x0c`（2 条）、`HTT 0x12`（FSE/FISA，`len=56`）、`HTT 0x15`（`len=12`，`w1=0x1f`，`w2=0xffffffff`）与 VDEV 挂接后的 `HTT 0x25`/`0x125`（`len=4`）；**未发 `HTT 0x11`（PPDU stats）**。

| 序号 | `HTT 0x0b` `w0` | `rid` | `pdev` | 方向 / 条目×字 | `w11` / `w12` | 与 `PianoWifi` 默认（7 条）对照 |
| --- | --- | --- | --- | --- | --- | --- |
| 1 | `0x0205000b` | `5` | `0` | `SW2SW` `16384×2` | `0x400000` / `0x400` | 同 `refill[0]` |
| 2 | `0x0206000b` | `6` | `0` | `SW2SW` `16384×2` | `0x400000` / `0x400` | 原厂额外 `refill[1]`（`PianoWifi` 默认缺） |
| 3 | `0x0109010b` | `9` | `1` | `SW2HW` `4096×4` | `0x10000` / `0x1000` | 原厂 `TX_MON_BUF` HAL 24（`PianoWifi` 默认缺） |
| 4 | `0x0100010b` | `0` | `1` | `SW2HW` `4096×2` | `0x400000` / `0x400` | 同 `mac_buf[0]` |
| 5 | `0x0007010b` | `7` | `1` | `HW2SW` `1024×8` | `0x10008` / `0x0` | **仅发一条** `RXDMA_ERR_DST`（HAL 15 `max=1`）；`PianoWifi` 默认发 `pdev=1,2` 两条 |
| 6 | `0x0101010b` | `1` | `1` | `SW2HW` `1024×2` | `0x400002` / `0x100` | 同 `mon_status[0]` |
| 7 | `0x000a010b` | `10` | `1` | `HW2SW` `2048×4` | `0x0` / `0x0` | 原厂 `TX_MON_DST` HAL 25 `pdev=1`（`PianoWifi` 默认缺） |
| 8 | `0x0100020b` | `0` | `2` | `SW2HW` `4096×2` | `0x400000` / `0x400` | 同 `mac_buf[1]` |
| 9 | `0x0101020b` | `1` | `2` | `SW2HW` `1024×2` | `0x400002` / `0x100` | 同 `mon_status[1]` |
| 10 | `0x000a020b` | `10` | `2` | `HW2SW` `2048×4` | `0x0` / `0x0` | 原厂 `TX_MON_DST` HAL 25 `pdev=2`（`PianoWifi` 默认缺） |

3. **`HTT 0x0c` 与 WMI 时序实测**：
   - Mission 冷启动仅发 2 条 `HTT 0x0c`（`0x0c00010c`、`0x0c00020c`，`len=112`，`w1=0x800`，`w4=0x1000000`，`w5=0x200000`，`w6=0xd`，`w7=0x110`，`w8=0x900000`，`w11=0x20`），与 `httBuildRxSelectionKiwi(..., mode4=false)` 逐字一致；**Mission 初始化阶段零 `MON_STATUS` `0x0c`**（`0x0801010c`/`0x0801020c` 仅出现在旧会话 teardown）。
   - **首次 `VDEV_CREATE` 后紧随 `WMI 0x1d010`**：`dp_vdev_attach_wifi3` → `send_lro_config_cmd_tlv`（`lro_en=0x1 tcp_flag=0x1ee10 pdev=0`），报文 `len=80, w0=0x1aa004c`，与 `KiwiGro` 模式逐字节一致（仅触发时机位于 `VDEV_CREATE` 之后）。
   - **初始化与入网 WMI**：`WMI 0x1` 后紧随 `0xa005`（`send_dfs_phyerr_offload_en_cmd_tlv`，`len=8`, `w0=0x2500004`）；`VDEV_START`（`0x5003`）前依次下发 `0x6001` → `0x6004` → 17×`0x6013` → `0x5021`（`76 B`，`w0=0x2fb0048`）→ 2×`0x5019`（`wma_set_tx_rx_aggr_size`，`len=20`, `w0=0x20e0010`；首条 AMPDU `w2=0x400, w3=0x400, w4=0x0`，次条 AMSDU `w2=0x0, w3=0x0, w4=0x4`，另据服务位 `0xf6` 附加 `0x40`）。
4. **已合入的纯可选开关（默认启动路径完全不变）**：

| 开关 / 标志位 | 值 | 作用 |
| --- | --- | --- |
| `kPreSingleErrDst`（`piano-wifi-l6pre`） | `1u << 12` | 仅宣告 `pdev=1` 单条 `RXDMA_ERR_DST`（跳过 `pdev=2`） |
| `kPreNoMonStatusRxSel`（`piano-wifi-l6pre`） | `1u << 13` | 仅省去 `MON_STATUS` 的两条 `HTT 0x0c`（保留 10 条或 7 条 `0x0b`） |
| `kPreStockExtraHtt`（`piano-wifi-l6pre`） | `1u << 14` | 按原厂 10 环序补充规划与宣告 `refill[1]`（`rid=6`）、`TX_MON_BUF`（`rid=9`）与 `TX_MON_DST`（`rid=10`） |
| `kPreDfsPhyerrOffload`（`piano-wifi-l6pre`） | `1u << 15` | 在 `WMI_READY` 后紧接发送 `WMI 0xa005`（`kLinkDfsPhyerr=633`） |
| `piano-wifi-rxhash-postvdev` | `1`（默认 `0`） | 将 `WMI 0x1d010` 推迟至首次 `VDEV_CREATE` 之后、首轮扫描之前发出 |
| `kStaFlagCustomAggrSize`（`piano-wifi-l7`） | `1u << 12` | 于 `VDEV_START` 前（`0x5021` 后）发送两条 `WMI 0x5019`（AMPDU `0x400` 与 AMSDU `0`/`0x4`） |
| `kWmiInitExtStockLive`（`piano-wifi-wmiinit-ext`） | `16`（`1u << 4`） | 在 `WMI_INIT` 中发送实机抓包还原的完整 83 字 `wmi_resource_config`（`W1=0x11`、`W13=0`、`W43=0x80080600`、`W53=1`、`W54=7`、`W55=0x10`、`W56=0x32`、`W58=2`、`W61=0xffffffff`、`W63=5`、`W67=0x40e0`、`W68=0x407b`、`W72=8`、`W73=1`） |
| `piano-wifi-qmi-stock` | `1`（默认 `0`） | `QMI HOST_CAP` 使用原厂 `feat=0x6`（`kWlfwFeatureListStockLive`）与 `mlo_chip_info[0]={0,2,1,1,1,1}`，并在 `WLAN_CFG` 写入 `"5.2.1.91G"` |

5. **实机完整 `WMI_INIT` 与 `hal_reo_config_kiwi` 补充抓取（`kprobe_wmi_init_full.txt`，仓库外存档）**：
   - `hal_reo_config_kiwi` 在原厂 Android 冷启动调用两次：`gen=0x807bff01, misc_b10=0x0`（对应 `REO1_GEN_ENABLE=0x807bff0d`、`REO1_MISC_CTL=0x0c000008`，与 Boot 66/67/68 实机 `DP state` 完全一致，排除 REO 配置差异）。
   - `WMI 0x0001`（`372 B`）之后、`HTT 0x0b` 之前，原厂还依次发出 `0x0a005`、`2×0x04034`（`send_dbr_cfg_cmd_tlv` `pdev=1,2`，`128×2048 B`）、`2×0x1d01f` 与 `2×0x04003`（`0xca=1, 0xcf=0`）；紧随 `HTT 0x0c` 与 `0x12`/`0x15` 之后下发 `14×0x04031`、`0x1d01f`、`0x03003`、`0x03007`、`0x3e001`、`0x0e003`。
6. **实机冷启动 MMIO 写寄存器抓包对照（`kprobe_mmio_init.txt`，3734 事件，仓库外存档）**：
   - 原厂冷启动期间对 RXDMA（`0x0094xxxx`）**零写入**（完全由 Q6 固件配置）。
   - 核心 CMEM/HWCC（`0xa38050/54`、`0xa34040/44/7c/90/94`）、REO 配置（`0xa38000=0x807bff0d`、`0xa38b7c=0x0c000008`、`0xa38b08..14`、`0xa38028/2c/4c`）、CE 与 36 影子槽及 `WBM_IDLE_LINK=0x43`/`SW2WBM=0x42`/`SW2REO=0x42`/`REO_CMD=0x42` 均与 `PianoWifi` 一致。
   - 仅有的 MMIO 差异均为 Level 8 TX/RX 多环及中断配置：`0xa440a4=0xc04`（TX bank 6 默认配置）、`0xa446c0=0x00fac688`（PCP-TID 映射）、`0xa38004=0x66543211` 与 `0xa3800c=0x21987321`/`0xa38010=0x73219873`（8 条 REO2SW 环哈希映射），以及第 4 条 TCL 环、第 5 条 WBM2SW 环和各环 MSI/中断阈值，留待 Level 8 跟进。

## 8. `rx_ring` hw 字段与 idx0/idx1 分叉（离线）

由 [wifi-q6-rxring-xref.py](../../tools/wifi-q6-rxring-xref.py) 对 `amss20.bin`（SHA-256 `bccb924d0482c1da...`）全部 7 个可执行 `PT_LOAD` 段反汇编并交叉引用得到：

1. **硬件表编排（已证实）**：
   - `wal_rx_ring_setup`（`0x0189be7c`，位于 `0x0189c038`、`0x0189c04c`、`0x0189c05c`、`0x0189c21c`、`0x0189c23c`）及 `get_rx_ring_hw`（`0x013691dc`）按 `hw = 0x015189f8 + idx * 0x130 + mac * 0x98` 寻址，每项 `0x98` 字节（38 字，对应日志中的 38 字 `.hw` 转储）。平行表 `dst_ring[i].hw`（`0x013691f4`、`0x018d6528`、`0x019291f0`）位于 `0x01519250 + idx * 0x130 + mac * 0x98`。
   - 对 `mac = 0`，`rx_ring[0].hw = 0x015189f8`、`rx_ring[1].hw = 0x01518b28`、`rx_ring[3].hw = 0x01518d88`、`dst_ring[0].hw = 0x01519250`。

2. **`boot74b-retry1` 字段偏移更正与语义分级（已证实 / 推断 / 不在镜像内）**：
   - **更正此前笔误（已证实）**：对照 `boot74b-retry1-wifi.log` 原始 38 字转储，`rx0`/`rx1`/`rx3` 的 `+0x70` 字均为 `00040000`；此前摘要写为 `[+70]=0x40000` vs `0x80000` 的差异实际位于 **`+0x74`**（`rx0` `[+0x74]=00040000`，`rx1`/`rx3` `[+0x74]=00080000`）。
   - **`+0x70` / `+0x72`（已证实）**：`wal_rx_ring_setup` 在 `0x0189c470` 写 `memh(r21+#0x72)`（`r13[14:0]`）、`0x0189c47c` 写 `memb(r21+#0x70)`（`r13[15]`）。当入参 `r16 == NULL` 时（`idx0_setup` `0x0189bcd0`、`internal_idx1_init` `0x018b6d74`、`idx3_setup` `0x0189c730` 均传 `0`），`0x0189bfd4` 固定赋 `r13 = 4`，故三环 `+0x72` 均得 `4`（`[+0x70]=00040000`）；仅当由 `htt_rx_ring_setup`（`0x0189c800`）经非空 `r18+0x78` 传入 `HTT 0x0b` 解析结果（`0x0192bc50` 放入 `W11` 高 16 位中断定时器）时才覆盖 `+0x72`/`+0x70`。**因此 `+0x72` 不是中断使能掩码**。
   - **`+0x74` / `+0x76`（已证实）**：`wal_rx_ring_setup` 在 `0x0189c460` 写 `memh(r21+#0x76) = r16`，在 `0x0189c488` 写 `memh(r21+#0x74) = r20 >> 12`。其中 `0x0189bfc4` 置 `r16 = (num_entries + 1) >> 2`，而 `0x0189bfd8` 对 `idx == 0` 显式覆写为 `4`；`rx1`/`rx3` 为 32 项（`r20 = 0x20`），故 `+0x76 = 32 >> 2 = 8`（`[+0x74]=00080000`）。该字段为按环深四分之一派生的批量/阈值参数，亦非中断位。
   - **`+0x94`（初值已证实；运行期语义推断 + 不在镜像内）**：`wal_rx_ring_setup`（`0x0189c3f0`）将其初始化为 `0`；全镜像 `amss20.bin` 中无任何 RAM 函数改写 `rx_ring.hw` 的 `+0x94`。`wal_rx_ring_setup` 将 `hw` 传入 ROM 辅助函数 `0x01c94858` / `0x01c9486c` / `0x01f2c444`（**不在镜像内**）。对照 `boot74b-retry1`：`rx0` `[+0x90]=0x40`、`[+0x40]=0x30`、`[+0x94]=0x10`，`rx1`/`rx3` `[+0x90]=0x40`、`[+0x40]=0`、`[+0x94]=0x40`；**推断** `+0x94` 为 ROM 维护的未消费/剩余字数计数（`0x40 - tp`），并非环 ID 位。
   - **`+0x34` / `+0x38` / `+0x40`（不在镜像内 / 未证实）**：全镜像无 RAM 指令直接读写 `rx_ring.hw` 的 `+0x34`/`+0x38`/`+0x40`；`wal_rx_ring_setup`（`0x0189c428`）将 `r21+0x30` 交给 ROM `0x01c94858`（**不在镜像内**），运行时 `+0x60` 回调 `0x01853748` 与 `+0x40` 定时器 `0x01851318` 亦跳往 ROM `0x01c01d20` / `0x01c01d2c`（**不在镜像内**）。`boot74b-retry1` 中 `rx0` `[+34]=1 [+38]=1`、`rx1` `[+34]=0 [+38]=0`、`rx3` `[+34]=0 [+38]=1` 的含义尚未证实。
   - **`tp_addr` SRAM 地址 `0x0147f30c/318/31c` 与 `cint_st=0x00040000`（已证实 / 不在镜像内）**：全镜像无 `0x0147f30c/318/31c` 字面量及对 `hw+0x70/+0x74` 写入 `0x40000`/`0x80000` 的指令；`wal_rx_ring_setup`（`0x0189c410`）在调用者未传入时调用 ROM `0x01c9488c`（**不在镜像内**）写入 `hw+0x20`（即 `tp_addr`）；`0xe094553c`/`0xe0945540`/`0xe094673c`/`0xe0946740` 的 3-bit 环映射由 `wal_rx_ring_setup` 经 `0x018d6cc8` 编程。

3. **建环调用链与 `idx0` vs `idx1/idx3` 分叉（已证实）**：
   - **`idx0` 路径**：由 `wal_rx_init`（`0x0191a628` ← `0x0189f644`）以及注册在 `#0x74`（`0x018c5990`）的处理函数 `0x0191ad5c` 调用 `idx0_setup`（`0x0189bc40`）→ `wal_rx_ring_setup`（传 `r16 = NULL`）。
   - **内部 `idx1`/`idx3`/`dst0` 路径**：`0x018c31c0` → `0x018b4cb0` → `0x018b6c7c`（`0x018b6d70`）→ `0x0189cb50`（传 `r1=1, r2=0x350, r3=8, r16=NULL`），先建 `idx1`，写 `rx_ctxt+0xcb4/+0xcb6`，再调 `idx3_setup`（`0x0189c6f4`）和 `dst_ring[0]`（`0x0189cbe4`）。
   - **主机 HTT `0x0b` 路径**：`0x0192b694`（HTT `0x0b` 处理函数）解析 W11/W12 后发线程消息至注册在 `#0x37`（`0x018c5f2c`）的 `htt_rx_ring_setup`（`0x0189c800`）；后者对 `type == 2`（`REFILL`）调 `wal_rx_refill_ring_setup`（`0x01936a94`），对其余 `0x0b` 环（非 `type == 2`）再调 `0x0189cb50`（`0x0189c8a4`）与 `wal_rx_ring_setup`。`HTT 0x0c`（`0x0192c544`）不直接调用上述 `rx_ring` 建环函数。
   - **线程消息 `0x3f`**：`wal_rx_ring_setup`（`0x0189c5ec`）仅对 `idx == 2` 或 `(flags & 0x70) != 0` 投递 `#0x3f` 给 `0x0191a938`（后者置 `memb(ring+#0x3c) |= 2` 并跳往 ROM `0x01c01d2c`）；`idx0`/`idx1`/`idx3` 均不投递 `#0x3f`。`rx1`/`rx3` 尾指针发布和中断使能逻辑位于 ROM（`0x01c01d20` / `0x01c01d2c` / `0x01c94858`，**不在镜像内**），静态上未证实其依赖特定主机 WMI/HTT 消息触发。

## 9. 原厂 `athdiag` / QMI `0x0030` 离线核查

对 `qca_cld3_kiwi_v2.ko`、`cnss2.ko` 与 `amss20.bin` 离线反汇编核查，结论严格区分如下：

1. **主机端 `athdiag` 与 `cnss2.ko`（已证实）**：
   - `qca_cld3_kiwi_v2.ko` 在 `athdiag_procfs_init` 中创建 `/proc/cldkiwi_v2/athdiagpfs`；`ath_procfs_diag_read`（`0x563cc`）从 `*pos` 拆出 `[63:60]`（`op_type`）与 `[59:52]`（`type`），对 `bus_type == 2`（PCI，`0x565cc`）将低 32 位按 `mem_type = w8 >> 24`、`offset = w8 & 0xffffff` 切分，再经 `pld_athdiag_read`（`0x328f4c`）→ `cnss_athdiag_read`（`0x4258`）→ `cnss_wlfw_athdiag_read_send_sync`（`0x2a17c`）。**24 位 `offset` 限制仅存在于 `procfs` 解析层**。*（2026-12-13 离线补充注记：仅 `op_type=0` 的 legacy 路径有 24 位截断；`op_type=1` 的 `ath_procfs_diag_read_ext` 路径见第 11.4 节，可传递完整 32 位 `offset` 与显式 `mem_type`。）*
   - `cnss_wlfw_athdiag_read_send_sync` 构造 QMI 消息 `0x0030`，请求最大长度 `0x15`（21 字节），显式拒绝 `data_len == 0` 或 `data_len > 0x1800`（6144 字节），并分配 `0x180c`（6156 字节）接收响应；检查 `le16` 返回头 `resp[0]` 作为错误判定。
   - `wlfw_athdiag_read_req_msg_v01_ei` 与 `wlfw_athdiag_read_resp_msg_v01_ei` 在 `cnss2.ko` 中均为 `*UND*` 外部符号，私有模块转储中不存在定义它们的内核模块。

2. **固件端 `amss20.bin` 服务表与校验/读路径（已证实 / 运行时填充 / 不在镜像内）**：
   - `amss20.bin` QMI 服务表（`0x01a398d0` 按半字解析）登记：`0x0030`（`tidx=0x1b`，最大长度 `0x15`）与 `0x0031`（`tidx=0x1d`，最大长度 `0x1813`）。
   - `0x0030` 处理函数（`0x01a2cda8` 起）要求 `data_len != 0`、`data_len <= 0x1800` 且 `offset` 按 4 字节对齐；随后调用 `0x01a2cd0c` 校验 `mem_type <= 0x3f` 并遍历 `0x01533950` 起的 16 项白名单区间表（`stride = 0xc`，含 `flags`/`start`/`end`）。*（2026-12-13 离线补充注记：进一步核查 `0x01a2cd0c` 与 `0x018c6fcc` 证实该 16 项表受 `0x01533958` 开关门控；因 `0x018c6fe0` 将其清零且无 RAM 代码置位、Boot 75 实测为 `0`，该允许表默认处于**禁用放行**状态，详见第 11.4 节。）*
   - 实际读取经 `0x018c7000` → `0x018c6ea8`：`offset` 为 `0x41`/`0x44`/`0x45` 时走特殊分支；其余情况走 `0x018c6f70` → `0x018c6e68`，将 `(region_idx < 0x25, offset)` 查表 `0x01561820`（37 项、`stride = 0x28`）校验边界并返回 `base[idx] + offset`。
   - **静态边界**：`0x01533950` 与 `0x01561820` 均位于未初始化 BSS（`seg11` `filesz=0x3276c < memsz=0x16d6a0`），由运行期代码（如 `0x018c3b00` 按区号分支写入常量基址或经 `0x0125dce0`/`0x014bc668` 动态分配、`0x01a2b450`、`0x018c6fcc` 调 `0x01a2cca4` 注册）填充，ROM 辅助逻辑（`0x01c00000+`）**不在镜像内**。

3. **QMI 线格式与 `mem_type` 地址映射（推断）**：
   - **QMI `0x0030` 线格式（推断：长度完全吻合 + 上游 IDL）**：因 EI 描述符不在转储中，按包长反推请求 TLV 为 `0x01` `offset`（`u32`，7 字节）、`0x02` `mem_type`（`u32`，7 字节）、`0x03` `data_len`（`u32`，7 字节），合计 `3 × 7 = 21`（`0x15`）；响应 TLV 为 `0x02` `resp`（`u16 result + u16 error`，7 字节）、`0x10` `data`（`u16 len + bytes`，最大 `3 + 2 + 6144 = 6149`，整包 `7 + 6149 = 6156 = 0x180c`）。QMI 本身支持完整 32 位 `offset`。
   - **`mem_type → base`（推断）**：`mem_type → base` 映射在运行期填充，静态不可定；Android `/proc/cldkiwi_v2/athdiagpfs` 读取 `0x0147f318`/`0x01518b28` 需写为 `mem_type = 1, offset = 0x47f318` / `0x518b28`，据此推断运行时 `mem_type = 1` 映射到 `0x01000000` 基址（仅为**推断**）。*（2026-12-13 实机 + 静态更正：该推断已被证伪。`procfs` 低 32 位的高 8 位实为区段表 `0x01561820` 的区段索引而非地址高位，`idx = 1` 实为 `HCRAM` `0x0148e000`、长度 `0x1f000`，详见第 10 节。）*

## 10. Android 原厂运行态 `athdiag` 采样（`device-verified`，2026-12-13）

本轮在不重启、不刷机、不改动 Wi-Fi 配置的前提下，先补充静态逆向 `amss20.bin` 的区段注册函数（`0x18c3b00` 及调用点 `0x1857874..0x18578e8`、`0x1857ac4`，区段名字符串 `0x1a63dc0..`），再通过 Android 原厂 `/proc/cldkiwi_v2/athdiagpfs` 完成只读采样并用 [`tools/wifi-athdiag-decode.py`](../tools/wifi-athdiag-decode.py) 解码核验。

1. **Q6 `athdiag` 区段映射表与寻址规则（静态，已证实）**：
   - `0x18c6e68(idx, off)` 规则：`idx > 0x25` 返回 `0`；`idx == 0x25` 直接透传 `off`（原始 32 位 VA）；其余查 `0x01561820[idx]`，仅在 `off < size[idx]` 时返回 `base[idx] + off`，否则返回 `0`。返回 `0` 时固件回传 `result=0, data_valid=1, data_len=0`，`procfs` 据此返回 `-EIO`。
   - 关键区段登记表（`idx`: 名称 `base` / `size`）：
     - `0x00` `HRAM`：`0x0147f000` / `0x0000f000`（覆盖 `tp_area` `0x0147f30c..0x0147f31c`，对应 `procfs pos = 0x0000030c..0x0000031c`）
     - `0x01` `HCRAM`：`0x0148e000` / `0x0001f000`
     - `0x04` `REMOTE`：`0x04000000` / `0x001ec000`
     - `0x05` `SRAM`：`0x01567e00` / `0x0009f000`
     - `0x06` `SRAM_AUX`：`0x01606e00` / `0x00066000`
     - `0x08` `CMEM`：`0xe0100000` / 运行期尺寸；`0x0c` `HWIO`：`0xe0000000` / 运行期尺寸
     - `0x09` `HRAM_PAGEABLE`：`0x0178c000` / `0x00006000`；`0x0a` `HCRAM_PAGEABLE`：`0x01772000` / `0x0001a000`
     - `0x14` `AMSS`、`0x1e` `SRAM_CLADE`：`base=0, size=0`
     - `0x1a` `SCRATCH`：`0x01473000` / `0x00004000`
     - `0x22` `PPDU`：`0x01750000` / `0x0000a000`；`0x23` `PPDU_PAGEABLE`：`0x0175a000` / `0x00018000`
     - 特殊值：`0x25`（原始 VA 透传）、`0x41`（读 `0x0166d13c` 区段描述符）、`0x44`（返回区段数 `0x25`）、`0x45`（特殊路径 `0x1cb82c0`）。
   - **首次探测 `-EIO` 解释（已证实）**：首次对 `procfs pos = 0x0147f300`（`idx=1 HCRAM, offset=0x47f300 >= 0x1f000`）读取时，内核 `dmesg` 记录 `cnss: athdiag read data is invalid, data_valid = 1, data_len = 0`（无 SSR/恢复），与 `0x18c6e68` 越界返回 `0` 的行为完全吻合。

2. **原厂 Android `tp_area`（`0x0147f30c..0x0147f31c`）实测结果（`device-verified`，已证实）**：
   - 采样方式：Wi-Fi 已连接（5 GHz 11ax）状态下，通过 `dd if=/proc/cldkiwi_v2/athdiagpfs iflag=skip_bytes,count_bytes skip=$((0x300)) count=$((0x40)) bs=$((0x40))` 采集 `probe_hram_tp`、`tp_t0`（空闲）、向默认网关 20 包 `ping` 期间 5 次（间隔 1 s）及 `tp_post`，全程零 `cnss`/SSR 异常；原始文件归档于本地私有目录 `../muyu-private-dump/android-athdiag-20261213/`。
   - 解码对照（与 macOS `boot74b-retry1` 对比）：

| 样本 | `0x0147f30c` (`rx0`) | `0x0147f310` | `0x0147f314` | `0x0147f318` (`rx1`) | `0x0147f31c` (`rx3`) |
| --- | --- | --- | --- | --- | --- |
| `boot74b-retry1` (macOS) | `0x00000030` | `-` | `-` | `0x00000000` | `0x00000000` |
| `probe_hram_tp.bin` | `0x0000002a` | `0x00000064` | `0x00000022` | `0x00000036` | `0x00000004` |
| `tp_t0.bin` | `0x0000002c` | `0x00000064` | `0x00000022` | `0x00000038` | `0x00000006` |
| `tp_ping_01.bin` | `0x00000018` | `0x00000064` | `0x00000022` | `0x0000001c` | `0x0000002a` |
| `tp_ping_02.bin` | `0x00000038` | `0x00000064` | `0x00000022` | `0x00000020` | `0x0000002e` |
| `tp_ping_03.bin` | `0x00000018` | `0x00000064` | `0x00000022` | `0x00000024` | `0x00000032` |
| `tp_ping_04.bin` | `0x00000024` | `0x00000064` | `0x00000022` | `0x0000001c` | `0x0000002a` |
| `tp_ping_05.bin` | `0x00000034` | `0x00000064` | `0x00000022` | `0x0000002a` | `0x00000038` |
| `tp_post.bin` | `0x00000034` | `0x00000064` | `0x00000022` | `0x0000002a` | `0x00000038` |

   - **核心结论（已证实，回答 H2）**：原厂 Android 运行态下，`rx0`、`rx1`、`rx3` 三者的 SRAM `tp` 全部非零且随业务流量持续按模 `0x40` 推进回绕（7 次正式样本中三者各有 5 个不同取值），且每次采样均严格满足 `(rx3_tp - rx1_tp) mod 0x40 == 0x0e`（含全 HRAM `t0` `0x06→0x14` 与 `post` `0x14→0x22`）。由此排除“原厂本就不推进 `rx1`/`rx3`”的假设，确认 macOS 移植版缺失驱动 `rx1`/`rx3` 消费推进的关键条件。

3. **全 HRAM（`0x0147f000..0x0148e000`）前后对比摘要（已证实）**：
   - 分 10 段（每段 `0x1800` B，共 `0xf000` B）采集 `hram_t0_00..09` 与 `hram_post_00..09`，共 `1431 / 15360` 个 32 位字发生变化，涵盖 `0x0147f2d4..0x0147f338` 环指针区（如 `0x0147f30c`: `0x3a→0x04`、`0x0147f318`: `0x06→0x14`、`0x0147f31c`: `0x14→0x22`）以及 `0x0147fe10..` / `0x0148034c..` / `0x01480c74..` 等运行期状态/统计区。

4. **不可达地址区间与 Phase B 路径（已证实）**：
   - `rx_ring.hw`（`0x015189f8`）、校验白名单（`0x01533950`）与区段表（`0x01561820`）位于 `0x01500000..0x01567dff`，**没有任何具名区段覆盖**；24 位 `procfs` 无法传达 32 位地址。*（2026-12-13 离线补充注记：此限制仅针对 `op_type=0` 路径；静态逆向 `op_type=1` 路径表明其支持显式 `mem_type=0x25` + 32 位 `offset`，且 `0x01533958==0` 使 16 项允许表未启用，详见第 11.4 节，尚未在实机测试。）*
   - **Phase B 路径**：一是利用 QMI `0x0030` 携带完整 `u32 offset` + `mem_type = 0x25`（受 `0x01a2cd0c` 区间表约束）做带内只读探测（`piano-wifi-q6peek`）；二是利用 RDDM 内已含的 4 MiB `Q6-SRAM.bin`（`0x01400000..0x01800000`，覆盖 `0x0147f30c`/`0x015189f8`/`0x01533950`/`0x01561820`；**注意 RDDM 不含 `0x01c00000+` Q6 ROM**）在断言瞬间定点保留关键 SRAM 区间。

## 11. HRAM 对象差异、环身份与激活路径（离线）

本节完全基于离线分析（Boot 75 `q6dump`、Android Phase A HRAM、`amss20.bin` 缓存反汇编及 `qca_cld3_kiwi_v2.ko`），零设备接触、零驱动改动。

### 11.1 环身份对照表（已证实 + 推断）

对照 [`tools/wifi-q6dump-compare.py`](../tools/wifi-q6dump-compare.py) `--full-rings` 与 `PianoWifi.cpp`（`L3923..3966`）读取的 BAR0 寄存器，**已证实** Q6 HWIO 与主机 BAR0 映射为精确线性偏移：`BAR0 = Q6_HWIO - 0xe0000000`。

| 环 | `hw` 地址 | 环基址 (`+08`) | 字深 (`+90`) | `tp/hp` 影子 (`+20`/`+28`) | Q6 `R0` / `R2` (`BAR0`) | 建环路径（已证实） | macOS vs Android `tp`（状态 vs 配置） |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `rx0.m0/m1` | `0x015189f8` / `a90` | `0x01482910` / `35c0` (HRAM) | `0x40` | `0x0147f30c` / `314` | `e0942258/3028` (`0x942258/3028`) / `22d0/3030` | `wal_rx_init` / `#0x74` | `m0`: `0x2a` vs `0x3a→0x04`；`m1`: `0` vs `0x22` |
| `rx1.m0/m1` | `0x01518b28` / `bc0` | `0x01484aa8` / `4cc0` (HRAM) | `0x40` | `0x0147f318` / `324` | `e0942168/3018` (`0x942168/3018`) / `21e0/3020` | 内部 `0x189cb50` | `m0`: `0` vs `0x06→0x14`；`m1`: `0` vs `0x10`（状态 vs 配置未定） |
| `rx2.m0/m1` | `0x01518c58` / `cf0` | `0x99860000` / `99878000` (主机 IOVA) | `0x2000` (4096) | `tp=0x0147f338` / `33c`, `hp=0x9982ee08/20` | `e0942000/3000` (`0x942000/3000`) / `2078/3008` | `HTT 0x0b` (HAL 14) + `#0x3f` | `m0`: `0` vs `0x0a6e→0x0ac2`；`m1`: `0` vs `0x12`（状态 vs 配置未定） |
| `rx3.m0/m1` | `0x01518d88` / `e20` | `0x01484bb0` / `4dc8` (HRAM) | `0x40` | `0x0147f31c` / `328` | `e09424b0/3050` (`0x9424b0/3050`) / `2528/3058` | 内部 `0x189c6f4` | `m0`: `0` vs `0x14→0x22`；`m1`: `0` vs `0x10`（状态 vs 配置未定） |
| `rx4.m0/m1` | `0x01518eb8` / `f50` | `0x99870000` / `99888000` (主机 IOVA) | `0x800` (1024) | `tp=0x9982ee1c/34` (主机 DDR) | `e0942348/3038` (`0x942348/3038`) / `23c0/3040` | `HTT 0x0b` (每 MAC 主机环) | 影子位于主机 DDR（非 Q6 HRAM） |
| `dst0.m0/m1` | `0x01519250` / `2e8` | `0x014a9ec0` / `aa940` (HCRAM) | `0x100` | `hp=0x0147f320` / `32c` | `e0942690/3074` (`0x942690/3074`) / `2708/307c` | 内部 `0x189cbe4` | `m0`: `0xa8` vs `0x50→0x88`；`m1`: `0` vs `0x40` |
| `dst2.m0` | `0x015194b0` | `0x99868000` (主机 IOVA) | `0x2000` (1024×8) | `hp=0x9982ee10` (主机 DDR) | `e0942618/306c` (`0x942618/306c`) | `HTT 0x0b` (`RXDMA_ERR_DST`) | 影子位于主机 DDR |

- **已证实**：`rx2.m0/m1` 基址为 `0x99860000` / `0x99878000`（4096 项），对应主机通过 `HTT 0x0b`（HAL 14）下发的每 MAC 射频收包缓冲环（而非 16383 项 `refill[2]` `0x998a0000`）；Boot 75 中 `refill tail 8222` 表明 Q6 已消费主机 refill 环，但 `rx2.m0` 的 `tp_addr`（`0x0147f338`）停在 `0`，而 Android 采样中 `0x0147f338` 从 `0x0a6e` 推进至 `0x0ac2`。**推断**：Q6 从主机 refill 环取缓冲投入 `rx2`，由 RXDMA 硬件消费。
- **重要保留（状态 vs 配置未定）**：Android Phase A 采于 **5 GHz 已关联且有数据流量** 态，而 Boot 75 采于 **2.4 GHz Level 6 扫描断言** 态；原厂在纯扫描（未关联）下是否同样不推进 `rx1`/`rx2`/`rx3` 尚不可知，须由纯扫描对照确认。

### 11.2 HRAM 差异聚类摘要（[`tools/wifi-hram-objects.py`](../tools/wifi-hram-objects.py)）

对 Boot 75 与 Android `hram_t0`/`hram_post` 共聚得 **32 个差异簇**（间隔 `>= 0x40` 分簇，完整明细留存本地临时目录）。主要簇及“状态差异 vs 配置差异”判定如下：

| 簇 | HRAM 地址范围 | 跨度 / 字数 (静态/动态) | 步长猜想 | 关键特征与判定（已证实 / 推断 / 未知） |
| --- | --- | --- | --- | --- |
| `#01` | `0x0148b984..0x0148e000` | `0x267c` / 2212 (1048/1164) | `0x14` | 运行态动态池/统计缓冲（半数以上在 Android 前后变动），大概率为**运行状态差异**（推断） |
| `#02` / `#05` | `0x01485188..564c` / `5c18..5e08` | `0x4c4` / `0x1f0` | `0x24` | 含 `0x0121xxxx..0x0127xxxx` 区间词（无 RAM 字面引用），用途**未知** |
| `#03` | `0x01484aa8..0x01484ec8` | `0x420` / 256 (130/126) | `0x8` | **已证实**为 `rx1.m0/m1` 与 `rx3.m0/m1` 环描述符本体内存（`0x01484aa8`/`4cc0`/`4bb0`/`4dc8`），反映两环是否推进 |
| `#04` / `#07` | `0x01480c00..0f84` / `08a8..09e0` | `0x384` / `0x138` | `n/a` | 含活跃计数器与状态字，主要为**运行状态差异**（推断） |
| `#08` | `0x0147fdc0..0x0147fef4` | `0x134` / 22 (15/7) | `n/a` | 含 `0x0147fdc0`（`0x107` vs `0x10107`）及 `0x0147fe24..fee8`（macOS 全 0，Android 含多组递减/递增计数器），无 RAM 字面引用，**未知** |
| `#14` | `0x0148034c..0x0148041c` | `0xd0` / 30 (19/11) | `0x2c` | **强推断（配置/日志状态差异，与 RXDMA 无关）**：5 项含 ROM 回调 `0x01276b6c` + 1500 B `HREMOTE` 缓冲（`0x0431xxxx`）；`0x01276b6c` 唯一引用在 `0x0137eca0`（`0x0137ec5c`），其全局指针 `0x01523260` 指向带字符串 `"wmi_fwlog"` 的对象（Android 开启 fwlog，Boot 75 `fwlog=0`） |
| `#15` | `0x0148013c..0x014801e4` | `0xa8` / 23 (16/7) | `0x2c` | macOS 4 项均持 `0x01d5db38`（**已证实**由 `0x18b639c ← 0x18b6330 ← 0x18a598c ← 0x18c6d4c` 写入 `0x1553d14` 并经 `0x18bf640 → 0x1277e50` 注册）；Android 对应项持 ROM 回调 `0x01cb38a0`/`0x01cb3d24`/`0x01cb2f00`（**不在镜像内**），且 `+0x1c/+0x20` 随 ping 活跃递增；用途**未知** |
| `#16` | `0x0147f2cc..0x0147f340` | `0x74` / 24 (13/11) | `n/a` | **已证实**为 Q6 SRAM 环尾/头指针阴影区（`rx0/1/2/3`、`dst0` 及周边槽位） |
| `#25`/`#27`/`#28`/`#29` | `0x0147f508`、`f000`、`f58c`、`fca4` | 单字/双字簇 | `n/a` | 标志字 `0x0147f508`（`0x01000401` vs `0x01070401`）、`0x0147f58c`（`0x500` vs `0x600`）、`0x0147fca4`（`0` vs `1`）无 RAM 字面引用，含义**未知** |

### 11.3 轮询路径核查（已证实）

全镜像中所有对 ROM 轮询入口 `0x01c01d2c` / `0x01c01d20` 的 RAM 调用**全部仅针对 `rx_ring[2]`（`rx_ctxt + 0x3b8`）**：
- **消息 `#0x97` 处理函数 `0x01830274`**（注册于 `0x018c59dc..e4`）：按位 `0`/`1` 取 MAC0/MAC1 的 `rx_ctxt`，调用 `0x01c01d2c(rx_ctxt + 0x3b8)`。
- **`0x0184fe28` 循环**：当 `memw(r21+#0x74c)==0` 时原子清除 `rx_ctxt + 0xaf4` bit 2，随后调用 `0x01c01d2c(rx_ctxt + 0x3b8)` 并递增 `rx_ctxt + 0xc0c`。
- **`rx_ring` `+0x60` 回调 `0x01853748`**：若 `memb(ring+#0x3b) == 2`（`idx == 2`），要求 `memh(+0x6e)==0` 且 `memh(+0x6c)==1`，清零 `+0x6c` 并在 `rx_ctxt + 0xaf4` bit 0 为 0 时跳往 ROM `0x01c01d20(rx_ctxt + 0xae4)`；对所有 `idx != 2`（含 `idx 0/1/3`）仅清除 `memb(+0x3c)` bit 2 即返回。
- **`idx 1` / `idx 3` 消费与推进逻辑**：完全位于 Q6 ROM（**不在镜像内**），静态 RAM 镜像无法确定其触发条件。

### 11.4 Android `procfs` 32 位扩展路径与固件校验器可达性（静态，已证实，未实机测试）

1. **`qca_cld3_kiwi_v2.ko` `op_type=1` 路径（`0x564ac..0x56828`，已证实）**：
   - 当 `op_type = pos[63:60] == 1`（`ath_procfs_diag_read_ext`）、`bus_type == 0`（PCI）且 `target_type <= 0x25` 命中掩码 `0x24_8880_0000`（含 Kiwi 全部目标型 `{31, 34, 37}`）时，`0x56800` 直接以 `w1 = pos[31:0]`（**完整 32 位 `offset`**）、`w2 = pos[59:52]`（显式 `mem_type`）调用 `pld_athdiag_read`。
2. **`amss20.bin` 校验器 `0x01a2cd0c` 与 `0x018c6fcc`（已证实）**：
   - 首次 QMI `0x0030` 调用时，`0x018c6fcc` 显式清零允许表总开关 `memw(0x01533958) = 0`（`0x018c6fe0`），并遍历 `0x01561820` 将前 16 个非空区段写入 `0x01533950+0x28`（按 Boot 75 实测表顺序依次为 `0x00 HRAM`、`0x01 HCRAM`、`0x02 HREMOTE`、`0x03 HCREMOTE`、`0x04 REMOTE`、`0x05 SRAM`、`0x06 SRAM_AUX`、`0x07 PAGEABLE`、`0x08 CMEM`、`0x09 HRAM_PAGEABLE`、`0x0a HCRAM_PAGEABLE`、`0x0c HWIO`、`0x0d CALDB`、`0x0f ETMREMOTE`、`0x13 SRAM_AUX_OVERFLOW`、`0x14 AMSS`，其余非空区段超出 16 槽被忽略）。
   - `0x01a2cd0c` 默认返回 `1`（放行），且在 `0x01a2cd40..48` 见 `memw(0x01533958) == 0` 即**直接返回 `1` 放行，完全跳过 16 槽表检查**；全 RAM 镜像无任何指令将 `0x01533958` 置非零，且 Boot 75 实测其为 `0`。
   - 叠加 `0x018c6e68(0x25, addr)` 原始 VA 透传：理论上 `pos = (1 << 60) | (0x25 << 52) | addr` 可读取任意 Q6 已映射地址，涵盖 SRAM 数据（`0x015189f8` `rx_ring.hw`、`0x01630240` `rx_ctxt`）及潜在的 Q6 ROM（`0x01200000..0x01361fff`、`0x01c00000+`，含 `line#845` `0x01c01bfc`）；此外 `idx=0x0c`（`HWIO`）在偏移 `< 16 MiB` 内覆盖 `0xe0000000..0xe0ffffff`（含 `0xe094xxxx` RXDMA 寄存器）。
3. **风险与状态（未实机测试 -> 已于第 12 节实机验证 SRAM/HRAM；HWIO 与 Q6 ROM 仍未实机测试）**：读取未映射地址或具读清副作用的硬件寄存器可能触发 Q6 异常/总线挂死并引发 WLAN SSR 或需重启。以上仅为静态结论，作为待用户决策项保留，未做任何设备测试。（注：第 12 节仅在已映射 HRAM/SRAM 数据区间验证 `op_type=1, mem_type=0x25` 只读路径；HWIO 与 Q6 ROM 读仍未实机执行。）

## 12. Android 已连接 vs 纯扫描态对照（device-verified，2026-12-13）

为回答第 11.1 节留存的核心问题——“原厂在**未关联纯扫描态**是否同样推进 `rx1`/`rx2`/`rx3`（状态差异 vs 配置差异）”，在已 root Android 上对原厂 `kiwi_v2` 执行了零重启、零刷写、只读 `athdiag`（仅 HRAM 与 SRAM 数据/BSS，零 HWIO、零 Q6 ROM、零写操作）三态对照：`C1`（原连接态）→ `S`（临时无损断开、保持 Wi-Fi 开启并触发主动扫描）→ `C2`（恢复原 AP 自动重连并 ping 网关）。全部原始二进制样本（41 份 `.bin` 及 `SHA256SUMS`）仅保存在本地私有目录 `../muyu-private-dump/android-athdiag-scan-20261213/`（权限 `700`），离线解码脚本为 [`tools/wifi-athdiag-states.py`](../tools/wifi-athdiag-states.py)。

### 12.1 采样方法与扩展读路径验证（已证实）

1. **无损断开与恢复**：使用 `cmd wifi help` 文档化子命令 `su -c 'cmd wifi start-restricting-auto-join-to-subscription-id 99999'` 于 1 s 内从当前 AP 断开并保持 `Wifi is enabled`、`connected=False`（未遗忘/修改任何已保存网络），随后触发 3 次 `cmd wifi start-scan`（`list-scan-results` 返回 31 行）并采完 `S` 组全部样本；采样结束后执行 `su -c 'cmd wifi stop-restricting-auto-join-to-subscription-id'`，5 s 内自动重连回原 SSID，网关 `ping -c 5` 5/5（0% 丢包），清理设备端 `/data/local/tmp/athdiag`，复核 `sys.boot_completed=1`、`ro.boot.slot_suffix=_a`、`macos_esp` SHA-256 仍为 Boot 58C `fd879a62bb6116e357b57271a7cf93c09078c35b03ea750b1e380cda67b9e4f4`，全程零 WLAN SSR / 崩溃 / `athdiag` 错误日志。
2. **`op_type=1, mem_type=0x25` 扩展路径实机证实**：以宿主机 64 位整数字面量构造 `POS = (1 << 60) | (0x25 << 52) | addr` 读取 `/proc/cldkiwi_v2/athdiagpfs`：
   - 预检：`extval_hram.bin`（`POS = 0x125000000147f300`，`0x40` B）与 `extval_idx0.bin`（`idx=0, off=0x300`，`0x40` B）**16/16 字完全一致**，零 `dmesg` 异常；
   - 实测允许表 `0x01533950`：`init=1`、**`enable (0x01533958) = 0`**（16 槽 `[0..15]` 已按首次 QMI `0x0030` 填满），**实机证实第 11.4 节关于 `0x01a2cd0c` 放行原始 VA 透传的静态结论**；
   - 实测区段表 `0x01561820`（37 项）：与 Boot 75 **36/37 项逐位一致**，仅 `idx=0x14 (AMSS)` 基址不同（Boot 75 `0x01457750` vs Android `C1` `0x014555a0`，同为 `size=0x7800`）。

### 12.2 `tp_area`（`0x0147f30c..0x0147f33c`）三态对照与核心裁定（已证实）

| 环 | Q6 地址 | Boot 75 (macOS 扫描断言) | Android `C1` (3×1s 空闲已连) | Android `S` (5×2s 未连纯扫描) | Android `C2` (2×1s 重连+ping 后) | 纯扫描态 `S` 裁定 |
| --- | --- | --- | --- | --- | --- | --- |
| `rx0.m0` | `0x0147f30c` | `0x2a` | `0x20 → 0x20` (const) | `0x14 → 0x3a → 0x0c → 0x2c → 0x34` | `0x0c → 0x24` (ADV) | **持续推进** |
| `rx1.m0` | `0x0147f318` | `0x00` | `0x24 → 0x24` (const) | `0x30 → 0x16 → 0x28 → 0x08 → 0x10` | `0x36 → 0x0e` (ADV) | **持续推进** |
| `rx3.m0` | `0x0147f31c` | `0x00` | `0x08 → 0x08` (const) | `0x14 → 0x3a → 0x0c → 0x2c → 0x34` | `0x1a → 0x32` (ADV) | **持续推进（与 `rx0.m0` 同值）** |
| `dst0.m0` | `0x0147f320` | `0xa8` | `0x20 → 0x20` (const) | `0x50 → 0xe8 → 0x30 → 0xb0 → 0xd0` | `0x68 → 0xc8` (ADV) | **持续推进（`= 4×rx0.m0 mod 0x100`）** |
| `rx0.m1` / `rx1.m1` / `rx3.m1` | `0x314`/`324`/`328` | 全部 `0x00` | 全部 `0x28 → 0x28` | 同步 `0x3a → 0x1e → 0x32 → 0x26 → 0x38` | 全部 `0x26 → 0x26` | **双 MAC 同步推进** |
| `dst0.m1` | `0x0147f32c` | `0x00` | `0xa0 → 0xa0` | `0xe8 → 0x78 → 0xc8 → 0x98 → 0xe0` | `0x98 → 0x98` | **持续推进** |
| `rx2.m0` | `0x0147f338` | `0x00` | `0x658 → 0x658` | **`0x6c8 → 0x6c8`（5 次全静止）** | `0x73a → 0x73a`（重连后跃升） | **纯扫描窗口内未推进** |
| `rx2.m1` | `0x0147f33c` | `0x00` | `0x00 → 0x00` | `0x00 → 0x00` | `0x00 → 0x00` | 始终为 0 |

- **核心裁定 1（已证实，`rx1`/`rx3` 排除状态假说）**：原厂在**未关联纯扫描态 `S`** 下，MAC0 与 MAC1 的 `rx0`/`rx1`/`rx3`/`dst0` 全部随扫描持续推进并回绕。因此 macOS Boot 75 在扫描期间 `rx1.m0`/`rx3.m0` 停在 `0` **不是“未关联扫描态的正常现象”**，而是实打实的运行/配置/启动路径异常。
- **核心裁定 2（已证实，`rx2.m0` 在纯扫描态不推进）**：原厂 `rx2.m0`（`0x0147f338`，HAL 14 主机收包缓冲环）在断开切换间从 `0x658` 移至 `0x6c8` 后，在整个 10 s 主动扫描窗口（5 次 `s_tp` + `s_rxhw` + `s_hram`、收到 31 行扫描结果）**全程恒为 `0x6c8`**，直到 `C2` 重连并 ping 网关后才跃升至 `0x73a`。因此 Boot 75 纯扫描期 `rx2.m0 = 0` 不能直接判定为异常。

### 12.3 `rx_ring` / `dst_ring` `.hw` 38 字逐字对照（已证实）

通过扩展读路径采得 `C1`/`S`/`C2` 完整 `0x015189e0..0x01519840`（`0xe60` B），与 Boot 75 对照全部 `rx0..rx4 × m0/m1` 与 `dst0/dst2 × m0/m1`：

| 环 | 状态 | `+08 base` | `+20 (tp/hp)` | `+38` | `+3c` | `+40` | `+70` | `+74` | `+90` | `+94` |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `rx0.m0` | Boot 75 / `C1`/`S`/`C2` | `01482910` | `0147f30c` | `1` / `1` | 活态 | `2a` / `20,02,2a` | `40000` | `40000` | `40` | `10` / `10` |
| `rx1.m0` | Boot 75 | `01484aa8` | `0147f318` | **`0`** | `003e003e` | `0` | `40000` | `80000` | `40` | **`40`** |
| `rx1.m0` | Android `C1`/`S`/`C2` | `01484aa8` | `0147f318` | **`1`** | `3c003a`/`360034`/`2c002a` | `24`/`1e`/`14` | `40000` | `80000` | `40` | **`18`** |
| `rx2.m0` | Boot 75 / Android | `99860000` / `9b5a0000` | `0147f338` | `1` / `1` | `1ffe0402` / 活态 | `0` / `658,6c8,73a` | `400000` | `4000000` | `2000` | `2000` |
| `rx3.m0` | Boot 75 | `01484bb0` | `0147f31c` | `1` | `003e003e` | `0` | `40000` | `80000` | `40` | **`40`** |
| `rx3.m0` | Android `C1`/`S`/`C2` | `01484bb0` | `0147f31c` | `1` | `20001e`/`1a0018`/`10000e` | `8`/`2`/`38` | `40000` | `80000` | `40` | **`18`** |
| `rx3.m1` | Boot 75 / Android | `01484dc8` | `0147f328` | `1` / `1` | `180000` / 活态 | `0` / `28,1c,26` | `40000` | `80000` | `40` | **`02`** / **`18`** |
| `dst0.m0` | Boot 75 / Android | `014a9ec0` | `e0943074` | `e0942690` | `0` | `400000` | `a8` / `20,08,e0` | `0` | `100` | **`40`** / **`18`** |
| `dst0.m1` | Boot 75 / Android | `014aa940` | `e094307c` | `e0942708` | `0` | `400000` | `0` / `a0,70,98` | `0` | `100` | **`00`** / **`08`** |

- **全 38 字稳定差异（`C1 == S == C2 != Boot 75`）仅 20 处**：其中 **14 处**为主机 DDR 环基址/影子地址及 MSI 基址/数据（`rx2.m0/m1 +0x08`、`rx4.m0/m1 +0x08/+0x20/+0x78/+0x80`、`dst2.m0 +0x08/+0x28/+0x48/+0x50`）；其余 **6 处全部集中在 `+0x38` 与 `+0x94`**：`rx1.m0 +0x38`（Boot 75 `0` vs Android `1`）、`rx1.m0/rx3.m0/dst0.m0 +0x94`（Boot 75 `0x40` vs Android `0x18`）、`rx3.m1 +0x94`（`0x02` vs `0x18`）、`dst0.m1 +0x94`（`0x00` vs `0x08`）。
- **结论（已证实）**：全部 `rx0..rx4` 与 `dst0/dst2` 的静态建环配置字段（含 `+0x00..+0x34`、`+0x60..+0x74`、`+0x90`）在 Boot 75 与 Android 之间**100% 逐位一致**，排除了“`rx_ring.hw` 静态建环参数错误”的可能。Boot 75 的 `+0x94 = 0x40` 与 `rx1.m0 +0x38 = 0` 反映的是 `rx1`/`rx3` 一直未消费导致的满环饱和态（对照 Android 健康稳态始终保持 `+0x94 = 0x18`、即 12 槽在途缓冲）。

### 12.4 `rx_ctxt`（`0x01630000..0x01633000`，`idx=6 SRAM_AUX`）对照（已证实）

使用 [`WifiRddm.h`](../drivers/soc/wifi/PianoWifi/WifiRddm.h) `rddmFindQ6RxRings` 规则（`cb=0x01853748 @+0x60`，自指针 `@+0x64`）在 Android `C1` 与 `S` 中均找到**全部 10 个 `rx_ring`**，且两个 `rx_ctxt` 地址与 Boot 75 **完全相同**（MAC0 `0x01630240`、MAC1 `0x01631c38`）：

- **10 个 `rx_ring` 静态字段完全一致**：`+0c hw`、SRAM 环 `+10 base`、`+18 size`、`+30 buf`、`+34`、`+38`、`+3c=1`、`+6c`（`rx2` 为 `0x000d0000`，其余为 `0`）在 Boot 75、`C1`、`S` 三者间逐字一致。
- **`rx_ctxt +0xae0..+0xb5f` 与 `rx_ctxt_tail @01630e00` 关键差异**：
  1. **MAC0 `0x01630240 +0xaf8`**（`+ae0` 第 6 字）：Boot 75 为 `0x00000008`，Android `C1` 与 `S` 均为 `0x00000000`；
  2. **MAC1 `0x01631c38 +0xafc` 与 `+0xb40` 定时器（`0x017b8dfc`）**：Boot 75 为 `+0xafc=2` 且 `+0xb40` 定时器未武装（`00000000 ... ffff0004`），而 Android `C1` 与 `S` 均为 `+0xafc=3` 且 MAC1 `+0xb40` 定时器已武装（`00010004` + 活跃时间戳）；
  3. **`rx_ctxt_tail @01630e00` `[+044..+050]`**：Boot 75 四字全 `0`，Android `C1`（`0x34, 0xf80ad, 0x34, 0xf80f3`）与 `S`（`0x42, 0x110335, 0x42, 0x110999`）均非零且持续递增；`+0c0`（`0x1f`）与 `+0e0`（`01630ee8 0159b678 000c000c`）三者一致。

### 12.5 HRAM 三态分裂（Boot 75 vs `S`，按 `C1 == S` 与 `C1 != S` 拆分）

对 60 KiB HRAM（15,360 个 32 位字）做三态分裂统计：

- **`Boot 75 != S` 且 `C1 == S`（跨状态稳定的疑似配置/初始化差异）**：**1,305 字**；
- **`Boot 75 != S` 且 `C1 != S`（状态相关差异）**：**1,824 字**；
- **`Boot 75 == S` 且 `C1 != S`（纯连接态差异，Phase A 假阳性）**：**495 字**。

重点簇裁定（对照第 11.2 节）：
- **`#29`（`0x0147fca4`）**：**已排除**（Boot 75 = `C1` = `S` = `0`，Phase A 的 `1` 属瞬态值）。
- **`#15`（`0x0148013c..0x014801e4`）**：**新证实为 4 槽轮转任务/回调队列**——Android `C1` 中槽 0（`0x0148014c`）持 `0x01d5db38`/`ffff0000`，`S` 中轮转到槽 3（`0x014801d0`）持 `0x01d5db38`/`ffff0000`，其余槽位轮转 `0x01cb38a0`/`0x01cb3d24`/`0x01cb2f00`；说明 `0x01d5db38` 是正常空闲/初始回调，Boot 75 上 4 槽均停在初始态从未轮转。
- **`#25`（`0x0147f508`：`0x01000401` vs `0x01070401`）、`#27`（`0x0147f000`：`0` vs `0x01430ff2`）、`#28`（`0x0147f58c`：`0x500` vs `0x600`）与 `#08`（`0x0147fdc0..fef4`：`0x0147fdc0` 为 `0x107` vs `0x10107`，且 `0x0147fe24..fee8` 5 项在 `C1` 与 `S` 均已填充而 Boot 75 全 0）**：在已连接 `C1` 与纯扫描 `S` 下均**稳定区别于 Boot 75**，是最优先的候选配置/初始化差异。

### 12.6 事实 vs 推断边界

- **已证实事实**：(1) Android `op_type=1, mem_type=0x25` 可无错读取任意已映射 Q6 SRAM/HRAM 且 `0x01533958==0`；(2) 原厂纯扫描态下 `rx0/rx1/rx3/dst0` 在双 MAC 持续推进，而 `rx2.m0` 在纯扫描窗静止、重连后推进；(3) `rx_ring`/`dst_ring` `.hw` 与 `rx_ctxt` 的全部静态建环配置在 Boot 75 与 Android 间逐字一致，差异仅在运行态指针/`+0x94`/`rx1.m0 +0x38`、MAC0 `+0xaf8`、MAC1 武装状态及 `1,305` 个跨状态稳定 HRAM 字（含 `#08`/`#25`/`#27`/`#28`）。
- **推断 / 仍未知**：`rx1`/`rx3` 消费触发条件及 `line#845`（`0x01c01bfc`）本身位于 Q6 ROM（不在 `amss20.bin` 镜像内）；`#08`/`#25`/`#27`/`#28` 及 `rx_ctxt +0xaf8`/`rx_ctxt_tail +0x44..50` 的直接读写者与是否因果决定 `rx1`/`rx3` 消费尚待进一步定位（离线追查 `rx_ctxt +0xaf8` / `#08` 周边，或评估受控只读读取 Q6 ROM 关键函数 `0x01c01bfc` / `0x01c01d20`）。

## 13. 线程消息 `#0x41` RX 暂停/恢复与 `rx_ctxt` 状态位（离线）

本节完全基于离线分析（[`tools/wifi-q6-rxpause-xref.py`](../tools/wifi-q6-rxpause-xref.py)、[`tools/wifi-athdiag-states.py`](../tools/wifi-athdiag-states.py)、[`tools/wifi-rxdma-timeline.py`](../tools/wifi-rxdma-timeline.py) 与既有本地样本），零设备接触、零驱动/KC 改动。

### 13.1 `rx_ctxt` 字段映射与双 MAC 交叉核对（已证实）

| `rx_ctxt` 偏移 | 对应日志/位置 | 位/字段含义（已证实 / 不在镜像内） | 主要读写点（`amss20.bin`） |
| --- | --- | --- | --- |
| `+0xaf4` | `[+ae0]` 字 5 | **已证实**：bit0 = RX 暂停/未恢复态；bit2 (`0x4`) = `#0x41` 暂停置位、恢复清零（条件 `memw(pdev+0x74c)==0`）；bit3 (`0x8`) 由 `0x189d7a8..c4` 原子置位 | `0x184fd9c`/`0x184fe4c`（`#0x41`）、`0x1853790`、`0x191a984`、`0x136fc90`、`0x189d7a8` |
| `+0xaf8` | `[+ae0]` 字 6 | **已证实**：bit0 (`0x1`) = `+0xb00` 定时器活跃；bit1 (`0x2`) = `+0xb20` 定时器活跃。**不在镜像内（ROM）**：bit3 (`0x8`) 在 `amss20.bin` 全部 7 个可执行段内**零写点** | `0x191a6a0` 清 0；`0x191aa78`/`0x191aaac`（`#0x3f`）置 bit0/1；`0x1851100`/`0x1850f54`（定时器回调）与 `0x184fdcc`/`0x184fde8`（`#0x41`）清 bit0/1 |
| `+0xafc` | `[+ae0]` 字 7 | **已证实**：bit1 (`0x2`) = `+0xb40` 定时器（回调 `0x017b8dfc`）已初始化；bit0 (`0x1`) = `+0xb40` 已按 1 s（`0xf4240` us）武装（`2 → 3`） | `0x136fd58..0x136fdc0`（位于 `0x136fa90`）：仅当 `r18 == 2` 时武装并置 bit0；`0x136fe5c` 读检查 |
| `+0xb00` / `+0xb20` / `+0xb40` | `[+b00..+b5f]` | **已证实**：3 组 Q6 定时器对象，回调依次为 `0x018510dc`、`0x01850f30`、`0x017b8dfc`（参数均含 `pdev = [rx_ctxt+0xae4]`） | `0x191a9dc`/`0x191a99c` 初始化 `+0xb00`/`+0xb20`；`0x136fd70`/`0x136fdb4` 初始化并武装 `+0xb40`；`0x184fdc0`/`0x184fde0` 取消 `+0xb00`/`+0xb20` |
| `+0xc04` / `+0xc08` | `rx_ctxt_tail +0x44/+0x48` | **已证实**：`#0x41` 暂停分支计数与时间戳（`0x1278d10()`） | `0x184fd80..0x184fd90`（`rx_ctxt_tail @01630e00 == MAC0 rx_ctxt(0x01630240) + 0xbc0`） |
| `+0xc0c` / `+0xc10` | `rx_ctxt_tail +0x4c/+0x50` | **已证实**：`#0x41` 恢复分支计数与时间戳（同时调用 ROM `0x01c01d2c(rx_ctxt+0x3b8)` 轮询 `rx_ring[2]`） | `0x184fe60..0x184fe7c` |

Android `c1_ctxt`/`s_ctxt`（`0x01630000..0x01633000`）与 Boot 75 双 MAC 核对（[`tools/wifi-athdiag-states.py`](../tools/wifi-athdiag-states.py)）：

| MAC | 状态 | `+0xaf4` | `+0xaf8` | `+0xafc` | `+0xc04` (pause) | `+0xc08` (ts) | `+0xc0c` (resume) | `+0xc10` (ts) |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| MAC0 (`0x01630240`) | Boot 75 | `0x0` | **`0x8`** | `0x3` | `0x0` | `0x0` | `0x0` | `0x0` |
| MAC0 (`0x01630240`) | Android `C1` | `0x0` | `0x0` | `0x3` | `0x34` (52) | `0xf80ad` | `0x34` (52) | `0xf80f3` |
| MAC0 (`0x01630240`) | Android `S` | `0x0` | `0x0` | `0x3` | `0x42` (66) | `0x110335` | `0x42` (66) | `0x110999` |
| MAC1 (`0x01631c38`) | Boot 75 | `0x0` | `0x0` | **`0x2`** | `-` | `-` | `-` | `-` |
| MAC1 (`0x01631c38`) | Android `C1` | **`0x4`** | `0x0` | `0x3` | **`0x35` (53)** | `0xf8369` | `0x34` (52) | `0xf80f3` |
| MAC1 (`0x01631c38`) | Android `S` | `0x0` | `0x0` | `0x3` | `0x42` (66) | `0x110335` | `0x42` (66) | `0x110999` |

- **交叉坐实**：Android `C1` 中读取 `c1_ctxt_01`（MAC1）的瞬间恰好处于一次 `#0x41` 暂停周期内（`+0xaf4=0x4`、`+0xc04=53`、`+0xc0c=52`），而在 `S` 中 MAC0 与 MAC1 的 `+0xc04..+0xc10` 精确同为 `0x42 / 0x110335 / 0x42 / 0x110999`，完全证实 `rx_ctxt_tail @01630e00 [+044..+050]` 即 `MAC0 rx_ctxt + 0xc04..+0xc10`。

### 13.2 `#0x41` 投递链、触发源与主机侧核对（已证实）

1. **注册与投递（[`tools/wifi-q6-rxpause-xref.py`](../tools/wifi-q6-rxpause-xref.py)）**：
   - `0x018c599c` 以 `r1:0 = combine(##0x184fd2c, #0x41)` 调用 `0x18c5a58 → 0x18c459c`，将 `0x0184fd2c` 注册至线程消息表 `0x0155f100[0x41]`（与 `#0x3f`、`#0x74`、`#0x97` 同表）。
   - 全镜像 **66 处** `0x127ac5c`（分配缓冲投递）调用中 **`#0x41` 零命中**；**72 处** `0x127a9c0`（内联载荷投递）调用中 **`#0x41` 唯一 RAM 命中为 `0x0190f600`**（位于 `0x0190f52c` `'offloadif_wow_resume_sequence'`，参数 `r1:0 = combine(#0x41, [0x155ed7c])`、`r5:4 = 0`）。
   - 3 层回溯链：`0x0190f52c ← 0x01a0ca38`（`0x01a0c9c0` `'wow unit test,id::%lx,pause: %lx'`，`id==1` 调 `0x0190f52c`，`id==0` 调 ROM `0x01d334ac`）`← 0x018bce74`（`0x018bcdb8` 模块 `6` 分发）。`#0x41` 暂停分支（`r3:2 == 1`）的正常投递点位于 **Q6 ROM**（不在镜像内）。
2. **Android `dmesg` 相关性与主机侧核对**：
   - 统计 `dmesg-post-c1.txt → dmesg-post-s.txt` 新增 369 行关键词计数：`wow = 14`、`pm = 37`、`scan = 6`、`disconnect = 4`、`chan = 4`、`roam = 1`、`offchan = 1`（`suspend`/`resume`/`pause`/`runtime`/`sleep`/`idle` 均为 0）。`wow` 计数 **14** 与 `rx_ctxt + 0xc04`/`+0xc0c` 增量 **`+14`**（`52 → 66`）呈精确 1:1 吻合，证实 `#0x41` 由 Android 运行期总线 PM / WoW 休眠唤醒周期触发。
   - **主机侧核对结论（不适用 / 未发送）**：`PianoWifi`（[`WifiWmi.h`](../drivers/soc/wifi/PianoWifi/WifiWmi.h)、[`WifiHtt.h`](../drivers/soc/wifi/PianoWifi/WifiHtt.h)、[`PianoWifi.cpp`](../drivers/soc/wifi/PianoWifi/PianoWifi.cpp)）在冷启动扫描/连接阶段不发送任何 WoW 休眠/唤醒 WMI 命令，且第 7 节 Android 冷启动抓包同样不含 WoW 命令。因此 Boot 75 上 `+0xc04..+0xc10` 全 0 属预期状态；此外 `#0x41` 恢复分支调用的 `0x01c01d2c(rx_ctxt+0x3b8)` **仅针对 `rx_ring[2]`**，没有任何静态证据表明 `#0x41` 缺失与 `rx1`/`rx3` 停滞存在因果关系。

### 13.3 历史日志 Boot 63–75 `rx_ctxt` 状态位对照（已证实）

[`tools/wifi-rxdma-timeline.py`](../tools/wifi-rxdma-timeline.py) 对全部 16 份含 `crash: q6 rx_ctxt @` 的历史 macOS 日志统计结果：

| 分组 | 日志 | MAC0 `+af4` | MAC0 `+af8` | MAC0 `+afc` | MAC1 `+af4` | MAC1 `+af8` | MAC1 `+afc` |
| --- | --- | --- | --- | --- | --- | --- | --- |
| **`line#845`（12/12）** | `boot63/64/65/66/67/68/71b-r1/72/73b/74a/74b-r1/75` | `0` | **`8` (bit3)** | `3` | `0` | `0` | **`2`** |
| **`line#456` 扫前（3/3）** | `boot69/70/71-retry1` | `1` | `0` | `0` | `0` | `0` | `0` |
| **`line#456` 4 帧（1/1）** | `boot73` | `1` | `0` | `2` | `1` | `0` | `2` |
| **Android 健康态** | `C1` / `S` | `0` / `0` | `0` / `0` | `3` / `3` | `4` / `0` | `0` / `0` | **`3` / `3`** |

- **`+0xaf8` bit3 (`0x8`)**：在全部 16 份 macOS 日志中与 `line#845` 呈 **100% 相关性（12/12 `line#845` 出现于 MAC0，4/4 `line#456` 与 Android `C1`/`S` 均为 0）**。因 RAM 镜像内无任何 `+0xaf8` bit3 写点，且 `line#845` 12 帧回溯中崩溃函数持 `R25 = rx_ctxt + 0xaf4`（`[R25 + 4]` 即 `+0xaf8`），其置位/清零逻辑确定位于 **Q6 ROM**。
- **MAC1 `+0xafc = 2` vs `3`**：`0x136fa90` 在 `0x136fd58..0x136fdc0` 初始化 `+0xb40` 定时器（`0x017b8dfc`）并置 bit1（`+0xafc=2`），仅在 `r18 == 2` 时武装 1 s 周期定时器并置 bit0（`+0xafc=3`，RAM 中传递 `r1=#0x2` 的入口为 `seg7` 开头 ROM 补丁桩 `0x1362004`）。Boot 63–75 中 MAC1 均未进入 `r18==2` 武装路径（macOS 仅在 2.4 GHz MAC0 上扫描），而 Android 双 MAC 均已武装。

### 13.4 HRAM 稳定簇（`#08`/`#25`/`#27`/`#28`）引用结果（已证实）

- `#27`（`0x0147f000`）：唯一字面量命中在 `0x0185787c`（`athdiag` `HRAM` 区段表注册，非运行期状态写点）。
- `#08`（`0x0147fdc0..0x0147fef4`）、`#25`（`0x0147f504..0x0147f50c`）、`#28`（`0x0147f58c`）：在 `amss20.bin` 全部 7 个可执行段中均为 **`no literal xref`**，说明直接读写这些地址的逻辑位于 Q6 ROM 或经未暴露的 ROM 指针表间接访问。

### 13.5 事实 vs 推断 vs 不在镜像内（ROM）

- **已证实事实**：(1) `#0x41`（`0x0184fd2c`）是 WoW/PM RX 暂停/恢复处理函数，更新 `+0xc04..+0xc10` 并在恢复分支仅对 `rx_ring[2]` 调用 `0x01c01d2c`；Android `C1→S` 的 `+14` 增量与 `dmesg` `wow=14` 精确对应，macOS 不发 WoW 命令故全 0 属预期；(2) 全 12 次 `line#845` 均在 MAC0 独现 `+0xaf8 = 0x8`（bit3）且 MAC1 `+0xafc = 2`（`+0xb40` 1 s 定时器未武装），4 次 `line#456` 与 Android 均无 `+0xaf8` bit3；(3) RAM 镜像内无 `+0xaf8` bit3 写点，亦无 HRAM `#08`/`#25`/`#28` 字面量引用。
- **不在镜像内（Q6 ROM）**：`line#845` 断言函数 `0x01c01bfc`、`rx_ring` 轮询/消费函数 `0x01c01d20`/`0x01c01d2c`、`#0x41` 暂停投递点、`+0xaf8` bit3 读写逻辑以及 `rx1`/`rx3` 消费者触发条件全部位于 Q6 ROM；**纯离线 RAM 镜像逆向已基本触顶**。
- **推断**：`#0x41` 缺失大概率不是 `line#845` 根因；要直接看清 `rx1`/`rx3` 消费条件与 `+0xaf8` bit3 含义，需要决定是否经已实机验证的 `op_type=1, mem_type=0x25` 受控只读采集关键 Q6 ROM 函数片段（`0x01c01bfc`、`0x01c01d20`、`0x01cb38a0`/`0x01cb3d24`），该操作存在中风险，需用户另行授权。（注：上述 Q6 ROM 只读采集与离线分析已获授权并完成，详见第 14 节。）

## 14. Q6 ROM 受控只读采集与 `line#845` / `rx1`/`rx3` 消费逻辑（device-verified + 离线）

### 14.1 采样方法、读取清单与回溯一致性验证（已证实）

在已 root Android（Wi-Fi 保持连接、零重启、零刷写、零 HWIO、零写操作）上，通过第 12 节已验证的 `athdiag` 扩展读路径 `POS = (1 << 60) | (0x25 << 52) | addr` 执行了 **19 次**只读采集（含探针双读与终检，总计约 47 KiB；原始 `.bin`、`manifest.json`、`dmesg` 与 `SHA256SUMS` 仅存于私有目录 `../muyu-private-dump/android-q6rom-20261213/` 权限 `700`，反汇编仅输出至本地临时目录，绝不入库）。全程零 WLAN SSR / `cnss` / `athdiag` 告警，Wi-Fi 未断开，测后已删除 `/data/local/tmp/athdiag` 并复核 `sys.boot_completed=1`、`ro.boot.slot_suffix=_a`、`macos_esp` SHA-256 仍为 Boot 58C `fd879a62...`。

| 窗口 | Q6 ROM 地址 | 长度 | SHA-256 前缀 | 覆盖目标 |
| --- | --- | --- | --- | --- |
| `probe_hi` / `dup` / `end` | `0x01c01d00` | `0x0040` | `40e9ebcc1ebd` | 首尾 3 次读完全一致（ROM 不可变性） |
| `w_c00c00` | `0x01c00c00` | `0x1800` | `0c683b37a893` | `0x01c017cc`、`0x01c01bfc`、`0x01c01c0c`、`0x01c01d20`/`d2c` |
| `w_cbb000` | `0x01cbb000` | `0x1800` | `14695e9e4a62` | 回溯 LR `0x01cbbc24`、`0x01cbbedc`、`0x01cbbfc4` |
| `w_cb2800` | `0x01cb2800` | `0x1800` | `ffc4e65516a4` | HRAM `#15` 回调 `0x01cb2f00`、`0x01cb38a0`、`0x01cb3d24` |
| `w_c94400` / `w_c4c000` / `w_c46a00` | `0x01c94400`/`c4c000`/`c46a00` | `0x800`/`0x400`/`0x200` | `723af94f` / `267cd770` / `d10a3e78` | `0x01c94858`/`88c`、`0x01c4c0d0`、`0x01c46ac8` |
| `w_d1a000` / `w_d33000` / `w_f2c000` | `0x01d1a000`/`d33000`/`f2c000` | `0x1000`/`0x1000`/`0x800` | `989bcfeb` / `ede92cbf` / `9f55e544` | `0x01d1a560`/`abfc`、`0x01d334ac`、`0x01f2c348`/`444` |
| `probe_lo` / `dup` + 下层 3 窗 | `0x01276e00` + `121d800`/`1279c00`/`1293600` | `0x40` + `0x800`/`0x1000`/`0x400` | `9dd46862` + `20f2e218`/`2d45f1a2`/`18fdfd65` | 下层回溯 LR `0x0121dc58`、`0x01279dd4`/`e48`/`a108`/`a694`、`0x01293864` |
| `w_e54800` / `w_e46800`（第 2 轮） | `0x01e54800` / `0x01e46800` | `0x1800` / `0x0400` | `f184cbf9fa7a` / `85ebdabd4cd6` | HAL SRNG 核心 `0x01e54e6c..0x01e55d7c`、`0x01e4689c` |

- **回溯一致性验证（[`tools/wifi-q6rom-disasm.py`](../tools/wifi-q6rom-disasm.py) `--check`）**：Boot 75 全部 **11/11** 条 ROM 回溯 LR（上层 5 条 + 下层 6 条）紧邻其前的 Hexagon 指令包均含 `call`/`callr`（如 `0x01c01bfc` 前为 `0x01c01bf8: call 0x1c93f5c`、`0x01cbbc24` 前为 `0x01cbbc20: call 0x1cbbc58`），证实全部窗口为真实可执行 Q6 ROM 代码。

### 14.2 六项核心离线分析结论

1. **`line#845`（`#0x34d`）精确断言条件与 Boot 75 实测吻合（已证实）**：
   - `0x01c017cc` 是 **`rx_ring[1]`（`rx_ctxt + 0x340`）的本地缓冲回补函数**（RAM 调用点 `0x17b4f64`/`0x17b92b0`/`0x17b930c`/`0x18b6e50`/`0x18b6ea0` 与 ROM `0x1c4c0d0` 均传入 `rx_ring[1]`）。
   - 推环关键指令（`0x01c01a3c..0x01c01a68`）：
     ```text
     1c01a3c: call 0x1e553ac(r17->hw)         # -> [0x141d048]=0x1e553b8 hal_srng_access_start
     1c01a48: call 0x1e55d70(r21)             # -> [0x141d09c]=0x1e55d7c entry_bytes (= entry_size<<2)
     1c01a50: call 0x1e55408(r21, r19, r0)    # -> [0x141d04c]=0x1e55414 hal_srng_src_push
     1c01a5c: if (p0.new) r0 = #0x34d         # #0x34d == 845
     1c01a60: p0 = cmp.eq(r0,#0x0); if (p0.new) jump 0x1c01bf8  # -> call 0x1c93f5c ASSERT line#845
     1c01a64: call 0x1e55564(r17->hw)         # -> [0x141d058]=0x1e55570 hal_srng_access_end
     ```
   - 在 `0x01e553b8`（`hal_srng_access_start`）中：检查 `+0x30==1` 与 `+0x38==1`，从 `tp_addr`（`[srng+0x20]`，即 `0x0147f318`）读 `*tp_addr` 存入 `cached_tp`（`+0x40`），置 **`+0x38 = 0`**（访问中锁标志），并将 `reap_hp`（`+0x3c`）设为 `hp`（`+0x3e`）。
   - 在 `0x01e55414` → `[0x0141d018] = 0x01e54f7c` 中：以 `hp (+0x3e)` 与 `cached_tp (+0x40)` 计算可用字数 `free = cached_tp - hp + ring_size(+0x90) - entry_size(+0x10)`，同时按 **`max_used = ring_size - free`** 更新高水位寄存器 **`+0x94`**（`0x01e55010..0x01e55020`）。
   - **代入 Boot 75 实测值**：`rx1.m0` 的 `ring_size = 0x40`、`entry_size = 2`、`hp = 0x3e`、`*0x0147f318 = 0` → `cached_tp = 0` → `free = 0 - 0x3e + 0x40 - 2 = 0`、`max_used = 0x40`（`+0x94` 刷新为 `0x40`），`0x01e55414` 返回 `0` 触发 `line#845`；因提前跳往断言未执行 `0x01e55570`（`memw(srng+#0x38) = 1`），导致崩溃瞬间 `rx1.m0` 必然呈现 `+0x38 = 0`、`+0x3c = 0x003e003e`、`+0x40 = 0`、`+0x94 = 0x40`（全部 12 次 `line#845` 实测完全吻合）。
2. **`0x01c01d20` 与 `0x01c01d2c` 语义（已证实）**：
   - `0x01c01d20` 尾跳 `0x01c01c0c(pdev, r1=1, r2=2)`，受 `memuh(0x151e93e)`/`memuh(0x1546f98)` 位 `r2` 门控，仅调用 `0x14ca1f0` 输出 `hp`/`tp` 遥测日志。
   - `0x01c01d2c` 在 `0x01c01d6c` 显式检查 `memb(rx_ring+#0x3b) == 2`（非 `idx=2` 直接返回），当 `rx_ring[2]` 空闲率 `> 0x18` 时经 `[0x0155e19c]` 从主机 `refill[2]` 发起 DMA 搬运并置 `memh(+0x6c) = 1`，与 `rx1`/`rx3` 无关。
3. **`rx_ctxt +0xaf8` bit3（`0x8`）语义与 `line#845` 关系（已证实）**：
   - `rx_ctxt + 0xaf8` bits `[6:3]`（`extractu(val, #0x4, #0x3)`）是 `0x01c017cc` 的**待回补队列（`rx_ctxt + 0x8/+0xc`）缓冲计数**：`0x01c01804..0x01c01854` 将本次入队数 `r3 = memuh(r1+#0x8)` 以 `addasl(r2, r3, #0x3)` 累加进 bits `[6:3]`（入队 1 个即置 `0x8`），循环正常完成后由 `0x01c01b78..0x01c01b94` 以 `&= #-0x79`（`~0x78`）清零。
   - **结论**：12/12 `line#845` 崩溃中 MAC0 `+0xaf8 = 0x8` 是 `0x01c017cc` 入队 1 缓冲后在环满处中断、未能走到 `0x01c01b94` 清零的**直接副产物**，而非断言诱因。
4. **`rx1`/`rx3` 消费逻辑与真正矛盾所在（已证实 + 推断）**：
   - **已证实**：`rx_ring[1]`（`0x01484aa8`，HWIO `0xe0942168`）与 `rx_ring[3]`（`0x01484bb0`，HWIO `0xe09424b0`）均为 Q6 生产、**RXDMA 硬件消费并写回 `tp_addr`（`0x0147f318`/`0x0147f31c`）**的源环；`rx_ring[1]` 初始化装填 12 槽（`hp=0x18`）后，扫描期 `dst_ring[0]` 收到 21–27 帧并触发 `0x01c017cc` 反复回补至 `hp=0x3e`（20 次推入即追尾 `tp=0` 断言）。
   - **推断（待下一轮定向核查 -> 已于第 15 节更正并定位）**：既然三环（`rx0`/`rx1`/`rx3`）的 `rx_ring.hw` 静态配置在 Boot 75 与 Android 间逐字一致，且 `rx0` 已成功将 `tp=0x2a`/`0x30` 写回同一 64 B Q6 HRAM 缓存行内的 `0x0147f30c`，而 `0x0147f318`（`rx1`）与 `0x0147f31c`（`rx3`）恒为 `0`，问题已精确收窄至两个互斥可能：(a) **RXDMA 硬件未启用/未写回 `rx1`/`rx3` 的 `TP`（或硬件根本未消费 `rx1`、`0x01c017cc` 回收的缓冲实由其他环交付并归还到了 `rx1`）**；(b) **主机侧某条尚未对齐的 WMI/HTT/DP 配置影响了 RXDMA 对 `rx1`/`rx3` 的消费或 `TP` 写回**。*（注：第 15 节离线池归属分析已证实 `dst_ring[0]` 条目直接引用 `rx3` 池且强推断 `rx1` 亦被硬件消费，问题已收窄为“硬件已消费但未写回 `tp`”，详见第 15 节。）*
5. **HRAM `#15` 回调 `0x01cb2f00`/`0x01cb38a0`/`0x01cb3d24` 用途（已证实 + 推断）**：
   - 三者共用全局 `[0x01566cb8]`（由 `amss20.bin` `0x0181e5dc` 分配）与每 MAC 表 `0x015679a0`，构造标识 `0x02160014`、上限 `0xb4` 字的数据块并按 MAC 推进；**强推断**为固件周期统计/遥测上报队列，与 `rx1`/`rx3` RXDMA 回补无直接调用关系。
6. **`0x01f2c444` 跳转链与 `tp_addr` 硬件编程（已证实）**：
   - `0x01f2c444 → [0x0141d0a4]=0x01f2c450 → [0x0141d0a0]=0x014c602c`（RAM `seg11`）先调用 `0x01f2c348`（`hal_srng_setup_hw`：写 `R0` 基址 `+0x00/+0x04`、项尺寸 `+0x08`、`RING_MISC` `+0x10`，并经 `0x01e4689c → [0x0142323c]=0x01d1abfc` 查 `0x01561820` 区段表将 32 位 `tp_addr` 转为硬件地址写入 `R0 +0x1c/+0x20`），随后执行 `memw(r2+#0x10) = setbit(#0xf)` 置位 `RING_MISC` bit15。

### 14.3 下一轮候选方向（暂不实现，待决策）

- **候选 A（纯离线优先 -> 已完成，见第 15 节）**：基于已证实的 `rx1`/`rx3` 为 RXDMA 硬件消费源环且 `rx_ring.hw` 与原厂完全一致，离线核查 `qca_cld3_kiwi_v2.ko` / `amss20.bin` 中决定 RXDMA 硬件消费 `rx1`（`0xe0942168`）与 `rx3`（`0xe09424b0`）以及将 `tp` 写回 `0x0147f318`/`0x0147f31c` 的硬件配置源（例如 `HTT 0x0c` 路由位、WMI PDEV/VDEV 扫描/RX 模式参数，或 `0x0147f508`/`0x0147f58c`/`0x0147fdc0` 对应的 ROM/寄存器配置）。
- **候选 B（单次诊断实机，默认关闭开关候选，暂不实现）**：若需实机区分“RXDMA 未消费 `rx1`”还是“已消费但未写回 `0x0147f318`”，可在单次 macOS 实机中于扫描后/断言时只读回读 `rx1`/`rx3` 的 `R0 +0x10/+0x1c/+0x20`（`BAR0 0x942178/84/88`、`0x9424c0/cc/d0`）及 `rx1` 槽位缓冲是否已被 RXDMA 写入有效内容。*（注：第 15 节已从既有 Boot 66–75 日志找齐 `R0` 寄存器并确认 `rx3` 已被消费；更新后的实机候选见第 15.6 节。）*

## 15. RXDMA 已消费 `rx1`/`rx3` 但未写回 `TP`（离线）

本节完全基于纯离线分析（[`tools/wifi-rxdma-hwcfg.py`](../tools/wifi-rxdma-hwcfg.py) 对 Boot 66–75 `*-wifi.log`、`amss20.bin` 7 个可执行段、第 14 节已采 Q6 ROM 反汇编、`android-athdiag-scan-20261213` 样本及 `PianoWifi` 源码的核查），零设备接触、零驱动/KC 改动。

### 15.1 历史日志 RXDMA 寄存器快照与 `R2 TP` 不可作证据（已证实）

[`tools/wifi-rxdma-hwcfg.py`](../tools/wifi-rxdma-hwcfg.py) 解析 Boot 66–75 全部 13 份含 `level 6: rxdma` 的 `*-wifi.log`（注意：Boot 66 旧日志无 `st=` 字段，Boot 69–71 的 `src r2` 标签映射有误，表中仅采用语义明确的 `hw`/`ctl`/`snap`/`pf` 行）：

| 日志阶段 | `ctl 401c` | `ctl 553c / 5540` | `rx1` (`hp/tp/st/misc`) | `rx0` (`hp/tp` / `q6 rx0_tp`) | `rx3` (`hp/tp/st`) | `dst0 hp` |
| --- | --- | --- | --- | --- | --- | --- |
| Boot 69/70/71-r1（MAC1 建环前） | `0x0000` | `09249249 / 01249249` | `18 / 00 / 003e0000 / 80c0` | `-` | `-` | `0x00` |
| Boot 73（`line#456`, 4 帧） | `0x0800` | `09249249 / 01249249` | `20 / 00 / 00360008 / 80c0` | `18 / -` / **`0x08`** | `20 / 00 / -` | `0x20` |
| Boot 74b-r1 扫前 (`before-scan`) | `0x0800` | `09249249 / 01249249` | `18 / 00 / 003e0000 / 80c0` | `10 / 00` / `-` | `18 / 00 / 003e0000` | `0x00` |
| Boot 74b-r1 崩溃 (`line#845`) | `0x0800` | `09249249 / 01249249` | `3e / 00 / 003e0000 / 8040` | `00 / 00` / **`0x30`** | `3e / 00 / 003e0000` | `0xc0` |
| Boot 75 崩溃 (`line#845`) | `0x0800` | `09249249 / 01249249` | `3e / 00 / 003c0002 / 8040` | `3a / 00` / **`0x2a`** | `3e / 00 / 003c0002` | `0xa8` |

- **全启动恒定控制寄存器**：所有 13 份日志均满足 `4000=0x800`、`4058=0x240`、`5500=0x350`、`5534=0x80`、`5538=0x2`、`553c=0x09249249`、`5540=0x01249249`；`401c` 在 MAC1 `rx2` 建环前为 `0`，建环后恒为 `0x800`。
- **`R2 TP = 0` 不能作为“硬件未消费”的证据（已证实）**：主机通过 BAR0 读取的全部源环 `R2 TP`（含 `rx0`、`rx1`、`rx3`、`rx4`）在所有日志中恒为 `0`，即使 `rx0` 已将 `tp = 0x08`/`0x2a`/`0x30` 正常写回 Q6 HRAM `0x0147f30c`。
- **`RING_MISC` bit7（`0x80c0 → 0x8040`）非 `rx1` 独有（已证实）**：`seg11` `0x014c609c..0x014c6120` 在清 bit6（`SRNG_ENABLE`）后轮询 `R0 + 0x10` bit7（硬件空闲/状态位），使能时由 `0x01f2c3c0` 置 bit6、`0x014c603c` 置 bit15。扫描收包后 `rx0`、`rx1`、`rx3` 同步由 `0x80c0` 变为 `0x8040`（`rx0` 同行为，非区分因素）。Boot 75 `rx1`/`rx3` 的 `st=0x003c0002`（Boot 73 `0x00360008`、Boot 74b-r1 `0x003e0000`）满足高 16 位 + 低 16 位 = `0x3e`，推测反映硬件内部预取/在途计数，仅凭静态反汇编未证实其精确位定义。

### 15.2 池归属与 `dst_ring[0]` 证据（已证实 / 强推断 / 缺数据）

对照 Boot 75 `q6dump hram`、Boot 74b-r1/Boot 75 崩溃日志 `dst_ring[0].ring @014a9ec0` 及 Android `C1`/`S` HRAM：

| 环 | 环体基址 | 池地址范围（Boot 75 == Android `C1` == `S`） | 唯一个数 / 步长 | Boot 75 非零槽与复用 |
| --- | --- | --- | --- | --- |
| `rx0.m0` | `0x01482910` | `0x014a2340..0x014a3f40` | 8 / `0x400` | `32/32`（顺序回绕复用） |
| `rx1.m0` | `0x01484aa8` | `0x01495530..0x01497e70` | 12 / `0x3c0` | **`31/32`（12 初填 + 19 次乱序回补，含重复复用）** |
| `rx3.m0` | `0x01484bb0` | `0x014a9880..0x014a9e00` | 12 / `0x80` | **`31/32`（12 初填 + 19 次回补复用）** |
| `rx1.m1` / `rx3.m1` | `0x01484cc0` / `0x01484dc8` | `0x01498270..9abb0` / `0x014aa300..aa880` | 各 12 / `0x3c0`、`0x80` | `12/32`（未扫描，仅初填） |

- **已证实（直接证据：`rx3.m0` 已被 RXDMA 硬件消费）**：Boot 74b-r1 与 Boot 75 日志均转储了 `dst_ring[0].ring @014a9ec0 [+000..+0e0]` 共 8 条 8 字目的条目，其 `W0`（`0x014a9880..0x014a9c00`）**8/8 全部落在 `rx3.m0` 缓冲池内**，且 `rx3.m0` 在 Boot 75 中已完成 19 次归还回补（对应 `dst0 hp=0xa8` = 21 帧）。由此直接证实 RXDMA 硬件确实从 `rx3.m0` 取出缓冲并交付至 `dst_ring[0]`。
- **强推断（`rx1.m0` 同样已被硬件消费）**：`rx1.m0` 全池仅有 12 个缓冲，而在 Boot 75 中 `0x01c017cc` 实际向其推入了 31 个槽（槽 `0..11` 为顺序初填，槽 `12..30` 为 **19 次乱序回补**，如 `#0..#4, #7..#10, #5, #6, #11, #0, #4, #7..#10, #1`，其中 `#0/#4/#7..#10` 均被回收复用了两次）。这些缓冲须经硬件消费并经 `dst_ring[0]` 路径交付 Q6 后方能回收重投；推测 `rx3` 的 128 B 缓冲为链/元数据描述符并间接引用 `rx1` 的 `0x3c0` 步长（`buf_size=0x350`）数据缓冲。
- **缺数据**：`rx3` 缓冲体本体位于 HCRAM（`0x014a9880..0x014a9e80`），Boot 75 与 Android 采样均未读取该区间，待后续按需确认。
- **核心问题转移**：问题不再是“RXDMA 为何不消费 `rx1`/`rx3`”，而是 **“RXDMA 硬件已持续消费 `rx1`/`rx3` 至少 20+ 次，却为何从未将 `tp` 写回 `0x0147f318`/`0x0147f31c`（而同一 64 B HRAM 缓存行内的 `rx0_tp 0x0147f30c` 与 `dst0_hp 0x0147f320` 均正常写回）”**。

### 15.3 `wal_rx_ring_setup` 控制寄存器逆向：排除环映射错误（已证实）

对 `seg16` `0x0189c008..0x0189c4c0` 完整反汇编及 [`tools/wifi-rxdma-hwcfg.py`](../tools/wifi-rxdma-hwcfg.py) 仿真确认：

- `0x018d6cc8(r0=mask, r1=nbits, r2=val)` 按 3 bit 步长将 `val` 填入 `mask` 置位槽。
- **`idx == 1`（`0x0189c0b8..0x0189c1d0`）**：仅依据 `mac = memb(r24)`（`0`/`1`）无条件写入：
  - `0xe0944058`：MAC0 置 bit6（`0x40`），MAC1 置 bit9（`0x200`）→ 合成 `0x240`；
  - `0xe094553c`（`memw(r26+#0x8)`，`r26=0xe0945534`）= `sim(0x3ff, 0x1e, 1) = 0x09249249`、`0xe0945540`（`memw(r26+#0xc)`）= `sim(0x1ff, 0x1b, 1) = 0x01249249`（与全部 Boot 66–75 日志逐位一致；MAC1 对应 `0xe094673c=0x24924924`、`0xe0946740=0x04924924`，Android HWIO 未实读）；
  - `0xe0945500`（MAC0）/ `0xe0946700`（MAC1）低 16 位写入 `buf_size = 0x350`（`0x0189c4ac..b8`）。
- **`idx == 3`（`0x0189c380`）**：向 `0xe0945534`（MAC0）/ `0xe0946734`（MAC1）低 16 位写入 `buf_size = 0x80`。
- **`idx == 2/5`（`0x0189c200..0x0189c37c`）**：向 `0xe0944060/64/68/6c` 写映射，向 `0xe0944000`（MAC0）/ `0xe094401c`（MAC1）写 `buf_size = 0x800`——直接解释了 Boot 69–71（MAC1 `rx2` 未建环）中 `401c=0`、建环后恒为 `0x800` 的现象。
- **`0xe0945538`/`0xe0946738`**：由 ROM `0x01e54b14..3c` 与 `0x01e54c0c..30`（`rom_01e54800.asm`）写入 bit1（`0x2`）。
- **结论（已证实）**：上述控制寄存器仅依赖固定 `idx`/`mac`/`buf_size`，Android SRAM 输入与 Boot 75 逐字一致，**正式排除 RXDMA 环映射寄存器配置错误**。

### 15.4 `TP` 写回路径：`[0x0141d000]`、`+0x1c`、`0x01c9488c` 与 `R0` 字段（已证实）

1. **`[0x0141d000] = 0x01e54c98`（`hal_srng_setup_intr_config`，位于 `rom_01e54800.asm`）**：
   - `hal_srng_setup_hw`（`0x01f2c348`）写完 `R0 +0x1c/+0x20`（`tp_addr`）后，在 `0x01f2c3f8` 以 `(r0=srng, r1=1)` 调用 `0x01e54c98`。其 SRC 分支（`0x01e54cbc..0x01e54cf0`）：
     ```text
     1e54cc0: r3 = memub(r16+#0x10); r2 = memh(r16+#0x16)   # srng+0x70 (tmr_mode), +0x76 (batch_thr)
     1e54ccc: r4 = memuh(r16+#0x14); if (!p0) r2 = memuh(r16+#0x12)  # srng+0x74 (low_thr), +0x72 (tmr)
     1e54cd4: if (!p0) r2 = aslh(r2); else r2 = #0x0        # (srng+0x72) << 16 = 0x00040000
     1e54cdc: r2 = insert(r3,#0x1,#0xf); r2 = insert(r4,#0xf,#0x0)
     1e54ce4: memw(r19+#0x30) = r2.new                      # R0+0x30 (cint[0]) = 0x00040000
     1e54cec: r2 = memuh(r16+#0x16); memw(r19+#0x34) = r2   # R0+0x34 (cint[1]) = 4 (rx0) / 8 (rx1/rx3)
     ```
   - 随后 `0x01f2c404` 将 `R0 +0x3c` 清零；`0x01e54d1c..4c` 仅在 `srng+0x78`（MSI 地址）非零时写 `R0 +0x48/+0x4c/+0x50`（`rx0`/`rx1`/`rx3` 均为 0）。
2. **`+0x1c` 标志、`0x01c9488c` 与 `tp_addr` 翻译路径完全一致**：
   - `0x01c9488c`（`rom_01c94400.asm`）从 `[0x0156603c]+0x4` 池经 `0x01e43ff0` 分配 4 字节清零槽返回 32 位 HRAM VA；`0x01c94858` 初始化 `+0x30=1/+0x38=1/+0x3e=0/+0x40=0`，`0x01c9486c` 初始化 `+0x68=R0/+0x88|=0xc0`。
   - `rx0`/`rx1`/`rx3`（双 MAC）均走同一分支：`+0x1c = 0x8`（bit2=0 → `hal_srng_setup_hw` 统一调 `0x01e4689c → 0x01d1abfc` 翻译为 `R0 +0x1c = 0x0147f30c/318/31c`、`R0 +0x20 = 0x00000010`），且 `+0x14/+0x18/+0x1c/+0x20/+0x24/+0x28/+0x70/+0x74/+0x88` 在 Boot 75 与 Android `C1`/`S` 间 **100% 逐位一致**（`rx2` 为 `+0x1c=0x9`、`rx4` 为 `+0x1c=0x5`）。
3. **`rx0` vs `rx1`/`rx3` 唯一可见的 `R0` 差异**：
   - 日志中 `rx0` 与 `rx1`/`rx3` 唯一数值差异为 `R0 +0x34`（`batch_thr`：`rx0=4`，`rx1`/`rx3=8`，对应 `+0x76`：`idx0` 显式覆写 4、32 项环为 `32>>2=8`）及 `pf_tmr`（`rx0`/`rx1=1`，`rx3=3`）。由于 Android `C1`/`S` 的 `srng+0x70/+0x74/+0x76` 与 Boot 75 完全一致且仍正常推进 `rx1`/`rx3`，单凭 `batch_thr=8` 无法解释为何 Android 可写回 `tp` 而 macOS 不行。

### 15.5 主机侧排除（已证实）

- 核查 [`drivers/soc/wifi/PianoWifi/`](../drivers/soc/wifi/PianoWifi/) 全部源码：对 BAR0 `0x00940000..0x00947fff` **零写入**（仅 `PianoWifi.cpp` L3871–3965 的诊断 `chipRead`）。
- 核查 [`WifiWlfw.h`](../drivers/soc/wifi/PianoWifi/WifiWlfw.h) `kShadowRingsPlanned`（L145–166，36 项）及 `shadowList()`：仅覆盖 REO（12）、TCL（5）、WBM（10）与 CE（9），**不包含任何 RXDMA `R2`（`0x00943000..0x009430ff`）**。

### 15.6 事实 / 推断 / 缺数据边界与下一步候选（暂不执行，待授权）

- **已证实**：(1) Boot 74b-r1/75 `dst_ring[0].ring` 前 8 项 `W0` 全部来自 `rx3.m0` 池（硬件已消费 `rx3`）；(2) `R2 TP=0` 与 `RING_MISC` bit7 在 `rx0`/`rx1`/`rx3` 同现，均非 `rx1` 独有异常；(3) `wal_rx_ring_setup` 环映射、`[0x0141d000]=0x01e54c98`、`0x01c9488c`、`+0x1c=8` 与主机 BAR0/shadow 均已核实排除。
- **强推断**：`rx1.m0` 同样被 RXDMA 硬件消费（12 缓冲池发生 19 次乱序回收重投）；故障严格收敛为 **RXDMA 消费 `rx1`/`rx3` 后未触发/未完成向 `0x0147f318`/`0x0147f31c` 的 `TP` 写回**。
- **缺数据**：Android 实机 `rx0`/`rx1`/`rx3` 的 `R0 +0x00..+0x50` 及周边 RXDMA 硬件寄存器真实运行值（尚未实读 HWIO），以及 `rx3` 缓冲体本体（HCRAM `0x014a9880`，`0x600` B）。
- **下一步候选（均需另行授权，本轮未执行）**：
  - **候选 C（最高信息增益，Android 只读 HWIO + HCRAM，零重启 -> 已获授权并完成，详见第 16 节）**：在已 root Android 上经 `athdiag` `idx=0x0c`（HWIO）受控只读采集 `rx0`/`rx1`/`rx3` 的 `R0 +0x00..+0x50`（`0xe0942258`/`2168`/`24b0`）与 RXDMA 控制寄存器（约 16 个配置寄存器，避开潜在读清寄存器），与 Boot 75 日志逐字对照，直接看出 Android 与 macOS 在 RXDMA 硬件寄存器层（如 `cint`/`pf_tmr`/`tmr_thr`/`R0` 或 `0xe09440xx`/`55xx`）究竟差在哪一位；可选同步读取 HCRAM `0x014a9880`（`0x600` B）核验 `rx3` 描述符与 `rx1` 缓冲引用关系。
  - **候选 B（单次 macOS 诊断启动）**：仅在候选 C 缩小目标位或需对照 macOS 侧实时状态时再评估（更新后的候选见第 16.5 节）。

## 16. Android RXDMA HWIO/HCRAM 受控只读对照（device-verified，2026-12-13）

### 16.1 采集方法、清单与安全记录（已证实）

在已 root 原厂 Android（Wi-Fi 保持连接、零重启、零刷写、零写入、零配置改动）上，通过 `athdiag` 扩展读路径完成 **29 次只读读取（总计 15,584 B）**：阶段 S（6 次，`mem_type=0x25` 读取 `tp_area`、`rx0`/`rx1`/`rx3` 环体、`rx_ring.hw`、HCRAM `0x014a9880..0x014aad40` 与 `rx1` 前 2 个缓冲头）、阶段 H（16 次，`mem_type=0x0c` 读取 `h_probe=0xe094553c`、`h_ctl5500`、10 个环 `R0` 窗口、`h_r2`、`h_ctl4000`/`4040`/`6700`）、阶段 B（向默认网关 `ping -c 5` 5/5 收到后 7 次复采含 `h_probe_end`）。原始 `.bin`、`manifest.json`、`dmesg` 与 `SHA256SUMS` 仅存于仓外私密目录 `../muyu-private-dump/android-rxdma-hwio-20261213/`（权限 `700`），离线比对工具为 [`tools/wifi-rxdma-hwio-compare.py`](../tools/wifi-rxdma-hwio-compare.py)。

- **安全与收尾验证**：全部 29 次读取 `rc=0`、长度与 SHA-256 全匹配，`h_probe == h_probe_end == 0x09249249`，全程 **0 硬告警 / 0 软告警 / 0 SSR**，Wi-Fi 未断开；测后已删除 `/data/local/tmp/athdiag` 并复核 `sys.boot_completed=1`、`ro.boot.slot_suffix=_a`、`macos_esp` SHA-256 仍为 `fd879a62...`。
- **活跃推进验证（A → B）**：`0x0147f30c`（`rx0.m0` `0x1c→0x26`）、`0x0147f318`（`rx1.m0` `0x3a→0x30`）、`0x0147f31c`（`rx3.m0` `0x12→0x08`）、`0x0147f320`（`dst0.m0` `0x48→0x20`）与 `0x0147f338`（`rx2.m0` `0xbb4→0xbbe`）在两次快照间全部真实推进。

### 16.2 `R0` 窗口逐字对照（`rx0`/`rx1`/`rx3`/`dst0`，Android vs Boot 74b-r1/75，已证实）

| 环 | 平台 | `+00/+04 base` | `+08 id` | `+0c st` | `+10 misc` | `+1c/+20 tp_addr` | `+30/+34 cint` | `+38 cint_st` | `+3c empty` | `+40 pf_tmr` | `+44/+48` |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `rx0.m0` | Android A/B | `01482910/00004010` | `2` | `003e0000` | **`000080c0`** | `0147f30c/00000010` | `00040000/00000004` | `00040000` | `0` | `1` | `0 / 0` |
| `rx0.m0` | Boot 75 | `01482910/00004010` | `2` | `003e0000` | **`00008040`** | `0147f30c/00000010` | `00040000/00000004` | `00040000` | `0` | `1` | `0 / 0` |
| `rx1.m0` | Android A/B | `01484aa8/00004010` | `2` | `003e0000` | **`000080c0`** | `0147f318/00000010` | `00040000/00000008` | `00040000` | `0` | `1` | `0 / 0` |
| `rx1.m0` | Boot 75 / 74b-r1 | `01484aa8/00004010` | `2` | `003c0002` / `003e0000` | **`00008040`** | `0147f318/00000010` | `00040000/00000008` | `00040000` | `0` | `1` | `0 / 0` |
| `rx3.m0` | Android A/B | `01484bb0/00004010` | `2` | `003e0000` | **`000080c0`** | `0147f31c/00000010` | `00040000/00000008` | `00040000` | `0` | `3` | `0 / 0` |
| `rx3.m0` | Boot 75 / 74b-r1 | `01484bb0/00004010` | `2` | `003c0002` / `003e0000` | **`00008040`** | `0147f31c/00000010` | `00040000/00000008` | `00040000` | `0` | `3` | `0 / 0` |
| `rx0/1/3.m1` | Android A | `014835c0`/`4cc0`/`4dc8` | `2` | `003e0000` | `000080c0` | `0147f314`/`324`/`328` | `40000/4,8,8` | `00040000` | `0` | `1,1,3` | `0 / 0` |
| `dst0.m0` | Android / Boot 75 | `014a9ec0/00010010` | `8` | `00f80000` | `028080c0` / `004080c0` | `hp=0147f320/10` (`+14/+18`) | `pint=400008/400000` (`+24/+28`) | `r2c=0x2b` | - | - | - |

- **静态配置零差异（已证实）**：Android 与 Boot 74b-r1/75 在 `rx0.m0`、`rx1.m0`、`rx3.m0` 的全部 `R0` 静态字段（`+00/+04 base`、`+08 id`、`+1c/+20 tp_addr`、`+30/+34 cint`）以及 `cint_st`/`pf_tmr`/`pf_st`/`tmr_thr`/`+4c/+50/+70` 上 **100% 逐位一致**（未实现偏移在两端均读回 `deadc0de`），且 Android A/B 两次快照的 `R0` 完全一致。
- **唯一动态 `R0` 差异**：Android 上 `rx0`/`rx1`/`rx3` 的 `R0 +0x10`（`RING_MISC`）均为 `0x000080c0`（bit7 = 1，硬件空闲位），而 Boot 74b-r1/75 扫后崩溃时三环均为 `0x00008040`（bit7 = 0）。

### 16.3 `R2` 指针与 RXDMA 控制寄存器对照（已证实）

- **Android Q6 HWIO `R2 TP` 真实非零且推进（修正对 `R2 TP` 的理解）**：通过 Q6 `idx=0x0c` 读取 `0xe0943000..0xe094307c`，活跃源环的 `R2 TP` **全部非零且随流量推进**——`rx2.m0 (0xe0943000)`: `(hp=0xbb2, tp=0xbb4) → (0xbbc, 0xbbe)`、`rx1.m0 (0xe0943018)`: `(0x14, 0x3c)`、`rx1.m1 (0xe0943020)`: `(0x32, 0x1a)`、`rx0.m0 (0xe0943028)`: `(0x2e, 0x1e) → (0x04, 0x34)`、`rx3.m0 (0xe0943050)`: `(0x2c, 0x14)`、`rx3.m1 (0xe0943058)`: `(0x32, 0x1a)`，且 `rx1.m0`/`rx3.m0` 均满足 `(hp - tp) mod 0x40 == 0x18`（12 槽在途）。由此澄清：macOS 主机通过 PCI BAR0 读到全部源环（含已推进的 `rx0`）`R2 TP = 0` 是主机 BAR0 读路径特性，而非硬件 `R2 TP` 本身恒 0。
- **RXDMA 控制寄存器（已读 8 项 100% 一致 + 新采基准）**：
  - 与 Boot 75 共有的 8 项控制寄存器全部 **逐位一致**：`0xe0944000=0x800`、`0xe094401c=0x800`、`0xe0944058=0x240`、`0xe0945500=0x350`、`0xe0945534=0x80`、`0xe0945538=0x2`、`0xe094553c=0x09249249`、`0xe0945540=0x01249249`。
  - MAC1 控制块 `0xe094673c=0x24924924`、`0xe0946740=0x04924924` 与第 15.3 节 `0x018d6cc8` 离线仿真结果逐位一致；`0xe0944060/64/68/6c` 为 `0 / 0x000c00db / 0 / 0x000c00db`（亦与 `wal_rx_ring_setup` `idx=2` 掩码计算吻合）。
  - 本次新采到的 Android 基准寄存器（macOS 尚未读过）：`4078=0x21`、`407c=0x9320e43f`、`4080=0xc2000019`、`4084=0x7007`、`4088=0x400`、`4090=0x70a3f`、`4094=0x1030c003`、`409c=0x55555545`、`5508=0x01480128`、`550c=0x01100008`、`5510=0x88`、`551c=0x400`、`5528=0x800`、`5548=0x7`、`5550=0x7`、`5564=0x10000`、`5568=0x1`、`6748=0x7`。

### 16.4 HCRAM 解码：`dst_ring[0]` 与 `rx3 → rx1` 引用证实（已证实）

- **`dst0.m0`/`dst0.m1`（各 32 条 32 B 条目）**：`W0` **32/32 全部落在各自 `rx3` 池**（`0x014a9880..0x014a9e00` / `0x014aa300..0x014aa880`），与 Boot 74b-r1/75 前 8 条完全同构。
- **`rx3 → rx1` 直接引用（第 15.2 节“强推断”升级为“已证实”）**：扫描 `rx3.m0`（12×`0x80` B）与 `rx3.m1`（12×`0x80` B）全部 24 个缓冲体，**12/12（MAC0）+ 12/12（MAC1）均在固定偏移 `+0x20/+0x24`** 精确匹配对应 `rx1` 缓冲（Q6 消费后将 `+0x20` 高 16 位覆写为标记 `0x1234`，低 16 位为 `rx1` 缓冲地址低 16 位，`+0x24` 为该 `rx1` 缓冲的精确 `W1` cookie/RBM 字）：
  ```text
  rx3.m0 buf[0] @0x014a9880 +20: 123467f0 e0ff0410  -> rx1.m0 0x014967f0 (W1=e0ff0410)
  rx3.m0 buf[1] @0x014a9900 +20: 12345cb0 e0cb0410  -> rx1.m0 0x01495cb0 (W1=e0cb0410)
  rx3.m1 buf[0] @0x014aa300 +20: 1234a430 e0c30410  -> rx1.m1 0x0149a430 (W1=e0c30410)
  rx3.m1 buf[1] @0x014aa380 +20: 12348630 e0e30410  -> rx1.m1 0x01498630 (W1=e0e30410)
  ```

### 16.5 事实 / 推断 / 仍未知边界与下一步候选（暂不实现，待授权）

- **已证实**：(1) `rx3` 128 B 描述符在 `+0x20/+0x24` 直接引用 `rx1` 缓冲（24/24 精确一一对应），正式证实 RXDMA 在 macOS 与 Android 上均通过 `rx3 → dst0` 消费 `rx1`；(2) `rx0`/`rx1`/`rx3` 的全部 `R0` 静态寄存器（含 `tp_addr` 与 `cint`）及已对比的 8 项 RXDMA 控制寄存器在 Android 与 Boot 75 间 **100% 逐位一致**；(3) Android Q6 HWIO 侧 `R2 TP` 真实非零且推进；(4) Android `rx0`/`rx1`/`rx3` `RING_MISC` 为 `0x80c0`（bit7=1），Boot 74b-r1/75 扫后崩溃时为 `0x8040`（bit7=0）。
- **仍未知（真正尚未比对到的剩余空间）**：既然 `rx0`/`rx1`/`rx3` 全部 `R0` 静态配置与 `4000/401c/4058/5500/5534/5538/553c/5540` 在两端 100% 相同，为何 Boot 75 上 `rx0` 将 `tp` 写回 `0x0147f30c` 而 `rx1`/`rx3` 不写回 `0x0147f318`/`0x0147f31c`？剩余可能已高度收敛至两类：
  1. **macOS 尚未读过的新采控制寄存器差异**：`0xe0944060..0xe094409c`（如 `4078=0x21`、`407c=0x9320e43f`、`4080..9c`）或 `0xe0945508..0xe0945574`（如 `5508..10`、`5548/50`、`5564/68`）中某位控制着 `rx1`/`rx3` 的 `TP` 写回或预取回写时机；
  2. **RXDMA 硬件/总线侧 `TP` 回写路径条件（与 `RING_MISC` bit7=0 相关）**：在 macOS 扫描阶段 `rx0`/`rx1`/`rx3` 均未回到 bit7=1 空闲态，且 `rx0` 的 `batch_thr=4` 已触发写回而 `rx1`/`rx3`（`batch_thr=8`）从未写回，可能与 RXDMA 内部状态机、UMAC/RXDMA 时钟门控或主机尚未对齐的某个 WMI/RXDMA 配置寄存器有关。
- **下一步修复/诊断候选（均不自动实现，待用户决策）**：
  - **候选 D1（纯离线优先，已于第 17 节完成）**：在 `amss20.bin` 与已采 ROM 中逆向上述新基准控制寄存器（`0xe0944078/7c/80/84/90/94/9c`、`0xe0945508/0c/10/48/50/64/68`）的写点与语义，确认哪些受主机 WMI/HTT 或芯片初始化控制（详见 [第 17 节](#17-rxdma-新采控制块0xe09440009c--55007c--67005cring_misc-bit7-与-hal-虚表离线逆向离线)）。
  - **候选 B（单次 macOS 诊断启动）**：仅在 D1/D2 定位到可疑控制寄存器后，在单次诊断启动中只读回读 macOS 上对应的 `0x944060..9c`、`0x945508..68`（与第 16.3 节 Android 基准逐字对照），直接锁定 macOS 与 Android 在 RXDMA 控制块上的首个真差异。

---

## 17. RXDMA 新采控制块（0xe0944000..9c / 5500..7c / 6700..5c）、RING_MISC bit7 与 HAL 虚表离线逆向（离线）

### 17.1 方法、ELF 重叠段陷阱与 88 字控制块全量归类（已证实）

- **纯离线范围与校验脚本**：本节全程零 `adb`、零重启、零刷机、零驱动/KC 修改，仅交叉核对 `amss20.bin`、已采 Q6 ROM 窗口（`rom_01e54800.asm`）与第 16 节 Android HWIO/SRAM 私有二进制（`../muyu-private-dump/android-rxdma-hwio-20261213/`）。全部 88 字逐字比对、公式仿真、88 槽虚表拆解与 28 处汇编锚点均由 [`tools/wifi-rxdma-ctl-xref.py`](../tools/wifi-rxdma-ctl-xref.py)（`--selftest` + `--check`）可复现验证。
- **ELF 段重叠陷阱（已证实）**：`amss20.bin` 中 Root-PD 可执行段 `seg2`（`0x01795000..0x017a7504`，`flags=0x3000005`）与 WLAN User-PD 段 `seg16`（`0x01792000..0x01a36000`，`flags=0x100005`）在虚址上重叠。解析 WLAN-PD 代码与数据（例如 `0x017a48c8`）时必须过滤掉 `flags & 0x3000000 == 0x3000000` 的 Root-PD 段，仅加载 `seg7`/`seg10`/`seg11`/`seg16` 及对应只读/数据段与 `q6rom`。
- **88 字全量归类汇总（`h_ctl4000` 8 字 + `h_ctl4040` 24 字 + `h_ctl5500` 32 字 + `h_ctl6700` 24 字 = 88 字，其中 77/88 离线闭环，仅 11/88 落入未采 ROM 或硬件默认）**：

| 归类 | 字数 | 覆盖寄存器与实测值 | 离线证实结论 |
| --- | ---: | --- | --- |
| `HOLE`（HWIO 未映射空洞） | 7 | `4040..4050`（5）、`4070..4074`（2）均读回 `0xdeadc0de` | Q6 HWIO 未实现偏移返回总线哨兵值，非有效寄存器 |
| `ZERO`（稳态全零） | 25 | `4004/4010/4054/4060/4068/408c/4098`、`5504/44/4c/54..60/6c..7c`、`6704/44/4c/54..5c` | `4010` 为 `HTT 0x0c` `msdu_start/end=0`；`4060/68` 为 `0x018d6cc8(0x3ff,30,0)=0`；`555c`/`6758..5c`（`0x01366534`/`0x014c2de0`）与 `556c..74`（`0x0191a57c..5d4`）按需写入，稳态为 `0` |
| `SHARED_MATCH`（Boot 75 已对平 + MAC1 镜像） | 13 | `4000/401c=0x800`、`4058=0x240`、`5500/6700=0x350`、`5534/6734=0x80`、`5538/6738=0x2`、`553c/40=0x09249249/0x01249249`、`673c/40=0x24924924/0x04924924` | 8 项与 Boot 74b-r1/75 100% 逐位一致，5 项 MAC1 镜像与 `wal_rx_ring_setup` / `0x01e54b00` 完全一致 |
| `RAM_PROVEN`（新采非零，RAM+数据段 100% 证实） | 16 | `4008=0x01100000`、`400c=0x90`、`4064/406c=0x000c00db`、`5508/6708=0x01480128`、`550c/670c=0x01100008`、`5510/6710=0x88`、`551c/671c=0x400`、`5528/6728=0x800`、`5548/6748=0x7` | 全部在 `amss20.bin` 中找到精确写点与计算公式（见 17.2），均为 Q6 内部常数或与 `PianoWifi` `l6rxsel=2` / `HAL 17` 完全一致 |
| `MASK_35BIT`（统一 35 位掩码） | 14 | `4014/18`、`5514/18`、`5520/24`、`552c/30`、`6714/18`、`6720/24`、`672c/30` 均恒为 `0x0007ffff / 0x0000ffff` | 4 类环 × 双 MAC 7 对完全一致（硬件复位默认值，或由 `0x013665d8` 尾部调用的未采 ROM `0x012874f8..0x0128812c` 统一写入） |
| `QDSS_TRACE`（非数据面） | 2 | `407c=0x9320e43f`、`4080=0xc2000019` | `amss20.bin` 唯一写点在 `0x01a24700`（`case 0x26` QDSS 漏斗 `0xe0904000` 跟踪事件选择），与数据面无关 |
| `UNCAPTURED_ROM_OR_HW`（剩余未闭环） | 11 | `405c=0x10`、`4078=0x21`、`4084=0x7007`、`4088=0x400`、`4090=0x70a3f`、`4094=0x1030c003`、`409c=0x55555545`、`5550/6750=0x7`、`5564=0x10000`、`5568=0x1` | 无完整 RAM/已采 ROM 初始化写点（其中 `4078` bit0 已由 `5538=2` 证实两端同为 `1`，`4090` bit16 由 RAM `0x017a48c8`/`0x01369bd8` 切换；其余位位于未采 ROM `0x01e53800..47ff` / `0x01287200..90ff` 或硬件复位默认） |

### 17.2 新采非零控制字精确公式与 `s_rxhw` 校验（已证实）

1. **`0xe0945508/0c/10`（及 MAC1 `6708/0c/10`）= `0x01480128 / 0x01100008 / 0x00000088`（100% 纯 Q6 内部表，零主机依赖）**：
   - `wal_rx_ring_setup`（`0x0189c638..0x0189c698`）以 `r0 = 0..4` 连续调用 `0x01e54be8 → [0x0141a280] = 0x01e54bf4`（已采 `rom_01e54800.asm`：`r0 = memuh(r0<<1 + 0x01401a70)`），从 `amss20.bin` 数据段 `0x01401a70` 读出 5 个半字 **`(0x0000, 0x0080, 0x0108, 0x0120, 0x0140)`**，各加 `r18 = memub(r17+#0x3a)`（`0x08`）得到 `(0x0008, 0x0088, 0x0110, 0x0128, 0x0148)`，填入栈上配置块 `+0x1a..+0x22`（`+1a=0x148, +1c=0x128, +1e=0x110, +20=0x008, +22=0x088`），经 `0x01288438` 路由至 `[0x0141a2b0] = 0x013665d8`（`r18==1`，`0x01366740..7a8`）按 `0x0ff80ff8` 打包写入 `5508/0c/10` 与 `6708/0c/10`，与 Android 实测逐位一致。
2. **`0xe0944008/0c/10` = `0x01100000 / 0x00000090 / 0x00000000`（主机 `HTT 0x0c` 272 B 布局）**：
   - `0x013665d8` 在 `r18==3` 分支（`0x01366a18..a8c` 写 MAC0 `4008/0c/10`，`0x01366974..9ec` 写 MAC1 `4024/28/2c`）写入 `(pkt_off<<16)|attn_off`、`(mpdu_end<<16)|mpdu_start` 与 `(msdu_start<<16)|msdu_end`。代入 Kiwi `HTT 0x0c` 偏移 `(272=0x110, 0, 0, 144=0x90, 0, 0)` 精确得到 `0x01100000 / 0x00000090 / 0x00000000`，与 `PianoWifi` `l6rxsel=2`（`WifiDp.h::httBuildRxSelection`）一致。
3. **`0xe0944064` / `0xe094406c` = `0x000c00db`（Hexagon VLIW 非 `.new` 并行包清零语义）**：
   - `wal_rx_ring_setup`（`idx=2`，`0x0189c294..340`）第一轮写 `0x018d6cc8(0x3ff, 30, 0) = 0` 到 `4060`/`4068`；第二轮写 `0x018d6cc8(0x1ff, 27, 3) = 0x036db6db` 到 `4064`/`406c`，随后执行 5 条按位与清零包（注意 `memw(r2+#0x0) &= r3` 使用的是**前一包**加载的旧 `r3`，而非同包新值）：
   ```asm
   0189c314: if (p3) r3 = ##-0xe01          ; ~0x00000e00 (bits 11:9)
   0189c31c: { r3 = #-0x7001; memw(r2) &= r3 }   ; 应用 ~0xe00，载入 ~0x7000
   0189c324: { r3 = ##-0x38001; memw(r2) &= r3 } ; 应用 ~0x7000，载入 ~0x38000
   0189c330: { r3 = ##-0xe00001; memw(r2) &= r3 }; 应用 ~0x38000，载入 ~0xe00000
   0189c33c: { memw(r2) &= r3 }                  ; 应用 ~0xe00000
   0189c340: { memw(r2) &= r23 }                 ; 应用 ~0x07000000 -> 0x000c00db
   ```
   - 计算 `0x036db6db & ~0x07e3fe00 == 0x000c00db` 逐位匹配 Android `4064` 与 `406c`；且 `0x013665d8`（`r18==2`，`0x013667ac..7d8`）在 `HTT 0x0c` `0x24924924` 路由掩码为 `0` 时跳过改写，保持 `0x000c00db`。
4. **其余 RAM 证实字与 `s_rxhw.bin` 实测**：
   - `wal_rx_ring_setup`（`0x0189c4ac..4b8`）把各环 `buf_size` 写入 `4000/401c=0x800`（`rx2`）、`5500/6700=0x350`（`rx1`）、`551c/671c=0x400`（`rx0`）、`5528/6728=0x800`（`rx4`，`0x01366834..864` 亦写低 16 位）、`5534/6734=0x80`（`rx3`）；`0x018d3328`（`0x018d3360..36c`）无条件向 `5548` 与 `6748` 写入 `#0x7`。
   - `s_rxhw.bin`（`0x015189e0`，3,680 B）完整包含 `0x015189f8 + idx*0x130 + mac*0x98`（`idx=0..5, mac=0..1`），核对 `rx0/1/3` MAC0/MAC1 的 `base_lo` 与 `tp_addr`（`0x0147f30c/14/18/24/1c/28`）与前文完全一致。
5. **动态位 `0xe0944090` bit 16 与 `0xe0944078` bit 0**：
   - `0xe0944078` bit 0 由 `0x01e54b00`（`[0x0141a278]`）同步镜像到 `5538`/`6738` bit 1（两端均为 `0x2`），并在 RX 休眠/唤醒（`0x0136f7b4..808` / `0x0136f96c..9c4`）切换 `rx2`/`rx4` `RING_MISC` bit 6 前后短暂清零再恢复；但 bit 5（`0x20`）无 RAM 写点。
   - `0xe0944090` bit 16（`0x10000`）由 `0x017a48c8`（`seg16`，由 MAC 复位 `0x017a15f4`、MAC 初始化/恢复 `0x017a16a8` 与单元测试分派 `0x0189d5dc` `case 0x2b` 调用）与 `0x01369bd8`（`seg7`，RX 休眠 `0x0136f770` 清 0、唤醒 `0x0136f9f4` 从 `[0x015345f8+mac*4]->byte_06` 恢复）与 `wmac+0xca5c` bit 31 反向联动；但 `0xe0944090` 的 bits `[18:17]=0b11` 与 `[15:0]=0x0a3f` 无 RAM 写点。

### 17.3 `R0 + 0x10`（`RING_MISC`）bit 7 = `SRNG_IS_IDLE` 硬件状态位证实（已证实 / 推断）

- **已证实（`seg11` `0x014c61d0..0x014c6278`，`hal_srng_enable_disable`，由 RXDMA 暂停/恢复 `0x018d64dc → 0x014c6174 / 0x014c627c` 调用）**：软件**仅写入 bit 6（`0x40`，`SRNG_ENABLE`）**，而 **bit 7（`0x80`）是硬件只读空闲状态位（`SRNG_IS_IDLE`）**：
  ```asm
  014c6218: { p0 = tstbit(r2,#0x7); if (!p0.new) r0 = #0xbc; if (!p0.new) jump 0x14c6270 } ; 启用前断言 bit7==1
  014c6224: { r2 = setbit(r2,#0x6); jump 0x14c626c; memw(r16+#0x10) = r2.new }            ; 置位 SRNG_ENABLE
  014c6230: { r2 = clrbit(r2,#0x6); r18 = #0x28; memw(r16+#0x10) = r2.new }               ; 关闭并轮询 40*2us
  014c623c: { r2 = memw(r16+#0x10) }
  014c6240: { p0 = tstbit(r2,#0x7); if (!p0.new) r0 = #0x2; if (p0.new) jump 0x14c625c }  ; 等待 bit7==1 (IDLE)
  014c6274: { call 0x1279434; r0 = #0xb6 }                                                ; 超时断言 0xb6
  ```
- **对 macOS Boot 74b/74b-r1/75 的直接含义（已证实 + 推断）**：
  - **已证实**：在同一次 macOS 诊断快照中，主机 PCI BAR0 在 `dst0`（`0x4080c0`）与 `rx4`（`0x80c2`）上均能读到 `bit 7 == 1`，唯独在三个 Q6 内部 HCRAM 源环 `rx0`/`rx1`/`rx3` 上（**甚至在 Boot 74b 扫前阶段**）全部读到 `0x00008040`（`bit 7 == 0`），而 Android A/B 两次快照中 `rx0`/`rx1`/`rx3` 全部为 `0x000080c0`（`bit 7 == 1`）。因此 macOS 上 `rx0`/`rx1`/`rx3` 的 `bit 7 == 0` **不是** BAR0 掩码屏蔽，而是这三个内部源环状态机在 macOS 上持续停留在非空闲（`!IDLE`）态（且 Q6 在 `WMI_INIT` 首次启用它们时未触发 `assert(0xbc)`，说明初始启用瞬间 bit 7 为 `1`，启用后即进入持续非空闲）。
  - **推断**：内部源环持续非空闲可能与剩余 11 个未闭环控制字（尤其是 `405c`/`4078` bit5/`4084`/`4088`/`4090`/`4094`/`409c`/`5550`/`5564`/`5568`）或 `HTT 0x0c` 硬件编程分支中的某项配置差异有关，仍待未采 ROM 或 macOS 控制块回读证实。

### 17.4 RXDMA HAL 虚表（`0x0141a1c0..0x0141a31c`，88 槽）拆分与 `HTT 0x0c` 缺口（已证实）

- `rom_01e54800.asm` 证实 Q6 ROM 补丁机制为每函数前置 12 B 跳板（`r7 = memw(##0x0141aXXX); jumpr r7`，默认 ROM 实现紧跟在跳板 `+0x0c` 处）。`amss20.bin` 的 88 槽 RXDMA HAL 虚表精确分布如下：
  - **12 槽 RAM 覆写**：`+0x008`（`0x01366300`）、`+0x00c`（`0x013664c8`）、`+0x014`（`0x01888754`）、`+0x030`（`0x0185224c`）、`+0x05c`（`0x018d45f0`）、`+0x060`（`0x01366b24`）、`+0x0e0`（`0x0188842c`）、`+0x0e4`（`0x01366c2c`）、`+0x0e8`（`0x01367368`）、`+0x0ec`（`0x01367878`）、`+0x0f0`（`0x013665d8`）、`+0x11c`（`0x01366534`）。
  - **16 槽已采 ROM**（`rom_01e54800.asm`：`0x01e5484c..0x01e54c80`）+ **1 槽 `NULL`**（`+0x0cc` `0x0141a28c`）。
  - **59 槽未采 ROM**，高度集中在两段连续小窗口：
    1. **`0x01e53800..0x01e54800`（4,096 B，含 28 槽 `+0x000..+0x088`）**：包含 `wal_rx_attach`（`0x0191a714..754`）调用的 RXDMA 硬件初始化 **`[0x0141a1c0] = 0x01e53898`**（跳板 `0x01e5388c`）、`0x01e54654`/`0x01e53b4c`/`0x01e54034`，LRO/RSS/FISA 配置（`0x0191a1d0..328`），以及 **`0x0191a32c`（`HTT 0x0c` 固件处理入口，拷贝消息字 `+0x08..+0x38` 即 `W2..W14`）直接调用的硬件写函数 `0x01e5440c`（跳板 `0x01e54400`）与 `0x01e542d0`（跳板 `0x01e542c4`）**。
    2. **`0x01287200..0x01289100`（7,936 B，含 14 槽 `+0x0d4..+0x124`）**：包含 `wal_rx_ring_setup`（`0x0189c6e0`）与 `0x013665d8`（`0x01366868`、`0x01366a9c..ac8`）调用的 `0x012874f8`/`0x012877d0`/`0x01287c54`/`0x0128812c`/`0x01288438`。
    3. 其余 17 槽：`0x01267200..0x01268800`（14 个短访问桩）与 `0x01c1f448..0x01c1f4e0`（3 个桩）。

### 17.5 收敛结论与最小下一步选项（暂不执行，待用户授权）

- **D1 收敛结论**：Android 88 字控制块中 **77/88** 已 100% 离线闭环（其中 `5508..10`、`551c`、`5548`、`4064/6c` 均为纯 Q6 内部初始化，`4008..10`/`5528` 与 `PianoWifi` 一致），剩余 **11 个控制字**（`405c/4078/4084/4088/4090/4094/409c/5550/6750/5564/5568`）及 `HTT 0x0c`（`0x0191a32c`）的底层寄存器写入全部收敛到上述两段合计 ~12 KiB 的未采 ROM 窗口；同时 `RING_MISC` bit 7 已证实为硬件 `SRNG_IS_IDLE` 状态位。
- **最小下一步候选（待用户选择，均未自动执行）**：
  - **候选 D2（已于 [第 18 节](#18-q6-rxdma-hal-虚表全量8888只读-rom-补采与离线闭环device-verified--离线) 完成，零重启、零刷机）**：已通过 Android `_a` 8 次只读 `athdiag`（`23,168 B`）补齐 88/88 全量虚表与相邻操作表；同时**更正第 17.4 节采前判断**——`0x0191a32c` 实为 FST/FSE（`HTT 0x12`）入口 `wal_rx_fse_msg_handler`（仅写 RXOLE `0xe091e058..`/`0xe09270d4`），真正的 `HTT 0x0c` 入口是 `0x0189c800`（`wal_rx_ring_setup_msg_handler → 0x01288438 → 0x013665d8`）。
  - **候选 B（单次 macOS 诊断启动，现为唯一最小实机候选，待授权）**：在单次 macOS 诊断启动中只读回读 `0x944000..9c` 与 `0x945500..74`，直接与 Android 88 字基准（重点核对 `0x944090` bit 16）及 `RING_MISC` bit 7 时序对照。

---

## 18. Q6 RXDMA HAL 虚表全量（88/88）只读 ROM 补采与离线闭环（device-verified + 离线）

### 18.1 受控只读采集与 88/88 虚表 100% 覆盖验证（已证实）

- **只读采样安全与完整性**：在已 root Android `_a` 上经 `op_type=1, mem_type=0x25` 执行 **8 次**白名单只读读取（合计 **`23,168 B`**），全程零重启、零刷机、零写入、零驱动/KC 改动；全部 8 次均 `rc=0`、`hard_alerts=0`、`soft_alerts=0`、Wi-Fi 持续保持连接（`wifi_ok=True`），首尾探针 `probe_hi == probe_hi_end == 40e9ebcc1ebd3380...`（与第 14 节首轮一致），已清理 `/data/local/tmp/athdiag`，`macos_esp` 保持 `fd879a62...` 不变。原始二进制与 `manifest.json`/`SHA256SUMS` 归档于仓库外私有目录 `../muyu-private-dump/android-q6rom-rxdma-20261213/`，反汇编缓存独立置于 `q6rom_d2/`（未改动首轮 `q6rom/`，确保第 17 节 `wifi-rxdma-ctl-xref.py --check` 持续可复现）。

| 窗口名 | 起始 VA | 长度（B） | SHA-256 前缀 | 作用 |
| --- | --- | ---: | --- | --- |
| `probe_hi` / `probe_hi_end` | `0x01c01d00` | 64 × 2 | `40e9ebcc1ebd` | 首尾只读一致性探针 |
| `w_1e52600` | `0x01e52600` | 4,608 | `2b522e55990c` | 前邻 RX HAL / WMAC 辅助函数 |
| `w_1e53800` | `0x01e53800` | 4,096 | `a05c42c3c1b8` | 28 槽核心 RXDMA HAL（`+0x000..+0x088`） |
| `w_1287200` | `0x01287200` | 4,096 | `3a0e118fdb08` | RXPCU/PARSER 掩码与 `4058` 槽段 |
| `w_1288200` | `0x01288200` | 4,096 | `5bdb5c12369b` | `0x01288438` 跳板、`4078` 镜像与阈值默认体 |
| `w_1267200` | `0x01267200` | 5,632 | `bde35de19cb2` | 尾部短访问桩与相邻 5 槽操作表 |
| `w_1c1f400` | `0x01c1f400` | 512 | `aa81de6e1d4e` | 3 个直接叶辅助函数（含 `0xe0943068/6c` 读回） |

- **88/88 全量覆盖与结构拆分（[`tools/wifi-rxdma-rom-xref.py`](../tools/wifi-rxdma-rom-xref.py) `--check` 验证）**：
  - `0x0141a1c0..0x0141a31c`（88 槽）已 **100% 闭环（`MISSING = 0`）**：**12 槽 RAM 覆写** + **16 槽首轮 ROM**（`rom_01e54800.asm`）+ **59 槽本轮 D2 ROM**（6 个 `.asm` 共 `5,759` 条指令）+ **1 槽 `NULL`**（`+0x0cc` `0x0141a28c`）。
  - 75 个 ROM 槽精确分为三类：**67 个标准 12 B ROM 补丁跳板**（`target - 0x0c` 载入 `0x0141aXXX` 并 `jumpr r7`，覆盖完整的 83 槽 RXDMA HAL 虚表 `0x0141a1c0..0x0141a308`）、**3 个无自跳板的直接叶函数**（`w_1c1f400`：`+0x038=0x01c1f4e0`、`+0x090=0x01c1f448`、`+0x120=0x01c1f478`），以及 **5 个紧邻直接操作表项**（`0x0141a30c..0x0141a31c`：`0x012672a0..0x01267784`，在 `rom_01267200.asm` 中经 `##0x0141a314` 直接引用）。

### 18.2 关键更正与新还原机制：`HTT 0x0c` vs `HTT 0x12`、`rx3` `0x1234` 标记与 `4054`（已证实 + 更正）

1. **更正第 17.4 节 `0x0191a32c` 归属（`HTT 0x12` FSE/FST，非 `HTT 0x0c`）**：
   - `amss20.bin` 字符串与 D2 ROM 证实：`0x0191a32c`（日志串 `'wal_rx_fse_msg_handler'` `@0x01a5b02d`，紧邻 `0x0191a2d0` `'wal_rx_fisa_config_msg_handler'` `@0x01a5b00e`）是 **RX FSE / FST（`HTT 0x12`）** 处理入口；其调用的 `[0x0141a214]=0x01e5440c` 与 `[0x0141a20c]=0x01e542d0` 仅写 RXOLE FSE/CCE 寄存器 `0xe091e058..0xe091e108`、`0xe091f134`、`0xe0921254/4254` 与 `0xe09270d4`，零触碰 `0xe0944xxx`/`0xe09455xx`。
   - **真正的 `HTT 0x0c`（`HTT_H2T_MSG_TYPE_RX_RING_SELECTION_CFG`）固件入口**为 **`0x0189c800`（`'wal_rx_ring_setup_msg_handler'` `@0x01a5b044`）**：解析消息字段后在 `0x0189ca5c`/`0x0189ca8c` 调用 `0x01288438` 跳板，直接落入 RAM 覆写 `[0x0141a2b0]=0x013665d8` 并分派至 4 个 RAM 覆写 `[0x0141a2a0..2ac]`（`0x0188842c`/`0x01366c2c`/`0x01367368`/`0x01367878`），随后调用 `0x0136fa90(pdev, 0xc, 0)`。无论默认 ROM 体（`0x01287504..8400`）还是 RAM 覆写，`[0x0141a2a0..2ac]` 均只写 WMAC RXPCU/PARSER 过滤寄存器 `0xe0921xxx`/`0xe0924xxx`/`0xe0929xxx`，不写 `0xe0944014/18` 或 `0xe0945514..30`。
2. **`[0x0141a1c0] = 0x01e53898`（`wal_rx_attach` `0x0191a71c` 传入 `-1, -1`）**：
   - 仅向 `memw(hal_mac+#0x4)` 偏移 `+0xc064`/`+0xc068` 写入 `r1`/`r2`。`seg16` `0x0181a1b4..1c0` 证实每 MAC WMAC 基址分别为 `0xe0500000`（MAC0）与 `0xe0800000`（MAC1），与 UMAC RXDMA `0xe094xxxx` 完全不相交。
3. **闭环第 16.4 节 `rx3` `0x1234` 标记来源（已证实）**：
   - `wal_rx_ring_setup`（`0x0189c79c`）遍历 `0x80` B 步长的 `rx3` 缓冲池，对每个缓冲调用 `0x01e54c34`（`[0x0141a288]=0x01e54c40`），由其调用 **`[0x0141a1fc]=0x01e5416c(buf, 0x80)`**，随后写 `memb(buf+0)=0x61` 并经 `0x01278ec0` 刷出缓存。`0x01e5416c` 循环 6 轮在 `+0x20/+0x30/+0x40/+0x50/+0x60/+0x70` 的 `+0x02` 高半字写入 **`##0x1234`**，与第 16.4 节 Android `s_hcram_rx3_dst0.bin` 24/24（MAC0 12/12 + MAC1 12/12）实测精确吻合：
   ```asm
   0189c79c: { call 0x1e54c34; r1 = #0x6; r18 = add(r18,#0x80) } ; 每 0x80 B rx3 缓冲初始化
   01e54c4c: { r2 = memw(##0x141a1fc) } ; { callr r2 }           ; -> 0x01e5416c(buf, 0x80)
   01e54c58: { r1:0 = combine(##0x80,r16); memb(r16+#0x0) = #0x61 }
   01e541c0: { jump 0x1e541ec; if (p0) memh(r12+#0x2) = ##0x1234 } ; +0x22/+0x32/+0x42
   01e541e8: { memh(r12+#0x2) = ##0x1234 }                         ; +0x52/+0x62/+0x72
   ```
4. **`0xe0944054` 清零与 `0xe0944078` 镜像确认（已证实）**：
   - `[0x0141a204]=0x01e5426c` 在配置 `0xe0942438` SRNG 后于 `0x01e542a0..2a8` 执行 `memw(0xe0944054) = clrbit(#0x0)`（解释 Android `4054=0`），紧邻的 `[0x0141a200]=0x01e54208` 配置 `0xe09425a0`/`0xe0942780`。
   - `[0x0141a2b4]=0x0128894c`（由 `0x0191a1a4` 调用）仅执行 `insert(r1,#0x1,#0x0)` 更新 `0xe0944078` bit 0 并镜像至 `0xe0945538`/`0xe0946738` bit 1（与 `0x01e54b00` 同逻辑，不触碰 `4078` bit 5 `0x20`）。

### 18.3 全窗口 `0xe094xxxx` 穷举审计与剩余 11 字裁定（已证实 / 推断）

- **已证实（全量穷举 5,759 条 D2 指令，含正立即数与负数补码 `##-0x1f6bxxxx`）**：
  - 6 个 D2 ROM 窗口内全部 `0xe0940000..0xe0947fff` 字面量仅命中 21 个封闭白名单地址/页前缀：`0xe0942438/25a0/2780`（SRNG R0）、`0xe0943068/6c`（R2 读回）、`4000`/`4054`/`4058`/`4064`/`4078` bit0/`5508..10`/`5538`/`5558`（均已在第 17 节或 18.2 闭环）。全部间接 `memw(rX+##off)` 偏移均落于每 MAC WMAC（`0xe050xxxx`/`0xe080xxxx`）或 RXPCU（`0xe0921xxx`/`0xe0924xxx`），**零**写点触碰 `0xe0944000..0xe09467ff`。
  - 合并第 17 节 RAM 审计与本轮 88/88 ROM 审计：**整个 `amss20.bin` WLAN-PD、88/88 全量 RXDMA HAL 虚表与原厂主机驱动均无任何代码写入**剩余 10 个控制字（`405c=0x10`、`4084=0x7007`、`4088=0x400`、`4090` 非 bit16 基值 `0x60a3f`、`4094=0x1030c003`、`409c=0x55555545`、`5550/6750=0x7`、`5564=0x10000`、`5568=0x1`）、`4078` bit 5（`0x20`）以及 14 个 `MASK_35BIT`（`0x0007ffff/0x0000ffff`）。
- **推断（高置信度）**：上述静态非零初值（如 2 位仲裁权重 `409c=0x55555545`、`4090` 硬件基值 `0x60a3f` 叠软件 bit 16 得 `0x70a3f`、`5550/6750=0x7`、`5564=0x10000`、`5568=0x1`、全 1 35 位掩码）属 WCN7850 硬件上电复位默认值（或早于 WLAN RXDMA HAL 的芯片级固定 ROM 初始化），**不受主机 WMI/HTT 消息参数化控制**；11 字中唯一由 WLAN 运行期固件主动切换的位即 **`0xe0944090` bit 16**（`0x017a48c8` / `0x01369bd8`）。

### 18.4 离线逆向收官结论与唯一最小实机候选（待授权）

- **离线阶段收官**：Q6 RAM + RXDMA HAL 88/88 ROM 与 Android 88 字控制块已 100% 离线闭环，无需再采集 Android Q6 ROM。已彻底排除“某个主机 `HTT 0x0c` 或未见 RXDMA HAL 配置字被漏发”的猜测——`HTT 0x0c` 全链路已在 RAM（`0x0189c800 → 0x013665d8`）内完全透明，且剩余静态初值并非主机可配项。
- **唯一最小下一步候选（候选 B，单次可选 macOS 诊断启动，已于第 19 节 Boot 76 完成）**：
  - 在 `PianoWifi` 仅增加默认关闭的只读诊断回读：采集 macOS BAR0 `0x944000..9c` 与 `0x945500..74` 与第 16.3 节 Android 88 字基准逐字比对（重点验证 **`0x944090` bit 16** 为 `0x70a3f` 还是 `0x60a3f`，以及其余静态位是否与硬件复位默认完全一致），并在 `WMI_INIT` 前后、`HTT 0x0b/0x0c` 前后分阶段采样 `rx0`/`rx1`/`rx3` 的 `R0+0x10`（`RING_MISC` bit 7 `SRNG_IS_IDLE`），精确锁定三个内部源环从 `IDLE(1)` 跌入持续 `!IDLE(0)` 的首个时机。

## 19. Boot 76 macOS vs Android 88 字 RXDMA 控制块实机对平与唯一差异 0x00944090 bit 16（device-verified）

经用户授权，于 2026-12-13 执行单次可选诊断启动 **Boot 76**（`piano-wifi-q6dump=11 piano-wifi-rxdmadiag=1`，默认全关、对 `0x94xxxx` 零写入；持久 KC `d9387ab9...`，`esp.img` `d52d4de0...`），采得 `../muyu-private-dump/boot76-xnu.log`（`330,759 B`）与 `boot76-wifi.log`（`208,073 B`，全部 6 段 `q6dump` **`dropped = 0`**），随后立即恢复 `macos_esp` 至 Boot 58C（`fd879a62...`）并在 Android `_a` 核对完整 SHA-256。所有结论均已固化至离线验证脚本 [`tools/wifi-rxdma-boot76-compare.py`](../tools/wifi-rxdma-boot76-compare.py)（`--selftest` / `--check` 全部通过）。

### 19.1 88 字 RXDMA 控制块五阶段对比（87/88 逐位一致，仅 `0x00944090` bit 16 不同）

`dpReadRxdmaCtl88` 跳过 7 个硬件空洞（`0x00944040..50`、`0x00944070..74`，两端均填 `0xdeadc0de`），在 5 个时机对 81 个有效控制寄存器做只读采样，与第 16.3 节 Android 88 字基准（`h_ctl4000/4040/5500/6700.bin`）逐位比对结果如下（**已证实**）：

| 阶段 | 时间 | 一致 / 总字数 | 差异寄存器与实测值（macOS vs Android） | 归因 |
| --- | --- | ---: | --- | --- |
| `post-wmi-ready` | `+2462 ms` | **76 / 88** | 11 个主机 `HTT 0x0b/0x0c` 目标字仍为 `0`（`4000/08/0c/1c`、`4064/6c`、`4078` bit0、`5528/38`、`6728/38`）+ **`0x00944090`=`0x00060a3f` vs `0x00070a3f`** | 实证第 18.3 节 10 个硬件复位初值与 14 个 `0x7ffff/0xffff` 掩码在发 HTT 前即与 Android 100% 相同 |
| `post-htt-rxsel` | `+2545 ms` | **87 / 88** | **唯一差异：`0x00944090` = `0x00060a3f` vs `0x00070a3f`（`xor = 0x00010000`）** | 11 个主机 HTT 字全部与 Android 逐位对齐 |
| `before-scan` | `+2865 ms` | **87 / 88** | **唯一差异：`0x00944090` = `0x00060a3f` vs `0x00070a3f`** | 扫前首 2 帧入环，其余 87 字零漂移 |
| `after-scan` | `+4041 ms` | **86 / 88** | `0x00944090` + **`0x00944078` = `0x00000001` vs `0x00000021`** | `4078` bit 5 (`0x20`) 瞬时清零 |
| `fail-state` | `+5942 ms` | **87 / 88** | **唯一差异：`0x00944090` = `0x00060a3f` vs `0x00070a3f`**（`4078` 恢复 `0x00000021`） | 证实 `4078` bit 5 为动态只读硬件状态位 |

### 19.2 `0xe0944090` bit 16 / `wmac+0xca5c` bit 31 固件调用图与 `halmac0/1` 实机取证

对 `amss20.bin` WLAN User-PD（`seg7/10/11/16`）与全量 88/88 RXDMA HAL ROM 交叉分析，并结合 Boot 76 `q6dump halmac`/`halmac0`/`halmac1` 实机读数（**已证实**）：

```asm
017a48c8(hal_mac, mode):  memb([0x015345f8+mac*4]+#0x6) = insert(mode, #2, #1)
  mode != 0 -> memw(0xe0944090) |= (1<<16); memw(wmac+0xca5c) &= ~(1<<31)
  mode == 0 -> memw(0xe0944090) &= ~(1<<16); memw(wmac+0xca5c) |= (1<<31)
01369bd8(hal_mac, mode):  同上配对切换 + 累加 [0x0153492c](置1) / [0x01534928](清0)
whalReset(017a2490) / wow_resume(0136f9f4): 01369bd8(hal_mac, (halmac->byte_06 >> 1) & 3)
wow_enter(0136f770):                        01369bd8(hal_mac, 0)
```

- **实机证实 `halmac0`/`halmac1` 处于 `mode = 0`**：Boot 76 `q6dump` 读得 `[0x015345f8] = 0x01569f50`、`[0x015345fc] = 0x0156a068`，两者 `word[1]` 均为 **`0x00480001`**（`byte_06 = 0x48`，**bits `[2:1] = 0b00`**）。因此每次切信道执行 `whalReset`（`0x017a2490`）都会调用 `0x01369bd8(hal_mac, 0)`，持续将 `0xe0944090` 维持在 `0x00060a3f`（bit 16 = 0）且令 `wmac + 0xca5c` bit 31 = 1。
- **非单测路径写点（已证实）**：排除两处 `WMI_UNIT_TEST` 入口（`0x0189cec8` `"swevt"` → `0x0189d600`、`0x018a2a74`）后，RAM 镜像中设置 `mode != 0` 的路径为 `0x01a2a4c8`（`memw(pdev+#0xe8) = setbit(#0x12)`，所在模块由 `seg10` 补丁槽 `[0x01422bc8] = 0x01a2a288` 挂载）→ `0x017bff30(pdev)` → `0x017a15fc(hal_mac, (pdev->word_e8 >> 17) & 3)` → `0x017a48c8`。

### 19.3 `RING_MISC` bit 7 (`SRNG_IS_IDLE`) 七阶段翻转时序

| 阶段（`step`） | `dst0_hp`（帧数） | `rx0/rx1/rx3` `RING_MISC` | `rx0/rx1/rx3` `SRNG_STATUS` | `m1_rx1` / `rx2,rx4` `MISC` | `4078` |
| --- | ---: | --- | --- | --- | --- |
| `post-wmi-ready` (`633`) | `0x00` (0) | **`0x000080c0` (`IDLE`)** | `002e0010 / 00260018 / 00260018` | `80c0` / `0080` | `0x20` |
| `post-htt-srng` (`631`) | `0x00` (0) | **`0x000080c0` (`IDLE`)** | `003e0000 / 003e0000 / 003e0000` | `80c0` / `80c2` | `0x21` |
| `post-htt-rxsel` (`635`) | `0x00` (0) | **`0x000080c0` (`IDLE`)** | `003e0000 / 003e0000 / 003e0000` | `80c0` / `80c2` | `0x21` |
| `before-scan` (`607`) | **`0x10` (2)** | **`0x00008040` (`!IDLE`)** | `003e0000 / 003e0000 / 003e0000` | `80c0` / `80c2` | `0x21` |
| `first-non-idle` (`609`) | `0x20` (4) | `0x00008040` (`!IDLE`) | `003e0000 / 003e0000 / 003e0000` | `80c0` / `80c2` | `0x21` |
| `after-scan` (`629`) | `0xd8` (27) | `0x00008040` (`!IDLE`) | `003e0000 / 003e0000 / 003e0000` | `80c0` / `80c2` | `0x01` |
| `fail-state` (`629`) | `0xd8` (27) | `0x00008040` (`!IDLE`) | `003e0000 / 003e0000 / 003e0000` | `80c0` / `80c2` | `0x21` |

- **已证实**：(1) `HTT 0x0b` 与 `HTT 0x0c` **不会**把 `rx0/rx1/rx3` 推出 `IDLE`（`post-htt-srng` 仅触发 `4078: 0x20→0x21` 使初始 8/12/12 项被预取、`st` 变为与 Android 一致的 `0x003e0000`）；(2) 三环同步在 **MAC0 收到首帧空口包（`dst0_hp: 0 → 0x10`）时** 从 `0x80c0` 跌至 `0x8040` 并持续锁定 `!IDLE`，同期 0 帧的 `m1_rx1`（`0x80c0`）、`dst0`（`0x004080c0`）与 `rx2/rx4`（`0x80c2`）全程保持 `IDLE`。

### 19.4 `rx3.m0` vs `rx3.m1` 同机对照：硬件已消费全部 27 帧 `rx1`/`rx3`，仅缺失 `rx1_tp`/`rx3_tp` 回写

Boot 76 `q6dump rx3buf`（`0x014a9880..0x014aa900`，132 行 `dropped=0`）在同一芯片、同一次启动中提供了零干扰的 MAC0 vs MAC1 对照（**已证实**）：

- **帧数 1:1 守恒**：`dst0_hp[@0147f320] = 0xd8`（`27` 帧）== `rx0_tp[@0147f30c] = 0x36`（`27` 帧；非 `batch_thr=4` 倍数，证明 `rx0` 的 `32 µs` `cint` 定时器正常触发回写）；`dst0.m0`（`0x014a9ec0`）前 27 个 32 B 条目严格按 `i % 12` 轮转引用 `rx3.m0[0..11]`（`12 + 12 + 3 = 27` 共 `2.25` 圈），`frame[27..31]` 全 0。
- **`rx3.m0`（MAC0，27 帧）12/12 硬件实写 + Q6 回收复写**：全部 12 个 128 B 缓冲呈现 `hdr=(00000061, 0, 0, 00010000)`、`s0=(1234xxxx, e0xx0410, len_flags, 0)`、`s1=0`，其中低 16 位 `xxxx` 与 `e0xx0410` 与 `rx1.m0[0..11]`（`01495530/e0d30410`..`01497e70/e0e70410`）**逐一对应**，且 `s0[2]` 为真实空口帧长标志（如 `0x0000061b`/`0x0010064b`/`0x00100c2b`），仅 `+0x22` 高半字被 Q6 回收器 `0x01e5416c` 复写为 `0x1234`。
- **`rx3.m1`（MAC1，0 帧）12/12 同机空白对照**：全部 12 个 128 B 缓冲仍为 `hdr=(00000061, 0, 0, 00000000)`、`s0=(12340000, 0, 0, 0)`、`s1=12340000`，彻底实证 `rx3.m0` 的内容确系 Boot 76 运行期 RXDMA 硬件真实弹出 `rx1.m0` + `rx3.m0` 并写入的结果。
- **追尾机理 100% 闭环**：`rx0.m0` 因 `0x0147f30c` 更新至 `0x36` 顺利重投全部 27 帧（`hp: 0x10→0x36→0x06`，`hal_srng[0].sw_tp=0x36`）；而 `rx1.m0`/`rx3.m0` 的 `tp_va`（`0x0147f318`/`0x0147f31c`）全程为 `0`，使 `hal_srng[2]`/`[6]` 最多仅能重投 19 次（`12+19=31` 槽 `hp=0x3e`，`slot[31]=0`），最终在 `hal_srng[2]` 持锁（`+0x38=0`）时命中 `line#845`。此外 `rxhw` 对照证实 macOS 主机 PCIe BAR0 读 `R2_TP`（如 `0x0094302c`）对正常工作的 `rx0.m0` 亦读为 `0`，与 Android Q6 侧 `athdiag` 读 `h_r2.bin` 读回实时非零 `SRC_TP` 属访问路径差异。

### 19.5 已证实 / 更正 / 推断 / 仍未知与下一步最小验证方案

- **已证实**：macOS 与 Android 88 字 RXDMA 控制块 87/88 逐位一致，唯一差异为 `0x00944090` bit 16（`0x00060a3f` vs `0x00070a3f`）及对应的 `halmac0/1` `byte_06=0x48`（bits `[2:1]=0`）；`rx0/1/3` 在首帧空口包到达后才同步转 `!IDLE`（`0x8040`）；RXDMA 硬件已真实消费全部 27 帧 `rx1.m0`/`rx3.m0` 并写入 `rx3.m0` + `dst0.m0`，唯一故障点为硬件未向 `0x0147f318`/`0x0147f31c` 回写 `TP`。
- **更正**：此前尚未最终裁定的“硬件究竟未消费 `rx1`/`rx3` 还是消费后未回写 `TP`”以及“`HTT 0x0b/0x0c` 是否导致 `rx0/1/3` 离开 `IDLE`”已由 Boot 76 实机彻底终结。
- **推断**：`0x00944090` bit 16（与其配对的 `wmac + 0xca5c` bit 31，在 `offloadif_wow_enter_sequence` `0x0136f770` 清零、正常 Android 态置 1）极可能与 RXDMA 缓冲环 `TP` 回写/提交或低功耗门控直接相关；但亦不排除 `0x00944090` bit 16 属独立特性开关而 `rx1`/`rx3` `TP` 回写受其他片上子系统门控。
- **仍未知**：(1) Android 实时运行态下 `halmac0/1`（`0x01569f50`/`0x0156a068`）`byte_06` bits `[2:1]` 与计数器 `[0x01534928/2c]` 的实测值，以及究竟是哪条主机 WMI/QMI 或固件内部状态机触发了 `0x01a2a4c8` → `0x017bff30` → `0x017a48c8`；(2) 令 `0x00944090` bit 16 = 1（及 `wmac+0xca5c` bit 31 = 0）后能否直接恢复 `rx1_tp`/`rx3_tp` 写回并消除 `line#845`。
- **下一步最小建议（待用户授权）**：先在已停于 Android `_a` 的平板上做 **零重启、仅 3 次只读 `athdiag`**（读 `0x01569f50`、`0x0156a068`、`0x01534920..30`）并离线追清 `0x01a2a4c8` / `[0x01422bc8]` 的触发源，再决定是通过对应原厂 WMI 命令还是最小单变量开关在 macOS 验证 `0x00944090` bit 16。（已于 [第 20 节](#20-方案-e0xe0944090-bit-16--halmac0-1--0x01534928-2c-离线全表追踪与-android-只读实测device-verified) 完成。）

---

## 20. 方案 E：`0xe0944090` bit 16 / `halmac0-1` / `[0x01534928-2c]` 离线全表追踪与 Android 只读实测（device-verified）

经用户授权，于 2026-12-13 完成离线 `amss20.bin` 全段指针/调用图核查，并在已停于 Android `_a` 的平板上执行**零重启、纯只读 14 次 `athdiag`**（合计 **`5,924 B`**，全部 `rc=0`、`hard_alerts=0`、`soft_alerts=0`、`wifi_ok=True`，首尾探针 `probe_hi == probe_hi_end == 40e9ebcc1ebd3380...`，`h_probe = 0x09249249`，已清理 `/data/local/tmp/athdiag` 且 `macos_esp` 保持 Boot 58C `fd879a62...` 不变）。原始二进制与 `manifest.json`/`SHA256SUMS` 归档于仓库外私有目录 `../muyu-private-dump/android-halmac-4090-20261213/`，所有离线与实测断言均固化于 [`tools/wifi-halmac-4090-xref.py`](../tools/wifi-halmac-4090-xref.py)（`--selftest` / `--check` 全部通过）。

### 20.1 受控只读实测结果：Android vs Boot 76 同址对照（已证实）

| 观测项 | 地址 / 路径 | Android 实测 | macOS Boot 76 | 差异与归因 |
| --- | --- | --- | --- | --- |
| `0xe0944090` | `h_ctl4080` (`+0x10`) | **`0x00070a3f`** (`bit 16 = 1`) | **`0x00060a3f`** (`bit 16 = 0`) | 仅差 `xor = 0x00010000`；其余 `4080..9c` 7 字 100% 一致 |
| `halmac0` 指针与 `word[1]` | `[0x015345f8] = 0x01569f50` | `0x004a0001` (**`byte_06 = 0x4a`**, `bits[2:1]=1`) | `0x00480001` (**`byte_06 = 0x48`**, `bits[2:1]=0`) | **同堆址，仅差 `bit 1` (`xor = 0x02`)**；`+0x10..1c` 为 5 GHz vs 2.4 GHz 时序表 |
| `halmac1` 指针与 `word[1]` | `[0x015345fc] = 0x0156a068` | `0x004a0001` (**`byte_06 = 0x4a`**, `bits[2:1]=1`) | `0x00480001` (**`byte_06 = 0x48`**, `bits[2:1]=0`) | **同堆址，`+0x08..1c` 全同，仅 `word[0]` (2 vs 1) 与 `byte_06` bit 1 不同** |
| `halmac0/1` 复位计数 | `+0x30` (`u16`, `0x01c21824`) | `0x62` (`98`) / `0x28` (`40`) | — | 合计 `138` 次 `whalReset` |
| `0x01369bd8` 清/置计数 | `[0x01534928]` / `[0x0153492c]` | **`171` (`0xab`) / `169` (`0xa9`)** | — | 证实 `0x01369bd8` 在 Android 运行期高频执行（清 0 / 置 1 配对） |
| `[0x014055f8/fc]` | `0x015699c0` / `0x01569c88` | `+0xa0 = 0x014aa1a0 / 0x014aa9e0`，`+0xe8 = +0x1a8 = 0` | — | 实为 WHAL/RXDMA per-MAC 上下文（非 `wal_pdev`） |

- **直接因果链闭环（已证实）**：Android 双 MAC 的 `halmac0`/`halmac1` 均呈 `byte_06 = 0x4a`（`0b0100_1010`，`bits[2:1] = 1`），且 `[0x01534928/2c] = 171 / 169` 实证 `0x01369bd8` 反复运行。结合 `whalReset`（`0x017a2488..2490`）与 `offloadif_wow_resume_sequence`（`0x0136f9ec..9f4`）均读取 `halmac->byte_06` 的 `bits[2:1]` 喂入 `0x01369bd8`，**`halmac0/1->byte_06` `bits[2:1]` 为 `1`（Android）还是 `0`（Boot 76）直接决定了 `0xe0944090` bit 16 为 `1` 还是 `0`（以及配对 `wmac+0xca5c` bit 31 为 `0` 还是 `1`）**。

### 20.2 离线 `amss20.bin` 全段审计、两项更正与 `whalReset` ROM 窗口验证（已证实 + 更正）

1. **更正第 19.2 节对 `[0x01422bc8] = 0x01a2a288` / `0x01a2a4c8` 的判断**：
   - 反汇编 `seg16` `0x01a2a288..0x01a2a560` 证实该模块操作 **`0xe2139000`（TLMM GPIO `0x39` = `0xe2100000 + 0x39 * 0x1000`，`0x01a2a2dc` 显式填 `#0x39`，句柄 `[0x01534384]`/`[0x01534460]`）**，因此 `0x01a2a4c8`（`memw(r16+#0xe8) = setbit(#0x12)`）写的是 GPIO 驱动状态结构体，**并非 `wal_pdev + 0xe8`**。
2. **更正 `[0x014055f8/fc]` 身份**：
   - 实测 `s_pdev0`/`s_pdev1`（`0x015699c0`/`0x01569c88`）在 `+0xa0` 指向 HCRAM RX 环（`0x014aa1a0`/`0x014aa9e0`）且 `+0x1a8 == 0`，证实 `[0x014055f8/fc]` 是 WHAL/RXDMA per-MAC 上下文而非携带 `+0x1a8 = hal_mac_outer` 的 `wal_pdev`。
3. **`amss20.bin` 全 24 段指针与 `halmac->byte_06` 全量写点审计（已证实）**：
   - 扫描 `amss20.bin` 全部 24 个 ELF 段确认 **`0x017a48c8` 与 `0x01369bd8` 的 32 位对齐指针数均为 `0`**（因此 ROM 无法经 `seg10` 跳板直接调用 `0x017a48c8`）。
   - `seg16` 中全部 5 个 `halmac->byte_06` 写点已穷举闭环：`0x017a48dc`（`bits[2:1]`）、`0x017a1f64`（bit 3 `0x08`）、`0x017a1f80`（bit 4 `0x10`）、`0x017a24f8`（bit 5 `0x20`）、`0x01895f48`（bit 6 `0x40`，Boot 76 的 `0x48 = 0x40 | 0x08` 即由此两位构成）。
   - RAM 中对 `0x017a48c8` 的全部直接调用仅 3 处且均属单测路径：`0x017a15f8`（传 `0`）、`0x017a16a8`（经 `0x018a2a74 → 0x017bff30 → 0x017a15fc`）与 `0x0189d600`（`0x0189cec8` `"swevt"` `case 0x2b`）。
4. **`whalReset` 两个 ROM 被调窗口 `w_1c21100` 与 `w_1e50e80` 反汇编验证（已证实）**：
   - `w_1c21100`（`0x01c21100..0x01c218ff`，2,048 B）包含 `0x01c211b4`（跳 `0x01297340`）、`0x01c21208`（从 `0x01414238+mac*0x64` 拷贝信道时序到 `halmac+0x08..+0x28`）、`0x01c213ac`（调 `0x018d6e18`）、`0x01c21650`（写 `halmac+0x0` 与 `wmac+0x9210` bit 16）、`0x01c216f0`（日志辅助）及未补丁 ROM `whalReset` `0x01c217b0`（递增 `halmac+0x30`）；`w_1e50e80`（`0x01e50e80..0x01e515ff`，1,920 B）全为经 `seg10[0x0141c268..2a8]` 分派的 WHAL TSF/定时器辅助桩。
   - 二进制全扫描证实两窗口内**零** `immext(#0xe0944080)`（`0x0e095102`）与**零** `immext(#0xca40)`（`0x00004329`），不触碰 `0xe0944090`、`wmac+0xca5c` 或 `halmac->byte_06`。

### 20.3 已证实 / 更正 / 推断 / 仍未知与下一步建议

- **已证实**：(1) Android 实时态下 `0xe0944090 = 0x00070a3f`（bit 16 = 1）与双 MAC `halmac0/1->byte_06 = 0x4a`（`bits[2:1] = 1`）严格对应，且 `0x01369bd8` 计数器 `[0x01534928/2c] = 171 / 169` 实证该路径在运行期高频活跃；(2) Boot 76 `0xe0944090 = 0x00060a3f`（bit 16 = 0）直接源于 `halmac0/1->byte_06 = 0x48`（`bits[2:1] = 0`）；(3) `amss20.bin` 全 24 段对 `0x017a48c8`/`0x01369bd8` 指针数均为 `0`，RAM 仅存 3 处单测调用，且 `w_1c21100`/`w_1e50e80` 均不写 `byte_06` 或 `0xe0944090`。
- **更正**：(1) `[0x01422bc8] = 0x01a2a288` / `0x01a2a4c8` 属 TLMM GPIO `0x39`（`0xe2139000`），并非 `wal_pdev + 0xe8`；(2) `[0x014055f8/fc]` 为 WHAL/RXDMA per-MAC 上下文，并非 `wal_pdev`。
- **推断**：既然 `amss20.bin` RAM 中不存在写 `halmac->byte_06` `bits[2:1] = 1` 的非单测路径，而 Android 正常连接态双 MAC 均被置为 `0x4a`，该位**极可能由尚未采集的 Q6 ROM 函数**（例如 `whalAttach` / `WMI_INIT` / `WMI_PDEV_SET_PARAM` 链路中经 `seg10` 指向 `0x01c2xxxx` 或其他 ROM 区域的原始 ROM 版 `whal` 函数）根据某项主机 WMI/QMI 参数或板级配置写入。
- **仍未知**：(1) 具体是哪一个 Q6 ROM 函数（以及上游哪条 WMI/QMI/BDF 配置）在 Android 上将 `halmac0/1->byte_06` `bits[2:1]` 设为 `1`；(2) `0xe0944090` bit 16 = 1（及配对 `wmac+0xca5c` bit 31 = 0）的硬件语义究竟是什么，置位后能否直接恢复 macOS 上的 `rx1_tp`/`rx3_tp` 写回并消除 `line#845`。
- **下一步最小候选（待用户授权）**：
  - **候选 F1（零重启，先离线缩小 `seg10` `0x01c2xxxx` + `WMI_PDEV_SET_PARAM` 候选，再做极小只读 Android Q6 ROM 采样）**：先离线定位 `WMI_INIT` / `WMI_PDEV_SET_PARAM` / `wal_pdev` 创建链路中所有调用到未采 Q6 ROM 的槽位，只读采集对应 ROM 窗口以找到真正的 `halmac->byte_06` bit 1 写点与原厂主机触发参数；（已于 [第 21 节](#21-候选-f1q6-rom-0x01c9857c-与-wmi-0x4003-param-0xca1-完整因果链闭环及-boot-74a-离线裁定device-verified--离线) 完成。）
  - **候选 F2（单次可选 macOS 受控实验，需显式授权）**：在 `PianoWifi` 仅加默认关闭的单变量诊断开关验证 `0x00944090` bit 16（已由第 21.3 节通过 `WifiLink.h` 与 Boot 74a 离线交叉核对排除，无需实机重启）。

---

## 21. 候选 F1：Q6 ROM `0x01c9857c` 与 `WMI 0x4003 (param 0xca=1)` 完整因果链闭环及 Boot 74a 离线裁定（device-verified + 离线）

经用户授权，于 2026-12-13 在已停于 Android `_a` 的平板上完成**零重启、纯只读 13 次 `athdiag`**（仅使用 `mem_type=0x25`，合计 **`25,344 B`**，全部 `rc=0`、`hard_alerts=0`、`soft_alerts=0`、`wifi_ok=True`，首尾探针 `probe_hi == probe_hi_end == 40e9ebcc1ebd3380...`，已清理 `/data/local/tmp/athdiag` 且 `macos_esp` 保持 Boot 58C `fd879a62...` 不变）。原始二进制与 `manifest.json`/`SHA256SUMS` 归档于仓库外私有目录 `../muyu-private-dump/android-q6rom-f1-20261213/`，全部离线与实测断言固化于 [`tools/wifi-halmac-f1-rom-xref.py`](../tools/wifi-halmac-f1-rom-xref.py)（`--selftest` / `--check` 全部通过）。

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

## 22. 候选 G：纯离线跨启动取证与冷启动全栈对平（`host-verified` + 离线）

本轮全程纯离线分析（零 `adb` 命令、零平板重启、零驱动/KC 修改），结合 Boot 73/73b/74a/74b-r1/75/76 实机日志、`android-baseline-20261213` 冷启动全抓包、`android-rxdma-hwio-20261213` 及 `amss20.bin`/`qca_cld3_kiwi_v2.ko` 完成全栈交叉核对，全部可复现断言已固化至 [`tools/wifi-rxdma-g-offline-xref.py`](../tools/wifi-rxdma-g-offline-xref.py)（`--selftest --check` 全部通过）。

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
  - **候选 H1（零重启，首选）**：在已停于 Android `_a` 的平板上只读采集 `0xe0942060/64`、`0xe0944500..ff`、`0xe0946000..30`、`0xe0947000..30`、`0xe0949000`、`0xe094c000..3f` 与对应 `WBM/UMAC` 状态字建立对照基准，离线识别与 `rx1`/`rx3` 写回相关的非零控制/门控寄存器。（已于 [第 23 节](#23-候选-h1零重启-android-只读采集剩余-0xe094xxxx-寄存器基准device-verified) 完成。）
  - **候选 H2（单次可选 macOS 只读诊断，视 H1 需要）**：若 H1 发现可疑差异寄存器，可安排单次仅读 macOS `BAR0` 对应新偏移及 `rx0/1/3 R0 +0x38..+0x74` 进行同址逐字比对，或单独验证 `m1 ERR_DST` 开关。

---

## 23. 候选 H1：零重启 Android 只读采集剩余 `0xe094xxxx` 寄存器基准（`device-verified`）

经用户确认，于 2026-12-13 在已停于 Android `_a` 的平板上完成**零重启、纯只读 16 次 `athdiag` 采集**（`mem_type=0x0c` 与首尾 `mem_type=0x25` 探针，合计 **`848 B`**；当前处于 `Wifi is enabled / connected=False` 空闲未连态，`rc=0`、`hard_alerts=0`、`soft_alerts=0`、`wifi_ok=True`、`probe_hi == probe_hi_end == 40e9ebcc1ebd3380...`、`h_probe == h_probe_end == 0x09249249`；已清理 `/data/local/tmp/athdiag` 且 `macos_esp` 保持 `fd879a62...` 不变）。原始二进制归档于仓库外私有目录 `../muyu-private-dump/android-rxdma-h1-20261213/`，全部断言已固化至 [`tools/wifi-rxdma-h1-ext-xref.py`](../tools/wifi-rxdma-h1-ext-xref.py)（`--selftest --check` 通过）。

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

## 24. 候选 I：`0xe094xxxx` 之外纯离线全量审计（`host-verified` + 离线，2026-12-13）

> 边界：`../muyu-private-dump/`（6 份启动日志、`kprobe_mmio_init.txt`、`ipc_logs_pre.txt`、`h_r0_rx{0,1,3}m0.bin`、`amss20.bin`、`cnss2.ko`）与源码由 [`tools/wifi-rxdma-i-outside-xref.py`](../tools/wifi-rxdma-i-outside-xref.py) 离线交叉验证；零 `adb`、零重启、零驱动或 KC 修改。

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
python3 tools/wifi-rxdma-i-outside-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/i_outside_94_report.json
```

### 24.4 已证实 / 更正 / 推断 / 仍未知

- **已证实**：(1) SMMU 6/6 启动零故障（`sGFSR=0`、`bank 69 fsr=0x400` 非故障位）；(2) Android 39 个非 SRNG/非影子/非 PPT 寄存器、4/4 QMI 下载、2 段 `fw_mem`、36 影子槽及 TME `0x110e` 空操作已完全核对清楚；(3) `CE4_SRC` 在 macOS 存在 QMI `256` vs BAR0 `32` 长度不一致，且 DP 缺 `REO2SW5..8`/`WBM2SW5`/`TCL4`、全无 MSI；(4) QMI 仅剩 `PHY_CAP` 时序、`pcss recovery`（`req 55`）与 `0x002f INI` 三项差异，以及 `0x014c609c` 引用片外开关 `0xe09030a4`。
- **更正**：(1) macOS `Boot 74b-r1/75/76` 已采 `rx0/1/3 R0 +0x38..+0x48` 且与 Android 30 字静态字段 100% 逐位一致；(2) 单 `m1 ERR_DST` 已自 Boot 67–76 生效，非未测开关。
- **推断**：`Q6` 拒绝把 `rx1_tp`/`rx3_tp` 写回 `0x0147f318/1c` 高度可能与 `0xe090xxxx`/`0xe095xxxx`/片上 SRNG 门控或上述 DP/CE4/QMI 门控之一有关（需进一步离线对照确认）。
- **仍未知**：Android 在线运行态下 `0xe09030a4`、`0x0147f300..40`、`0x015189f8/b28/d88` 实测值，以及 Boot 75/76 `q6dump hram` 剩余非 IOVA 簇 `#08/#25/#27/#28` 与 `CE4`/`REO2SW5..8`/`pcss recovery` 在 `amss20.bin` 中的精确语义。

## 25. 候选 H2：零重启 Android 只读采集 `0xe090xxxx` / `[0x014052a0]` 与运行态 `rx_ring` 基准（`device-verified`，2026-12-13）

> 边界：在已 root Android `_a`（`Wifi is enabled / connected=False`）经 `/proc/cldkiwi_v2/athdiagpfs` 完成 **14 次只读读取（928 B）**；零重启、零写入、零硬/软告警（`rc=0, hard=0, soft=0, wifi_ok=True`），`probe_hi == probe_hi_end`、`h_probe == h_probe_end == 0x09249249`，已清理 `/data/local/tmp/athdiag`；`macos_esp` 采集前后保持不变（`412e9bad4598...`，由之前并行非 Wi-Fi 测试设置）。原始归档于私有 `../muyu-private-dump/android-umac90-h2-20261213/`，离线由 [`tools/wifi-umac90-h2-xref.py`](../tools/wifi-umac90-h2-xref.py) 验证。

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
python3 tools/wifi-umac90-h2-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/h2_umac90_report.json
```

### 25.3 已证实 / 推断 / 仍未知

- **已证实**：(1) H2 实测 Android `[0x014052a0]=0x01569568`（`+0xc=0`）且 `0xe09030a4=0x3f`（`bit0=1`），`u_0000/c000/f000` 匹配 `0x018d2ef0`/`0x018d3f88`；(2) 未关联闲置 Android 上 `rx0_tp == rx1_tp == rx3_tp == 0x12` 与 `dst0_hp=0x48` 精确按 `2×帧数` 同步推进；(3) macOS Boot 76 的 `rx_ring[0/1/3].hw` 全部 **34/34** 静态字与 Android 运行态 100% 逐位一致。
- **推断**：既然 `rx_ring[0/1/3].hw` 静态配置、`0xe094xxxx` 主控制字（88 + 38）及 SMMU 均与 Android 一致，`rx1_tp`/`rx3_tp` 不写回的原因要么在 macOS `0xe090xxxx`/`0xe095xxxx`/Q6 SRAM 某控制字不同（尚未从 macOS 实机读回），要么在主机侧未建环/不同协议参数（`CE4_SRC BAR0 32 vs QMI 256`、`REO2SW5..8`、`pcss recovery req 55` 等）。
- **仍未知**：macOS 启动态下 `0xe09030a4` 与 `[0x014052a0]` 实值，以及 Boot 75/76 `q6dump hram` 剩余非 IOVA 簇 `#08/#25/#27/#28` 与 `CE4`/`REO2SW5..8`/`0xe090xxxx`/`0xe095xxxx` 在 `amss20.bin` 中的确切写法。

## 26. 候选 J：纯离线深度审计 — HRAM `#08/#25/#27/#28`、`0xe090/0xe095`、`CE4`/QMI `0x0055` 闭环（`host-verified`，2026-12-13）

> 边界：纯离线对照 `amss20.bin`、`cnss2.ko`、`boot75/76-wifi.log`、`hram_post_*.bin` 与 `PianoWifi` 源码，由 [`tools/wifi-j-deep-offline-xref.py`](../tools/wifi-j-deep-offline-xref.py) 自动验证；零 `adb`、零重启、零驱动或 KC 修改。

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
python3 tools/wifi-j-deep-offline-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/j_deep_offline_report.json
```

### 26.3 已证实 / 推断 / 仍未知

- **已证实**：(1) `#08`/`#25`/`#27`/`#28` 已全部离线定性为 **HTC 服务槽数量（2 vs 多服务）与 `athdiag` 区域填充**，非 `rx1`/`rx3` `tp_addr` 写回缺环原因；(2) `amss20.bin` 全部 **20/89** `0xe090xxxx` 与 **14/34** `0xe095xxxx` 引用均属 `UMAC_CMN` 时钟/投票、无条件冷启表或调试遥测；(3) QMI `0x0055` 属 `pcss_ssr.bin` SSR 级别开关、`CE4_SRC` 在 Boot 76 未回绕（16 < 32）、`REO2SW5..8` 不门控片上 `rx1`/`rx3` `tp_addr` 写回。
- **推断**：至此，整个已知 `0xe094xxxx`、`0xe090xxxx`、`0xe095xxxx`、HRAM 非 IOVA 差异簇、44 环与 QMI 主流程均已闭环或大幅排清；`rx1_tp`/`rx3_tp` 拒绝写回高度收敛至 **(a) 硬件描述符/环地址本身在 PCIe/iATU/MHI/WBM/RXOLE 中的片上访问或冷启时钟差异**（而非主机少发某个 WMI/HTT 命令），或 **(b) 位于 Q6 ROM `0x01c00000+` 中的冷启/传输条件**。
- **仍未知**：Boot 75/76 `q6dump hram` 内部真实 `rx0`/`rx1`/`rx3` 缓冲体/描述符与冷启阶段 `PCIe`/PMIC 电源域或 `RXOLE`/`WBM` 默认初始化寄存器是否存在隐藏差异。

## 27. 候选 K：纯离线 `rx0`/`rx1`/`rx3` 描述符本体、`0x0147f300` 全部 16 槽、PMIC/PCIe 与 `0xe0xxxxxx` 外设全景审计（`host-verified`，2026-12-13）

> 边界：纯离线对照 `boot75/76-wifi.log`、`hram_post_*.bin`、`s_tp_area.bin` 与 `amss20.bin`，由 [`tools/wifi-k-desc-pmic-xref.py`](../tools/wifi-k-desc-pmic-xref.py) 验证；零 `adb`、零重启、零驱动或 KC 修改。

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
python3 tools/wifi-k-desc-pmic-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/k_desc_pmic_report.json
```

### 27.3 已证实 / 推断 / 仍未知

- **已证实**：(1) Boot 75/76 的 `rx0`/`rx1`/`rx3` 描述符池、地址与 `W1=0x...410` 字段全部正常，且 `rx1`/`rx3` 已填满 0..30 槽（含 B75 乱序回收与 B76 顺序投递，均差最后 1 槽停在 `hp=0x3e`）；(2) Boot 76 冷启 9 路 PMIC、PCIe0 `Gen2 x2 L0`、BAR0、MHI 与 MSI 均正常；(3) 已完整测绘出 `amss20.bin` 全 43 个 `0xe0xxxxxx` 外设空间，除已采的 `0xe094xxxx`/`0xe090xxxx` 外，剩余未知实机差集中于 `0xe091/92`（`RXOLE`）、`0xe093`、`0xe095` 及部分未采样 UMAC/PCIE 内部域。
- **推断**：现有离线日志与静态固件的审计空间已经穷尽；继续“猜写”某个 WMI/HTT/DP 寄存器缺乏依据。要确认 macOS 运行态到底哪一处片上开关（`0xe09030a4` / `[0x014052a0]` / `RXOLE` / `0xe093` / `0xe095`）与 Android（H2/D2）存在真实数值差异，最具性价比的下一步是**单次只读 macOS 诊断采样**。
- **仍未知**：macOS 启动态下 `0xe0903080..bc`、`[0x014052a0]`、`0xe091/92`（`RXOLE`）、`0xe093` 与 `0xe095` 寄存器的真实读回值。

## 28. 候选 H3：零重启 Android 只读采集 `RXOLE (0xe091/92)`、`0xe093` 与 `0xe095` 基准（`device-verified`，2026-12-13）

> 边界：在已 root Android `_a`（`Wifi is enabled / connected=False`）经 `/proc/cldkiwi_v2/athdiagpfs` 完成 **18 次只读读取（1,416 B）**；零重启、零写入、零硬/软告警（`rc=0, hard=0, soft=0, wifi_ok=True`），`probe_hi == probe_hi_end`、`h_probe == h_probe_end == 0x09249249`，已清理 `/data/local/tmp/athdiag`；`macos_esp` 采集前后保持 `412e9bad4598...` 不变。原始归档于私有 `../muyu-private-dump/android-rxole-h3-20261213/`，离线由 [`tools/wifi-rxole-h3-xref.py`](../tools/wifi-rxole-h3-xref.py) 验证。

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
python3 tools/wifi-rxole-h3-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/h3_rxole_report.json
```

### 28.2 已证实 / 推断 / 仍未知

- **已证实**：至此 Android 正常基线侧的 **`0xe094`、`0xe090`、`0xe091/92`（`RXOLE`）、`0xe093` 与 `0xe095`** 五大 UMAC/RXDMA 外设域，连同 `[0x014052a0]`、`0x0147f300..3c`、`rx_ring[0/1/3].hw` 及核心 Q6 ROM 窗口，均已**零重启只读采集归档并完成自检闭环**。
- **推断**：全部 Android 对照基准与离线逆向已完全就绪；下一轮唯一值得上机的动作是**单次只读 `Boot 77` 诊断启动**，在不改变驱动收发逻辑的前提下补采 macOS 侧的 `0xe0903080..bc`、`[0x014052a0]`、`0xe091/92/93/95`，直接与 H2/H3/H1/Boot 76 一键比出唯一实机寄存器差异。
- **仍未知**：上述 macOS 运行态 `0xe090/91/92/93/95` 与 `[0x014052a0]` 读回值（待后续授权单次 `Boot 77` 只读采集获取）。

## 29. Boot 77 只读诊断扩展与离线比对器（`host-verified`，2026-12-14）

> 边界：**100% 离线实现与主机自检**（零 `adb`、零平板重启、零写入 `macos_esp`、零构建 KC/镜像）。新增能力全部置于默认关闭（`0`）的只读启动参数位之后，默认开机行为零改动，实机 `Boot 77` 采样另待授权。

### 29.1 只读扩展位与安全洞表设计

- **`piano-wifi-rxdmadiag` bit 1（`& 2u`）**（[`WifiDp.h`](../drivers/soc/wifi/PianoWifi/WifiDp.h)、[`PianoWifi.cpp`](../drivers/soc/wifi/PianoWifi/PianoWifi.cpp)）：在 `before-scan` 与 `fail-state` 阶段调用只读 `dumpUmacH2H3`，按 `kUmacH2H3Blocks[18]` 逐行打印 `47` 条 8 字记录（覆盖 H2 的 4 块 `0x0090xxxx` 与 H3 的 14 块 `0x0091/92/93/95xxxx`）；总计 **`376` 字 = `275` 次安全 BAR0 读取 + `101` 个 `0xdeadc0de` 硬件洞跳过**（经 H2/H3 原厂 `.bin` 位掩码实测核验，绝不触碰未映射 HWIO）。
- **`piano-wifi-q6dump` bit 4（`& 16u`）**（[`PianoWifi.cpp`](../drivers/soc/wifi/PianoWifi/PianoWifi.cpp)）：在 RDDM `crashReport` 阶段追加转储 `clkvote`（`0x014052a0` 起 `0x20` B，满足 `rddmDumpSramRows` 32 B 对齐）并解引用 `clkobj`（`[0x014052a0] & ~3u` 起 `0x20` B，覆盖决定 `0x014c609c` 分支走向的 `byte[+0xc]`）。
- **离线比对器**（[`tools/wifi-boot77-umac-compare.py`](../tools/wifi-boot77-umac-compare.py)）：离线校验 `WifiDp.h::kUmacH2H3Blocks` 与 H2/H3 原始抓包 1:1 对齐，并支持 `--log <boot77.log>` 全量解析 `umac h2h3` 与 `clkvote`/`clkobj` 并与 Android 逐字差分：

```sh
python3 tools/wifi-boot77-umac-compare.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/boot77_spec_report.json
```

### 29.2 已证实 / 推断 / 仍未知

- **已证实**：14 组 `*_host` C++ 主机测试（含 [`dp_host.cpp`](../drivers/soc/wifi/PianoWifi/tests/dp_host.cpp) 验证 18 块、`376` 字、`275` 读、`101` 洞零误读与 `0xdeadc0de` 填充）、4 组 ASan/UBSan、全套 Wi-Fi Python 审计及比对器 `--selftest --check` 已全部离线通过。
- **仍未知**：macOS 实机态 `0x00903080..bc`（含 `0x009030a4` bit0）、`[0x014052a0]->byte[+0xc]` 与 `0xe091/92/93/95` 运行值（待授权后执行 `piano-wifi-rxdmadiag=3 piano-wifi-q6dump=27` 单次只读 `Boot 77` 采集并用本比对器闭环）。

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
python3 tools/wifi-boot77-umac-compare.py --selftest --check \
  --log ../muyu-private-dump/boot77-wifi.log \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/boot77_live_report.json
```

### 30.2 已证实 / 推断 / 仍未知

- **已证实**：macOS `0x009030a4` 为正常 `0x0000003f`、`0xe093` 与 `0xe095` 100% 正常一致；真正只剩上表 **9** 处差异字，集中在 `0xe0903084`/`0xe090c00c`/`0xe090f008` 与 RXOLE `0xe091/0xe092`。
- **推断**：`0x00921000/4000`（`0x00231020→0x00231080`）与 `0x0092123c`（`0x00610070→0x00610073`）共出于 `amss20.bin` `0x01888798` 函数的参数分流（`r1=0` vs `r1=2`），而 `0x00903084`/`0x0091f014`/`0x00921088` 可能直接对应某项尚未发送或不同值的 WMI/HTT 配置。
- **仍未知**：上述 9 处差异各自在 `amss20.bin` 与 `qca_cld3_kiwi_v2.ko` 中的精确触发源头，以及 `clkvote`/`clkobj` 在 RDDM 下的 `byte[+0xc]` 运行值——下一步应**先纯离线反汇编与全链追踪这 9 处**，暂不上机。

## 31. Boot 77 全部 9 处 UMAC/RXOLE 差异纯离线闭环与 `kStockLive[13]` 错配发现（`host-verified`，2026-12-14）

> 边界：**100% 纯离线**（零 `adb`、零平板重启、零驱动 C++ / KC 改动），通过 [`tools/wifi-boot77-9diffs-xref.py`](../tools/wifi-boot77-9diffs-xref.py)（`--selftest --check`）交叉核验 `amss20.bin`、Android H2/H3/`s_14052a0_obj.bin`/`s_pdev0-1.bin`、主机 `kprobe_*.txt`、`WifiWmi.h` 与 `boot77-wifi.log`。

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
python3 tools/wifi-boot77-9diffs-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/boot77_9diffs_report.json
```

## 32. 纯离线主机双项修复与 `0xe090..0xe095` 之外片上写回通路闭环审计（`host-verified`，2026-12-14）

> 边界：**100% 纯离线**（零 `adb`、零平板重启、零 `macos_esp` / KC 触碰），完成两部分工作：(1) 修复两项经 Boot 77 闭环确认的主机配置对平缺陷并更新全套主机单测与 Python 比对器；(2) 对 `0xe090..0xe095` 之外的全部未审计硬件写回、未发送 WMI、`clkobj`/`HAL_SRNG`、CMEM HWCC 及外设基址完成全景测绘与交叉验证（[`tools/wifi-rxdma-outside-95-xref.py`](../tools/wifi-rxdma-outside-95-xref.py)）。

### 32.1 Part 1：主机双项对平修复与校验对齐

- **Mission `WMI_INIT` `cfg[13]` 对齐**：[`drivers/soc/wifi/PianoWifi/WifiWmi.h`](../drivers/soc/wifi/PianoWifi/WifiWmi.h#L506-L521) 中 `kStockLive[13]` 由 `0`（原误采自 Android `con_mode=4` FTM Init #1）改为 **`2`**（`kWmiCfgDecapModeEthernet`，与 Android Mission `con_mode=0` Init #2 L998..L1003 全 83 字逐位一致）。
- **`HTT 0x0c` `RXDMA_MONITOR_STATUS` 补全**：[`drivers/soc/wifi/PianoWifi/WifiDp.h`](../drivers/soc/wifi/PianoWifi/WifiDp.h#L689-L702) `httBuildRxSelectionMonStatusKiwi` 补入 `kHttRxSelDropThreshValid`（`w0` bit 27：`0x0801010c`/`0x0801020c`）与 `put32(at + 4 * 11, kHttRxSelKiwiDropThresh)`（`w11=0x20`），与 Android `kprobe_cold_init.txt` 逐位一致。
- **单测与审计器同步**：同步更新 [`tests/wmi_host.cpp`](../drivers/soc/wifi/PianoWifi/tests/wmi_host.cpp)、[`tests/dp_host.cpp`](../drivers/soc/wifi/PianoWifi/tests/dp_host.cpp)、[`tools/wifi-qwz-rxdma.py`](../tools/wifi-qwz-rxdma.py)、[`tools/wifi-rxdma-g-offline-xref.py`](../tools/wifi-rxdma-g-offline-xref.py) 及 [`tools/wifi-boot77-9diffs-xref.py`](../tools/wifi-boot77-9diffs-xref.py)。

### 32.2 Part 2：`0xe090..0xe095` 之外片上写回通路闭环与外设全景收敛

| 审计对象 / 地址 | 离线取证锚点 | 核心证实与排清结论 |
| --- | --- | --- |
| Run 1 未发 WMI `0x4034` / `0xa005` / `0x1d01f` / `0x5008` | `amss20.bin` `0x0151f918`→`0x0198411c`（DBR）、`0x01a7c3d8`→`0x019b0b58`（DFS）、`0x01a7bd98`→`0x01983810`、`0x0151fbc4`→`0x01826a64` | `0x4034` 仅写 Spectral/CFR 环元数据；`0xa005` 仅置 DFS phyerr 位3；`0x5008` 属 VDEV 建后参数（而 Boot 73 扫前已 `rx1_tp=0`），均非停滞源头 |
| `HAL_SRNG` 与 `[0x014052a0]`（`clkobj->byte[+0xc]`） | `0x0141d080`→`0x014c609c`、`0x0141d0a0`→`0x014c602c`（`setbit(#15)`）；全 `PF_X` 对 `0x01405280..bf` 共 `17` 处 `immext`（精准 `7` 处读/存 `0x014052a0`） | `0x0181aba4` 创建并初始化 `clkobj`，全 RAM 仅在 `0x014befa4`/`0x014c60b0/1e4` 只读 `bit2`，**`0` 处写非零值到 `+0xc`**——`clkobj` 绝不会将 `0x014c609c` 带入异常门控分支 |
| 主机 MMIO `0x00113000` CMEM LUT | `kprobe_mmio_init.txt` 仅写 `5` 个 64 KiB 域，其中 `0x00113000..3dfc` 共 `224` 次 | 已定位为 CMEM HWCC SPT 查表写，Boot 76 实机日志已证实 `cmem valid 1 (0x113000, 20480 B) hwcc 1 spt 65` 对平生效 |
| 30 字 `R0`（`rx0/1/2/3/dst0`）与 Boot 76 `rxhw` | Android `h_r0_*m0.bin`（`rx0/1/3 == _b`）+ Boot 76 `s_rx{0,1,3}_hw` **34/34 静态字全同** | `rx0/rx1/rx3` `R0+0x20 == 0x00000010`（`TP_ADDR_MSB=0x10` 直写 Q6 片上 SRAM `0x0147f30c/18/1c`，不走 PCIe/SMMU），仅 `R0+0x34` 阈值 `4` vs `8` 与 Boot 76 运行态 `rx1.m0 +0x3c=0x003e003e/+0x40=0` 不同 |
| `0xe090..0xe095` 之外剩余外设普查 | `amss20.bin` 全 `PF_X` `immext` 扫描 | 主机不碰的 **`0xe0b4..0xe0bb`**（WMAC/RXPCU/TXPCU/PDG/SCH：**257 处 / 24 个 4 KiB 页**，含 `0xe0b50000` `67` 处与 `0xe0bb0000` `35` 处）及 Q6 侧 **`0xe0a3xxxx`**（WBM/REO：**115 处 / 10 页**）与 **`0xe0a4xxxx`**（TCL：**45 处 / 7 页**）是目前仅剩未审计硬件域 |

```sh
python3 tools/wifi-rxdma-outside-95-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/outside95_report.json
```

## 33. `0xe0a3xxxx`（WBM/REO）与 `0xe0b4..0xe0bb`（PMM/CXC）及 38 项芯片 MMIO 表纯离线闭环（`host-verified`，2026-12-14）

> 边界：**100% 纯离线**（零 `adb`、零平板重启、零 `macos_esp` / KC / C++ 触碰），通过 [`tools/wifi-e0a3-e0b4bb-xref.py`](../tools/wifi-e0a3-e0b4bb-xref.py)（`--selftest --check`）校验 `amss20.bin` 中 §32 留待审计的 `0xe0a3xxxx`、`0xe0b4..0xe0bb`、38 项完整 MMIO 描述符表、`seg12` 硬件字符串及 [`WifiHw.h`](../drivers/soc/wifi/PianoWifi/WifiHw.h#L512-L520) `RING_MISC` 定义。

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
python3 tools/wifi-e0a3-e0b4bb-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/e0a3_e0b4bb_report.json
```

## 34. `0xe0a4xxxx`（TCL）与全 `874` 处 `0xe0xxxxxx` 收口、官方 RXDMA 环表及 `rx1`/`rx3` 消费通路纯离线闭环（`host-verified`，2026-12-14）

> 边界：**100% 纯离线**（零 `adb`、零平板重启、零 `macos_esp` / KC / C++ 触碰），通过 [`tools/wifi-tcl-rxdma-rings-xref.py`](../tools/wifi-tcl-rxdma-rings-xref.py)（`--selftest --check`）校验 `amss20.bin` 全部 `874` 处 `0xe0xxxxxx` `PF_X` `immext`、`0xe0a4xxxx`（TCL）、`4` 张官方固件环表（`27` 环）、`s_rxhw.bin` 152B/MAC 结构及 Boot 75/76 `R2 TP` 日志。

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
python3 tools/wifi-tcl-rxdma-rings-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/tcl_rxdma_rings_report.json
```

## 35. 间接寻址 WMAC/RXPCU 域（`0xe0a8xxxx`/`0xe0acxxxx`）与 RXPCU↔RXDMA 联动链纯离线闭环（`host-verified`，2026-12-14）

> 边界：**100% 纯离线**（零 `adb`、零平板重启、零 `macos_esp` / KC / C++ 触碰），通过 [`tools/wifi-wmac-rxpcu-indirect-xref.py`](../tools/wifi-wmac-rxpcu-indirect-xref.py)（`--selftest --check`）核验 `amss20.bin` `seg2` 重叠段剥离、运行时 `PF_X`（`seg 7/10/11/16`）`8` 个 WMAC 子块真实 `immext`（`3,635` 处）、`RXPCU↔RXDMA` 调用链（`17` 条直接调用/跳转边）及 Android `s_pdev0/1.bin` / `kprobe_cold_init.txt` `0x4003` 对平。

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
python3 tools/wifi-wmac-rxpcu-indirect-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/wmac_rxpcu_indirect_report.json
```

## 36. Android Mission 建 VDEV 前全 4 层冷启动 1:1 差集闭环（`host-verified`，2026-12-14）

> 边界：**100% 纯离线**（零 `adb`、零平板重启、零 `macos_esp` / KC / C++ 改动），通过 [`tools/wifi-pre-vdev-cold-init-diff.py`](../tools/wifi-pre-vdev-cold-init-diff.py)（`--selftest --check`）对 Android Mission 态（`con_mode=0`）`VDEV_CREATE` 之前全部 4 层线序（`QMI`、`BAR0 DP/CE MMIO`、`HTT H2T`、`WMI`）及 `amss20.bin` 分发函数进行 1:1 差集闭环，核验 [`ipc_logs_pre.txt`](../../muyu-private-dump/android-baseline-20261213/ipc_logs_pre.txt)、[`kprobe_mmio_init.txt`](../../muyu-private-dump/android-baseline-20261213/kprobe_mmio_init.txt)、[`kprobe_cold_init.txt`](../../muyu-private-dump/android-baseline-20261213/kprobe_cold_init.txt)、[`kprobe_wmi_init_full.txt`](../../muyu-private-dump/android-baseline-20261213/kprobe_wmi_init_full.txt)、[`boot76-wifi.log`](../../muyu-private-dump/boot76-wifi.log)、`amss20.bin` 与 [`PianoWifi`](../drivers/soc/wifi/PianoWifi/) 源码。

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
python3 tools/wifi-pre-vdev-cold-init-diff.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/pre_vdev_cold_init_diff_report.json
```

## 37. Q6 ROM `HAL_SRNG` 全虚表、未测 `0xe090xxxx` 基线与 `cnss2.ko`/DTS 主机平台层纯离线闭环（`host-verified`，2026-12-14）

> 边界：**100% 纯离线**（零 `adb`、零平板重启、零 `macos_esp` / KC / C++ 改动），通过 [`tools/wifi-q6rom-srng-cnss2-xref.py`](../tools/wifi-q6rom-srng-cnss2-xref.py)（`--selftest --check`）核验全部 **`26` 个 Q6 ROM 窗口（`92,160 B`, `25` 项 `u32` 锚点）**、`amss20.bin` 完整 `HAL_SRNG` 虚表（`16` 项 `u32` 锚点）、`android-srng-h2-20261213` 未测 `0xe090xxxx` 基线、`boot73`/`boot76` 预取时序，以及 `cnss2.ko` / `xiaomi_wifi_gpio.ko` / `live-fdt.dts` / `ipc_logs_pre.txt` 主机平台层。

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
python3 tools/wifi-q6rom-srng-cnss2-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/q6rom_srng_cnss2_report.json
```

## 38. 候选 H4：零重启 Android 只读采集 `WBM/REO (0xe0a3xxxx)` 与 `WMAC/RXPCU (0xe0a8/0xe0ac)` 基准（`device-verified`，2026-12-14）

> 边界：在已 root Android `_a`（`Wifi is enabled / connected=False`）经 `/proc/cldkiwi_v2/athdiagpfs` 完成 **20 次只读读取（`1,268 B`）**；零重启、零写入、零硬/软告警（`rc=0, hard=0, soft=0, wifi_ok=True`），首尾双探针均不变（`probe_hi == probe_hi_end == 40e9ebcc...`、`h_probe == h_probe_end == 0x09249249`），已清理 `/data/local/tmp/athdiag` 且 `macos_esp` 保持 `fd879a62bb61...` 不变。原始归档于私有 `../muyu-private-dump/android-rxpcu-wbm-h4-20261214/`，离线由 [`tools/wifi-rxpcu-wbm-h4-xref.py`](../tools/wifi-rxpcu-wbm-h4-xref.py) 验证。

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
python3 tools/wifi-rxpcu-wbm-h4-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/h4_rxpcu_wbm_report.json
```

## 39. 主机底层 PCIe / SMMU / MHI / DTS 纯离线深度核查（`host-verified`，2026-12-14）

> 边界：`100%` 纯离线静态核对（零 `adb`、零重启、零 C++/KC/ESP 改动），对照 `../muyu-private-dump/os4040/` 下的 `live-fdt.dts`、`pci-msm-drv.ko`、`cnss2.ko`、`mhi.ko` 与 [`PianoWifi`](../drivers/soc/wifi/PianoWifi/PianoWifi.cpp) 头文件及 `boot76-wifi.log`，由 [`tools/wifi-pcie-mhi-smmu-xref.py`](../tools/wifi-pcie-mhi-smmu-xref.py) 全量自动验证。

### 39.1 `live-fdt.dts` 与 SMMU / DMA 缓存一致性核查

- **PHY 与流映射逐项对平**：[`live-fdt.dts`](../../muyu-private-dump/os4040/live-fdt.dts) 中 `qcom,pcie@1c00000` 声明 `dma-coherent;`、`qcom,smmu-sid-base = <0x1400>`、`iommu-map`/`msi-map`（`0x00 -> 0x1400`, `0x100 -> 0x1401`）、`qcom,aux-clk-freq = <0x14>`、`qcom,pcie-phy-ver = <0x6b>`、`qcom,drv-supported;`；`qcom,phy-sequence` 共 `115` 组写操作且全 `115` 项延时均为 `0`，与 [`WifiPhySeq.h`](../drivers/soc/wifi/PianoWifi/WifiPhySeq.h#L14-L39) `115/115` 逐字一致（`0` 差异）。
- **SMMU/CPU DMA 缓存属性一致（并澄清旧注释）**：`cnss_pci_iommu_group0` 声明 `"stall-disable", "HUPCF", "non-fatal"`、`qcom,iommu-pagetable = "coherent"`、`qcom,iommu-dma = "fastmap"`、`qcom,iommu-dma-addr-pool = <0x98000000 0x18000000>`（`qcom,wlan-ramdump-dynamic = <0x780000>`）。[`WifiSmmuWindow.h`](../drivers/soc/wifi/PianoWifi/WifiSmmuWindow.h#L54-L66) 与 [`PianoWifi.cpp`](../drivers/soc/wifi/PianoWifi/PianoWifi.cpp#L1575-L1589) 实际均按一致性 Normal WB-Cacheable 配置（Bank 69：`sctlr=0x0a5f0127` `WACFG/RACFG=2, SHCFG=1, MEMATTR=0xf`、`tcr=0x00803520`、`mair0=0x000000ff`、`0x98000000 + 128 MiB`；CPU 侧直接沿用 `cached` 地址，零 `NC/WC` 混用），仅 [`WifiSmmuWindow.h:L11-L12`](../drivers/soc/wifi/PianoWifi/WifiSmmuWindow.h#L11-L12) 与 [`WifiMhi.h:L71`](../drivers/soc/wifi/PianoWifi/WifiMhi.h#L71) 旧注释仍残留 "write-combined mapping" 表述；`boot76` 全程 `sGFSR=0`、`CB69 FSR=0x400`（无任何故障位）。

### 39.2 `pci-msm-drv.ko` / `cnss2.ko::cnss_pci_enable_bus` 与 [`WifiBringup.h`](../drivers/soc/wifi/PianoWifi/WifiBringup.h) 对照

| 控制面寄存器 / 属性 | 原厂 `pci-msm-drv.ko` / DTS | macOS `PianoWifi` (`boot76`) | 核查定性 |
| --- | --- | --- | --- |
| PARF/DBI 核心写点 | `+0x1000=4`, `+0=0x365e`, `+0x174\|=0x10`, `+0x1a8\|=0x80000000`, `+0x2c4` clr0/set8, `DBI+0x714\|=0x20`, `+0xb40=0x14` | `12` 个 ELF64 `.text` 锚点全覆盖且实机日志值逐位一致（含 `0x0168`/`0x08000020`） | **已对齐** |
| `PARF_SLV_ADDR_SPACE_SIZE` (`+0x358/35c`) | 写 `0x350=0`、`0x358=0x04000000`（取自 DTS `<0x4000000>` 64 MiB） | 主线 `cfg_1_9_0`：`0x350=0x60000000`、`0x358=0`、`0x35c=0x80000000`、`0x634=0x60001000` | 无害差异（入站地址全覆盖） |
| `PARF_INT_ALL_MASK` (`+0x22c`) | 写 `0x7f80d202` 启用控制器中断 | 纯轮询宿主保持屏蔽（MSI 落入窗口页 `0x98f01000`） | 无害差异 |
| `DEVCTL` / 链路速率 (`dbi+0x78` / L1ss) | `DBI+0x78\|=0xf`、`+0x3c\|=0x30000`、`Gen3 x2` + L1ss | `EP/RP devctl=0x2810`（MPS 128B/MRRS 512B/RO/NS）、`Gen2 x2` | 无害（`rx MRd 67237/tx CplD 67237`, `UR=CA=CTO=0`, AER 全 0） |

### 39.3 `cnss2.ko` + `mhi.ko` 与 [`WifiMhi.h`](../drivers/soc/wifi/PianoWifi/WifiMhi.h) / [`WifiChannels.h`](../drivers/soc/wifi/PianoWifi/WifiChannels.h) 对照及全纯离线闭环结论

- **MHI 配置与初始化序列对平（`12 + 7` 个 ELF64 锚点）**：`cnss2.ko::cnss_pci_register_mhi` 在 `0x1107` `major=2`（`boot76` TCSR `0x40170200`）时选中 `cnss_mhi_config_default`（`max_channels=72, timeout_ms=10000, buf_len=32768, num_channels=10, num_events=4`）。[`WifiMhi.h`](../drivers/soc/wifi/PianoWifi/WifiMhi.h#L525-L589) 与 [`WifiChannels.h`](../drivers/soc/wifi/PianoWifi/WifiChannels.h#L138-L165) 在 IPCR 通道 `20/21`（64 项、8 KiB、ER 1）、ER 0/1（32/256 项、`intmod=0`、MSI 1/2）、128 项命令环、高字先写 64 位寄存器（`mhi_init_mmio`）、以及 `BHIe+0x60` 7 字（28 B）清零 + `0x780000` RDDM 大小上完全对齐，仅按精简目标省去非 Wi-Fi 通道（`0/1 LOOPBACK`、`4/5 DIAG`、`50/51/70/71 ADSP`）、ER 2/3 及可选 `mhi_misc_init_mmio`；`boot76` 在 `+476 ms` cleanly 进入 `EE AMSS` 且至 `line#845` 前零 MHI SYSERR。
- **纯离线全栈审计总结论**：至此，从物理电源/PHY/PARF/DBI/SMMU/MHI 到 QMI/BAR0/HTT/WMI/Q6 ROM 与 RAM 镜像的全部纯离线可控层级已 `100%` 闭环排查，未发现会导致 Q6 片上 `rx1_tp`/`rx3_tp=0` 的主机底层或配置缺陷；`rx1_tp=rx3_tp=0` **仍未解决**，单纯依赖现有本地离线物料已无进一步可掘盲点，后续推进需经授权转入单次受控实机对比（验证 `799bb82` 队列/参数修复并同步采读 macOS `WMAC/RXPCU` 与 `0x00903000/30c0/6000/9000` 对照已齐备的 H2/H3/H4 Android 基线）。

```sh
python3 tools/wifi-pcie-mhi-smmu-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/pcie_mhi_smmu_report.json
```

## 40. Boot 78 离线准备：`799bb82` 主机修复 + 17 块 H2 剩余 / WBM / WMAC-RXPCU 只读诊断与镜像归档（`host-verified`，2026-12-14）

> 边界：纯离线编码、回归验证、持久 KC 编译与镜像打包归档（**未刷机、未重启平板、`macos_esp` 未改动**）；新增开关 `piano-wifi-rxdmadiag` bit 2（`& 4u`）默认关闭（`0`），不改变默认启动路径。

### 40.1 新增 17 块只读 BAR0 诊断覆盖与主机回归

- **覆盖范围**：在 [`WifiDp.h`](../drivers/soc/wifi/PianoWifi/WifiDp.h#L1246-L1260) 新增独立只读表 `kBoot78H4Blocks[17]`（未改动 `kUmacH2H3Blocks[18]`），并在 [`PianoWifi.cpp`](../drivers/soc/wifi/PianoWifi/PianoWifi.cpp#L3945-L3948) 经共用辅助 `dumpUmacBlockTable` 在 `before-scan` 与 `fail-state` 输出 `level 6: h4 diag (<when>)`（共 `17` 块 / `296` 字 = `287` 次安全读 + `9` 个 `0xdeadc0de` 硬件洞 = `37` 行/阶段），精确补齐 macOS 尚未读过的全部剩余 Android 基准块：
  - **H2 剩余 4 块**：`h2_903000`（`0x00903000`, 1 洞）、`h2_9030c0`（`0x009030c0`, 8 路门控）、`h2_906000`、`h2_909000`；
  - **WBM/REO 3 块**：`a3_00c0`、`a3_4040`（5 洞）、`a3_8000`（2 洞）；
  - **双 MAC WMAC/RXPCU 10 块**：MAC0 `m0_c060/c380/c4e0/c5a0(1 洞)/ca50/cdc0` + MAC1 `m1_c060/c380/ca50/cdc0`。
- **主机测试与离线规范校验**：[`dp_host.cpp`](../drivers/soc/wifi/PianoWifi/tests/dp_host.cpp#L1515-L1563) 实测 `287` 次零写入零误读洞读取；**`14/14` 主机测试 + `4/4` ASan/UBSan（`wmi`/`sta`/`dp`/`ba`）**、`tools/wifi-flow-audit.py` 及 [`tools/wifi-boot78-h4-compare.py`](../tools/wifi-boot78-h4-compare.py)（`--selftest --check` 对平 H2/H4 原始二进制与 `WifiDp.h`）全部通过。

### 40.2 Boot 78 离线持久 KC 与镜像归档（待授权上机）

- **离线持久 KC（包含 `799bb82` 主机双修 + `Boot 78` 只读诊断）**：归档于 `../muyu-build/boot78-h4-rxpcu-offline/`（基于纯净 `HEAD` 分离工作树构建，未触碰主工作区其他模块改动），`78 entries and 321 private segments; all requested bundles present`，`PianoWifi`（`856 pointers`）与 `PianoWifiEthernet`（`1675 pointers`, `0 problem slots`），`kernelcollection-persistent.bin` SHA-256 为 `411d2dd5d582d3595dab8330ad6dfbada5c3fb9aa1fab9dd43e4cee58497673a`。
- **离线 `Boot 78` 镜像包**：打包归档于 `../muyu-build/boot78-h4-rxpcu/image/`（在 Boot 74b 参数上仅设 `piano-wifi-q6dump=27 piano-wifi-rxdmadiag=7`，同步复核 `0x0092123c` 在 `kStockLive[13]=2` 下的变化及 17 块 H2-rem/WBM/RXPCU），稀疏往返与 bundle 校验全通过：`esp.img` `8052cca339e4677f29db5d15f4312519f5f9f5832fff749c7ecf580113ac53fd`、`esp.simg` `098156f42d52471258e8a54e12eb42206191d23b4a7498a0a726cf9823f2a2e9`、`BOOT.BIN` `5ec1b5556b81b647f92d6e67cbef0daac3b1cc16abf0ead19998b0f198c35c2a`、`boot-esp-persistent.img` `32b43a7cadbe4fca4b308732e2961f79672b8f1d324995479e58b2bc48910899`。

```sh
python3 tools/wifi-boot78-h4-compare.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/boot78_h4_spec_report.json
```

## 41. Boot 78 实机采样结果：H2 剩余 / WBM / WMAC-RXPCU 17 块与 `799bb82` 对平（`device-verified`，2026-12-14）

> 边界：单次受控实机只读采样（`piano-wifi-q6dump=27 piano-wifi-rxdmadiag=7`，持久 KC `411d2dd5...`、`esp.img` `8052cca3...`），采后立即回刷原镜像，`macos_esp` 已恢复并实机校验为 `1928c8dca66a1eb0d6ac1bc9255853a36d8764220919cfc6de54d0f7a3342840`，平板已干净停在 Android `_a`（`sys.boot_completed=1`）。私有日志：`../muyu-private-dump/boot78-xnu.log`（`254,360 B`, `30c10808...`）与 `boot78-wifi.log`（`112,535 B`, `a0cc60d2...`）。

### 41.1 `799bb82`（`kStockLive[13]=2`）实机生效与 H2+H3（8 差）实证

- **`0x0092123c` 已彻底对齐**：[`tools/wifi-boot77-umac-compare.py`](../tools/wifi-boot77-umac-compare.py) 对平 `boot78-wifi.log`（`before-scan` `47` 行 / `376` 字 / `101` 洞）证实安全字匹配由 Boot 77 的 **`266/275`（9 差）** 提升至 **`267/275`（8 差）**——`0x0092123c` 已如期由 `0x00610070` 变为与 Android 一致的 **`0x00610073`**，仅余 §31 已闭环的 `8` 处非门控差异。
- **扫描与 `rx1_tp`/`rx3_tp` 表现**：`before-scan`（`step 607` `VDEV_CREATE` 后）`dst0_hp=0`；Level 6 被动扫描正常完成（`14` BSS / `16` 管理帧，`after-scan` `dst0_hp=0x000000c0 / tp=0x00000080` = 24 帧，`rx0_tp=rx1_tp=rx3_tp=0`，`rx1/rx3 hp=0x38`、`rx0 hp=0x30`、`0x00944090=0x00060a3f`）；因环境无匹配 AP 于 `step 701` 超时退出，未进 `VDEV_START`/RDDM（无 `fail-state` / `q6dump`）。

### 41.2 17 块 H2 剩余 / WBM / WMAC-RXPCU（257/287 一致，30 处精确差集）

| 域 | 实测 `before-scan` vs Android H2/H4 | 关键实测差异（macOS vs Android） |
| --- | --- | --- |
| H2 剩余 4 块 (`0x00903000..9000`) | `h2_9030c0` **`16/16` 全等**（`0x9f + [0x1f]×8`）；其余 5 差 | **`903000`: `0x20` vs `0x1`**、**`903038`: `0` vs `0x4000`**；`906014/909014`: `0` vs `6`；`909020`: `0x03850cf1` vs `0x02850cd0` |
| WBM/REO 3 块 (`0x00a300c0/4040/8000`) | `7` 洞安全跳过，公共控制块 5 差（含 1 动态时间） | **`a3_00f0`: `0x21` vs `0`**、**`a3_011c`: `0x1a1a0101` vs `0x303`**；**`a3_4074`: `4` vs `0`**；**`a3_8030`: `3` vs `0`**；`a3_8024` |
| MAC0 RXPCU 6 块 (`0x00a8c060..cdc0`) | **`+c384=0x3200`, `+c5a0=[-1×4,1]`, `+ca5c=0x5d0c245e` (`bit31=0`), `+cdd0=0x0703402d`, `+cdd4=0`** 与 Android 一致；6 差 | **`m0_c388`: `0x1000` vs `0`**、**`m0_c4f4`: `0x333` vs `0x300`**、**`m0_c4fc`: `9` vs `0`**、`m0_ca7c`: `0x3c9` vs `0x380`、`m0_cdfc`: `0xa0` vs `0x80`、`m0_c084`: `0x5a4` vs `0x5ac` |
| MAC1 RXPCU 4 块 (`0x00acc060..cdc0`) | `+c384=0x3200`, `+cdd0=0x0703402d`, `+cdd4=0` 与 Android 一致；14 差 | **`m1_c388`: `0x1000` vs `0`**；MAC1 未建 VDEV 致 **`m1_ca5c=0x8d000000` (`bit31=1`)**、`m1_c09c=0x176f0002`、`m1_ca74=0x8000` 与 9 项统计/窗口词未初始化 |

- **结论与纯离线下一步**：`0x00a8ca5c`（MAC0）在 `VDEV_CREATE` 后本已为 `bit31=0` 且 `c384/c5a0/cdd0/cdd4` 全同 Android，却依然不回写 `rx1_tp`/`rx3_tp`；真正新增的实体硬件差集高度收敛为 **`0x00903000/3038`、`0x00a300f0/011c/4074/8030` 与双 MAC `0x00a8c388`/`c4f4`/`c4fc`（+ MAC1 `ca5c..8c` 未开）**，下一步先在 `amss20.bin` 纯离线反汇编这几个精确偏移的写点与门控逻辑。

```sh
python3 tools/wifi-boot78-h4-compare.py --selftest --check --log ../muyu-private-dump/boot78-wifi.log \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/boot78_h4_live_report.json
```

## 42. Boot 78 全部 30 处硬件差集纯离线反汇编闭环（`host-verified`，2026-12-14）

> 边界：`100%` 纯离线静态反汇编与表结构核对（零 `adb`、零重启、零 C++/KC/ESP 改动），围绕 [`amss20.bin`](../../muyu-private-dump/os4040/firmware/kiwi/amss20.bin)、`26` 个已归档 Q6 ROM 窗口、[`kprobe_mmio_init.txt`](../../muyu-private-dump/android-baseline-20261213/kprobe_mmio_init.txt) 与 [`boot78-wifi.log`](../../muyu-private-dump/boot78-wifi.log)，由 [`tools/wifi-boot78-30diffs-xref.py`](../tools/wifi-boot78-30diffs-xref.py) 自动验证。

### 42.1 全 30 处差集的 6 类精确分区与固件/硬件机理（0 项可行动宿主缺陷）

[`kprobe_mmio_init.txt`](../../muyu-private-dump/android-baseline-20261213/kprobe_mmio_init.txt) 对这 **`30`** 个 BAR0 地址的宿主写次数为 **`0`**；全部分为 `6` 类（`2 + 3 + 2 + 5 + 5 + 13 = 30`）：

| 类别 | 数量 | 实测差集（macOS vs Android） | `amss20.bin` / Q6 ROM / `seg13` 关键锚点与定性 |
| --- | --- | --- | --- |
| 1. UMAC W1C 原始中断状态 | `2` | `903000`: `0x20` vs `0x1`; `903038`: `0` vs `0x4000` | `seg11` 仅 `4` 处 `immext(#0xe0903000)`（`0x014be69c/e804/ee18/c9380`）；ISR `0x014be844..50`（bank 0 `r19+#0/+#0x40`）与 `0x014bed88..e0`（bank 14 `r19+#0x38/+#0x78`）仅对使能位 W1C 清零，未使能原始粘滞状态位无害 |
| 2. PMM 休眠历史与醒睡态 | `3` | `906014/909014`: `0` vs `6`; `909020`: `0x03850cf1` vs `0x02850cd0` | `seg7:0x01364e48..fa4`（关联 `seg17` 串 `"_whal_pmm_wlan_pwr_seq_sleep_cmn___RAM"` `@0x01a4a74e`、`"PMM_TOP_AON_INT_RAW_STAT"` `@0x01a4a775`）置 `memw(0xe0906014/9014) \|= 6`；`ROM w_1e53800:0x01e5410c..28` 读 `906020/909020` bit5；Android 闲置态双 MAC 均入过 PMM 休眠且 MAC1 在睡，macOS 冷启未休眠 |
| 3. 双 MAC `+0xc388` 保持表遗漏 | `2` | `m0_c388/m1_c388`: `0x1000` vs `0` | **`seg16:0x0191a754 -> ROM 0x01e54034 -> seg10:0x0141a1f0(0x0185224c) -> ROM w_1e53800:0x01e54040..fc`** 无条件写 `+c384=0x3200` 与 `+c388=0x1000/0x1100`（`amss20.bin` `PF_X` 零其他写点）；**关键实证**：`seg13:0x01517008/20 -> 0x0152bf90`（`1277` 项，由 `0x01889490` 巡检）保存恢复 `+c384/c38c/c390/c398/cdd4` 却**唯独遗漏 `0x00a8c388`**，致 Android PMM 休眠掉电归零而 macOS 保留冷启初值 `0x1000` |
| 4. UMAC/WBM/REO 实时计数/状态 | `5` | `a3_00f0`: `0x21` vs `0`; `a3_011c`: `0x1a1a0101` vs `0x303`; `a3_4074`: `4` vs `0`; `a3_8024`; `a3_8030`: `3` vs `0` | `0x014bfb08` / `0x014c15d8` 读 REO 自由运行计时器 `0xe0a38024`；其余 `4` 字在 `amss20.bin` `PF_X` 零写入；`seg13:0x015293a8..bf90`（`2810` 字）覆盖相邻已对齐配置（`0x00a300d8..f4`、`4040/58/7c`、`8000/50`）与 `8024/8030` 却不含 `00f0/011c/4074` |
| 5. MAC0 RXPCU 只读状态与索引字段 | `5` | `m0_c084`: `0x5a4` vs `0x5ac`; `c4f4/c4fc/ca7c/cdfc` (`0x333/9/0x3c9/0xa0`) | `c4f4/c4fc/ca7c/cdfc` 在 `amss20.bin`/`w_1c20200` 仅读不写（`0x014c86c0`/`0x017a1b5c`）且不在 `0x0152bf90`，与 Android 闲置 MAC1 值（`0x300/0/0x380/0x80`）一致；`+c084` 为 `seg13:0x01528bc8[3]`（`0x014c49bc/e4` 读写、`0x0187186c` 初值 `0x580`），Android 同机双 MAC 亦不同（`0x5ac` vs `0x5ae`） |
| 6. MAC1 未建 VDEV 闲置态 | `13` | `m1_c084/c09c`, `m1_ca5c` (`bit31=1`), `ca60..70`, `ca74=0x8000`, `ca80..8c` | 全 `13` 项 MAC0 等效偏移（`-0x40000`）均在 `0x0152bf90`（`0x01517020 base=0xe0040000`）；`+c09c` (`0x018d3ca0`)、`+ca5c bit31` (`0x01369c14`)、`+ca74` (`0x017a3c68`) 随 VDEV/Reset 激活，且在 Boot 78 已建 VDEV 的 MAC0 上 `12/13` 与 Android 完全对齐 |

### 42.2 全 BAR0 外设审计总结论与未解边界

- **外设控制面审计完结**：结合 §30–41（H2/H3/H4、88 字 RXDMA、`0xe090..0xe095`、WBM/REO/TCL/PMM/CXC 与 PCIe/SMMU/MHI），所有已采集的 BAR0 块（包括 Boot 78 新发现的 `30` 项差集）**未发现任何导致 `rx1_tp`/`rx3_tp = 0` 的宿主配置或 BAR0 缺口**。
- **仍未解决的核心问题**：`rx1_tp`（`0x0147f318`）与 `rx3_tp`（`0x0147f31c`）在硬件消费 `dst0`/`rx3` 并使 `rx0/1/3` 出现 `R0_ST=0x003e0000`（`post-wmi-ready -> post-htt-srng` 跳变）与 `RING_MISC=0x80c0 -> 0x8040` 后仍恒为 `0` 这一根本现象**仍未解决**；当前问题边界已彻底脱离已知 BAR0 静态配置，集中在 **Q6 内部 SRAM（`0x0147f300..0x0147f340`、`rx_ring[1].hw`、`post-htt-srng` 至首帧到达期间状态机与 Q6 ROM `tp_addr` 片上写回通路）**，后续需围绕未采样 Q6 ROM/SRAM 运行期行为制定最小化新采样方案后再授权上机。

```sh
python3 tools/wifi-boot78-30diffs-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/boot78_30diffs_report.json
```

## 43. Q6 `tp_addr` 写回通路、`0x0147f300` 池与 `R0_ST` 预取状态机纯离线闭环（`host-verified`，2026-12-14）

> 边界：`100%` 纯离线静态反汇编与跨启动定量分析（零 `adb`、零重启、零 C++/KC/ESP 改动），由 [`tools/wifi-q6-tp-r0st-xref.py`](../tools/wifi-q6-tp-r0st-xref.py) 自动核验，覆盖 [`amss20.bin`](../../muyu-private-dump/os4040/firmware/kiwi/amss20.bin)、Q6 ROM 窗口（`w_c94400`/`w_e54800`/`w_f2c000`/`w_1c20200`）、Android `s_rxhw.bin`/`h_r0_*.bin`/`probe_hram_tp`/`tp_t0`/`s_tp_*` 与 Boots `73/74b-r1/75/76/78` 日志。

### 43.1 `R0_ST`（`R0 + 0x0c`）硬件预取 FIFO 状态机定量闭环

- **精确硬件公式与 FIFO 参数**：所有 RXDMA 源环的 `R0_ST` 均满足 `lo16 = (HP - PF_PTR) mod RING_SIZE`（未预取字数）与 `hi16 = (RING_SIZE - ENTRY_SIZE) - lo16`（恒有 `hi16 + lo16 == RING_SIZE - ENTRY_SIZE`）。Android `h_r0_rx2m0.bin`（`size=0x2000`, `st=0x00201fde`）与 `h_r0_rx4m0.bin`（`size=0x0800`, `st=0x002007de`）同 Boot 73/76 一致，证实硬件预取 FIFO 深度为 **`0x20` 字（16 项）**、半满补取水线为 **`0x10` 字（8 项）**，并由 `0xe0944078` bit 0 门控。
- **跨阶段与跨 4 次启动证实硬件主动消费并续取 `rx1`/`rx3`**：

| 采样点 / 启动 | 消费帧 (`dst0_hp/8`) | `rx0_tp` / `rx1_tp` / `rx3_tp` | `rx1` (`hp`, `st`, `misc`) | 推算 `PF_PTR` / FIFO 存量 (`in_fifo`) | 机理定性 |
| --- | ---: | --- | --- | --- | --- |
| `boot76/78` `post-wmi-ready` | `0` | `0 / 0 / 0` | `0x18, 00260018, 80c0` | `PF=0, in_fifo=0` | `4078=0x20` 预取器关闭 |
| `boot76/78` `post-htt-srng` | `0` | `0 / 0 / 0` | `0x18, 003e0000, 80c0` | `PF=0x18, in_fifo=0x18` | `4078=0x21` 使能即预取全部 12 项（同 Android） |
| `boot73` (`step 637`) | `4` | `0x08 / 0 / 0` | `0x20, 00360008, 80c0` | `PF=0x18, in_fifo=0x10` | `IDLE` 下仍现 `rx1_tp=0` |
| `boot75` (`line#845`) | `21` | `0x2a / 0 / 0` | `0x3e, 003c0002, 8040` | `PF=0x3c, in_fifo=0x12` | 越过 `0x18` 多续取 `+0x24` 字（第 30 项未取） |
| `boot74b-r1` (`line#845`) | `24` | `0x30 / 0 / 0` | `0x3e, 003e0000, 8040` | `PF=0x3e, in_fifo=0x0e` | 越过水线补齐第 31 项 |
| `boot76` (`line#845`) | `27` | `0x36 / 0 / 0` | `0x3e, 003e0000, 8040` | `PF=0x3e, in_fifo=0x08` | 全部 31 项均已进入 FIFO |

- **结论**：`post-wmi-ready → post-htt-srng` 的 `00260018 → 003e0000` 属 `100%` 正常预取行为，且 Boot 75 `PF_PTR=0x3c` 直接量化证明 RXDMA 硬件内部消费者指针确已沿 `rx1`/`rx3` 前进并触发跨半满续取。

### 43.2 `HAL_SRNG` 全虚表（`44` 槽）、`tp_addr` 建环/读写链与 `s_rxhw.bin` 920 字逐字对平

- **`0x0141d000..bc` 全 `44` 槽与 ROM/RAM 指令链**：扫描证实 `HAL_SRNG` 虚表含 `44` 个非零函数指针（`41` ROM + `3` RAM 补丁 `0x014c604c`/`0x014c609c`/`0x014c602c`）。`w_c94400:0x01c9488c` 经 `0x01e43ff0` 分配 4 B 影子槽并清 0（RAM `16` 处 + ROM `0x01c944dc`）；`0x014c602c → 0x01f2c348` 经 `0x01e4689c`（`MSB=0x10`）写 `R0+0x1c/20`（`TP_ADDR`）、`+0x3c=0`、`R0+0x10 bit15` 及 `0x01e54c98`（`+0x30/+0x34`）。全 `HAL_SRNG` 对 `*tp_addr` 的唯一软件写点为 `w_e54800:0x01e54ee4`（仅复位清 `#0`），`0x01e55570` 仅只读并缓存至 `srng+0x6e`。
- **`s_rxhw.bin` `920/920` 字、18/18 `R0` 与 `rx3buf`/`dst0` 对平**：Android `s_rxhw.bin`（3,680 B = `920` 字）与 Boot 76 `q6dump rxhw` 逐字比对仅见 `38` 处运行态指针/锁或宿主 IOVA/MSI 差异，**`0` 处静态配置差异**；`rx0`/`rx1`/`rx3` 全部 `18/18` 非洞 `R0` 字逐位相等，且 Boot 76 `rx3buf[0..11]`（`0x00000061`, `+0x20=0x1234xxxx`, `W1=0xe0xx0410`）与 `dst0[0..26]`（`0x014a9880..e00`, `W1=0xe1xx0410`）均与 Android 一致。

### 43.3 `0x0147f300..0x0147f33f` 全池、单帧写回实证与未解边界

- **同 32 B 缓存行对照与零批处理单帧写回**：Boot 75/76 `q6dump hram @0147f340 = 0x0147f344` 证实顺序 4 B 分配池，且同一 **32 B SRAM 行（`0x0147f300..1f`）**内非 RXDMA 槽 `0x0147f308=0x14` 与 `0x0147f30c=0x2a/0x36` 均正常写回（排除缓存行/总线一致性故障）；Android `probe_hram_tp -> tp_t0` 证实 **单帧**即触发 `rx0/1/3/dst0` 同步 `+2/+2/+2/+8` 写回（无 `cint0` 4 批门控）。
- **未解核心与下一步精确诊断目标**：`rx1_tp`/`rx3_tp` 恒为 `0` **仍未解决**；在硬件已续取 `rx1`/`rx3` 且 `R0/ctl/SMMU` 全同 Android 的前提下，下一步最高区分度诊断为读取 Q6 内部 `R2.tp`（`0xe094301c`/`0xe0943054`，由 `amss20.bin` `0x014c5ca4` 转存至 `0x01564ec0`、`0x014c4ad0`/`0x01c20d90` 直接读取，区别于始终返回 0 的 PCIe BAR0 侧读数）以判定“内部 `R2.tp` 已前进而唯独缺 `TP_ADDR` DMA 写回”或“`R2.tp` 未退休”，并复核冷启 `44` 环全集与当前子集差异。

```sh
python3 tools/wifi-q6-tp-r0st-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/q6_tp_r0st_report.json
```

## 44. Boot 79 离线准备：默认关闭 `piano-wifi-q6peek=1` 与 `piano-wifi-dp-full23=1`（`host-verified`，2026-12-14）

> 边界：`100%` 纯离线编码、单元测试、离线持久 KC 构建与镜像打包归档（**未刷机、未重启平板、`macos_esp` 未改动**）；`piano-wifi-q6peek` 与 `piano-wifi-dp-full23` 均默认关闭（`0`），不改变默认启动路径。

### 44.1 默认关闭 `piano-wifi-q6peek=1`（`QMI 0x0030` Q6 侧实时快照）

- **动机与 `amss20` 依据**：§43 揭示 `0x014c5ca4 → 0x01564ec0` 仅由 PMM 休眠/唤醒触发，冷启 macOS RDDM 必全 0，且 PCIe BAR0 读 `R2_TP` 恒为 0；核验 [`amss20.bin`](../../muyu-private-dump/os4040/firmware/kiwi/amss20.bin) `0x018c6e68` 与 [`manifest.json`](../../muyu-private-dump/android-rxdma-hwio-20261213/manifest.json) 证实 `mem_type=0x0c` 需传 `offset=0x00943000`（Q6 `0xe0943000..7f`, `128 B`）而 `mem_type=0x25` 透传全 32 位 VA（`0x0147f300..3f`, `64 B`）。
- **状态机与采样点**：[`WifiWlfw.h`](../drivers/soc/wifi/PianoWifi/WifiWlfw.h) 新增 `wlfwStartAthdiagRead` / `wlfwCancelAthdiagRead`，并在 `wlfwReceive` 的 `kWlfwStepDone` 分支仅在 `athdiagActive` 时匹配同 `transaction` 的 `kWlfwAthdiagRead` 响应（不扰动 `step`/`error`）；[`PianoWifi.cpp`](../drivers/soc/wifi/PianoWifi/PianoWifi.cpp) 新增 `q6PeekRead` / `dumpQ6Peek`，在 `before-scan`、`after-scan` 与 `fail-state` 同步采样并输出 `summary`，可直接二分支裁定：`R2.tp != 0 && tp_area == 0`（纯 `TP_ADDR` DMA 写回阻塞） vs `R2.tp == 0 && tp_area == 0`（仅预取未退休），且在 `step 701` 无 RDDM 退出时仍可直接拿回实时 `tp_area`。

### 44.2 默认关闭 `piano-wifi-dp-full23=1`（`23` 环冷启 + `CE4_SRC=256`）与主机回归

- **冷启全环对齐**：在不改动 [`WifiHw.h`](../drivers/soc/wifi/PianoWifi/WifiHw.h) 默认常量（`kDpTclMaxRings=3`、`kDpReoDstRings=4`、`kCeHostPipes[4]=32`）及 `kShadowRingsPlanned[36]` 影子槽位表的前提下，[`WifiCe.h`](../drivers/soc/wifi/PianoWifi/WifiCe.h) 支持 `cePlan(..., ce4Full256)` 将 `CE4_SRC` 从 `32` 扩至 `256`（`0x40000`），[`WifiDp.h`](../drivers/soc/wifi/PianoWifi/WifiDp.h) 支持 `dpPlan(..., full23)` 追加 `TCL4`（`0x00a44a68/0x00a46018`, `1024` 项）、`WBM2SW5`（`0x00a35060/0x00a370f0`, `1024` 项, `rid=133`）与 `REO2SW5..8`（`0x00a386c4..882c`, `2048` 项, `rid=5..8`），补齐为 `23` 个主机 DP 环。
- **主机测试与离线验证**：[`qmi_host.cpp`](../drivers/soc/wifi/PianoWifi/tests/qmi_host.cpp)、[`dp_host.cpp`](../drivers/soc/wifi/PianoWifi/tests/dp_host.cpp) 与 [`wmi_host.cpp`](../drivers/soc/wifi/PianoWifi/tests/wmi_host.cpp) 新增端到端测试；**`14/14` 主机测试 + `4/4` ASan/UBSan（`wmi`/`sta`/`dp`/`ba`）**、`wifi-flow-audit.py`、[`tools/wifi-boot79-q6peek-compare.py`](../tools/wifi-boot79-q6peek-compare.py)（`--selftest --check` 对平 `amss20` `0x018c6e68`、`h_r2_b`/`s_tp_b` 与 `kprobe_mmio_init.txt` `full23_specs=7`，`--out` 拒写仓内返回 `rc=2`）与全历史 `xref` / `boot-matrix` 全部通过。

### 44.3 离线持久 KC 与 Boot 79 镜像归档（待授权上机）

- **离线持久 KC（提交 `1ecb6fb` 纯净分离工作树构建）**：归档于 `../muyu-build/boot79-q6peek-dp23-offline/`，`78 entries and 321 private segments; all requested bundles present`，`PianoWifi`（`856 pointers`）与 `PianoWifiEthernet`（`1675 pointers`, `0 problem slots`），`kernelcollection-persistent.bin` SHA-256 为 `c2e89c50ed9857c791f4cfe032e35c5d542dcb5e45a24ad581ab3f26c5a083a7`。
- **离线 `Boot 79` 镜像包**：归档于 `../muyu-build/boot79-q6peek-dp23/image/`（在 Boot 74b 参数上设 `piano-wifi-q6dump=27 piano-wifi-rxdmadiag=7 piano-wifi-q6peek=1`，默认保持 `dp-full23=0` 以单变量隔离 `q6peek`，同份 KC 已编译支持 `dp-full23=1`）；稀疏往返与 bundle 校验全通过：`esp.img` `a1b80dde0304a2d57a5975256f1a59d146433e0e816410878673589fb0f82693`、`esp.simg` `ca883889c54a88cc7e6b3074821b3b0acc34091f155fb75ce4817174e6f6c76c`、`BOOT.BIN` `ade29878a280be10ff90ad10dcef250b6d5e607a21817b1c43ec574605a2a18b`、`boot-esp-persistent.img` `32b43a7cadbe4fca4b308732e2961f79672b8f1d324995479e58b2bc48910899`。

```sh
python3 tools/wifi-boot79-q6peek-compare.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/boot79_q6peek_spec_report.json
```

## 45. Boot 79 `q6peek`（`QMI 0x0030`）实机采样结果与新关键反常（`device-verified`，2026-12-14）

> 边界：在用户明确授权下执行单次受控实机（`boot79`：`piano-wifi-q6peek=1`, `dp-full23=0`），测后立即执行 `restore` 恢复 `macos_esp` 至原 `1ace86fd9f290fe048f29134af7585a052f0a8d84e7c04eb80e38afd78cf18c7` 并在 Android `_a`（`sys.boot_completed=1`）实机核对完整 SHA-256。

### 45.1 `q6peek before-scan` / `after-scan` 实测数据与对比

| 阶段 | Q6 位置 / 语义 | Android 基线 (`h_r2*` / `s_tp_*`) | Boot 79 (`q6peek`, `2 ms` `rc=0`) |
| --- | --- | --- | --- |
| `before-scan` | `r2`: `rx1`/`rx0`/`rx3`/`dst0` | `0x14/0x3c`, `0x2e/0x1e`, `0x2c/0x14`, `0x50/0x50` | `0x18/0`, `0x10/0`, `0x18/0`, `0/0` |
| `before-scan` | `tp @0147f300` (`f308/rx0/rx1/rx3/dst0`) | `0x50/0x1c/0x3a/0x12/0x48` | `0/0/0/0/0` |
| `after-scan` | `r2 @e0943000` (`rx1`/`rx0`/`rx3`/`dst0`) | `0x14/0x3c`, `0x04/0x34`, `0x2c/0x14`, `0x50/0x50` | `0x38/0`, **`0x30/0`**, `0x38/0`, `0xc0/0x80` |
| `after-scan` | `tp @0147f300` (`f308/rx0/rx1/rx3/dst0`) | `0x168/0x26/0x30/0x08/0x20` | **`0x14`/`0x20`/`0`/`0`/`0xc0`** |

### 45.2 关键实证与新收敛边界

- **`QMI 0x0030` 通道彻底打通且无需 RDDM 即可读 `tp_area`**：Boot 79 扫描完成（`13` BSS，`24` 帧）后于 `step 701` 无 AP 退出，`q6peek` 在 `before-scan` 与 `after-scan` 均用 **`2 ms`**、零错包取回 Q6 `0xe0943000`（`128 B`）与 `0x0147f300`（`64 B`）；`before-scan` H2+H3（`267/275`）与 H4（`257/287`）与 Boot 78 一致。
- **新关键反常——Q6 HWIO 侧 `rx0 R2.tp`（`0xe094302c`）亦读 `0`**：按 `wifi-boot79-q6peek-compare.py` 二分支规则，`rx1`/`rx3` 在 Q6 `R2.tp` 与 SRAM 均为 `0`（形式上命中 `branch_b_r2_tp_never_retired_prefetch_only`）；**但对照组 `rx0` 已向 SRAM `0x0147f30c` 正常 DMA 写出 `0x20`（`16` 帧），却在 Q6 侧直读 `0xe094302c` 仍返回 `0x00000000`**（而 Android `h_r2_b.bin` 可经完全相同的 `QMI 0x0030 mem_type=0x0c` 读出 `0x00000034`）。
- **结论边界**：(1) 确认 `rx0`/`rx1`/`rx3` 的 `R2+4`（`TP`）寄存器在 macOS 扫描态通过 `0xe09430xx` HWIO 读取时均返回 `0`（仅 `dst0` `0xe0943070/74=0xc0/0x80` 非零），因此单靠 `0xe094301c/54==0` 不能再当作“RXDMA 未退休 `rx1`/`rx3` `R2.tp`”的充要判据；(2) `rx1_tp=rx3_tp=0` **仍未解决**，下一步应先纯离线核查 `amss20.bin` 中 RXDMA `R2+4`（`TP`）硬件读出差异的根因（为何 Android `QMI 0x0030` 可读非零而 macOS 连已工作的 `rx0` 都读 `0`），再决定是否试开已编译就绪的 `piano-wifi-dp-full23=1`。

```sh
python3 tools/wifi-boot79-q6peek-compare.py --selftest --check \
  --log ../muyu-private-dump/boot79-wifi.log \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/boot79_live_report.json
```

## 46. Boot 79 纯离线深度闭环：SRC `R2+4` 语义、`0x0147f300` 全 16 槽与扫后 8 帧滞后 + Boot 79b (`dp-full23=1`) 离线打包（`host-verified`，2026-12-14）

> 边界：`100%` 纯离线收口（**零 `adb`、零刷机、零重启平板、`macos_esp` 未改动**），基于 [`amss20.bin`](../../muyu-private-dump/os4040/firmware/kiwi/amss20.bin)、[`android-rxdma-hwio-20261213`](../../muyu-private-dump/android-rxdma-hwio-20261213/manifest.json)、21 份 Android `tp` 抓包与 Boot 73–79 全部实机日志；所有结论严格区分**已证实**与**推断/未证实**。

### 46.1 SRC `R2+4`（`TP`）冷启 vs Android PMM WoW 机理闭环（已证实）

- **推翻“Q6 HWIO 侧 `R2+4` 实时反映源环消费”假设**：Boot 79 `after-scan` 中，连已正常向 SRAM `0x0147f30c` 写出 `0x20`（`16` 帧）的 `rx0`，在 `QMI 0x0030` 直读 `0xe094302c` 仍返回 `0x00000000`；而同轮 Android 基线 `h_r2.bin` vs `h_r2_b.bin` 经同通路却读得 `rx1=(0x14,0x3c)`、`rx3=(0x2c,0x14)`、`rx0=(0x2e,0x1e)->(0x04,0x34)`。
- **双重实证证明原因为 PMM 休眠保存/唤醒恢复（非硬件实时更新）**：
  1. **Android `h_r2` vs `h_r2_b` 与 `s_tp_a/b` 解耦**：[`manifest.json`](../../muyu-private-dump/android-rxdma-hwio-20261213/manifest.json) 与 [`dmesg-post.txt`](../../muyu-private-dump/android-rxdma-hwio-20261213/dmesg-post.txt) 证实 `11:53:xx` 内共发生 `17` 次 PMO WoW/唤醒事件；在 `h_r2`（`11:53:35.214`）与 `h_r2_b`（`11:53:45.148`）之间恰有 **`5` 轮休眠（`drv wow`）+ `5` 次唤醒（`Host wakeup`，末次距 `h_r2_b` 仅 `41.27 ms`）**。其间 `rx1`/`rx3` SRAM `s_tp_a -> s_tp_b` 已从 `0x3a/0x12` 推进至 `0x30/0x08`，而 HWIO `h_r2 -> h_r2_b` 上 `rx1`/`rx3` 恰好停在完全一致的 `(0x14,0x3c)` / `(0x2c,0x14)`，同时 `rx0` 推进 `38` 项并仍严守 `(hp - tp) mod 0x40 == 0x10`（`0x2e-0x1e` → `0x04-0x34`），`rx2` 推进至 `(0xbbc, 0xbbe)`（与 `s_tp_b +0x38=0xbbe` 对平）。
  2. **`amss20.bin` PMM 寄存器恢复表与反汇编证实**：描述符 `@0x01517068` 指向表 **`0x0152d3b8`**（共 `0x117 = 279` 项），完整囊括全 **32** 个 RXDMA `R2` 寄存器（`0x00943000..0x00943084`，不含 `0x10/14`）；`0x014c5dc8`（PMM 休眠前）调用快照器 `0x014c5ca4` 并尾跳 `0x014c5e74 -> 0x01e27618`，`0x014c5e7c`（PMM 唤醒后，校验 `0xe0b50230` bit8 与 `0xe09425a0==0`）调用 `0x014c5c9c -> 0x01e2769c` 写回 `R2` 并跳 `0x014c5ca4`。
- **结论边界**：WCN7850 SRNG 源环的硬件 `R2+4`（`TP`）寄存器在正常运行期不随单帧消费更新，仅由建环初值（`=0`）与 PMM 唤醒恢复（`HAL_SRNG`/Q6 固件）软件回填；macOS 处于无 WoW 休眠/唤醒的首次冷启动，故工作环 `rx0` 与停滞环 `rx1`/`rx3` 在 Q6 HWIO 侧 `R2+4 == 0` 均属正常基线。

### 46.2 `0x0147f300..0x0147f33c` 全 16 槽归属表与 `0x0147f308=0x14` 闭环（已证实）

| `0x0147f3xx` | 归属环 / 逻辑名 | 对平依据（`s_rxhw` / `amss20` / Android） | R0 / R2 (`Q6` 基址) | Android `21/21` / Boot 75/76/79 值 |
| --- | --- | --- | --- | --- |
| `+0x00` / `+0x04` | 非 RXDMA（`0x28` 字长或 `8` 字环组、`MAC0/1`） | `01c9488c` 分配槽先于 `0x0147f308`；Android `0x188->0x1a8`（差 `0x20`）、`+0x04=0` | 待按需求追踪具体模块 | macOS `0 / 0`；Android `0x188..1a8 / 0` |
| **`+0x08` / `+0x10`** | **WMAC0 / WMAC1 DST 环**（`0x280` 字 = `32 × 0x14`） | **`0x01893620..3770` (`0x018936c4 -> 0x01c9488c`)**：`r2=#0x280`，写 `r23+#0x28`（DST `hp_addr`） | `R0=mac+0x17668`、`R2=mac+0x1a14c`、`ctl=+0x17660` | Android **`21/21`** 为 `0x14` 整倍；Boot `75/76/79` **`0x14 / 0`**（1 项） |
| `+0x0c` / `+0x14` | `rx0.m0` / `rx0.m1`（`RX_SRC_RING_LOCAL_STATUS`） | `s_rxhw.bin` `0x015189f8` / `0x01518a90` | `e0942258/3028`、`e09422d0/3030` | Android 随 `dst0` 推进；macOS `rx0.m0=0x20..36` |
| `+0x18` / `+0x24` | `rx1.m0` / `rx1.m1`（`RX_SRC_RING_LOCAL_PKT`） | `s_rxhw.bin` `0x01518b28` / `0x01518bc0` | `e0942168/3018`、`e09421e0/3020` | Android 活跃推进；macOS **`0 / 0`** |
| `+0x1c` / `+0x28` | `rx3.m0` / `rx3.m1`（`RX_SRC_RING_LOCAL_DESC`） | `s_rxhw.bin` `0x01518d88` / `0x01518e20` | `e09424b0/3050`、`e0942528/3058` | Android **`21/21` `rx3_tp == dst0_hp/4`**；macOS **`0 / 0`** |
| `+0x20` / `+0x2c` | `dst0.m0` / `dst0.m1`（`RX_DEST_RING_FW_DEST`） | `s_rxhw.bin` `0x01519250` / `0x015192e8` | `e0942690/3074`、`e0942708/307c` | `dst0_hp = 8 × 帧数`（Boot 79 `after-scan` `0xc0`） |
| `+0x30` / `+0x34` | 未使用/空闲槽（或同池非活跃环） | Android 全部 `21/21` 样本恒 `0` | — | Android/macOS 恒 `0 / 0` |
| `+0x38` / `+0x3c` | `rx2.m0` / `rx2.m1`（主机 `4096` 缓冲源环） | `s_rxhw.bin` `0x01518c58` / `0x01518cf0` | `e0942000/3000`、`e0942078/3008` | Android 活跃（与 `R2+4` 对平）；macOS `0 / 0` |

### 46.3 `after-scan` 8 帧滞后跨启动定量对照（Boot 73–79，已证实）

- **全 `8/8` 扫后样本同律**：[`tools/wifi-boot79-r2tp-lag-xref.py`](../tools/wifi-boot79-r2tp-lag-xref.py) 核验 Boot `73b, 74a, 74b, 74b-retry1, 76, 77, 78, 79` 共 `8/8` 份 `after-scan` 快照，**无一例外**满足 `dst0.hp - dst0.tp == 0x40`（恰好 `8` 帧未由 Q6 收割）、`rx0.hp == (0x10 + dst0.tp/4) mod 0x40` 及 `rx1.hp == rx3.hp == (0x18 + dst0.tp/4) mod 0x40`（因 FW 仅在收割 `dst0` 后回补 `rx0/1/3`），且实测 `boot76/77/78/79` 上 **`0x00944078` 均在 `before-scan=0x21 → after-scan=0x01`**（bit 5 清零）。
- **Boot 79 `rx0_tp=0x20` vs `dst0_hp=0xc0` 差 `8` 帧的定性**：Boot 79 `after-scan` 无 RDDM 退出前采得 `rx0_tp = 0x20`（`= dst0.tp/4`，滞后 `dst0.hp/4 = 0x30` 整 `8` 帧 / `0x10` 字即 `rx0` 全池 8 缓冲深度）；而具有完全相同 `after-scan`（`dst0=0xc0/0x80`）的 Boot `73b`/`74a`/`74b-retry1` 及 Boot `76`（`0xd8/0x98`）进入 `VDEV_START` 后，在 **零新空口帧进入 `dst0`** 的条件下把余下 `8` 帧收割完（`dst0.tp == dst0.hp`，`4078` 恢复 `0x21`、`rx0 pf empty=1` 仅见于 `74b-r1`/`76`，Boot 75 `empty=0` 仍已更新），**`6/6` RDDM 启动中 `rx0_tp` 均追平 `dst0_hp/4`（`0x30`/`0x36`）**。同期 `rx1_tp`/`rx3_tp` 在 `after-scan`（已收割 `16` 帧）与 RDDM（全 `24/27` 帧收割完且 `4078=0x21`）**全程保持 `0x00000000`**，排除该 8 帧滞后现象为 `rx1`/`rx3` 故障机理。

### 46.4 Boot 79b (`dp-full23=1 q6peek=1`) 纯离线打包归档（`host-verified`，未上机）

- 复用 `1ecb6fb` 已验证的离线持久 KC `../muyu-build/boot79-q6peek-dp23-offline/kernelcollection-persistent.bin`（SHA-256 `c2e89c50ed9857c791f4cfe032e35c5d542dcb5e45a24ad581ab3f26c5a083a7`，免重编 KC），在 Boot 79 参数基础上仅叠加 `piano-wifi-dp-full23=1`（开齐 `23` DP 环与 `CE4_SRC=256`，保留 `q6peek=1`）离线打包归档至 `../muyu-build/boot79b-dp-full23/image/`（脚本 `pack.py`、`run.zsh`、`readlog.py` 已就位，**未触碰平板 / `macos_esp` 仍为 `1ace86fd...`**）：
  - `esp.img`: `09ac6ee883167419e64dfbee2504e29c18261aa64d54c93686eca529170bcbc8`
  - `esp.simg`: `20573898a559df9551e7b87202d4210807f2aae81a28e917f2e7f7d9d2a74596`（稀疏往返核对全一致）
  - `BOOT.BIN`: `ab92068f18ca4fca889333dc239460c723ecb0abbb3af2795f35496361d85aba`（含 `piano-wifi-q6peek=1 piano-wifi-dp-full23=1`）
  - `boot-esp-persistent.img`: `32b43a7cadbe4fca4b308732e2961f79672b8f1d324995479e58b2bc48910899`

```sh
python3 tools/wifi-boot79-r2tp-lag-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/boot79-r2tp-lag-xref.json
```

## 47. Boot 79b (`dp-full23=1 + q6peek=1`) 实机采样结果（`device-verified`，2026-12-14）

> 边界：在用户明确授权下执行单次受控实机（`boot79b`：`piano-wifi-q6peek=1 piano-wifi-dp-full23=1`，复用同份 KC `c2e89c50...`、`esp.img` `09ac6ee8...`），测后立即执行 `run.zsh restore` 恢复 `macos_esp` 至原 `1ace86fd9f290fe048f29134af7585a052f0a8d84e7c04eb80e38afd78cf18c7` 并在 Android `_a`（`sys.boot_completed=1`）实机核对完整 SHA-256。

### 47.1 Boot 79 (`dp-full23=0`) vs Boot 79b (`dp-full23=1`) 单变量对照

| 观测维度 | Boot 79 (`dp-full23=0`) | Boot 79b (`dp-full23=1`) | 判定 |
| --- | --- | --- | --- |
| `CE4_SRC` / 主机 DP 环数 | `ce4=32`, `17` 环 (`485` phase1 写) | **`ce4=256`**, **`23` 环 (`508` phase1 写)** | `TCL4`/`WBM2SW5`/`REO2SW5..8` 与 `CE4=256` 实机生效 |
| `before-scan` H2+H3 / H4 | `267/275` (`47` 行), `257/287` (`37` 行) | `267/275` (`47` 行), `257/287` (`37` 行) | H2+H3 零新增差；H4 仅运行计数差 |
| 扫描与退出 | `13` BSS, `step 701` 无 AP 退出 (`10023 ms`) | `13` BSS, `step 701` 无 AP 退出 (`10011 ms`) | 零回归 / 零 SMMU 或 WMI 异常 |
| `after-scan` `r2 @e0943000` | `rx1=38/0, rx0=30/0, rx3=38/0, dst0=c0/80` | `rx1=38/0, rx0=30/0, rx3=38/0, dst0=c0/80` | 与 Boot 79 逐字一致 |
| `after-scan` `tp @0147f300` | `0x14 / 0x20 / 0 / 0 / 0xc0` | **`0x14 / 0x20 / 0 / 0 / 0xc0`** | **`rx1_tp=rx3_tp=0` 未变，排除 `dp-full23` 单因** |

### 47.2 收敛结论

- **已证实排除**：在保持相同 KC 与其余参数不变的单变量实机对照下，同时将 `CE4_SRC` 从 `32` 扩至 `256` 并补齐主机侧全部 `23` 个 DP 环（`TCL4`、`WBM2SW5`、`REO2SW5..8`）完全无报错运行，却对 `rx1_tp`/`rx3_tp` 写回无任何改变；由此正式排清主机侧 `17` 环 vs `23` 环与 `CE4=32` vs `256` 为 `rx1_tp=rx3_tp=0` 根因，[`WifiHw.h`](../drivers/soc/wifi/PianoWifi/WifiHw.h) 保持默认 `dp-full23=0`。

```sh
python3 tools/wifi-boot79-q6peek-compare.py --selftest --check \
  --log ../muyu-private-dump/boot79b-wifi.log \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/boot79b_live_report.json
```

## 48. Boot 79b 后纯离线全量收口：4 处剩余 RXDMA R2 环、665 项非影子 BAR0 写差集、QMI/HRAM 簇与下一步最小收窄（`host-verified`，2026-12-14）

> 边界：`100%` 纯离线收口（**零 `adb`、零刷机、零重启平板、`macos_esp` 保持 `1ace86fd...` 不变**，零 C++/KC 改动），基于 [`amss20.bin`](../../muyu-private-dump/os4040/firmware/kiwi/amss20.bin)、[`w_1e53800.bin`](../../muyu-private-dump/android-q6rom-rxdma-20261213/w_1e53800.bin)、[`kprobe_mmio_init.txt`](../../muyu-private-dump/android-baseline-20261213/kprobe_mmio_init.txt)、[`ipc_logs_pre.txt`](../../muyu-private-dump/android-baseline-20261213/ipc_logs_pre.txt)、`boot76/79b-wifi.log` 与 `android-rxdma-hwio-20261213` / `android-athdiag-scan-20261213`，全部结论由 [`tools/wifi-boot79b-offline-closure-xref.py`](../tools/wifi-boot79b-offline-closure-xref.py) 固化验证，严格区分**已证实**与**推断 / 仍未知**。

### 48.1 `q6peek r2` 其余 `4` 处未映环完整定位（已证实）

| R2 (`+0x00`) | R0 基址 | 官方环定位与双向调用点（`w_1e53800` / `amss20` / `s_rxhw`） | Boot 79b 扫后 | Android (`h_r2 -> h_r2_b`) |
| --- | --- | --- | --- | --- |
| `0xe0943048` | `0xe0942438` | `WBM2RXDMA_DESC_RING`（HW-to-HW：ROM `0x01e5426c` 配 SRC `tp_addr=0xe0a3709c`；`amss20` `0x014ca838..8c` 配 WBM DST `hp_addr=0xe0943048`） | `0x70 / 0x0` | `0x40/0x42 -> 0x40/0x4c` |
| `0xe0943060` | `0xe09425a0` | `RXDMA2REO_CMD_RING`（HW-to-HW：ROM `0x01e54208 -> 0x01e54210(r1=0)` 配 DST `hp_addr=0xe0a3b000`；`amss20` `0x01888c44` 配 REO SRC `R0=0xe0a3807c, tp_addr=0xe0943064`） | `0x0 / 0x0` | `0x100/0x100 -> 0x128/0x128` |
| `0xe0943068` | `0xe0942618` | `RX_DEST_RING_HOST_DEST`（`RXDMA_ERR_DST`，`s_rxhw.bin slot[18]` `r2=0xe094306c`） | `0x0 / 0x0` | `0x0 / 0x0 -> 0x0 / 0x0` |
| `0xe0943080` | `0xe0942780` | `RXDMA2WBM_REL_RING`（HW-to-HW：ROM `0x01e542bc -> 0x01e54210(r1=1)` 配 DST `hp_addr=0xe0a37030`；`amss20` `0x014ca89c` 配 WBM SRC `R0=0xe0a3455c, tp_addr=0xe0943084`） | `0x0 / 0x0` | `h_r2` 止于 `307c`（`s_rxhw` 对平） |

- **已证实**：macOS 被动扫描尚未产出待 REO 重排或 WBM 释放的数据 MSDU，`0xe0943060`/`3068`/`3080` 保持 `0/0` 与 `WBM2RXDMA` `0x70/0x0`（冷启 HW-to-HW 供给）均属正常现象，排除 `4` 处未映环为 `rx1_tp`/`rx3_tp=0` 盲区。

### 48.2 `kprobe_mmio_init.txt` 全量 `665` 项非影子 BAR0 写 vs Boot 79b (`dp-full23=1`) 逐项对平（已证实）

- **全量分布（已证实）**：Android [`kprobe_mmio_init.txt`](../../muyu-private-dump/android-baseline-20261213/kprobe_mmio_init.txt) 共 **`687`** 个唯一偏移 = **`22`** 项页 0 影子偏移（`< 0x1000`） + **`665`** 项非影子偏移（`224` CMEM PPT `0x113000..dfc` + `123` CE `0x1b80000..f40c` + `167` REO `0xa38000..b0ac` + `94` WBM `0xa34040..70f4` + `57` TCL `0xa44020..601c`）。
- **逐项切分（`0` 项未解释缺漏）**：[`PianoWifi`](../drivers/soc/wifi/PianoWifi/WifiDp.h) Boot 79b（`dp-full23=1`）已直接覆盖 **`561 / 665`**；剩余 **`104`** 项完全收敛为以下 `3` 组：
  1. **`54` 项 SRNG MSI1/MSI2 地址高低字**：均写 `0x98000040` / `0x100`（Android MSI 门铃地址，`PianoWifi` 为纯轮询设 `0`）；
  2. **`48` 项 SRNG MSI 数据 / MSI2 使能 / 中断阈值（`INT_SETUP`）**：WBM2SW `12` 项（含 `0xa34e58/5c/68` 等、`0x2000c000`）、REO2SW/REO_ST `21` 项（含 `0xa38534/38/44` 等、`0x40009000`）与 CE `15` 项（`0x1b80050`, `0x1b83040/50/a8/ac`, `0x1b85040/50/a8/ac`, `0x1b86050`, `0x1b88050`, `0x1b8f040/50/a8/ac`）；
  3. **`2` 项纯发送路径 TCL Bank 配置**：`0x0a4408c = 0x204` 与 `0x0a44090 = 0x404`（对应 `kDpTclBankConfig`）。

### 48.3 `rx0` vs `rx1`/`rx3`、`dst0`/`rx3buf`、QMI 其余项与 Boot 76 HRAM `55` 簇收口（已证实 / 推断）

- **`s_rxhw`、`R0` 与 `ctl88` 全项对照（已证实）**：Android [`s_rxhw.bin`](../../muyu-private-dump/android-rxdma-hwio-20261213/s_rxhw.bin) 中 `rx0.m0`/`rx1.m0`/`rx3.m0` 全 `38` 字有 **`29/38` 逐位一致**，仅 `9` 处为正常环身份与运行时计数（`+0x00/08/20/28/3c/40/68/74/94`，其中 `+0x74` 为 `0x40000` vs `0x80000` 批量水线）；`30` 字 `R0` 仅 `base_lo`、`tp_addr`、`cint[1]`（`4` vs `8`）与 `st` 差分；Boot 79b 扫后 `ctl88` 与 Android **`86/88` 一致**，仅差 `0x00944090`（`0x60a3f` vs `0x70a3f`，已于 §21/Boot 74a 排除）与 `0x00944078`（`0x1` vs `0x21`，§46.3 已证为扫后 `8` 帧瞬时状态）。
- **QMI 其余步骤与 `55` 簇 HRAM 归类（已证实 + 推断）**：[`ipc_logs_pre.txt`](../../muyu-private-dump/android-baseline-20261213/ipc_logs_pre.txt) 中与 `Boot 79b` 不同的额外 QMI/PCI 步骤——`TME-L` 跳过、`qdss_trace_config_v2.cfg` (`4939 B`)、SSSR 恢复状态 (`req 55`)、`fw_log_mode=1`（QMI `0x002f`）与 `cnss_mhi_bw_scale (1,1)`——连同 4 条未发冷启 WMI（`0x04031`/`0x03007`/`0x3e001`/`0x0e003`）均无 `0xe094xxxx` 写点；Boot 76 HRAM 对平 `s_hram`/`c1_hram` 共有 `784` 个非 IOVA 稳定差字，聚为 **`55` 簇**（代表性如 `0x0147f508` 帧/能力计数、`0x014825d4..26d4` `33w` 宿主环元数据、`0x0148273c` `0x100000` vs `0x70000` DDR 块大小、`0x01484078` 校验卸载与 `C43..C48` `rx1`/`rx3` 环描述符）；另在 `amss20.bin` `0x01a6b600..b7d0` 确认 38 项 UMAC/WBM/REO/TCL/WMAC 表之外的 **`10` 组外设 MMIO 基址**（`0xe0348000..0xe0440000`）。

### 48.4 剩余未证实边界与下一步最小区分项（待用户后续决定）

- **已排除方向汇总**：`dp-full23`（`23` DP 环 + `CE4=256`）、`4` 处未映 `R2` 环、`665` 项非影子 BAR0 中的非 MSI 写缺失、`0xe094xxxx` 全 `88` 控制字与 `0xe090..0xe095` 静态差异均已闭环排除。
- **仍未知（收敛后仅余两类窄候选）**：(1) 上述 `10` 组片上外设段（`0xe0348000..0xe0440000`）中是否存在 Q6 `rx1`/`rx3` 片上写入链路门控；(2) `PianoWifi` 未设 SRNG `INT_SETUP`/MSI 与 Android 有设（或 Q6 `rx0`/`rx1`/`rx3` `R0 +0x38..+0x44` 运行期 `cint_st`/定时器寄存器实时态）是否真实相关。下一步可先在 Android `_a` **零重启只读采样**新外设段，或在 macOS 单次 `q6peek` 回读 `rx0`/`rx1`/`rx3 R0 +0x38..+0x44`。

```sh
python3 tools/wifi-boot79b-offline-closure-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/boot79b-offline-closure-xref.json
```

## 49. 候选 H5：零重启 Android 只读采集 `UMAC_REG (0xe014)`、`WCSS_REG (0xe0b4..ba)`、`DMAC_REG (0xe094b/900)` 与 `s_pmm_r2` 基准及 `PHYA0_REG` 更正（`device-verified`，2026-12-14）

> 边界：经用户授权（“零重启 Android 只读采样”）在已停于 Android `_a` 的平板上通过 `/proc/cldkiwi_v2/athdiagpfs` 完成 **`20` 次**白名单只读读取（合计 **`1,740 B`**，全程零重启、零刷机、`rc=0`、`hard_alerts=0`、`soft_alerts=0`、`wifi_ok=True`、`probe_hi == probe_hi_end`、`h_probe == h_probe_end == 0x09249249`，已清理 `/data/local/tmp/athdiag` 且 `macos_esp` 保持 `07a4224c30de...` 前后完全不变）。原始二进制归档于 `../muyu-private-dump/android-wcss-umac14-h5-20261214/`，所有断言由 [`tools/wifi-wcss-umac14-h5-xref.py`](../tools/wifi-wcss-umac14-h5-xref.py) 固化验证。

### 49.1 采前 `PHYA0_REG` 更正（已证实）

- **更正 §48 对 `0x01a6b600..b7d0` 的外设归属判断**：核对 `amss20.bin` `_REG` 描述符表（`0x0153144c..0x0153258c`）证实 `0x01a6b600`（`cnt=15`，含 `0xe03c0000`/`0xe0348000..349000`/`0xe037f200..37f600`/`0xe0440000`/`0xe04c0000`）实为 **`PHYA0_REG`**（`@0x01531b7c`），运行在独立 PHY 电源域（`w11=0x19, w12=0x0`）且 `0xe037fxxx`/`0xe0440xxx` 在全 `amss20.bin` `PF_X` 仅含 `0` 条 RXDMA `immext`（`0xe0348/3c0` 仅各 `1` 条：`0x014c0e3c`/`0x01a25b14`）；因此在未连 AP 的闲置态下未盲采 `PHYA0_REG`，转而采集同属常开 UMAC/WCSS 域（`w11=0x5, w12=0x3`）的未采区块。

### 49.2 Android `H5` 实时基准实测与 `amss20.bin` / 宿主写审计（已证实）

| 采得域 / 快照 | 实测关键值（Android `H5`, `connected=False`） | `amss20.bin` 与 [`kprobe_mmio_init.txt`](../../muyu-private-dump/android-baseline-20261213/kprobe_mmio_init.txt) 归因 |
| --- | --- | --- |
| `UMAC_REG` (`0xe0140000..4084`) | `0000/0200/0600+0x4 == 0xbc66d227`、`0008=3`、`0240=0xfdff` (`bit0=1`)、`4020=0x0140083f` | `0x01819fc0` 无条件初始化 `0xe0140008=3` 与 `0xe0140240\|=1`；宿主 `0` 写 |
| `WCSS_REG` (`0xe0b4/b5/b6/ba`) | `0xe0b50230=0x00100000` (`bit8=0`)、`b4_0028..4c` 仲裁矩阵、`b6_0044/60=0x100103/07` | PMM 唤醒检查 `0xe0b50230` `bit8==0` 与常开 PMM/CXC 基态；宿主 `0` 写 |
| `DMAC_94b` (`0xe094b000..7c`) | `b000..b024 = [0x000f478f, c7ff000f, 8f, 61009, fc78f, fc78f, ffffffff, f000f, c78fc78f, 10e0e]` | `0x018d57b0` 仅作断言 `0x2f` 诊断读表（无写点）；宿主 `0` 写 |
| `DMAC_900` (`0xe0900000..7c`) | `+0x1c/30/44/58 = 0x22000001 / 22000004 / 22000002 / 1a000004` | 与 `0x018d2ef0` 无条件冷启配置逐字吻合；宿主 `0` 写 |
| `s_tp_area` & `s_pmm_r2` (`0x01564ec0`) | `tp_m0`: `rx0=rx1=rx3=0x1a, dst0=0x68`；`s_pmm_r2`: `rx1=32/1a, rx0=2a/1a, rx3=32/1a` (`m1` `3c`) | 实证 `0x014c5ca4` 快照表与实时 `s_tp_area` 1:1 吻合 |
| `rx0/1/3 R0 +0x30..+0x4c` | `+30=40000`, `+34=4/8/8`, `+38=40000`, `+3c=0`, `+40=1/1/3`, `+44/48/4c=0` | `cint`/MSI 槽均一致，`+40` 为状态字段且宿主均置 `0` |

### 49.3 收敛状态与下一步可选项（已证实 vs 仍未知）

- **已证实排清**：全 `kprobe_mmio_init.txt` 未触及的常开 `UMAC_REG`（`0xe014xxxx`）、`WCSS_REG`（`0xe0b4..ba`）与 `DMAC_REG`（`0xe094b`/`0xe0900`）均属 Q6 内部无条件冷启配置或只读遥测，未发现缺失的宿主 MMIO 或 WMI 开关；`s_pmm_r2` 与 `R0 +0x30..+0x4c` 基准均已齐备。
- **仍未知**：macOS 上 `rx1_tp=rx3_tp=0` 仍聚焦于最后一类尚未直测的运行时因素——(1) macOS `q6peek` 单次只读扩展回读 `rx0`/`rx1`/`rx3` `R0 +0x38..+0x44` 与关键 `UMAC`/`DMAC` 状态（验证运行期 `cint_st` / `+0x40`）；(2) 若确认完全一致，再按需最小化实验宿主侧 `SRNG` `INT_SETUP`/MSI 设位或对比 QMI/BDF 运行期微差。

```sh
python3 tools/wifi-wcss-umac14-h5-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/h5-wcss-umac14-report.json
```

## 50. Boot 80 离线准备：默认关闭 `piano-wifi-q6peek` bit1（`rx0/1/3 R0 +0x30..+0x4c` + H5 12 域）与持久 KC/镜像打包（`host-verified`，2026-12-14）

> 边界：`100%` 纯离线编码、单元测试、离线持久 KC 构建与 Boot 80 镜像打包（**未刷机、未重启平板、当前设备 `macos_esp` 仍保持 `07a4224c30de...` 未触碰**）；`piano-wifi-q6peek` 默认保持 `0`，不改变默认启动路径。

### 50.1 驱动扩展与 Host / ASan 回归（已证实）

- **默认关闭 `q6peek` bit 1（仅只读 `QMI 0x0030`）**：[`WifiDp.h`](../drivers/soc/wifi/PianoWifi/WifiDp.h) 新增 `kQ6PeekH5Specs[15]`（与 §49 `H5` 清单及 `manifest.json` 1:1 绑定：`r0_rx0_30` `0x00942288`、`r0_rx1_30` `0x00942198`、`r0_rx3_30` `0x009424e0` 各 `32 B`，以及 `u14_*`/`wcss_*`/`dmac_*`/`s_pmm_r2` 共 `1,540 B`/阶段）；[`PianoWifi.cpp`](../drivers/soc/wifi/PianoWifi/PianoWifi.cpp) 将原 `r2`/`tp` 拆分至 `gArgs.q6peek & 1u`，在 `& 2u` 时顺序回读这 15 块并在 [`dp_host.cpp`](../drivers/soc/wifi/PianoWifi/tests/dp_host.cpp) 校验全表边界；[`tools/wifi-boot80-q6peek-h5-compare.py`](../tools/wifi-boot80-q6peek-h5-compare.py) 验证 C++ 表定义与 H5 基准精确对齐并支持 `--log` 逐字比对。
- **全量回归通过**：`14/14` 主机测试 + `4/4` ASan/UBSan（`wmi_host`、`sta_host`、`dp_host`、`ba_host`）+ `wifi-boot80-q6peek-h5-compare.py --selftest --check` + `wifi-boot79-q6peek-compare.py --selftest --check --log ../muyu-private-dump/boot79b-wifi.log` + `wifi-flow-audit.py` + `wifi-boot-matrix.py` 全过。

### 50.2 离线持久 KC 与 Boot 80 镜像包归档（待授权上机）

- **持久 KC（自干净分离工作树 `f74ced4` 构建）**：归档于 `../muyu-build/boot80-q6peek-h5-offline/`，`78 entries and 321 private segments; all requested bundles present`，`PianoWifi`（`871 pointers`）与 `PianoWifiEthernet`（`1675 pointers`, `0 problem slots`），`kernelcollection-persistent.bin` SHA-256 = `d8023d68d09c326003bf346ef157604428e5c56c8c246e9a9ae6f6217056e7b0`。
- **Boot 80 镜像包（`piano-wifi-q6dump=27 piano-wifi-rxdmadiag=7 piano-wifi-q6peek=3`）**：归档于 `../muyu-build/boot80-q6peek-h5/image/`，稀疏往返与 bundle 核验全过：`esp.img` `c85300474ea6cbfff069256cf241c1493b23dcf6afaca27e6a9bffbb825e64d9`、`esp.simg` `0789ab194f0f4f2949f2bd28346feea31a56aebb3f2f4fac26ae438d048545d0`、`BOOT.BIN` `96b4360bdf5b5235742f0df4ef593b4b1e20c3461086cb9c80e760f48e309259`、`boot-esp-persistent.img` `32b43a7cadbe4fca4b308732e2961f79672b8f1d324995479e58b2bc48910899`。注意实机刷入前需由用户授权并备份/确认当前平板 `macos_esp`（`07a4224c30de...`）的恢复基线。

```sh
python3 tools/wifi-boot80-q6peek-h5-compare.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/boot80-q6peek-h5-spec.json
```

---

## 51. Boot 80（`piano-wifi-q6peek=3`）实机采样结果：Q6 侧 `rx0/1/3 R0 +0x30..+0x4c` 与 H5 15 块对平（`device-verified`，2026-12-14）

> **本节核心结论**：经授权先完整备份当前 `macos_esp` 后完成单次受控 **Boot 80** 实机（`boot80-wifi.log`，`244,595 B`，SHA-256 `ab8c2b99...`，测后已立即恢复至原 `07a4224c...`）。**已证实**：`before-scan` 与 `after-scan` 两次同步取回全部 `15/15` 块（`1,540 B`、`2–3 ms`、`rc=0`），其中 `rx0/1/3` `R0 +0x30..+0x4c` 全部 **`8/8` 与 Android H5 逐位相同**，且 `u14_0000/0200/0600/4020`、`wcss_b6_0000`、`dmac_94b000/900000` 全部 `100%` 一致（`10/15` 块全等）；余 `5/15` 块差集落在 `s_pmm_r2` 与 `wcss_b5/b4/ba`。

### 51.1 构建、备份与回退验证

1. **受控镜像与日志**：备份原 `macos_esp`（`../muyu-build/boot80-q6peek-h5/backup-orig/esp.img`，SHA-256 `07a4224c30de3d8bc3a5a8c8a61381aef3023ca6a01b72701e01d58bfe0849c6`），刷入纯净持久 KC `d8023d68...` + `esp.img` `c8530047...`（`piano-wifi-q6dump=27 piano-wifi-rxdmadiag=7 piano-wifi-q6peek=3`，`dp-full23=0`、`ce4=32`），采得 `../muyu-private-dump/boot80-xnu.log`（`402,055 B`，`06749561...`）与 `boot80-wifi.log`（`244,595 B`，`ab8c2b99...`）。
2. **回退完成**：测后立即执行 `../muyu-build/boot80-q6peek-h5/run.zsh restore`，回刷原 `esp.simg` 并核对平板 `macos_esp` SHA-256 回到 `07a4224c30de3d8bc3a5a8c8a61381aef3023ca6a01b72701e01d58bfe0849c6`，干净停在 Android `_a`（`sys.boot_completed=1`）。

### 51.2 H5 15 块实机对平汇总（[`tools/wifi-boot80-q6peek-h5-compare.py`](../tools/wifi-boot80-q6peek-h5-compare.py)）

1. **阶段完整性**：`before-scan` 与 `after-scan` 均为 **`15/15` 块 `rc=0`**（`1,540 B` 全到，单次 `2–3 ms`）；`fail-state`（`+7429..+8183 ms`）因在此前 `Level 7 VDEV +12 ms`（`+5967 ms`）已触发 Q6 断言，前 `4` 块 `QMI` 超时 `rc=-11`、后 `6` 块 `rc=-8` 后提前中止（`10/15` 块均 `0` 字节）。
2. **`10/15` 块 `before-scan` / `after-scan` 双阶段 `100%` 全等（共 `357/385` 字匹配于扫前、`353/385` 字匹配于扫后）**：
   - **`r0_rx0_30`（`0xe0942288`）、`r0_rx1_30`（`0xe0942198`）、`r0_rx3_30`（`0xe09424e0`）**：`before-scan` 与 `after-scan` 均 **`8/8` 逐位匹配 Android H5**——`rx0` `[0x40000, 0x4, 0x40000, 0, 1, 0, 0, 0]`、`rx1` `[0x40000, 0x8, 0x40000, 0, 1, 0, 0, 0]`、`rx3` `[0x40000, 0x8, 0x40000, 0, 3, 0, 0, 0]`。
   - **UMAC `0xe014xxxx` 与 WCSS B6 / DMAC**：`u14_0000`（`16/16`）、`u14_0200`（`32/32`）、`u14_0600`（`32/32`）、`u14_4020`（`25/25`）、`wcss_b6_0000`（`32/32`）、`dmac_94b000`（`32/32`）、`dmac_900000`（`32/32`）全部 `100%` 吻合 Android。
3. **余 `5/15` 块精确差集**：

```text
s_pmm_r2     15/32  mac 全 0（17 槽无 WoW 休眠快照；第 46 节已证属 PMM WoW 行为）
wcss_b5_0200 25->23 +00/+04/+08/+20(后)/+30(0 vs 0x100000)/+3c/+44/+54(后)/+58
wcss_b5_0000 31/32  0xe0b5001c: mac 0x0 vs and 0x4（两阶段同差 1 字）
wcss_b4_0000 31->29 +00(0x80->0x180 vs 0x280); 扫后增 +58(0x1018 vs 0x1008)、+68(0x80014 vs 0x80001)
wcss_ba_0000 30/32  +50(0x0 vs 0x400), +54(0x0->0x10 vs 0x4012)
```

### 51.3 扫描、Level 7 pre-TX 断言、UMAC/H4 与事实/推断边界

1. **已证实事实**：
   - `before-scan` H2+H3 为 `47` 行 `267/275`（`8` 差不变）、H4 为 `252/287`（`35` 差，较 Boot 79b 多出的 `5` 差为 `0x00906030/34/3c` 等运行期动态计数）。
   - `after-scan`（`+5204 ms`）`q6peek` 返回 `dst0_hp=0xd0`、`rx0_tp=0x24`、`rx1_tp=rx3_tp=0`、`r2` 与 Boot 79/79b 一致；进 Level 7 后建 `peer 2 / hw_peer 58`、`17` 队列，于 **`VDEV +12 ms` pre-TX** 发生 Q6 断言 `Q6-SFR.bin`: `"cmnos_thread_patch.c:1240:0x400Asserted in:0x1c01bfc:0x1cbbedc, line#845"`（`BHI 014fbff9/000004d8`）；RDDM `q6dump` 中 `rx0_tp=0x34` 追平 `dst0_hp=0xd0`（`26` 帧），而 `rx1_tp=rx3_tp=0`。
   - **关键排除**：运行期 Q6 侧 **`rx0/1/3 R0 +0x30..+0x4c`（`cint`、`hw_state`、`MSI +44..+4c`）与 `UMAC 0xe014xxxx`/`DMAC 0xe094b/0xe0900` 与 Android 全等**，不再是导致 `rx1_tp=rx3_tp=0` 的隐藏差集。
2. **推断 / 仍未知**：
   - `wcss_b5_0200`（尤其 `0xe0b50230=0`）与 `s_pmm_r2` 已由第 46/49 节在 `amss20.bin` 归因为 PMM/休眠域，但 **`wcss_b5_0000 +0x1c`（`0` vs `4`）、`wcss_b4_0000 +0x00/+58/+68` 与 `wcss_ba_0000 +50/+54`** 究竟同属电源/时钟门控遥测还是含 RX 门槛，**尚未反汇编定位写入点（仍未知）**。
   - 本次 `VDEV +12 ms` 断言（`0x1c01bfc:0x1cbbedc, line#845`）与 `rx1_tp=rx3_tp=0` 是否相关、以及真正拦住 `rx1/rx3` 写入 `tp_addr` 的芯片侧条件（如 CE/DP/VDEV 之前的 Q6 侧状态机、非已排除的 `R0 +30..+4c` 与 `UMAC14`/`DMAC`）亦待后续**纯离线**在 `amss20.bin` 反汇编 `0x1c01bfc` 与余下 `wcss_b4/b5/ba` 调用点后再定案。

---

## 52. Boot 80 后纯离线全量闭环：H5 剩余 5 块 `WFSS_PMM`/`wcss_b4/b5/ba`、`VDEV +12 ms` 断言与 HRAM 54 簇（`host-verified`，2026-12-14）

> 边界：`100%` 纯离线静态反汇编与跨日志核验（**零 `adb`、零刷机、零重启平板、`macos_esp` 保持 `07a4224c...` 不变**，零 C++/KC 改动），由 [`tools/wifi-boot80-h5-closure-xref.py`](../tools/wifi-boot80-h5-closure-xref.py)（`--selftest --check`）固化校验。

### 52.1 H5 剩余 `5/15` 块 `amss20.bin` 闭合归因（已证实 `0` 处 RXDMA 门槛）

1. **ELF 重叠段陷阱（已证实）**：`amss20.bin` 在 `0x017a0690` 处存在两个重叠 `PT_LOAD` 段——`SEG[2]`（`va=0x01795000..0x017a7504`, `off=0x2000`, `flg=0x3000005`）与 `SEG[16]`（`va=0x01792000..0x01a36000`, `off=0xe0000`, `flg=0x100005`）；静态工具必须取高索引可执行段 **`SEG[16]`**，方能正确反汇编 `0x017a0660`/`0x017a0690`/`0x017a06f4`。
2. **全 `5` 块差集固件定性（已证实，`kprobe_mmio_init.txt` 对以下域写入均为 `0`）**：

| H5 差异块 | Boot 80 扫前→扫后 vs Android | `amss20.bin` 反汇编 / 数据表精确归因（已证实） |
| --- | --- | --- |
| `wcss_b5_0200` | `25/32 → 23/32` | **`WFSS_PMM_R0_*`**（串 `0x014faa25/5b/82`）：`0x014c34cc`（`0xe0b50204`）、`0x014c0e34`（`+20`）、`0x014c02dc/fc` & `0x014c5e8c..fdc`（`+30`）与 `0x01405b38..68` PMM 掩码表（`(0x11111111 & 0xeffefeff) & ~0x10 = 0x01101001`，保留 bit 20 `0x00100000`）；`+54/+58` 为 `0x014c1668/9c` 双 MAC 睡眠态；`+00/+08/+3c/+44` 在 `PF_X` 零直接写 |
| `wcss_b5_0000` | `31/32`（`+1c: 0 vs 4`） | `PF_X` 唯一 `0xe0b50000` `immext` 位于 `SEG[16]:0x0181a360`（读 `0xe0b50014` `-0x1f4affec` 写 `+0/+0x84`，紧跟 `0xe09030c4..e4` 低功耗滞后循环）；`0xe0b5001c` 在 `PF_X` 与 `seg13` 零引用 |
| `wcss_b4_0000` | `31/32 → 29/32` | **`+58=0x1008` 与 `+68=0x80001` 在 Boot 80 `before-scan` 与 Android 逐位相等**，仅 `after-scan` 转为 `0x1018` / `0x80014`；`0xe0b40040` 由 `SEG[7]:0x0136286c/cec`（`+58/+60`）与 `SEG[16]:0x017a0660/690/6f4`（`+58/+5c/+60`）访问，`0xe0b40000` 在 `PF_X` 零命中、仅见于描述符表 `0x01a6a548`（`size=0x718`） |
| `wcss_ba_0000` | `30/32`（`+50/+54`） | `0xe0ba0000..007f` 在 `PF_X` 零 `immext` 命中；`seg13`（`0x01528998..cc`）`14` 项仅覆盖 `0xe0ba0080..0170`，`0x014b4d60` 将 `0xe0ba0098..114` 转存调试环 `0x01563128` |
| `s_pmm_r2` | `15/32`（全 `0`） | Android 含 `15` 个 0 与 `17` 个 WoW 休眠快照槽；macOS 冷启零 WoW 周期 |

### 52.2 Boot 80 `VDEV +12 ms` pre-TX 断言与 `54` 簇 HRAM / `33` 组 `0xe094xxxx`

1. **`VDEV +12 ms` 断言定量闭环（已证实）**：`amss20.bin` `0x014fbff9` 即 `"cmnos_thread_patch.c"`，`0x04d8 == 1240`，正是第 14 节在 `w_c00c00.bin` 闭环的同一 **`line#845`（`#0x34d`）`rx_ring[1]` 追尾满环断言**（`0x01c01a3c..a68` → `0x01c01bf8: call 0x1c93f5c`）——扫前 `dst0_hp=0x10 / rx0..3_tp=0` → 扫后 `dst0=0xd0/0x90, rx0_tp=0x24, rx1/3_tp=0` → RDDM `q6dump` 见 `rx0_tp=0x34`（`.hw +3c=0x00040002, +40=0x34, +94=0x10`）追平 `dst0_hp=0xd0`，而 `rx1.hw`（`+38=0, +3c=0x003e003e, +40=0, +94=0x40`）与 `rx3.hw`（`+3c=0x003e003e, +40=0, +94=0x40`）仍因 `rx1_tp=rx3_tp=0` 在后续预取/回补推进至 `hp=0x3e` 处触发 `free == 0`。
2. **官方 RXDMA 命名、`33` 组 `0xe094xxxx` 与 HRAM `54` 簇**：`seg17` 官方命名表（`0x01a4aa5b` `whal_rxdma_release_ring_leaked`、`0x01a4aad4..abbc` `RX_SRC_RING_LOCAL_{STATUS,PKT,DESC}`、`RX_SRC_RING_REMOTE_PKT`、`RX_DEST_RING_FW_DEST`）由 `0x01926bcc/bec` 与 `0x01368f0c` 索引；`amss20.bin` `PF_X` 仅含 `33` 个唯一 `0xe094xxxx` `immext` 基址；对照 Boot 76 & Boot 80 `q6dump hram`（`2,944` 字）与 Android `s_hram`/`c1_hram` 得到 `799` 个非 IOVA 稳定差字、聚为 **`54` 簇**（代表如 `C00..04` HTC 状态、`C05..14`/`C17..22` CE 描述符、`C38/C39` `33w` 宿主 DDR PA/尺寸、`C42..C47` `rx1`/`rx3` 环描述符及 `C48..C52` `5 × 0x5e0` 步长 `0x07000000` VDEV/睡眠槽）。

### 52.3 事实边界与全局剩余未排查差集

- **已证实**：至此**所有已采 H5 块（含 `r0_rx0/1/3_30`、`u14_*`、`wcss_b6`、`dmac_*` 与剩余 `5` 块 `WFSS_PMM`/`wcss_b4/b5/ba`/`s_pmm_r2`）**及 Boot 80 `line#845` 均已闭合，`0` 处隐藏 RXDMA 写回门槛落入 H5 差集。
- **仍未知（全局收窄后的少数未经组合/实机验证候选）**：(1) **已实现但从未实机测试的主机开关**：[`PianoWifi.cpp`](../drivers/soc/wifi/PianoWifi/PianoWifi.cpp) / [`WifiWlfw.h`](../drivers/soc/wifi/PianoWifi/WifiWlfw.h) 中的 **`piano-wifi-qmi-stock=1`**（Android 实机 `HOST_CAP`/`WLAN_CFG`）与 **`piano-wifi-fwlog=1`**（`QMI 0x002f INI`，对应 `WCNSS_qcom_cfg.ini` 中 `157` 项默认参数 / `dp_reo_rings_map=0x3F` 等），以及 **QMI `0x0055`（SSSR）/ `0x0057` 时序**；(2) **`128 MiB` vs `384 MiB` IOVA** 与 **`48` 项 SRNG `INT_SETUP`/MSI**；(3) **尚未采样/对照的外设与 SRAM**：**`PHYA0_REG`（`0xe0348000..0xe0440000` `10` 组）** 与 HRAM `54` 簇中仍未知的小计数槽；(4) 硬件层真正在芯片内部判定仅写 `rx0_tp`（`+0x0c`）而跳过 `rx1_tp`/`rx3_tp`（`+0x18/+0x1c`）的片上开关。

```sh
python3 tools/wifi-boot80-h5-closure-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/boot80-h5-closure-report.json
```

---

## 53. 纯离线闭环：QMI 1:1 二进制审计（发现并修复 stockQmi MLO 缺陷）、PHYA0_REG、48 项 INT_SETUP/MSI 与 HRAM C24..C37（host-verified，2026-12-14）

> **边界声明**：本轮为 `100%` 纯离线核查（零 `adb`、零刷机、`macos_esp` 保持 `07a4224c...` 在 Android `_a` 不变）。以下仅陈述反汇编、二进制对照与主机单元测试直接观测到的事实，未做实机验证，且尚不足以宣称 `rx1_tp=rx3_tp=0` 片上根因已闭环。

### 53.1 QMI 1:1 二进制审计与 `WifiWlfw.h` `stockQmi` MLO 缺陷修复（已证实）

对照 Android `os4040` 原厂模块（`cnss2.ko` + `qca_cld3_kiwi_v2.ko`）与 `amss20.bin` 完成逐条审计：

1. **发现并修复 `WifiWlfw.h` `stockQmi=true` MLO 编码缺陷（已证实 + 主机测试更新）**：反汇编 `cnss2.ko` `cnss_wlfw_server_arrive` 内联 `cnss_wlfw_host_cap_send_sync`（`.text+0x2d818..0x2d834`：`mov x9, #0x0101010101010101; movk x9, #1, lsl #16; movk x9, #2, lsl #32; str x9, [x21, #0x144]; strb w8(#1), [x21, #0x14c]`）证实原厂 `[0x144..0x14c]` 小端字节为 **`[1, 1, 1, 0, 2, 0, 1, 1, 1]`**，即 `mlo_chip_info[0]` 实为 **`{0, 2, 0, 1, 1, 1}`**（`link[0].hw_link_id=0`, `link[1].hw_link_id=1`）。默认 `stockQmi=false` 本已正确，而此前 `WifiWlfw.h` `stockQmi=true` 在字节 `2` 误写 `1` 导致两链路均报 `hw_link_id=1`。现已修正 [`WifiWlfw.h`](../drivers/soc/wifi/PianoWifi/WifiWlfw.h) 统一输出 `{0, 2, 0, 1, 1, 1}` 并更新 [`qmi_host.cpp`](../drivers/soc/wifi/PianoWifi/tests/qmi_host.cpp) 断言，`qmi_host` 常规与 `ASan+UBSan` 双通过。
2. **余项 QMI 逐条对平（已证实）**：

| 审计项 | 原厂内核/固件二进制证据 | 与移植版对比结果 |
| --- | --- | --- |
| `QMI 0x0034` (`HOST_CAP`) | `cnss2.ko` `.text+0x2d4e0..0x2d900` & `.rodata+0x10b53` | 仅余 `4` 项实差：`wake_msi=13`、`host_ddr_range`（`384 MiB+64 KiB` vs `128 MiB`）、`feature_list`（`0x06` vs `0x04`，原厂串 `"BIT1 -- wlan pcss recovery\n"` 证 bit 1 仅配 `QMI 0x0055`）、`platform_name` |
| `QMI 0x0023` (`WLAN_CFG`) | `qca_cld3_kiwi_v2.ko` `.data+0x43f0`/`0x41ec`、`hif_wlan_enable`/`pld_pcie_wlan_enable` | `target_ce_config_wlan_kiwi[9]` 与 `target_service_to_ce_map_kiwi[15]` 同 [`WifiHw.h`](../drivers/soc/wifi/PianoWifi/WifiHw.h) `kCePipes`/`kCeServices` `100%` 全等；原厂两函数清零 `cfg+0x40`/`cfg+0x58`；`amss20.bin` 对 `"WIN"`/`"\x00WIN[0-9_]"` 命中 **`0`** 次 |
| `QMI 0x002f` (`INI`) | `cnss2.ko` `cnss_wlfw_ini_send_sync`（`.text+0x2aaec` `mov w2, #2`） | QMI 仅传 `2 B` 载荷（`valid=1, fw_log_mode=1`）；`WCNSS_qcom_cfg.ini` `157` 项纯在宿主侧解析 |
| `QMI 0x0055` (`SSSR`) | `cnss2.ko` `cnss_send_subsys_restart_level_msg`（`.text+0x2eba8..0x2ed20`） | 仅发送 `1 B` `pcss_recovery_status=1` |

### 53.2 `PHYA0_REG`、`48` 项 `INT_SETUP`/MSI 与 HRAM `C24..C37` 纯离线闭环（已证实）

1. **`PHYA0_REG`（`0xe0340000..0xe0450000`）闭环与 Hexagon duplex 解码陷阱（已证实）**：此前按 `(w & 0xf0000000) == 0` 粗扫会把 Hexagon parse bits `[15:14]==0b00` 的双工指令（如 `0x017b0720`/`0x0191113c` 处 `0x0e032904`）误判为 `immext`。加入 **`(w & 0x0000c000) != 0`** 过滤后，`amss20.bin` `PF_X` 仅存 **`3`** 处真实 `immext`：`SEG[11]:0x014c0e3c`（`0xe0348000` PMM 睡眠 telemetry）、`SEG[16]:0x01889c3c`（`0xe03fffc0|0x3f`=`0xe03fffff` 纯位掩码）与 `SEG[16]:0x01a25b14`（`0xe03c0e08` QDSS funnel），且 `26` 个已采 Q6 ROM 窗口（`android-q6rom*`）命中 **`0`** 次，无需再补采 Android `PHYA0_REG`。
2. **`48` 项 SRNG `INT_SETUP`/MSI 与 `2` 项 TCL Bank BAR0 写闭环（已证实）**：`amss20.bin` `PF_X` 对 CE（`0xe1b80000..0xe1bc0000`）命中 **`0`** 次、`26` 个 Q6 ROM 窗口对 REO/TCL `INT_SETUP` 区间命中 **`0`** 次；全 `11` 处邻域命中中，仅 `SEG[11]:0x014c077c`（`0xe0a38500` -> `+0x30 + idx*0x78`）属 PMM 睡眠态保存/恢复 `REO2SW` bit 8 宿主中断使能，`0xe0a4408c/90`（`2` 项 TCL Bank 写）与宿主 MSI data/addr 均 **`0`** 固件引用。
3. **HRAM `C24..C37`（`0x01480c10..0x01481ec8`）归因（已证实）**：为静态/瞬态 HTC/WMI 消息槽——`0x01480d50/ee0`（`0x00120000` WMI TLV 头）与 `0x01480d80/f00`（`0x015c0002` HTC ep=2 `len=0x15c`）在 Boot 76 / Boot 80 / Android `s_hram` 三者全等；而 `0x01481d48`（Boot 76/80 `0x00006002` `WMI_VDEV_START_REQUEST_CMDID` vs Android `0x00013011`）与 `0x01481dd4/d8`（Boot 76 `2462` → Boot 80 `2412` MHz vs Android `0`）随最新控制帧变化。

### 53.3 事实边界与剩余仍未知候选项

- **已证实**：经 [`tools/wifi-qmi-phya-intsetup-closure-xref.py`](../tools/wifi-qmi-phya-intsetup-closure-xref.py) 全自动核验，`stockQmi` MLO 字节缺陷已修复并通过宿主测试；`QMI 0x002f`、`QMI 0x0023` CE 表/`host_version`、`PHYA0_REG`、`48` 项 SRNG `INT_SETUP`/MSI、`2` 项 TCL Bank 及 HRAM `C24..C37` 已离线闭合。
- **仍未知（未排查候选项）**：(1) 已编码但未实机验证的 `piano-wifi-qmi-stock=1`（含修复后 MLO、`feature_list=0x06`、`5.2.1.91G`）/ `piano-wifi-fwlog=1` / `QMI 0x0055/0x0057` 及 QMI `wake_msi=13`/`platform_name`/`384 MiB host_ddr_range` 实机效应；(2) `rx1_tp=rx3_tp=0` 的真正片上或尚未覆盖之数据路径/PHY/环门限机制（不作猜测）。

```sh
python3 tools/wifi-qmi-phya-intsetup-closure-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/qmi-phya-intsetup-closure.json
```

---

## 54. 纯离线深度逆向：Boot 53–80 历史纠偏、全 36 种 Run 2 WMI/83 字 WMI_INIT 闭环、`RING_MISC` bit 7 与 `rx0_tp` 异常及全局 902 处 MMIO 地图（`host-verified`，2026-12-14）

> **边界声明**：本轮为 `100%` 纯离线深度逆向与日志对平（零 `adb`、零刷机、`macos_esp` 保持在 Android `_a` 不变）。全部结果仅陈述二进制、反汇编与既有实机日志中直接观测到的事实，严禁对硬件因果做猜测。

### 54.1 Boot 53–80 `stock_qmi` / `ddr` 历史纠偏与全量 `WMI_INIT`/描述符对平（已证实）

1. **历史日志纠偏（推翻“未曾实机测试 `stock_qmi=1` 或 `384 MiB DDR`”）**：
   - `boot53-retry1..boot67`（`18` 份日志）实际均发 **`ddr=0x98000000+0x18010000`** 与 **`feat=0x4`（`stock_qmi=0`，含正确 `{0,2,0,1,1,1}` MLO）**，均止于 `line#845`。
   - `boot70..boot80`（除 L5 失败的 `boot71` 外共 `16` 份日志）实际已全数切至 **`feat=0x6, stock_qmi=1`**（且同样使用 `384 MiB + 64 KiB DDR`），其中 `boot73` 为 `postWmi=4`、`boot74a` 为 `preWmi=4`（含 `0x4034` FTM、`23` 组 `pdev`、`FST/FISA`），但有记录的 `rx1_tp`/`rx3_tp` 均仍为 `0`。第 53 节对 `WifiWlfw.h` 的修复仅针对 `stock_qmi=1` 中 `mlo_chip_info[0]` 字节 `2` 的 `1 → 0`（在 `feat=0x4, stock_qmi=0` 轮次 `0` 本已测过且仍复现 `line#845`）。
2. **`WMI_INIT`（`83` 字）与 `rx0`/`rx1`/`rx3`/`dst0` 环描述符全等**：对照 [`WifiWmi.h`](../drivers/soc/wifi/PianoWifi/WifiWmi.h) `kStockLive[83]` 与 Android Run 2 `WMI_INIT`（`w09..w91`），**`83/83` 字 `0` 差异**；Android `s_rx0ring`/`s_rx13ring` 与 Boot 80 `rx0`/`rx1`/`rx3` 的 `W1` tag/cookie 集合 **`8`/`12`/`12` 全部一致**，且 Android `s_hcram_rx3_dst0.bin` 同时包含 `W3=0x0e` 与 `W3=0x00` 条目（扫描/未关联帧同样走通回写）。

### 54.2 Android Run 2 全 `36` 种 WMI 命令（`195` 条）及独立处理器 3 跳 MMIO 扫描（已证实）

解析 `kprobe_wmi_init_full.txt` Run 2 全部 `195` 条 WMI 命令（`36` 种唯一 ID），在 `amss20.bin` 数据段全数命中 `36/36` 分发槽；对全部 `19` 个独立处理器（含从未发过的 `0x03007`/`0x04031`/`0x0e003`/`0x3e001` 等）执行受函数 prologue/epilogue 边界约束的 `3` 跳调用图扫描，**`18/19` 为 `0` MMIO `immext` 命中**，仅 `0x0a005`（移植版已发送）经 `0x01a2a1a4` 访问 `0xe0800000`。

### 54.3 两项新揭露的硬件行为反常（已证实现象，因果仍未知）

| 观测维度 | Android 基线实测证据 | macOS 实机（Boots 74b–80）实测证据 | 已证实编码 / 边界 |
| --- | --- | --- | --- |
| `RING_MISC` bit 7 (`SRNG_IS_IDLE`, `R0+0x10`) | 连续唤醒 `18.2 s`（`11:53:22.643856 → 11:53:40.870004`，无 WoW 事件）期间 `rx0`/`rx1`/`rx3` 均读 `0x000080c0`（bit 7=`1` 空闲） | `boot76/77/79/79b/80` 在 `after-scan` 及 `4078=0x21` 恢复后的 `fail-state` 下 `rx0`/`rx1`/`rx3` 均滞留 **`0x00008040`**（bit 7=`0` 忙；`dst0=004080c0`, `rx2/4=80c2`, `m1_rx1=80c0`） | `amss20` `0x014c60c4/11c`（`tstbit(r2,#7)`）与 `cld3` `0x3ddd48/6c` 证实 bit 7 为硬件 `SRNG_IS_IDLE`；原因未知 |
| `rx0_tp` 写回与 `10 ms` 未冲刷 / `R0_ST` 差异 | `android-srng-h2` `s_tp_area.bin` 与 `s_rx0_hw` 满足 `(rx0_hw_hp-0x10)&0x3f == rx0_tp == rx1_tp == rx3_tp == 0x0a`（`dst0_hp=0x28`, `m1=0x20`） | 全部 **`10/10`** 快照（`74b-r1`/`75`/`76`/`79`/`79b`/`80`）均精确满足 **`rx0_tp == (rx0_hw_hp - 0x10) mod 0x40`**；且 Boot 80 `before-scan` 已有 `dst0_hp=0x10, rx0.misc=8040` 后 `10 ms` 采样 `rx0_tp=0`；`first-non-idle` 现 `rx0.st=003e0000` vs `rx1/3.st=003a0004` | 仅证实“水线滞后 `0x10` + 非定时冲刷”规律与 `rx1/3` 在 `first-non-idle` 已率先进入预取；片上触发门槛仍未知 |

### 54.4 `amss20.bin` 全局 `0xe0..0xe1xxxxxx` 双工安全 MMIO 全图（已证实）

全可执行段（按高段号去重 + 过滤 `[15:14]==0b00` 双工指令）扫描确认共 **`902` 处 `immext` 命中，跨 `46` 个 64 KiB 域**（其中 `0xe094xxxx` `130` 处/`33` 基址，`0xe0a3/a4` `115/45` 处，`0xe0b4..bb` `257` 处，`0xe102` `WCSSDBG_REG` 由 `0x01a25358` 写 `0xc5acce55` 解锁，`0xe000/0xe004` `PMAC0/1_REG` 由 `0x014c49cc/d4` 切换，`0x014c6688..0x014c6a40` 覆写 `HAL_SRNG` bit 6 使能）。全部 assertions 由 [`tools/wifi-rxdma-deep-offline-xref.py`](../tools/wifi-rxdma-deep-offline-xref.py) 固化验证。

- **已证实**：`WMI_INIT` `83/83`、`Run 2` `36` WMI 处理器、`rx0/1/3` `W1` 标签集、Boot 53–80 主机 `stock_qmi`/DDR 覆盖事实、两项硬件行为反常及 `902@46` 全局 MMIO 地图。
- **仍未知**：`rx1_tp=rx3_tp=0` 与 `rx0/1/3` `RING_MISC` bit 7 清零（`0x8040`）的片上直接成因（不猜测）；尚未验证的已编码开关组合为 `piano-wifi-fwlog=1` / 修复 MLO 后结合新参数或 Q6 内片上只读调试。

```sh
python3 tools/wifi-rxdma-deep-offline-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/rxdma-deep-offline-closure.json
```

---

## 55. 纯离线深度逆向：RXDMA 源环 `R2_TP == 0` vs `tp_addr` 硬件反常、`HAL_SRNG` 虚表与 `line#845` 闭环、`s_rxhw` 920 字及 `amss20`+28 窗 `0xe094/0xe090` 审计（`host-verified`，2026-12-14）

> **边界声明**：本轮为 `100%` 纯离线二进制与日志对照审计（零 `adb`、零刷机、`macos_esp` 保持在 Android `_a` 不变）。全部结论仅陈述直接观测事实，严禁猜测片上硬件因果。

### 55.1 RXDMA 源环 `R2_TP == 0` vs `tp_addr` 硬件反常与 Android 12.5 s 零 WoW 唤醒实证（已证实）

| 环形域 | Android 零 WoW 清醒窗 (`h_r2` vs `s_tp_a`) | macOS Boots 73–80 实机实测 | 关键观测边界 |
| --- | --- | --- | --- |
| 非 RXDMA 源环 (`CE3` / `WBM_IDLE`) | `pipe3 hp=tp=sh`（正常推新） | Boot 80: `pipe3 hp=tp=0x24`、`wbm_idle tp=0x1d0`、`misc` bit 7=`1` | 同板非 RXDMA SRC 环 `R2_TP` 正常推进 |
| RXDMA `dst0` (`0xe0943070/74`) | `hp=tp=0x50`（`+0x14 tp_addr=0x0147f320`） | Boot 79/80 正常：`0xd0/0x90 -> 0xd0/0xd0`、`misc=0x004080c0` | `dst0` 硬件写 `hp_addr` 与软件推 `R2_TP` 正常 |
| RXDMA `rxbuf_m0` (`3000/04`) & `rel` (`3048/4c`) | `0x0bb2/0x0bb4`、`0x0040/0x0042` | Boot 80 扫后：`0x1ffe/0x0000`、`0x0070/0x0000` | `q6peek after-scan r2`（Boot 79/79b/80）**全部 5 个 RXDMA SRC `R2_TP == 0`** |
| RXDMA `rx0` (`3028/2c` / `tp@f30c`) | `hp=0x2e tp=0x1e`（`s_tp_a 0x1c -> +2`） | `19/19 snap` **`R2_TP == 0`**；`7/7 RDDM` `rx0_tp == (dst0_hp/4)&0x3f` | Boot 79/79b=`0x20`, Boot 80=`0x24 -> 0x34`（滞后 `0x10`） |
| RXDMA `rx1` & `rx3` (`3018/50` / `tp@f318/1c`) | `0x14/0x3c`、`0x2c/0x14`（`s_tp_a -> +2`）；`h5 s_pmm_r2 == s_tp_area == 0x1a` | `19/19 snap` **`R2_TP == 0`**；`rx1_tp == rx3_tp == 0`；零帧 `0x80c0` (`5/5`) -> 收帧后恒 `0x8040` (`14/14`) | Android `android-rxdma-hwio` 在 `11:53:22.687..37.427`（`s_tp_a..h_r2..h_ctl6700`, 含 `12.5 s` 间隔）**`0` 次 WoW/唤醒**（首次 WoW 发生于 `11:53:40.870` 后 `_b` 段），且 `h_r0_rx{0,1,3}m0` bit 7=`1` (`0x80c0`) |

### 55.2 `HAL_SRNG` 44 项虚表、零软件 `tp_addr` 写回与 `w_c00c00.bin` `line#845` 精确闭环（已证实）

1. **`HAL_SRNG` 虚表（`amss20.bin` `0x0141d000..bf`）**：共 `44` 个非零函数指针，关键槽位包括 `+0x00=0x01e54c98`（`src/dst_hw_init`）、`+0x0c=0x014c604c`、`+0x10=0x01e54e6c`（`get_hp_tp`）、`+0x14=0x01e54ee4`、`+0x18=0x01e54f7c`、`+0x30=0x01e55184`、`+0x34=0x01e55200`（仅 `access_end` 调用，写回 `R2` HP/TP）、`+0x4c=0x01e55414`（`get_next_entry`）、`+0x58=0x01e55570`（`src access_end`）、`+0x5c=0x01e555c4`（`dst access_end`）、`+0x7c=0x01e55908`、`+0x80=0x014c609c`（`enable_disable`）、`+0xa0=0x014c602c`。反汇编确认 `w_e54800.bin` 与 `amss20.bin` 在 SRC 环上仅通过 `[+0x10]`/`+0x18` **只读** `*tp_addr`，软件从不代替硬件向 `tp_addr` 写回。
2. **`line#845` 断言指令链（`w_c00c00.bin` `0x01c01a50..64` -> `0x01c01bf8`）**：`0x01c01a50` 调用 `0x01e55408`（`vtable[+0x4c]`）取 `rx1` 空槽；返回 `r0 == 0` 时 `0x01c01a5c`（`0x7e0369a0`）置 `r0 = #0x34d`（`845`）并经 `0x01c01a60`（`0x1000c0ce`）跳至 `0x01c01bf8`（`0x5a12d1b2` `call 0x1c93f5c`，返回地址即为日志报告的 `0x01c01bfc`）。
3. **Q6 对 `R2_TP` 的软件访问**：`amss20` `0x014c5ca4` PMM 保存路径读取 `0xe09420bc + 0xf60/f70/f98`（即 `0xe094301c/2c/54` = `rx1/rx0/rx3 R2_TP`）；`0x018d66b0` 与 `w_1c20200` `0x01c20e10/ed8` 检查相同 `R2_TP`；Boot 80 `s_pmm_r2`（`0x01564ec0..f3f`）全 `0` 仅因 macOS 未进 Q6 PMM 睡眠。

### 55.3 `s_rxhw` 920 字、`rx3buf`/`dst0` 载荷与对齐 HRAM 27 簇闭环（已证实）

1. **`q6dump rxhw` 全量 `920` 字对比 `s_rxhw.bin`**：在 `24` 个 `0x98` B 环结构中，`Ring[0]`（`rx0`, `0x015189f8`）仅 `+0x3c`（`hp/chp`）与 `+0x40`（`tp`）不同；`Ring[2]`（`rx1`, `0x01518b28`）仅多 `+0x38`（`locked=0` 断言瞬间）与 `+0x94`（`hi_wm=0x40` 满环高水位 vs Android `0x18`）；`Ring[6]`（`rx3`, `0x01518d88`）仅 `+0x3c/+0x40/+0x94=0x40`。**全部静态基址/掩码/门限字段与 Android 逐字相同 (`0` 差)**。
2. **Boot 80 `rx3buf` & `dst0` 实装载荷**：`0x014a9880..0x014a9e00` 共 `12` 个 `rx3` 缓冲全部首字为 `0x00000061` 且 `+0x20` 含 `0x1234xxxx` 标记；`dst0` `@0x014a9ec0..0x014aa1ff` 共 `26` 条非零完成描述符（`[0..25]`）均有效指向上述 `rx3buf`。
3. **对齐 HRAM 27 簇差集**：按正确基址 `0x0147f000` 对齐比对 Boot 80 `2,944` 字 `q6dump hram` 与 `android-athdiag-scan/s_hram_00..09.bin`，实得 **`1,101` 差字 / `27` 簇**（`gap > 0x40`）：`rx0` 环（`0x01482910`）`32/32` 槽位与 Android 逐位相同，`rx1`/`rx3`（`0x01484aa8`/`0x01484bb0`）填满前 `31` 槽且 `[31] == (0, 0)`。

### 55.4 合并 `amss20` + `28` ROM 窗 `0xe094`/`0xe090` 审计（已证实）

对 `amss20.bin` 全 `PF_X` 段与全部 **`28` 个 `android-*/w_*.bin` Q6 ROM 窗**合并执行双工安全 `immext` 扫描，共覆盖 **`36` 个唯一 `0xe094xxxx` 基址**（`amss20` `33` 个 + ROM 独占 `3` 个：`0xe0942400`、`0xe0942780`、`0xe094e000`）与 **`20` 个 `0xe090xxxx` 基址**。其中 `0x014be69c`/`0x014be7d8..e4` 同时向 `0xe0903084` 与 `[0x014052a0][0]` 写 `0x7fff`（UMAC 错误中断掩码，ISR 清零后变为 `0`）。全部检查固化于 [`tools/wifi-rxdma-r2tp-srng-xref.py`](../tools/wifi-rxdma-r2tp-srng-xref.py)。

- **已证实**：(1) Android 零 WoW 连续清醒 `12.5 s`（`11:53:22.687..37.427`）期间全 `5` 个 RXDMA SRC 环均更新 `R2_TP` 且 `rx0/1/3 RING_MISC=0x80c0`，而 macOS Boots 73–80 在 `19/19` `snap` 保持全 `5` 个 RXDMA SRC `R2_TP == 0`、`5/5` 零帧 `0x80c0`、`14/14` 收帧后 `0x8040`、`7/7` `RDDM rx0_tp == (dst0_hp/4)&0x3f`；(2) `HAL_SRNG` 软件侧对 `tp_addr` 只读，`line#845` 为 `0x01c01a5c` 因 `rx1` 空槽耗尽断言；(3) `s_rxhw` `Ring[0/2/6]` 静态零差，`rx0` 环 `32/32` 相同，合并 `amss20+28 ROM` 覆盖 `36` 组 `0xe094` 基址。
- **仍未知**：RXDMA 硬件为何只在 macOS 上令 `rx0/1/3/rxbuf_m0/rel` 的 **`R2_TP == 0`** 且 `rx1`/`rx3` 写入 `tp_addr` 停在 `0`、`rx0/1/3` `RING_MISC` bit 7 在首帧后停于 `0x8040` 的片上硬件原因（仍待核查，禁止猜测）；纯代码层尚未上机实测的组合为已修复 MLO 的 `piano-wifi-qmi-stock=1` / `piano-wifi-fwlog=1` 或进一步纯离线逆向其余 Q6 RXDMA/WMAC 初始化路径。

```sh
python3 tools/wifi-rxdma-r2tp-srng-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/rxdma-r2tp-srng-closure.json
```

---

## 56. 纯离线闭环：Run 2 剩余 17 种共享/ROM WMI 子处理器、`0xe0944..0xe0952` RXDMA 状态机与 L2–L5 冷启/Mission 1:1 对照（`host-verified`，2026-12-14）

> **边界声明**：本轮为 `100%` 纯离线二进制与日志对照审计（零 `adb`、零刷机、`macos_esp` 保持在 Android `_a` 不变）。全部结论仅陈述直接观测事实，严禁猜测片上硬件因果。

### 56.1 Run 2 全部 17 种共享/ROM WMI 子处理器全量审计（`36/36` 收口，已证实）

与 §54 已审 `19` 种独立 WMI 命令严格互补（`19 + 17 = 36`，无重叠、覆盖 [`kprobe_wmi_init_full.txt`](../muyu-private-dump/android-baseline-20261213/kprobe_wmi_init_full.txt) Run 2 全部 `195` 条命令），由 `qca_cld3_kiwi_v2.ko` 符号表与 `amss20.bin` 机器码实证：

| WMI ID | Run 2 次数 / `cld3` 发送符号名 | `amss20` 顶层注册入口 | 分支解析 / 3 跳 `0xe0..0xe1` MMIO 行为 |
| --- | --- | --- | --- |
| `0x00001` | `1` (`WMI_INIT_CMDID`) | `0x018b4ca8` | 3 跳 `0` MMIO（`5` RAM 函数、`3` ROM 边） |
| `0x04003` | `9` (`WMI_PDEV_SET_PARAM_CMDID`) | `0x01cb5f50`(ROM), `0x018207b4` | `r4=0x03 -> 0x018283d8`；含参数化路由到 `0x014c6348`（`0xe0942..c000`/`0xe0a3xxxx`）；`PianoWifi` 已齐 `23/23` |
| `0x04007` | `6` (`wma_process_set_pdev_ht_ie_req`) | `0x018207b4`（唯一） | **NO-OP**：`0x01821450..64` 仅判 `r4∈{6,9,0xa}`，落至 `0x01821f4c -> 0x012b5c70` 直接返回 |
| `0x04008` | `6` (`wma_process_set_pdev_vht_ie_req`) | `0x018207b4`（唯一） | **NO-OP**：同上落至 `0x01821f4c` 直接返回 |
| `0x0401f` | `1` (`WMI_PDEV_SET_DUAL_MAC_CONFIG`) | `0x018207b4` | `0x0182173c call 0x0198f6d4` + `0x01c106ac`(ROM)；`0x0198f6d4` 3 跳 `0` MMIO |
| `0x0402e` | `2` (`send_set_del_pmkid_cache_cmd_tlv`) | `0x018207b4` | `r7=0x01840afc`；3 跳 `0` MMIO（PMKID 缓存） |
| `0x04031` | `14` (`WMI_PDEV_SET_ACTION_OUI`) | `0x018207b4` | `0x018219a0 jump 0x019830f0`；3 跳 `0` MMIO |
| `0x04034` | `2` (`WMI_PDEV_DMA_RING_CFG_REQ`) | `0x018207b4` | `0x01821aac jump 0x0198411c`；3 跳 `0` MMIO（仅 CFR/Spectral 环配置） |
| `0x1d010` | `1` (`WMI_LRO_CONFIG_CMDID`) | `0x018207b4` | `0x01821338`/`0x01821688 -> 0x0191a1d0`/`0x0191a250`；3 跳 `amss20` `0` MMIO（含 `7` ROM 边） |
| `0x05001` | `3` (`WMI_VDEV_CREATE_CMDID`) | `0x01826a64` | `r7=0x0183ab40`；3 跳 `0` MMIO |
| `0x05008` | `10` (`WMI_VDEV_SET_PARAM_CMDID`) | `0x01826a64` | `r7=0x01c84860`（**Q6 ROM 独占**，未入 `28` `w_*.bin` 窗） |
| `0x05013` | `28` (`send_process_set_ie_info_cmd_tlv`) | `0x01826a64` | `r7=0x0183b3f8`；3 跳 `0` MMIO（Beacon/Probe IE 载荷） |
| `0x1c005` | `2` (`send_set_sta_keep_alive_cmd_tlv`) | `0x01826a64` | `r7=0x01c14c1c`（**Q6 ROM 独占**，STA 保活） |
| `0x13004` | `2` (`WMI_WOW_ENABLE_CMDID`) | `0x01815bd8` | `0x01815c0c jump 0x01a0d3a0`；WoW 睡眠冲刷 `0xe0944540`/`0xe0943040`/`0xe0b500c0` |
| `0x13005` | `1` (`WMI_WOW_HOSTWAKEUP_FROM_SLEEP`) | `0x01815bd8` | `0x01815c4c jump 0x01824794`；WoW 唤醒恢复（`0xe0942..7000`/`0xe0a3xxxx`/`0xe0b5xxxx`） |
| `0x1d012` | `3` (`send_enable_enhance_multicast_offload_tlv`) | `0x019d76bc` | `r2=0x12 -> 0x019d7380`；3 跳 `0` MMIO |
| `0x29002` | `2` (`send_process_ch_avoid_update_cmd_tlv`) | `0x01f00c54` | **Q6 ROM 独占**（信道规避更新，未入 `28` `w_*.bin` 窗） |

### 56.2 `0xe0944000..0xe0952000` RXDMA 状态机现场汇总（已证实）

在合并 `amss20.bin` `PF_X` + `28` 个 `android-*/w_*.bin` ROM 窗中精确定位 `7` 组 RXDMA 状态/冲刷/空闲寄存器基址：`0xe0944540`（`7` 处，含 WoW 休眠冲刷 `0x013688b4` 轮询 `tx/rx` 队列 bit 18 并经 `0x0136892c` 检查 `0xe090e000`；另含 `0x01c21080`）、`0xe0944580`（`5` 处，如 `0x014c7050`、`0x018d31fc`）、`0xe094c000`（`10` 处，如 `0x014c64bc`、`0x014c7098` 配合 `0xe0954000`）、以及 **MAC0/MAC1 休眠唤醒/状态检查域** `0xe094e000`（`1` 处，ROM 独占 `0x01c208a8`）、`0xe094f000`（`3` 处，`0x018d3288/9c` + ROM `0x01c2083c` 读 `0xe094f034`）、`0xe0951000`（`1` 处，ROM 独占 `0x01c208b4`）与 `0xe0952000`（`3` 处，`0x018d32ac/bc` + ROM `0x01c207a0`）。

### 56.3 Level 2–5 冷启与 Mission Pass 1:1 对照（`cnss2.ko`/Android vs `Boot 80`/`PianoWifi`，已证实）

| 阶段 / 子系统 | Android (`cnss2.ko` + `dmesg_wlan.txt` + `ipc_logs_pre.txt`) | macOS Boot 80 (`boot80-wifi.log` + `PianoWifi`) | 1:1 对照结论 |
| --- | --- | --- | --- |
| **双阶段冷启 + `caldb`** | `6.789s` Pass 1 (`8316ms`, `HW_XPA:1 CalDB:0`) → `15.535s` 断链 → `16.171s` Pass 2 (`ready_extract_init_status_tlv:0`, `regdb=24278`, `bdf=88800`) | Pass 1 (`mode=7 cal=1`, `0x003e`, `caldb 8256 KiB @ 0x9f000000`, `119168/2113536` 非零字, `finishCal` 仅失败清零) → Pass 2 (`cal_done=1`, 同 `regdb`/`bdf`/`phy_ucode`) | 流程与固件载荷文件**一致**（Android `DMS QMI` 未连同为非阻塞） |
| **`cnss2.ko` 专属钩子** | `cnss_pci_config_regs` 仅判 `0x1103`/`0x1101`；`cnss_pci_load_tme_patch` 仅判 `0x110e` | 未调用两函数 | 对 WCN7850 `0x1107` 均属 **NO-OP**（`0` 实差） |
| **PCIe 链路 / L1ss** | `cnss_wlfw_send_pcie_gen_speed_sync`（支持 Gen3）+ PCIe DRV 休眠 (`cnss_pci_set_link_down`) | `Gen2 x2` (`status 30220008`)，无 ASPM/L1ss 休眠 | **已证实实差 1**（`PianoWifi` 故意保守） |
| **MHI 电源与通道拓扑** | `mhi_pm_fast_suspend/resume`（活跃 M0↔M1↔M2↔M3）；`cnss_mhi_channels` `10` 通道 + `4` 事件环 (`[32,256,32,256]`)，其中 `IPCR 20/21` 为 `64` 槽 `er=1` | `device wake` 常拉高（`0` 次 M0/M1）；仅 `2` 通道 (`IPCR 20/21`, `64` 槽) + `2` 事件环 (`32/256`) | **已证实实差 2–3**（IPCR 几何 1:1 相同，缺省为省电状态机与 LOOPBACK/DIAG/ADSP 通道） |
| **SMMU S1 与 MSI** | 实硬件 GIC MSI IRQ；`qcom,iommu-dma=fastmap` 全窗 | 32-bit 窗 `0x98000000+128 MiB`（`0` SMMU 错），而 `HOST_CAP 0x1f` 报 `384 MiB` (`0x18010000`)；轮询 RAM MSI 页 `0x98f01000` | **已证实实差 4–5**（Boot 80 全部 QMI 分配均在 `128 MiB` 内：`0x99000000` + `0x9f000000`） |
| **`stockQmi` MLO 字节** | `cnss2.ko` `0x2d818..34` 实发 `[1,1,1, 0,2,0,1,1,1]` | Boot 80 早于 `c19c4c0` 修复，现 [`WifiWlfw.h`](../drivers/soc/wifi/PianoWifi/WifiWlfw.h) 已改为 `{0,2,0,1,1,1}` | **已证实实差 6**（代码已修，待实机测） |

- **已证实**：(1) Run 2 全部 `36/36`（`19 + 17`）WMI 命令分发已完全审计：`0x04007`/`0x04008` 为 `0x018207b4` NO-OP，除 `0x04003`（`23/23` 已齐）与 `0x13004`/`0x13005`（WoW 休眠/唤醒）外，全部可展开的 `9` 个 RAM 子处理器（含 `0x0401f`/`0x0402e`/`0x04031`/`0x04034`/`0x1d010`/`0x05001`/`0x05013`/`0x1d012`）3 跳扫描 `0` `0xe094xxxx` 写入，另 `3` 个（`0x05008`/`0x1c005`/`0x29002`）位于未进窗 Q6 ROM；(2) `0xe0944..0xe0952` `7` 组状态机基址共 `30` 处命中全数归位；(3) `cnss_pci_config_regs`/`cnss_pci_load_tme_patch` 对 `0x1107` 均 NO-OP，L2–L5 与 Android 精确存在上述 `6` 项实差。全部检查固化于 [`tools/wifi-wmi-l2l5-offline-xref.py`](../tools/wifi-wmi-l2l5-offline-xref.py)。
- **推断/仍未知**：RXDMA `rx1/rx3` `R2_TP == 0`、`RING_MISC` 首帧后停于 `0x8040`、及 `rx0_tp == (dst0_hp/4)&0x3f` 的确切片上原因仍未揭示（禁猜硬件）；未上机组合包含已修 MLO 的 `piano-wifi-qmi-stock=1` / `piano-wifi-fwlog=1` 与 `0x05008`/`0x1c005`/`0x29002` 三条 Q6 ROM-only 路径。

```sh
python3 tools/wifi-wmi-l2l5-offline-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/wmi17-l2l5-closure.json
```

---

## 57. 纯离线闭环：`whal_rxdma_ring_setup` (`0x0189be7c`)、`HTT 0x0b/0x0c` 1:1 核验、`hal_srng_advance_tp` 与 `11` 次实机 `rx0_tp` vs `rx1/rx3_tp` 解耦分析（`host-verified`，2026-12-14）

> **边界声明**：本轮为 `100%` 纯离线二进制与日志对照审计（零 `adb`、零刷机、`macos_esp` 保持在 Android `_a` 不变）。全部结论严格区分**已证实**（直接来自固件机器码、`qca_cld3_kiwi_v2.ko` 符号/反汇编及实采日志）与**推断/仍未知**，严禁猜测未证实片上硬件因果。

### 57.1 `whal_rxdma_ring_setup` (`0x0189be7c`) 调用图、描述符编码与环表对照（已证实）

1. **`rx0`/`rx1`/`rx3`/`dst0` 固件建环调用图**：`amss20.bin` WLAN User-PD（`SEG[16]`）精确存在 `11` 条直接建环调用边：
   - `rx0_setup` (`0x0189bc40`, 由 `0x0191a6bc` 与 `0x0191ad88` 调用) → `0x0189bcec call 0x0189be7c`（`whal_rxdma_ring_setup`），配 `buf_size = 0x400`、`32` 项、初填 `8` 项（`hp = 0x10`）。
   - `rx1_rx3_dst0_setup` (`0x0189cb50`, 由 `wal_rx_ring_setup_msg_handler` `0x0189c8a4` 与 `0x018b6d70` 调用) → `0x0189cb74 call 0x0189be7c`（配 `rx1`）、`0x0189cbc0 call 0x0189c6f4`（`rx3_setup`）、`0x0189cbcc call 0x0189cbe4`（`dst0_setup`）；`rx3_setup` (`0x0189c6f4`, 亦由 `0x0191ad8c` 调用) 经 `0x0189c734 call 0x0189be7c` 配 `buf_size = 0x80`、`32` 项、初填 `12` 项（`hp = 0x18`）；`0x0189c800` 另于 `0x0189c904` 调用 `0x0189cbe4`。
2. **统一描述符格式器 `0x01e54b40`（`w_e54800.bin` `0x01e54b4c..0x01e54be4`）**：固定置位 `dword1` bit 10（`0x400`）并拼装 `(rbm << 28) | (ring_id << 23) | (cookie << 12)`。该格式器在 `amss20.bin` `rx0_setup` (`0x0189bdb0`)、`rx3_setup` (`0x0189c77c`) 与 Q6 ROM `w_c00c00.bin` 运行时 `rx1` 补环 (`0x01c01a34`) 中**完全共享**。
3. **Boot 80 RDDM vs Android 环描述符逐项对照**：
   - `rx0` (`0x01482910`) 在 Boot 80 RDDM 与 Android [`s_rx0ring.bin`](../muyu-private-dump/android-rxdma-hwio-20261213/s_rx0ring.bin) 上 **`32/32` 项 64 位描述符逐字全等**（`8` 个 `0x400` B 槽 `0x014a2340..0x014a3f40` 严格按 `4×` 轮转）。
   - `rx1` (`0x01484aa8`, `0x3c0` B 步长) 与 `rx3` (`0x01484bb0`, `0x80` B 步长) 在 Boot 80 RDDM 中均有 **`31/32` (`[0..30]`) 已填充**（`12` 初填 + `19` 补环 → `hp = 0x3e`），仅保留硬件自由槽 `[31] == 0/0`。

### 57.2 `qca_cld3_kiwi_v2.ko` `HTT 0x0b/0x0c` 1:1 核验、`s_rxhw` 与 `ctl88` 对平（已证实）

1. **Android 驱动符号与包长核验**：[`qca_cld3_kiwi_v2.ko`](../muyu-private-dump/os4040/modules/wifi-ref/qca_cld3_kiwi_v2.ko) 含全部 `15` 枚已审 HTT/RXDMA/REO/MON 符号；反汇编证实 `htt_srng_setup` 通过 `mov w1, #0x38` + `skb_put` 严格构造 `56 B` 消息（类型 `0xb`），`htt_h2t_rx_ring_cfg` 通过 `mov w1, #0x70` + `skb_put` 严格构造 `112 B` 消息（类型 `0xc`），与 [`WifiHtt.h`](../drivers/soc/wifi/PianoWifi/WifiHtt.h) / [`WifiDp.h`](../drivers/soc/wifi/PianoWifi/WifiDp.h) 一致，**`rx0/1/2/3/4/dst0` 硬件配置未发现剩余主机端 `HTT` 线协议缺陷**。
2. **`s_rxhw` 与 `ctl88` 全量比对**：[`s_rxhw.bin`](../muyu-private-dump/android-rxdma-hwio-20261213/s_rxhw.bin) 与 Boot 80 `q6dump rxhw` 的全部 `12` 个活跃槽（SRC `slot[0..9]` 查 `+0x10/+0x14/+0x18/+0x1c/+0x68/+0x70/+0x74/+0x88/+0x90`，DST `slot[14..15]` 查 `+0x18/+0x1c/+0x20/+0x40/+0x48/+0x4c/+0x60`）呈 **`0` 处静态配置差**；`fail-state` `88` 字控制块 (`h_ctl4000/4040/5500/6700`) 呈 **`87/88` 逐位全等**，唯一差异为已由 Boot 74a 排除单因的 `0x944090` bit 16（Android `0x00070a3f` vs Boot 80 `0x00060a3f`）。

### 57.3 `hal_srng_advance_tp` 与 `11` 次实机 `rx0_tp` vs `rx1/rx3_tp` 定量解耦（已证实）

| 观测对象 | 关键样本 / 阶段 | 指针与状态观测值 | 定量不变量 / 结论 |
| --- | --- | --- | --- |
| `boot74b..80` `snap` | 全 `11` 轮 `17` 处 `snap` | `rx0/1/3 R2_TP == 0`；未收帧 `misc=0x80c0`，首帧后 `0x8040` | 冷启硬件/固件均不实时写 SRC `R2_TP` |
| `boot79/79b/80` `q6peek` | `4` 处未排空 (`dst0_hp > dst0_tp`) | `boot80 b4`: `10/00 -> rx0_tp=0x00`；`79/79b after`: `c0/80 -> 0x20`；`80 after`: `d0/90 -> 0x24` | 严格服从 `rx0_tp == (dst0_tp // 4) & 0x3f`，同期 `rx0 R2_TP == 0` |
| `boot73..80` RDDM | `6` 处 `dst0` 排空态 (`dst0_hp == dst0_tp`) | `73: 20->08`, `73b/74a: c0->30`, `75: a8->2a`, `76: d8->36`, `80: d0->34` | `rx0_tp` 全部追平，而 `rx1_tp == rx3_tp == 0` 保持 `6/6` |
| `boot73` 特例 | 超时停在 `step 637` 前 | `rx1 hp=0x20 tp=0 st=00360008 misc=000080c0`; `r2000 misc=0x8082`; `dst0=20/20` | `rx1` 首补环未追尾、`misc` 保 `0x80c0`，仍已写 `rx0_tp=0x08` 且 `rx1/rx3_tp=0` |
| Android 基准 | `h_r2`, `s_tp_b -> h_r2_b` | `h_r2` 差 `(hp-tp)&0x3f` = `0x10 / 0x18 / 0x18`；`_b` 步进 `rx1/3 +0x0c (+6)`, `dst0 +0x30 (+6)`, `rx0 +0x0e (+7)` | 硬件常驻维持 `rx0/1/3` `8/12/12` 槽预取差并独立写回三个 `*tp_addr` |

- **`hal_srng_advance_tp` (`w_e54800.bin` `0x01e55820 -> vtable+0x78`, 函数体 `0x01e5582c..0x01e558f8`)**：仅当软件显式调用时才无条件写 `*tp_addr` (`0x01e558e8: 0xa1a0d200 memw(r0+#0x0) = r2.new`) 并按 `r3` 门控条件写 `R2_TP` (`0x01e558f8: 0x4482c308 if (!p0) memw(r2+#0x4) = r3`)；全量扫描 `amss20.bin` `PF_X` 与全部 `28` 个已采集 `android-*/w_*.bin` ROM 窗确认**对其直接调用点为 `0` 处**——Android 与 macOS 正常运行时三个 RXDMA SRC `*tp_addr` 的推进均来自硬件 RXDMA DMA 写回或未入窗 ROM。

- **已证实**：(1) `amss20.bin` 全部 `11` 条 RXDMA 建环调用边、`0x01e54b40` 共用描述符编码器及 Boot 80 vs Android `rx0` (`32/32` 相同) / `rx1`/`rx3` (`31/32` `[31]=0/0`) 闭环；(2) `qca_cld3_kiwi_v2.ko` `15` 符号 / `56 B HTT 0x0b` / `112 B HTT 0x0c` 与 `s_rxhw` `12` 活跃槽 (`0` 静态差)、`ctl88` (`87/88` 同) 闭环；(3) 全 `11` 次 macOS 实机（含 `4` 个未排空 `q6peek` 点与 `6` 个 RDDM 点）严守 `rx0_tp == (dst0_tp // 4) & 0x3f` 而 `rx1_tp == rx3_tp == 0`，且 `hal_srng_advance_tp` (`0x01e5582c`) 在 `amss20+28` 窗零直接调用。全部检查固化于 [`tools/wifi-rxdma-htt-srng-setup-xref.py`](../tools/wifi-rxdma-htt-srng-setup-xref.py)。
- **推断/仍未知**：为何同一 RXDMA 硬件引擎在 macOS 上持续向 `0x0147f30c` (`rx0_tp`) 写回且 `0` 写向同池相邻的 `0x0147f318`/`0x0147f31c` (`rx1_tp`/`rx3_tp`)，以及 QMI `0x0055`/`0x0057`、`stockQmi` 已修 MLO（`c19c4c0`）或未进窗 Q6 ROM 是否影响该硬件写回通道，仍待后续分析或授权实机验证。

```sh
python3 tools/wifi-rxdma-htt-srng-setup-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/rxdma-htt-srng-setup-closure.json
```

---

## 58. 纯离线闭环：Q6 QMI WLFW 全量分发树（`0x34`/`0x44`/`0x53`/`0x55`/`0x57`/`0x5b`/`0x3b`）、Run 2 ROM 独占 WMI（`0x05008`/`0x1c005`/`0x29002`）与 `HAL_SRNG` vtable `+0xa0`（`host-verified`，2026-12-14）

> **边界声明**：本轮为 `100%` 纯离线二进制与日志对照审计（零 `adb`、零刷机、`macos_esp` 保持在 Android `_a` 不变、`0` 项 C++ 源码修改）。全部结论严格区分**已证实**（来自 `amss20.bin` Hexagon 反汇编、`cnss2.ko`/`qca_cld3_kiwi_v2.ko` ARM64 反汇编、`w_f2c000.bin` 与实采日志）与**推断/仍未知**。

### 58.1 Q6 QMI WLFW 全量分发树与 `cnss2.ko` / `ipc_logs_pre` 1:1 闭环（已证实）

1. **`amss20.bin` `seg[16]` QMI WLFW 请求分发器（`0x01822c0c..0x018236f8` & `0x01823a48..0x01823ab0`）**：Hexagon 分组反汇编证实共分发 **`35`** 个 `cmp.eq(r17,#<id>)` QMI 请求号（`0x20, 0x22..0x27, 0x29, 0x2f..0x31, 0x33..0x34, 0x36, 0x3c, 0x40, 0x42..0x45, 0x49..0x4a, 0x4c, 0x4e..0x50, 0x53, 0x55..0x57, 0x59..0x5b, 0x5d..0x5e`），`cmp.gt(r17,#59)` 直接二分 `<=59`（`#52/#54`）与 `>59`（`#60+`），**`QMI 0x003b`（`DYNAMIC_FEATURE_MASK`）在固件分发器中彻底缺席（`0` 命中）**。
2. **Android Pass 2 冷启实发 QMI 全序（[`ipc_logs_pre.txt`](../muyu-private-dump/android-baseline-20261213/ipc_logs_pre.txt) `16.171s..16.513s`）与 `cnss2.ko` 逐项审计**：Android Pass 2 实际在线路发送 **`11`** 种 QMI 请求，[`WifiWlfw.h`](../drivers/soc/wifi/PianoWifi/WifiWlfw.h) 已实现其中 **`10/11`**（含常被误认为缺失的 `kWlfwQdssDownload` `0x0044` 与 `kWlfwWlanIni` `0x002f`），唯一未发送的 `0x0055` 经完整反汇编证实为纯 PCSS 崩溃恢复开关：

| QMI 消息 ID | 名称 | Android Pass 2 实发 | `cnss2.ko` 行为 | `amss20.bin` `seg[16]` 处理器行为 | `WifiWlfw.h` 状态 |
| --- | --- | --- | --- | --- | --- |
| `0x0034` (`#52`) | `HOST_CAP` | 实发 (`16.181s`, `feat=0x6`) | `cnss_wlfw_server_arrive` (`568 B` 结构) | 拷 `#568 B` 至 `r25+#200`；**`feature_list` 仅测 bit 0/4/2(`0x014baad4` 写 `0x015288b0`)/3，未测 bit 1 (`0x02`)** | 已实现（`c19c4c0` 修 MLO） |
| `0x0044` (`#68`) | `QDSS_DNLD` | 实发 (`16.398s`, `4939 B`) | `cnss_wlfw_qdss_dnld_send_sync` (`qdss_trace_config_v2.cfg`) | `0x01822da8` 置位后 `call 0x01a27b10`（QDSS 配置） | 已实现（`kWlfwStepQdss`） |
| `0x0053` (`#83`) | `PCIE_GEN` | **未发** (`16.417s` 早退) | `cbz w8` 判空后打 `"PCIE Gen speed not setup"` 返回 | `0x01823288` 切换 PCIe 速率模式 | 无需发送 |
| `0x0055` (`#85`) | `SUBSYS_RESTART_LEVEL` | **实发** (`16.417s`, `pcss=1`, `req 55 success`) | `cnss_send_subsys_restart_level_msg` (`4 B`, `w3=#0x55`) | `0x01822e18` 打 `"QMI Platform: restart level req received"` (`seg[22]:0x0166e270`) 并写 `.bss` **`0x015423b4`**，**`0` `0xe0xxxxxx` MMIO** | 未实现（仅改 PCSS 自恢复） |
| `0x0057` (`#87`) | `PHY_CAP` | **未发** (`0` 调用点) | `cnss2.ko` 全 `33` 处 `qmi_send_request` 中 **`0` 处含 `#0x57`** | `0x018231cc -> call 0x0196dcec -> jump 0x018235c4` 只读查询，`0` MMIO | 已实现（可选） |
| `0x005b` (`#91`) | `TME_PATCH` | **未发**（早退） | `mov w9, #0x110e; cmp x8, x9; b.ne -> ret 0`（对 `0x1107` 实作 NO-OP） | `0x018234bc` 处理 TME 补丁下载 | 无需发送 |
| `0x003b` (`#59`) | `DYN_FEAT_MASK` | **未发** | 仅响应特定异步路径，冷启不触发 | 分发器完全缺席 | 无需发送 |

3. **`QMI 0x0055` 写入目标 `0x015423b4`（`##22291380`）全固件交叉引用**：扫描全部 `amss20.bin` `PF_X` 段及全 `28` 个 `android-*/w_*.bin` ROM 窗，精确锁定 `0x015423b4` 在 `amss20.bin` 仅 **`4`** 处引用（`seg[7]:0x0136fbc8` PCSS 模式分支、`seg[16]:0x01822e18` QMI `0x55` 写入、`seg[16]:0x018997d4` 设置器、`seg[16]:0x018d6428` 在 `call 0x01279434 (r0=#392)` 断言前决定是否尝试 `0x01cbc020` PCSS 自恢复），全 `28` 个 ROM 窗 **`0` 命中**——确认 macOS 不发 `0x0055` 仅保留断言触发 RDDM 抓包，不构成 `rx1_tp=rx3_tp=0` 门槛。

### 58.2 Run 2 ROM 独占 `14` 条 WMI 命令（`0x05008`/`0x1c005`/`0x29002`）全解码（已证实）

1. **[`kprobe_wmi_init_full.txt`](../muyu-private-dump/android-baseline-20261213/kprobe_wmi_init_full.txt)（Run 2 `lines[997:]`）全部 `14` 条 ROM 独占命令逐条解码**，并于 [`qca_cld3_kiwi_v2.ko`](../muyu-private-dump/os4040/modules/wifi-ref/qca_cld3_kiwi_v2.ko) 反汇编中逐一定位发送函数，证实**无一涉及 RXDMA/HWIO/SRNG 配置**：

| WMI 命令 ID | 次数 | 解析载荷（`vdev` / 字段） | `qca_cld3_kiwi_v2.ko` 精确调用点与语义 |
| --- | --- | --- | --- |
| `0x05008` (`WMI_VDEV_SET_PARAM_CMDID`) | `3` | `param=0x30 (48), val=1`, `vdev=0/1/2` | `wma_post_vdev_create_setup` (`ucfg_get_enable_sifs_burst`, `mov w2, #0x30 -> wma_vdev_set_param`, SIFS burst) |
| `0x05008` (`WMI_VDEV_SET_PARAM_CMDID`) | `3` | `param=0x2c (44), val=0x21`, `vdev=0/1/2` | `hdd_vdev_create` (`mov w1, #0x2c -> wma_cli_set_command`, RTS/CTS 门限) |
| `0x05008` (`WMI_VDEV_SET_PARAM_CMDID`) | `2` | `param=0x81 (129), val=1`, `vdev=0/1` | `hdd_vdev_create` (`wlan_mlme_get_rtt_mac_randomization`, `mov w1, #0x81 -> wma_cli_set_command`, RTT MAC 随机化) |
| `0x05008` (`WMI_VDEV_SET_PARAM_CMDID`) | `2` | `param=0xbe (190), val=4`, `vdev=0/2` | `hdd_set_vdev_phy_mode` (`mov w1, #0xbe -> wma_cli_set_command`, VDEV PHY 模式) |
| `0x1c005` (`WMI_STA_KEEP_ALIVE_CMDID`) | `2` | `len=40`, `vdev=0/1`, `method=1`, `interval=0x1e (30 s)` | `send_set_sta_keep_alive_cmd_tlv`（STA ARP 保活开关，`w6..w15==0`） |
| `0x29002` (`WMI_CH_AVOID_UPDATE_CMDID`) | `2` | `len=4`, `w0=0x01140000`（空 TLV） | `send_process_ch_avoid_update_cmd_tlv`（LTE/BT 信道避让通知） |

### 58.3 `HAL_SRNG` vtable (`0x0141d000`) `+0xa4` / `+0xa0` (`0x014c602c`) 闭环（已证实）

1. **`whal_rxdma_ring_setup` (`0x0189be7c`) 收尾分发链闭合**：[`w_f2c000.bin`](../muyu-private-dump/android-q6rom-20261213/w_f2c000.bin) `0x01f2c444` 从表基址 `0x0141d000`（`+0x78=0x01e5582c`）加载 `+0xa4` (`0x0141d0a4 -> 0x01f2c450`) 校验环参数（`+0x30` / `+0x60`），随后经 `+0xa0` (`0x0141d0a0 -> 0x014c602c`) 进入 `amss20.bin` `0x014c602c..0x014c6048`：`call 0x014c6044 (jump 0x01f2c348)` 并执行 `r2 = memw(r16+#8); memw(r2+#16) = setbit(#15); dealloc_return`（置位结构 `+0x10` bit 15）。

- **已证实**：(1) `amss20.bin` `seg[16]` QMI 分发器全 `35` ID、`0x003b` 缺席、`0x0057` 只读、`0x0034` `568 B`/`feature_list` 仅测 bit `{0,2,3,4}`、`0x0055`（Android Pass 2 实发 `req 55` `pcss=1`）仅写 `0x015423b4`（`amss20` `4` 处/`28` ROM 窗 `0` 处、`0` MMIO）且 `cnss2.ko` 对 `0x0053`/`0x005b` 均早退、`WifiWlfw.h` 已覆 `10/11` Pass 2 QMI；(2) Run 2 ROM 独占 `14` 条 WMI（`0x05008 ×10` `4` 类 param、`0x1c005 ×2`、`0x29002 ×2`）全解码至 `qca_cld3_kiwi_v2.ko` 语义调用点；(3) `HAL_SRNG` vtable `+0xa4`/`+0xa0` (`0x014c602c`) 闭环。全部核验固化于 [`tools/wifi-qmi-wmi-rom-closure-xref.py`](../tools/wifi-qmi-wmi-rom-closure-xref.py)。
- **推断/仍未知**：主线主机协议（PCIe L2–L5 QMI 已知消息及 `stockQmi` 外差异、WMI Run 2 全 `36` 种、HTT `0x0b`/`0x0c` 与已知 DP MMIO）现已 **100% 离线核查闭环**；`rx1_tp == rx3_tp == 0` 剩余待验证项已精准收敛至两类：**已编码未实机测的 `c19c4c0` MLO 修正（`stockQmi=1`）或 `0x01c00000..0x01f80000` 未进窗 Q6 ROM（可于授权后通过 `fwlog=1` 或针对性 `q6peek` / 单变量实机确认）**。

```sh
python3 tools/wifi-qmi-wmi-rom-closure-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/qmi-wmi-rom-closure.json
```

---

## 59. 纯离线闭环：L2–L5 剩余 5 项传输层实差（PCIe Gen / MHI Wake / 10ch+4er / SMMU / MSI+`wake_msi`）与 `whal_rxdma_ring_setup` 全分支对照（`host-verified`，2026-12-14）

> **边界声明**：本轮为 `100%` 纯离线二进制与日志对照审计（零 `adb`、零刷机、`macos_esp` 保持在 Android `_a` 不变、`0` 项 C++ 源码修改）。全部结论严格区分**已证实**（来自 [`cnss2.ko`](../muyu-private-dump/os4040/modules/wifi-ref/cnss2.ko)、[`mhi.ko`](../muyu-private-dump/os4040/modules/wifi-ref/mhi.ko)、[`pci-msm-drv.ko`](../muyu-private-dump/os4040/modules/wifi-ref/pci-msm-drv.ko)、[`live-fdt.dts`](../muyu-private-dump/os4040/live-fdt.dts)、[`amss20.bin`](../muyu-private-dump/os4040/firmware/kiwi/amss20.bin) 与实采日志）与**推断/仍未知**。

### 59.1 L2–L5 剩余 `5` 项传输层实差逐项关闭（已证实）

| 差集项 | Android 基线实测 / 模块定义 | macOS Boot 80 实测 / 代码配置 | 二进制 / 日志关闭依据 |
| --- | --- | --- | --- |
| PCIe 链路速率 | 冷启 `cnss_mhi_bw_scale: Setting link speed:0x1, width:0x1` + `Gen1 speed` | `status 30220008 (Gen2 x2)`（大于或高于基线速率） | Android 冷启与建环扫描本身跑在 `Gen1 x1`，macOS `Gen2 x2` 不欠带宽 |
| MHI Wake / 电源态 | 首条 `SUSPEND(6)` 发生在 `1015.841s`（QMI/WMI/扫描全程未入 `M3`） | Mission 后拉高 `dev_wake`（chan `127`）阻止芯片进 `M1/M3` | 冷启扫描期 Android 同样保持常醒，与空闲 `M3` 休眠无关 |
| MHI `10ch/4er` vs `2ch/2er` | [`cnss2.ko`](../muyu-private-dump/os4040/modules/wifi-ref/cnss2.ko) `cnss_mhi_channels` (`560 B`)：`LOOPBACK(0/1)`、`DIAG(4/5)`、`IPCR(20/21)`、`ADSP_0..3(50/51/70/71)`；`cnss_mhi_events` (`4×32 B`, elems `[32,256,32,256]`, `irq [0,1,2,1]`, `irq_mod [1,2,1,2]`) | [`WifiMhi.h`](../drivers/soc/wifi/PianoWifi/WifiMhi.h) 启用 `IPCR(20/21)` + `2` 个事件环 | [`amss20.bin`](../muyu-private-dump/os4040/firmware/kiwi/amss20.bin) 全串无 `"LOOPBACK"`，仅含 `ADSP crash`；多出 8 通道为 BT/音频离线通道与诊断/回环，零 RXDMA 依赖 |
| SMMU / DMA 一致性 / `ddr_range` | [`live-fdt.dts`](../muyu-private-dump/os4040/live-fdt.dts) `dma-coherent;`、`smmu_iova_ipa = <0xb0000000 0x10000>`；`cnss2` IOVA 窗口 `0x98000000+0x18010000` | `iova: window 0x98000000 + 128 MiB`, `sctlr 0a5f0127`, `tcr 00803520` (`kTcrSh0Ish`), `mair0 000000ff` (`kMair0Wb`), `HOST_CAP` 上报 `0x18010000` | 同域全等一致属性，且与 `rx1/rx3` 相邻同池的 `rx0` 及 `dst0` 均正常 DMA 读写无故障 |
| MSI 与 QMI `wake_msi` | `msi_users[4]`：`MHI(3@0)`/`CE(10@3)`/`WAKE(1@13)`/`DP(18@14)` 共 `32` 向量写 `0x98000040` | `cap 0x50 010a->015b`, `32` 向量入 `0x98f01000`（实测写回 `+0=00004d41`），未写 `WAKE MSI=13` | 全量扫 `amss20` `PF_X` 证 `HOST_CAP` copy 基址 `0x01532f30+200=0x01532ff8` 中 **`wake_msi_valid (0x01533000)`/`wake_msi (0x01533004)` 仅 `seg[16]:0x018186a8 -> jump 0x0122f000` 唯一读点**（纯 WoW 唤醒中断，零 RXDMA） |

- **补充核验**：[`mhi.ko`](../muyu-private-dump/os4040/modules/wifi-ref/mhi.ko) `mhi_init_mmio` 初始化标准寄存器组 (`0x58..0x6c, 0x80..0x8c, 0x98..0xa4, 0x10`) 后调 `mhi_misc_init_mmio` 查询可选扩展能力 `2/3/6`；[`pci-msm-drv.ko`](../muyu-private-dump/os4040/modules/wifi-ref/pci-msm-drv.ko) 含 `msm_pcie_cesta_map_apply` 与 `msm_pcie_config_l1ss`。

### 59.2 `whal_rxdma_ring_setup` (`0x0189be7c..0x0189c628`) `rx0`/`rx1`/`rx3` 全分支对照（已证实）

1. **三环同汇同一公共建环尾部 `0x0189c3d0`**：以基址 `r25 = 0xe0944000`（`##-527155200`）分发后：
   - **`rx0` 分支 (`0x0189c048..c090`, `0x0189c1d4..c1fc`)**：`r9 = 0xe0942258` (`rx0 R0`), `r13 = 0xe0943028` (`rx0 R2`), `r7 = 0xe094551c` → `jump 0x0189c3d0`。
   - **`rx1` 分支 (`0x0189c0d0..c1d0`)**：`r24 = 0xe0942168` (`rx1 R0`), `r2 = 0xe0943018` (`rx1 R2`), `r26 = 0xe0945500`，写 `0xe0944058` (`memw(r25+#88)`)、`0xe094673c`/`0xe0946740` → `jump 0x0189c3d0`。
   - **`rx3` 分支 (`0x0189c380..c3cc`)**：`r24 = 0xe09424b0` (`rx3 R0`), `r4 = 0xe0943050` (`rx3 R2`), `r26 = 0xe0946734` (`add(r25,##10036)`) → 顺序落入 `0x0189c3d0`。
2. **共有段 (`0x0189c3d0..0x0189c4a4`) 与 `rx0` 独有掩码**：三环共同执行 `call 0x01c9488c`（`tp_addr` 槽分配）、`call 0x01c94858`、`call 0x01f2c444`、`call 0x01c9486c`、`call 0x01f2c444`；`rx0` 另有 `0x0189c4f0..c538` 安装 `0x09249249`（`##153391689`）`h_probe` 过滤掩码（仅影响入环帧类，不改变写回路径）。

- **已证实**：(1) §56 遗留的 L2–L5 全部 `5` 项传输层实差（PCIe Gen、MHI `dev_wake`、`10ch/4er`、SMMU/`ddr_range`、`32` 向量 MSI 与 `wake_msi` 唯一读者 `0x018186a8`）均**已由原厂二进制与日志闭环排除为 `rx1_tp=rx3_tp=0` 门槛**；(2) `whal_rxdma_ring_setup` 完整反汇编证实 `rx0`/`rx1`/`rx3` 共享完全相同的 `0x0189c3d0` `tp_addr`/虚表收尾段。至此，**全部已知主机端 L2–L6 静态与协议层已 `100%` 离线核查闭环**，全部核验固化于 [`tools/wifi-l2l5-transport-rxdma-xref.py`](../tools/wifi-l2l5-transport-rxdma-xref.py)。
- **推断/仍未知**：主机端已无已知待查协议项；剩余验证入口严格收敛为**已合入但尚未实机跑过的 `c19c4c0` MLO 修正（`stockQmi=1`）+ `fwlog=1` 实机回读 Q6 日志，或对未入窗 Q6 ROM（含 `0x01f2c348` 等）进行只读补采**。

```sh
python3 tools/wifi-l2l5-transport-rxdma-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/l2l5-transport-rxdma-closure.json
```

---

## 60. 纯离线筹备：Boot 81（`c19c4c0` MLO TLV `0x26` 实机首发 + 默认关闭 `piano-wifi-fwlog` bit 1 `0x1d011`/`0x1d003` 有界捕获、干净 worktree 持久化 KC 与双镜像包，`host-verified`，2026-12-14）

在 §58–§59 将已知主机端 L2–L6 静态与协议层全部离线闭环后，本节以 **`100%` 纯离线**方式完成下一阶段实机验证所需全部代码、持久化 KernelCollection 与双路径刷机镜像筹备（**零 `adb`、零刷机、`macos_esp` 保持 `07a4224c30de3d8bc3a5a8c8a61381aef3023ca6a01b72701e01d58bfe0849c6` 于 Android `_a` 原封不动**）。

### 60.1 代码新增与单元测试（本地提交 `1847fba`，`host-verified`）

- [`WifiLink.h`](../drivers/soc/wifi/PianoWifi/WifiLink.h)：新增 `LinkOptions::captureFwlog = false`（默认关闭）、`kFwlogRingMax = 24`、`kFwlogWords = 8`、`FwlogEntry` 与 `Link` 环形计数（`fwlogRing` / `fwlogHead` / `fwlogCount` / `fwlogTotal` / `fwlogDropped` / `fwlogEpochMs`），抽出统一助手 `linkdetail::recordFwlog` 并在 `onEvent` 的 `kWmiEvtDiag` (`0x1d011`) 与 `kWmiEvtDebugMessage` (`0x1d003`) 两条事件分支共享调用。
- [`PianoWifi.cpp`](../drivers/soc/wifi/PianoWifi/PianoWifi.cpp)：`gArgs.fwlog = bootArg("piano-wifi-fwlog", 0);`（bit 0 控制 `wlfwStart` 的 `sendIni`，bit 1 控制 `options.captureFwlog`）；新增有界只读转储 `dumpFwlog(const char *when)`，仅当 `(gArgs.fwlog & 2u)` 置位时于 `before-scan` / `after-scan` / `fail-state` 输出最近至多 `24` 条、`每条 <= 8` 个 `uint32_t` 的日志。
- [`wmi_host.cpp`](../drivers/soc/wifi/PianoWifi/tests/wmi_host.cpp) 与 [`tools/wifi-boot81-fwlog-audit.py`](../tools/wifi-boot81-fwlog-audit.py)：新增并注册 `testFwlogCapture()`（验证默认 OFF 零记录、非扫描阶段开启后可捕获、截断 TLV 安全、`kFwlogWords=8` 上限与超过 `24` 条滚动覆盖）；新增审计脚本固化上述源码不变量及 `boot81a/81b` 工件校验（`--out` 拒写仓内，`rc=2`）。
- **主机自测全部通过**：`14/14` 项主机单元测试 + `5/5` ASan/UBSan（`wmi_host`、`qmi_host`、`sta_host`、`dp_host`、`ba_host`）+ `wifi-flow-audit.py` + `wifi-boot-matrix.py --check` + `wifi-boot81-fwlog-audit.py --selftest --check` 全 `PASS`。

### 60.2 干净独立 worktree 持久化 KC 与 Boot 81a / Boot 81b 双镜像包（已证实）

1. **持久化 KC（来自提交 `1847fba` 干净独立 worktree `.wt-boot81`，构完已删除 worktree）**：
   - 产物：`../muyu-build/boot81-mlo-fwlog-offline/kernelcollection-persistent.bin`（`112541696` bytes，SHA-256 `354404f4b4150d3d109d03822e91b039bceb6fa668007088f923d061936c85eb`）。
   - 链接结果（`collection-persistent.log`）：`78 entries and 321 private segments; all requested bundles present`、`0 problem slots`、`com.unixnu.driver.PianoWifi` (`871` pointers)、`com.unixnu.driver.PianoWifiEthernet` (`1675` pointers)。
2. **双路纯离线 Boot 81 镜像包**（完全复用 `boot80-q6peek-h5/pack.py` Docker 流程与基线 boot-args，`--selftest --check --kc-dir ... --image-dir ...` 全通过）：

| 镜像包 | `boot-args` 差异 | `esp.img` SHA-256 | `esp.simg` SHA-256 | `BOOT.BIN` SHA-256 | `boot-esp-persistent.img` / `boot-args.txt` |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `../muyu-build/boot81a-mlo-fix/image` | 单变量实机首测 `c19c4c0` MLO TLV `0x26`（`piano-wifi-qmi-stock=1`，`piano-wifi-fwlog` 默认 `0`） | `7cb10b2efddd51018f7c77b0243cce33e9195f7bbffa7a90a48bed52a85723eb` | `128ac5ed086b3113aedaf135fa77a1e678bd86c2aa0215a3fab2ccafe6d27756` | `7a0c03d16f9edf299e1b6e8758fbcadfccf7729c463c8f359c1b68a15ccf4391` | `32b43a7cadbe4fca4b308732e2961f79672b8f1d324995479e58b2bc48910899` / `93d283ad1746188770b761aa6d657860023196067c18f6939f2d7423c41180e7` |
| `../muyu-build/boot81b-fwlog/image` | 同 KC 叠加 `piano-wifi-fwlog=3`（若 `81a` 仍卡 `rxdma_ring0_hp == 0`，启用 `sendIni=1` + `0x1d011`/`0x1d003` 有界回读） | `f170159b20049fb23a21a43714640c1fb363f0b4f55c39e619dbb22e189b0fb4` | `bd67e5e51db75cf1a3ef5616634ae2707432d90f9e4edd9bf3c1afc2255f1523` | `f0e153b93c406596a0404a8389361926a8126722cbfb78629bea93cb6f091982` | `32b43a7cadbe4fca4b308732e2961f79672b8f1d324995479e58b2bc48910899` / `c0619b8359faabccb40ca3d55aea7f32197644468feb21480808f739988eb148` |

- **已证实**：默认 OFF 的 `piano-wifi-fwlog` bit 1 有界 `0x1d011`/`0x1d003` 捕获、`c19c4c0` 原厂对称 MLO TLV `0x26` 洁净状态、干净 worktree 持久化 KC 与 Boot 81a/81b 双镜像包完整哈希一致性均已在主机与镜像层面离线证实，且实机零改动。
- **待实机判定（推断/仍未知）**：`c19c4c0` MLO TLV `0x26` 修正能否在实机解锁 `rxdma_ring0_hp > 0`，以及若仍未解锁时 Q6 `0x1d011`/`0x1d003` 会报出何种内部门限或拒绝码，须待用户明确授权刷入 Boot 81a（必要时 Boot 81b）后实机验证。

```sh
python3 tools/wifi-boot81-fwlog-audit.py --selftest --check \
  --kc-dir ../muyu-build/boot81-mlo-fwlog-offline \
  --image-dir ../muyu-build/boot81a-mlo-fix/image \
  --image-dir ../muyu-build/boot81b-fwlog/image
```

---

## 61. Boot 81a 实机结果（`c19c4c0` MLO TLV `0x26` 修正首发 + `piano-wifi-fwlog=0`、`q6peek=1`，`device-verified`，2026-12-14）

在获得用户明确实机授权后，使用 §60 构建的 [`boot81a-mlo-fix`](../../muyu-build/boot81a-mlo-fix/image/SHA256SUMS) 对平板执行单次受控 **Boot 81a** 实机测试（单变量测试 `c19c4c0` 修复后的原厂对称 MLO TLV `0x26` `{0,2,0,1,1,1}` + `piano-wifi-qmi-stock=1`，`piano-wifi-fwlog` 保持默认 `0`）。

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
| Level 7 退出 | 本轮 `8 BSSs` 未命中目标 AP（`no matching AP in scan`），`step 701` 等待 `10011 ms` 后于 `FAILED at stage 718` 退出（未进 `VDEV_START`/`line#845`） | `tools/wifi-boot-matrix.py --check` 解析 `boot81a` 为 `scan ok`，零未解析日志 |

- **已证实**：在 `stockQmi=1` 下修复为与 `cnss2.ko` 逐字节对称的 MLO TLV `0x26`（`c19c4c0`）并经实机 **Boot 81a** 验证后，**`rx1_tp = rx3_tp = 0` 与 `R2_TP = 0` 依然复现**，从而正式排除“此前 `stockQmi=1` MLO TLV `0x26` 错位”作为 `rx1_tp=rx3_tp=0` 单因。
- **推断/仍未知**：主机端所有已知 L2–L6 静态配置与 MLO QMI 差异均已实机或离线排除后，下一条实机可观测路径为已打包好的 **`../muyu-build/boot81b-fwlog/image`**（开启 `piano-wifi-fwlog=3`，即 `sendIni=1` + 捕获 Q6 `0x1d011`/`0x1d003` 事件）或对未入窗 Q6 ROM 只读转储，须待用户明确授权后执行。

```sh
python3 tools/wifi-boot-matrix.py --check --min 76
```

---

## 62. Boot 81b 实机结果（`piano-wifi-fwlog=3`：`sendIni=1` + Q6 `0x1d011` diag 有界捕获与 `q6peek=1`，`device-verified`，2026-12-14）

在用户授权后，使用 §60 构建的 [`boot81b-fwlog`](../../muyu-build/boot81b-fwlog/image/SHA256SUMS) 对平板执行单次受控 **Boot 81b** 实机测试（同份 KC `354404f4b4150d3d109d03822e91b039bceb6fa668007088f923d061936c85eb`，在 Boot 81a 基础上仅开启 `piano-wifi-fwlog=3`，同时启用 bit 0 `sendIni=1` 与 bit 1 `captureFwlog`）。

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
| Level 7 退出 | 本轮 `8 BSSs` 无匹配 AP，`step 701` 等待 `10009 ms` 后于 `FAILED at stage 718` 退出 | `tools/wifi-boot-matrix.py --check` 解析 `boot81b` 为 `scan ok`，无未解析日志 |

- **已证实**：(1) `piano-wifi-fwlog=3` 在实机同步验证了 QMI `0x002f`（`accepted`）及有界 `fwlog` 环形捕获（`29` 条 `0x1d011`、共 `42,716 B`）；(2) **正式排除“`sendIni=0` 未发 QMI `0x002f` INI”作为 `rx1_tp=rx3_tp=0` 与 `R2_TP=0` 单因**。
- **推断/仍未知**：主机侧已知静态/协议差与 `stockQmi`/`sendIni` 均已逐一排除；若不解析 `0x1d011` 后续 `1.4 KB` 二进制 diag 帧，唯一确定性根因定位入口为 **Android 零重启只读采集缺失的 Q6 ROM 代码段**（如 `0x01f2c348` 等 `amss28` 未入窗段）直读 `rx1`/`rx3` `tp_addr` 写回函数条件。

```sh
python3 tools/wifi-boot-matrix.py --check --min 76
```

---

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

## 64. 零重启 HyperOS 只读补采：候选 R1 缺失 Q6 ROM 窗与 Boot 81b `0x1d011` 交叉闭环（`device-verified` 采集 + `host-verified` 离线反汇编，2026-12-14）

在 §63 归档 WoA 离线字典并由 Boot 81a/81b 实机排除 MLO TLV `0x26` 与 `sendIni=0` 后，按零重启白名单流程对停在 HyperOS Android `_a`（`macos_esp` 保持 `f5cb9e74416b4d135eec522af346eb37df640c0205a0099e1024ddb7273ecf6a` 原封不动）执行候选 **R1** 只读补采，并完成 `100%` 纯离线 Hexagon 反汇编与脚本固化（[`tools/wifi-q6rom-rxdma-r1-xref.py`](../tools/wifi-q6rom-rxdma-r1-xref.py)）。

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
python3 tools/wifi-q6rom-rxdma-r1-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/q6rom-rxdma-r1-report.json
```

---

## 65. 纯离线筹备：Boot 82（栈安全 `piano-wifi-fwlog` bit 2 `tlv=0x11` 全量载荷捕获、`Data20.msc` 离线解码器与持久化 KC/镜像包，`host-verified`，2026-12-14）

结合 §62（Boot 81b 首次触发 `29` 条 `0x1d011` diag）与 §63–§64（`Data20.msc` 版本 `0x10018568` / `0x11038136`、含 `13,503` 条 WCN7850 ROM 词条），本节以 **`100%` 纯离线**方式完成 **Boot 82** 筹备（零 `adb`、零刷机、`macos_esp` 保持 `f5cb9e74416b4d135eec522af346eb37df640c0205a0099e1024ddb7273ecf6a` 于 HyperOS `_a` 原封不动）。

### 65.1 栈安全 bit 2 全量载荷捕获与离线解码器（本地提交 `3f1584a`，`host-verified`）

- [`WifiLink.h`](../drivers/soc/wifi/PianoWifi/WifiLink.h) / [`PianoWifi.cpp`](../drivers/soc/wifi/PianoWifi/PianoWifi.cpp)：为保护 `16 KiB` 内核线程栈（`linkReset` 会调用 `renew(link)`），全量 `32 KiB` 缓冲置于全局静态 BSS `gFwlogFullBuf[kFwlogFullMaxBytes]`（默认未挂接）；仅当启动参数 `piano-wifi-fwlog` 置位 bit 2（Boot 82 使用 `7` = bits `0|1|2`）时将 `options.fwlogFullBuf`/`fwlogFullCap` 指向 `gFwlogFullBuf`，`Link` 内仅增 `FwlogFullMeta[24]` 与偏移计数（`sizeof(Link) < 12288` 静态断言通过）。`dumpFwlog` 增量以 `fwlogfull` 与 `16` 字/行的 `fwloghex[seq] +off/len:...` 输出且跨阶段不重复。
- [`wmi_host.cpp`](../drivers/soc/wifi/PianoWifi/tests/wmi_host.cpp)：扩充 `testFwlogCapture()` 覆盖默认 OFF 零记录、外部缓冲 `64 B` 全量写入、非 `4 B` 奇数尾字节安全、满容量 `fwlogFullDropped` 递增及防越界保护；**`14/14` 项主机单测 + `5/5` ASan/UBSan（`wmi_host`、`qmi_host`、`sta_host`、`dp_host`、`ba_host`）+ `wifi-flow-audit.py` + `wifi-boot81-fwlog-audit.py --selftest --check` 全通过**。
- [`tools/wifi-fwlog-decode.py`](../tools/wifi-fwlog-decode.py)：实现 `Data20.msc`（解析全两段版本 `0x10018568`/`0x11038136`、共 `15,007` 条含 `13,503` ROM 词条）与 `WMI 0x1d011` `wlan_diag_data` 二进制子记录解码，`--selftest --check`（校验实机 `boot81b-wifi.log` `24` 条头均命中 `CONFIG_VERSION` / `CONFIG_BUILD_ID`、`--out` 拒写仓内 `rc=2`）PASS。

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
python3 tools/wifi-fwlog-decode.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/fwlog-decode-boot81b.json
```

---

## 66. Boot 82 实机验证（`piano-wifi-fwlog=7` 全量 `tlv=0x11` 捕获 + 原厂 `kiwi/Data20.msc` `100%` `478/478` 解码，`device-verified` + `host-verified`，2026-12-14）

经用户明确授权，使用 §65 构建的 Boot 82 镜像包（`../muyu-build/boot82-fwlog-full/image/`，`piano-wifi-fwlog=7`）完成单次受控实机并立刻执行 `run.zsh restore` 恢复 `macos_esp` 至原基线 `f5cb9e74416b4d135eec522af346eb37df640c0205a0099e1024ddb7273ecf6a`（Android `_a` 核验一致）；随后只读拉取本机原厂 HyperOS `/vendor/firmware_mnt/image/kiwi/Data20.msc` 并更新 [`tools/wifi-fwlog-decode.py`](../tools/wifi-fwlog-decode.py)，实现对捕获 `tlv=0x11` 固件日志的 **`478/478`（`100%`）精确解码**。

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
  - [`tools/wifi-fwlog-decode.py`](../tools/wifi-fwlog-decode.py) 对 `boot82-wifi.log` 完整解码 `seq 0..8`（`complete_trailing=0`，共 `13,196 B`）及部分打印的 `seq 9`（`320/1484 B`），产出 **`msgs=478, matched=478/478, exact_argc=478/478`**（输出写入 `../muyu-private-dump/boot82-fwlog-decoded.json`）。

### 66.2 已解码 `seq 0..9` 的 Q6 运行期关键发现与 `seq 10..28` 截断原因

1. **HTT SRNG 配置（`seq 2..3`）**：`htt_tgt_sring_setup`（`htt_tgt_rx.c:76/213`）仅调用 `wal_rx_control.c:1550`（`rx_src_ring_setup ring_id:2` 与 `ring_id:4`）、`wal_rx_control.c:1837`（`rx_dest_ring_setup ring_id:2`）及 `wal_tx_mon.c`；`rx0`/`rx1`/`rx3` 并不经由 HTT SRNG 消息创建。
2. **`rx0` 挂起/恢复与硬件过滤（`seq 3, 7`）**：`wal_rx_control.c:2292`（`rx_suspend on pdev:0, module:12/2`）与 `wal_rx_mgmt.c:374`（`rx_suspend_resume_msg on pdev:0, data_value:1/0, status ring flag 1, head 10, tail 0`）直接追踪到 `caller: 0x189ca08`（HTT 建环期）及 `caller: 0x1c45f90`（切信道前）对 `head=0x10, tail=0` 状态环的处理；`whal_recv_config_patch.c:161` 在 `mac=0` 置位 `reg_rx_filter=00002000, reg_rx_filter2=00000000`。
3. **INI 与 CTL 告警（`seq 0, 8..9`）**：`wlan_firmware_ini.c:330` 报 `g_ini_iteminfo is not allocated. No need to print`；`hca_HwComponentTrxHamilton_bdf.cpp:15635` 在扫描 CTL 阶段连续刷屏 `CTL_ENGINE: Rule NOT FOUND! found_rule = 0, regDmn = 255`（`seq 8..9` 共 `58` 次）。
4. **`seq 10..28`（尤以 `+1885ms step=626` `seq 15..28` 为主）未完整打印原因**：`fwlogfull` 报告共缓存 `22` 帧（`32,288/32,768 B`），后 `7` 帧（`seq 22..28`）超出 `32 KiB` 上限被 `dropped 7`；且一次突发输出 `seq 0..21` 时在 `seq 9 +256/1484` 触发 XNU `IOLog` ~240 行/ms 突发限流，致使 `seq 10..21` 被内核串口/DBGC 丢失，扫描实际收包（`rx0_tp=0x18` / `dst0_hp=0x80`）所处的 `seq 15..28` 尚未完整落盘。

- **已证实**：Boot 82 栈安全采集正常、`macos_esp` 已无损恢复 `f5cb9e74...`、原厂 `kiwi/Data20.msc` 解码 `diag_type=7` 达 **`478/478`** 精确匹配。
- **推断/仍未知**：扫描实际收包窗口 `seq 15..28` 中的 RXDMA 固件消息尚待后续“限速分批输出 + 覆盖/扩大捕获窗”实机补采，或先纯离线交叉反汇编 `0x189ca08`/`0x1c45f90` 与 `wal_rx_control.c`/`whal_recv_config_patch.c`。

```sh
python3 tools/wifi-fwlog-decode.py --check \
  --msc /Users/yujiale/muyu-private-dump/kiwi-Data20.msc \
  --log /Users/yujiale/muyu-private-dump/boot82-wifi.log \
  --out /Users/yujiale/muyu-private-dump/boot82-fwlog-decoded.json
```

---

## 67. 纯离线分析与 Boot 83 筹备（Boot 82 Q6 交叉反汇编、`gDeferDropped=316` 根因修复、`64 KiB`/`48` 帧 + `noteDrain()` 持久化 KC 与离线镜像包，`host-verified`，2026-12-14）

在零 `adb`、零刷机、`macos_esp` 保持 `f5cb9e74416b4d135eec522af346eb37df640c0205a0099e1024ddb7273ecf6a`（Android `_a`）原封不动的约束下，本节完成 Boot 82 解码暴露的 Q6 调用点纯离线反汇编、核平 `seq 10..21` 截断与 `316` 行日志丢失根因，并构出无损全量捕获的 **Boot 83** 持久化 KC 与离线镜像包（本地提交 `fe3d0d2`）。

### 67.1 Boot 82 Q6 交叉反汇编、`0x3003` 对比与 `gDeferDropped=316` 根因（`host-verified`）

- 新增纯离线脚本 [`tools/wifi-boot82-fwlog-xref.py`](../tools/wifi-boot82-fwlog-xref.py)（`--selftest --check` PASS、`--out` 拒写仓内 `rc=2`）：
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
python3 tools/wifi-boot82-fwlog-xref.py --selftest --check \
  --out /Users/yujiale/muyu-private-dump/boot82-fwlog-xref.json
```

## 68. Boot 83 实机验证（无损全量 `28/28` 帧 `1608/1608` Q6 日志解码：锁定 `dst0` 中断失灵、`whalStopPcuReceive status:0x8` 与延迟排水根因，`device-verified` + `host-verified`，2026-12-14）

- **单次受控实机采样与即时恢复（`device-verified`）**：按严格流程将离线镜像 `../muyu-build/boot83-fwlog-all/image/`（`esp.img` SHA-256 `6ae81dcd...`，`piano-wifi-fwlog=7`）单次刷入 `macos_esp` 后立即恢复 HyperOS `macos_esp`（`Android muyu _a, ESP verified`，`/Users/yujiale/muyu-build/boot83-fwlog-all/restore/device.sha256 == f5cb9e74416b4d135eec522af346eb37df640c0205a0099e1024ddb7273ecf6a`）：
  - `../muyu-private-dump/boot83-xnu.log`：`396988` bytes（SHA-256 `d2b4d0cca411d865f35bf0229346a1e0e590052db70f76bd6b07f3cc16ff7ea6`）
  - `../muyu-private-dump/boot83-wifi.log`：`245874` bytes（SHA-256 `2a3379eca4a882fb3759a096b476e30e7100f0e2ff94eb8a194824a21faae209`）
- **无损日志完整性实测（彻底消除 Boot 82 截断）**：
  - `options: q6peek 0x1`、`options: fwlog 0x7`，QMI `0x002f` `result 0 error 0 (accepted)`；
  - `fwlog after-scan: total 28 (diag 28 dbg 0) bytes 41272 range 4..28 [+6782 ms]`；
  - `fwlogfull after-scan: frames 0/28 bytes 41160/65536 dropped 0 [+10839 ms]`（`64 KiB` / `48` 帧环形缓冲零溢出）；
  - `log: 1117 line(s) held for 23592 ms, 1117 printed by the helper thread and 0 now`（零 `were not kept` 丢行，`noteDrain()` 完全生效）；
  - 使用 [`tools/wifi-fwlog-decode.py`](../tools/wifi-fwlog-decode.py) 对照 `../muyu-private-dump/kiwi-Data20.msc`（`VERSION 0x10018568/0x20008023`，`13287` ROM / `14791` total）全量离线解码产出 `../muyu-private-dump/boot83-fwlog-decoded.json`：**`CHECK PASS: ... headers=24, full=28, partial=0, complete_trailing=0, cfg_ver=28, cfg_build=28, msgs=1608, matched=1608/1608, exact_argc=1596/1608`**（`host-verified`）。
- **核心硬件/固件阻塞机理突破（解码 `seq 0..27` 与 `q6peek` 实证）**：
  1. **停留期间无 RX 中断，仅靠信道切换冲刷被动排出**：首个信道 `2412 MHz` 驻留约 `350 ms` 期间 `ring snap 0..2`（`+100/+200/+300 ms`）始终卡在 `events 13` 且 **0 条** `wal_rx.c:2256` 事件，尽管主机 `rxdma stage first-non-idle (step=609)` 已见 `dst0=004080c0`（bit 22 置位）与 `dst0_hp=0x18`。直至 `2412 -> 2462 MHz` 切信道时，Q6 才触发 `seq=19 +103605: [ROM #17216 s=0d] [ whal_recv_recipes.c : 1409 ] whalStopPcuReceive: RX flush failure status: 0x8` → `rx_suspend on pdev:0, module:2, status:16, flags 1, caller: 1c45f90` → `rx_suspend_resume_msg on pdev:0, data_value:1, status ring flag 1, head 10, tail 0`（`s=15`），进而唤醒 Q6 RX 线程 `s=15` 排出滞留的 `8` 个信标（`seq=19 +107192..123977 wal_rx.c:2256`, `gid:12, dup_drop|mask:0x137`），随后 `seq=24 +7923: WAL_DBGID_CHANNEL_CHANGE_FORCE_RESET: rx_stop|tx_stop = 0x90001 pf_cnt = 65535`、`seq=24 +20436: rx_suspend_resume_msg ... data_value:0 ... head 20, tail 0`、`seq=25 +1115: wal_channel_change: ... rx_suspend = 110367 ... rx_resume = 2884` 及 `seq=26` `FORWARD_TO_HOST: mgmt pkt` → `WMI_EVT_SEND EvtId=0x7001`；末信道 `2437 MHz` 因无后续切信道，残余 `3` 帧（`dst0=0xb0/0x80`）继续滞留未排。
  2. **`rx0`/`rx1`/`rx3` 消费与补充正常，`dst0`（`RXDMA2FW`）实为阻塞焦点**：`q6peek after-scan summary` 实测 `r2(rx1=00000038/00000000 rx0=00000030/00000000 rx3=00000038/00000000 dst0=000000b0/00000080) tp(rx0=00000020 rx1=00000000 rx3=00000000 dst0_hp=000000b0)`，`rx0_hp`（`0x10->0x30`）、`rx1_hp`（`0x18->0x38`）、`rx3_hp`（`0x18->0x38`）均正常递增 `+0x20`，证实 Q6 已正常消费并补充 `rx1`/`rx3` buffer，真正卡死点在于 **`dst0`（`RXDMA2FW`）驻留期内未能触发 Q6 实时 RX 中断**及 `whalStopPcuReceive` 返回 `status: 0x8`。
  3. **`whal_ilp.c` 满/空计数器排除 REO/RXDMA 环溢满**：扫描前（`seq=5..6`）与扫描后（`seq=26 +891624..892130`）`whal_ilp.c:101..125` 均打印 `PRODUCER RING FULL COUNTERS: REO2SW0..8=0x0, REO2FW=0x0, RXDMA2REO=0x0, RXDMA2FW: M0 0x0 M1 0x0`；`CONSUMER RING EMPTY COUNTERS` 除扫描前已存在且扫描后保持不变的 `WBM2RXDMA_LINK 0x1` 外其余均为 `0x0 0x0`。
  4. **扫描汇总实测**：`scan batch 1/1 id 0xa000 freq 2412/2462/2437 MHz sent 0 ms visits 3 completed 1 duration 1071 ms BSS total 9 passive`，`probe results at exit: 9 BSSs, 15 management events, 0 ignored, 68 WMI events, last event 0x1d004`。
- **离线交叉复现与下一步路线（纯离线优先）**：
  - 优先离线交叉反汇编 `Data20.msc` / `amss20.bin` / Q6 ROM：`whal_recv_recipes.c:1409`（`whalStopPcuReceive status:0x8` 触发条件与 SRNG/PCU 注册表检查）、`rx_suspend` `caller 0x1c45f90` 与 `wal_channel_change_hw_patch` / `wal_rx.c:2256`、`dst0` (`RXDMA2FW`) UMAC/CE/MSI-X 或 LM/MAC 中断映射，并核对 MHI/QMI 阶段（含 `0x0024`/`0x002f`/BDF/regDmn）是否有导致 `dst0` IRQ 未路由或 `WBM2RXDMA_LINK=0x1` 的初始化差异。

```sh
python3 tools/wifi-fwlog-decode.py --check \
  --msc /Users/yujiale/muyu-private-dump/kiwi-Data20.msc \
  --log /Users/yujiale/muyu-private-dump/boot83-wifi.log
```

## 69. Boot 83 Q6 固件日志纯离线交叉反汇编：whalStopPcuReceive status:0x8、DMAC_M0 中断路由与 SLP_TMR=0（host-verified，2026-12-14）

- **100% 纯离线**（零 `adb`、零 `fastboot`、零 `run.zsh`、未修改任何 C++/驱动/KC/ESP 与无关脏文件）：新增 [`tools/wifi-boot83-fwlog-xref.py`](../tools/wifi-boot83-fwlog-xref.py)（`--selftest --check` 全过、`--out` 拒写仓内返回 `rc=2`），对 Boot 83 无损解码全量 `28/28`（`1608/1608`）消息、`amss20.bin`、`w_1c20200.bin` / `w_1e52600.bin`、`kiwi-Data20.msc`、`boot80`/`boot83` 实机日志与 Android 基准完成交叉反汇编与定量对平：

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
python3 tools/wifi-boot83-fwlog-xref.py --selftest --check \
  --out /Users/yujiale/muyu-private-dump/boot83-fwlog-xref.json
```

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
python3 tools/wifi-dmac-irq-slp-r2-xref.py --selftest --check \
  --out /Users/yujiale/muyu-private-dump/android-dmac-irq-slp-r2-xref.json
```

## 71. 纯离线闭环：0xe0903030/3070 DMAC_CMN 总控中断、SLP_TMR 全部 5 处固件引用与 cnss2/PMK8550 时钟契约（host-verified，2026-12-14）

- **100% 纯离线**（零 `adb`、零 `fastboot`、零 `run.zsh`、未改任何 C++/驱动/KC/ESP 与无关脏文件）：新增 [`tools/wifi-dmac3070-slptmr-offline-xref.py`](../tools/wifi-dmac3070-slptmr-offline-xref.py)（`--selftest --check` 全过、`--out` 拒写仓内 `rc=2`），完成以下三项离线闭环：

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
python3 tools/wifi-dmac3070-slptmr-offline-xref.py --selftest --check \
  --out /Users/yujiale/muyu-private-dump/dmac3070-slptmr-offline-xref.json
```

## 72. 纯离线筹备 Boot 84：默认关闭只读 R2 `DMAC_CMN`/`SLP_TMR` `q6peek` bit 2 与 `PMK8550` GPIO 3 SPMI 探针、`14/14` 单测、`5/5` ASan 及离线 KC/镜像（host-verified，2026-12-14）

在 `100%` 纯离线约束下（零 `adb`、零 `fastboot`、零 `run.zsh`，`macos_esp` 保持 `f5cb9e74416b4d135eec522af346eb37df640c0205a0099e1024ddb7273ecf6a` 原封不动，不触碰任何无关脏文件），完成 **Boot 84** 默认关闭只读诊断代码、主机测试、比对脚本与干净独立 worktree 持久化 KC / 离线镜像构建。

### 72.1 默认关闭只读诊断扩展与主机测试（本地提交 `3768383`）

- [`WifiDp.h`](../drivers/soc/wifi/PianoWifi/WifiDp.h)：新增 `kQ6PeekR2Specs[8]`（`220 B`，`mem_type=0x0c` HWIO 只读 QMI `0x0030`，门控于 `piano-wifi-q6peek` bit 2 = `0x4`），1:1 对齐 Android 候选 R2：`h_903030`（`4 B`）、`h_903070`（`4 B` `DMAC_CMN` 总中断使能）、`h_906000`（`64 B` `DMAC_M0` 空闲位 `0xe0906020`）、`h_906040`（`64 B` `D_ISR_RX_OK`/`D_IMR_RX_OK`）、`h_909040`（`64 B` MAC1 镜像）、`h_b51030`（`8 B` `GLOTIM`）、`h_b9001c`（`4 B`）与 `h_b900a8`（`8 B` `SLP_TMR_VAL`）。
- [`WifiSurvey.h`](../drivers/soc/wifi/PianoWifi/WifiSurvey.h) 与 [`PianoWifi.cpp`](../drivers/soc/wifi/PianoWifi/PianoWifi.cpp)：新增 `kPmk8550GpioPins[4]`（`SID 0` 页 `0xb8..0xbb`，含 `pmk8550_gpio3` = `PPID 0x0ba` `alt_sleep_clk`）与 `surveyPmk8550Gpios`（严守 `kOpExtReadL` 只读、`piano_wcn_pmu_lock` 持锁运行）；`gArgs.q6peek` 保持默认 `0`，仅当 `gArgs.q6peek & 4u` 时在 `reportPmic()` 读 PMIC GPIO 且在 `dumpQ6Peek()` 各阶段读 `8` 块并输出 `r2_summary` 后调用 `noteDrain()`。
- [`dp_host.cpp`](../drivers/soc/wifi/PianoWifi/tests/dp_host.cpp) 与 [`wifi_host.cpp`](../drivers/soc/wifi/PianoWifi/tests/wifi_host.cpp)：新增 `kQ6PeekR2Specs` 长度/对齐/非重叠/220 B 约束断言及 `testPmk8550Gpios` 只读 SPMI 模型测试；实跑 **`14/14` 主机单测 + `5/5` ASan/UBSan**（`wmi`/`sta`/`dp`/`ba`/`qmi`，`UBSAN_OPTIONS=halt_on_error=1`）全数 `PASS`。
- 新增 [`tools/wifi-boot84-dmac3070-compare.py`](../tools/wifi-boot84-dmac3070-compare.py)：`--selftest --check` PASS（`specs=8/8 bytes_per_stage=220 pmk_gpio3=0x0ba artifacts=kc=ab56b9df83cc`），对平 Android R2 `manifest.json`/`.bin`、`live-fdt.dts` 与离线产物，且 `--out` 指向仓内直接以 `rc=2` 拒绝；同步通过 `wifi-boot80-q6peek-h5-compare.py`、`wifi-dmac3070-slptmr-offline-xref.py`、`wifi-dmac-irq-slp-r2-xref.py` 与 `wifi-flow-audit.py`。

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
python3 tools/wifi-boot84-dmac3070-compare.py --selftest --check \
  --out /Users/yujiale/muyu-private-dump/boot84-dmac3070-prep-check.json
```

## 73. Boot 84 实机验证：macOS `0xe0903070=0x9`（缺 `0x0db6`）、`0xe0906040..7f`/`9040..7f` 全等与 `PMK8550` GPIO 3 未配为 `func1` / `SLP_TMR=0`（device-verified + host-verified，2026-12-14）

经授权刷入 `../muyu-build/boot84-dmac3070/image/`（`esp.img` `4f61a7e7...`，`piano-wifi-q6peek=5 piano-wifi-fwlog=7`，`dp-full23` 关闭）完成单次受控 **Boot 84** 只读采集，测后立即通过 `run.zsh restore` 将 `macos_esp` 恢复至原 `f5cb9e74416b4d135eec522af346eb37df640c0205a0099e1024ddb7273ecf6a`（`Android muyu _a, ESP verified`）。采得 `boot84-xnu.log`（`392,188 B`, SHA-256 `0b3619cf318532f5d2e9f3f938f59902e0f487324373e16f04a2a134d90a454d`）与 `boot84-wifi.log`（`252,034 B`, SHA-256 `2c99350147d3e72557a372d3f82299bd94705d86061f2645a0f090e8c3e8352a`），全日志 `1157/1157` 行零丢行、`fwlogfull` `28/28` 帧 `dropped=0`（`wifi-fwlog-decode.py --check` `1610/1610` 全解码）；扫描收 `12` 帧/`7` BSS（无匹配目标热点，于 `step 701` 超时退出），`after-scan` 仍为 `rx0_tp=0x18, rx1_tp=0, rx3_tp=0, dst0_hp=0x88`。

### 73.1 Boot 84 R2 8 块 `q6peek`（`220 B`）vs Android 候选 R2 实机对平（`device-verified`）

- [`tools/wifi-boot84-dmac3070-compare.py`](../tools/wifi-boot84-dmac3070-compare.py) `--log` 在 `before-scan`（`+3556..3572 ms`）与 `after-scan`（`+5422..5439 ms`）均 `2–3 ms` 内零错误取回全 `8/8` 块（`rc=0, ok=0xff`）：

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
python3 tools/wifi-boot84-dmac3070-compare.py --selftest --check \
  --log ../muyu-private-dump/boot84-wifi.log \
  --out /Users/yujiale/muyu-private-dump/boot84-dmac3070-compare.json
```

## 74. 纯离线闭环 Boot 84 实机差值：`0xe0903070` 的 `0x0db6`、Boot 77 `0xe0903084` 与 `0xe0906014=0x6` 归因（host-verified，2026-12-14）

在 `100%` 纯离线条件下（零 `adb`、零 `fastboot`、零 C++/KC/ESP 改动），新增 [`tools/wifi-boot84-0db6-offline-xref.py`](../tools/wifi-boot84-0db6-offline-xref.py)（`--selftest --check` PASS、`--out` 拒写仓内 `rc=2`），反汇编 `amss20.bin` 彻底闭环 Boot 84 测得的全部 `3` 处寄存器差值：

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
python3 tools/wifi-boot84-0db6-offline-xref.py --selftest --check \
  --out /Users/yujiale/muyu-private-dump/boot84-0db6-offline-xref.json
```

## 75. 候选 R3：HyperOS 零重启只读采样 `PMK8550` GPIO 3（`alt_sleep_clk`）基线与 Boot 84 对照（device-verified + host-verified，2026-12-14）

在零重启、零刷机、Wi-Fi 持续连接（`_a` 槽 `sys.boot_completed=1`）下，临时只读挂载 `debugfs`（`mount -t debugfs -o ro`，采后立即 `umount` + `rmdir` 清理），将 HyperOS 实机 `PMK8550` `pinctrl@b800` 采样归档至 `../muyu-private-dump/android-pmk8550-gpio3-r3-20261214/`（`12` 份校验文件、`SHA256SUMS` 全通过，`macos_esp` 前后均保持 `f5cb9e74416b4d135eec522af346eb37df640c0205a0099e1024ddb7273ecf6a` 不变）。

| 观测维度 | HyperOS `_a` 实机（候选 R3） | macOS Boot 84 实机 | 结论 |
| :--- | :--- | :--- | :--- |
| `PMK8550` `gpio3`（`0x0ba`）引脚复用 | `pmk8550@0:pinctrl@b800` **`(HOG) function func1 group gpio3`**（`gpio1/2/4/5/6` 均 `UNCLAIMED`） | **`owner 0, mode=00, vin=00, pull=04, src=00, out=01, en=80`**（静态高输出，非 `func1`） | **已证实硬件时钟复用分叉** |
| `PMK8550` DTS 默认 hog 契约 | `alt_sleep_clk_default`: `pins="gpio3"`, `function="func1"`, `output-enable`, `bias-disable` | UEFI 未执行该 hog，`pinctrl-spmi-gpio` 在 macOS 侧尚无驱动 | **解释为何停留在 `src=00 out=01`** |
| WCN7850 `0xe0b900a8` (`SLP_TMR_VAL`) | `0x013e24aa`（约 `32.83 kHz` 递增，候选 R2） | `0x00000000`（Boot 83/84 全程为 `0`，`GLOTIM` 正常递增） | **直接吻合 `32.768 kHz` 输入缺失** |

- 新增 [`tools/wifi-pmk8550-gpio3-r3-xref.py`](../tools/wifi-pmk8550-gpio3-r3-xref.py)（`--selftest --check` PASS、`--out` 拒写仓内 `rc=2`）自动对平上述 `12` 份归档文件、[`live-fdt.dts`](../../muyu-private-dump/os4040/live-fdt.dts)、`boot84-dmac3070-compare.json` 与 `android-dmac-irq-slp-r2-20261214/h_b900a8.bin`。
- **已证实**：(1) HyperOS 仅通过 `pmk8550@0:pinctrl@b800` `(HOG)` 将 `gpio3` 切到 **`function func1`**，其余 `gpio1/2/4/5/6` 均为未认领；(2) macOS 上 `gpio3`（`PPID 0x0ba`）归属 **`owner EE 0`**，因 UEFI 未接管该 hog 而停在 `mode=00 src=00 out=01 en=80` 静态高电平态，致使芯片 `SLP_TMR_VAL = 0`。
- **仍未知（待判断）**：`PMK8550` GPIO 3 `32.768 kHz` 缺失究竟仅导致 `aon_pmm_sync_success 0` 还是同时影响扫描期内 `dst0` 中断 / `DMAC_M0` 排水，须通过纯离线追踪 `0xe0906030/34/3c` 硬件握手或受控对比验证。

```sh
python3 tools/wifi-pmk8550-gpio3-r3-xref.py --selftest --check \
  --out /Users/yujiale/muyu-private-dump/android-pmk8550-gpio3-r3-xref.json
```

## 76. 纯离线闭环 `DMAC_M0` `0xe0906020 / 6030 / 6034 / 603c / 6074` 与 `SLP_TMR` 耦合审计（host-verified，2026-12-14）

在 `100%` 纯离线条件下（零 `adb`、零 `fastboot`、零 C++/KC/ESP 改动），新增 [`tools/wifi-dmac-m0-6030-offline-xref.py`](../tools/wifi-dmac-m0-6030-offline-xref.py)（`--selftest --check` PASS、`--out` 拒写仓内 `rc=2`），基于 [`amss20.bin`](../../muyu-private-dump/os4040/firmware/kiwi/amss20.bin)、Q6 ROM 窗口（`w_1c92c00.bin`/`w_1c20200.bin`/`w_1c1eb00.bin`/`w_1e52600.bin`/`w_1e53800.bin`）、Android 候选 R2 与 `Boot 80/84` 实机日志完成 `DMAC_M0` 与 `SLP_TMR` 全链路审计：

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
python3 tools/wifi-dmac-m0-6030-offline-xref.py --selftest --check \
  --out /Users/yujiale/muyu-private-dump/dmac-m0-6030-offline-xref.json
```

## 77. 纯离线深挖：`HAL_SRNG` / `rx_suspend_resume_msg` 写回闭环、`rx0` vs `rx1/rx3` 8 轮实机规律与 Android H2 活态 `DMAC_M1` 对照（host-verified，2026-12-14）

在 `100%` 纯离线条件下（零 `adb`、零 `fastboot`、零 C++/KC/ESP 改动），新增 [`tools/wifi-rx-tp-writeback-offline-xref.py`](../tools/wifi-rx-tp-writeback-offline-xref.py)（`--selftest --check` PASS、`--out` 拒写仓内 `rc=2`），深入闭合软件写回路径、全 `24` 份 Android 与 `8` 轮 macOS 实机指针规律以及 Android H2 活态对照：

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
python3 tools/wifi-rx-tp-writeback-offline-xref.py --selftest --check \
  --out /Users/yujiale/muyu-private-dump/rx-tp-writeback-offline-xref.json
```

## 78. 候选 R4：HyperOS 零重启只读补采（突发 `t0/t1`、`WBM2RXDMA_LINK` 等 `3` 环 `R0` 与缺失 Q6 ROM `w_1c4cc00/1c4e400/1e51800`，device-verified + host-verified，2026-12-14）

在用户授权下对已停留在 HyperOS `_a` 的平板执行零重启、零刷写、全只读采集（通过 `/proc/cldkiwi_v2/athdiagpfs` 完成 **31/31 次白名单只读读取，合计 `12,716 B`**，全部 `rc=0`、零硬/软 `dmesg` 告警、`wifi_ok=True`、`probe_hi == probe_hi_end == 40e9ebcc1ebd...`、`h_probe == h_probe_end == 0x09249249`，采毕立即清理 `/data/local/tmp/athdiag` 并复核 `macos_esp` SHA-256 保持 `f5cb9e74416b4d135eec522af346eb37df640c0205a0099e1024ddb7273ecf6a` 不变）。原始镜像与 `manifest.json`/`SHA256SUMS` 归档于仓外私有 `../muyu-private-dump/android-rxdma-r4-20261214/`，所有结论由 [`tools/wifi-rxdma-r4-xref.py`](../tools/wifi-rxdma-r4-xref.py) 离线验真。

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
python3 tools/wifi-rxdma-r4-xref.py --selftest --check \
  --out /Users/yujiale/muyu-private-dump/android-rxdma-r4-xref.json
```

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

- **已证实**：(1) 全 `14` 组主机单测、`6` 组 ASan/UBSan、持久化 KC（`0 problem slots`）与双单变量镜像（`SHA256SUMS` 全 `OK`，[`tools/wifi-boot85-prep-compare.py`](../tools/wifi-boot85-prep-compare.py) 验真仅相差 `["piano-wifi-pmk-sleep-clk=1"]`）全部纯离线通过；(2) `macos_esp` 保持 `f5cb9e74...` 未动，`.wt-boot85` 与临时暂存目录均已清理。
- **待实机判定（推断 / 仍未知）**：`WBM2RXDMA_LINK`/`dst0 R0` 在 macOS 运行期的真实值（85A），以及恢复 `PMK8550` GPIO 3 `func1`（`SLP_TMR` 32.768 kHz 恢复计数）后 `rx1`/`rx3` `tp_addr` 写回与 `DMAC_M0` `6020`/`6030`/`6034`/`603c` 是否发生变化（85B），均须待用户授权单次实机验证。

```sh
python3 tools/wifi-boot85-prep-compare.py --selftest --check \
  --out /Users/yujiale/muyu-private-dump/boot85-prep-check.json
```

---

## 80. Boot 85B 单变量实机突破：恢复 `PMK8550` GPIO 3 `func1`（`32.768 kHz` `alt_sleep_clk`）一并修通 `SLP_TMR`、`rx1`/`rx3` `tp_addr` 回写、`DMAC_M0` 空闲与实时收帧（device-verified + host-verified，2026-12-14）

在用户显式授权下对严格单变量对照包 **`boot85b-pmk-clk`**（`esp.img` SHA-256 `4b54f10066f789a040c2502574294d54d1f55f9406254df1389d12789009af10`，仅较 `boot84`/`boot85a` 多出 **`piano-wifi-pmk-sleep-clk=1`**，带只读 `q6peek=13`）执行单次实机启动，随后立即执行 `restore` 退回 HyperOS `_a`（`macos_esp` 核验恢复 `f5cb9e74416b4d135eec522af346eb37df640c0205a0099e1024ddb7273ecf6a`）。离线日志 [`boot85b-wifi.log`](../../muyu-private-dump/boot85b-wifi.log) 与 [`boot85b-fwlog-decoded.json`](../../muyu-private-dump/boot85b-fwlog-decoded.json)（[`tools/wifi-fwlog-decode.py`](../tools/wifi-fwlog-decode.py) `msgs=1583, matched=1583/1583, exact_argc=1573/1583`）证实 **`PMK8550` GPIO 3 `alt_sleep_clk` 缺失即导致 `rx1`/`rx3` 停滞在首访信道末才被动刷新与 `DMAC_M0` 假忙的总硬件根因**：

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
   - **已证实**：macOS 下 WCN7850 Level 6 `RXDMA`/`DMAC_M0` 不空闲与 `rx1`/`rx3` 首轮停滞的唯一根因为 **`PMK8550` GPIO 3 `func1` (`32.768 kHz`) 未使能**；开启 `piano-wifi-pmk-sleep-clk=1` 后 Level 6 扫描期实时收帧、双环回写、三环归零空闲与 `DMAC_M0` 空闲已 **100% 通畅**。回归锁已固化至 [`tools/wifi-boot85-prep-compare.py`](../tools/wifi-boot85-prep-compare.py)（`--check-boot85b`）。
   - **下一步（尚未上机验证）**：(1) 将 `PMK8550` GPIO 3 `func1` 时钟恢复从调试开关转为默认安全初始化路径（或先在正常模式加 `piano-wifi-pmk-sleep-clk=1` 并闭关调试 peek）；(2) 进行 **Level 7 真实关联（WPA2-PSK/开放热点入网 + DHCP/EAPOL/数据面）** 实机推进（需先筹备 KC 与单步计划，并待用户明确授权后执行）。

```sh
python3 tools/wifi-boot85-prep-compare.py --selftest --check --check-boot85b \
  --log ../muyu-private-dump/boot85b-wifi.log \
  --out /Users/yujiale/muyu-private-dump/boot85b-compare.json
```

---

## 81. 纯离线将 `PMK8550` 32.768 kHz 时钟修复并入默认初始化，并完成 Level 7 入网路径对平审计（host-verified，2026-12-14）

在 Boot 85B 实机确认根因后，100% 纯离线（零 `adb`、零 `fastboot`、零实机刷机、零 `git push`）完成两项收口工作：将 **`PMK8550` GPIO 3 `func1`（`32.768 kHz` `alt_sleep_clk`）** 提升为 Level 2+ 默认初始化并保住 Level 1 只读零写语义，同时对照原厂 Android `kprobe_cold_init.txt` 与 `qca_cld3_kiwi_v2.ko` 核查全套 Level 7 关联命令、时序与交接开关。

1. **`PMK8550` 32.768 kHz 修复并入默认 Level 2+ 上电流程**：
   - **默认开启 + 显式退回开关**：[`PianoWifi.cpp`](../drivers/soc/wifi/PianoWifi/PianoWifi.cpp) 将 `gArgs.pmkSleepClk` 默认值由 `0` 改为 **`1`**（`bootArg("piano-wifi-pmk-sleep-clk", 1) != 0`；保留 `=0` 作纯 A/B 退回），同时维持所有调试采数参数（`q6peek` / `rxdmadiag` / `q6dump` / `fwlog` / `dpFull23`）默认 **`0`**。
   - **保住 Level 1 只读零写入契约**：将该配置从 Level 1 `reportPmic()` 迁出至独立辅助函数 **`ensurePmk8550SleepClk(stageName)`**，并在 Level 2 校准流 **`runCalPass()`** 与常规流 **`runPass()`**（持 `piano_wcn_pmu_lock(&gWcn.rails, 1)` 且紧邻 `powerUp()` 前）调用——Level 1（`piano-wifi=1 piano-wifi-spmi=1`）维持 `0 other stores`。
   - **幂等快路径（`already configured`）**：[`WifiSurvey.h`](../drivers/soc/wifi/PianoWifi/WifiSurvey.h) 新增 `pmk8550SleepClkConfigured()` 辅助函数。若 `before` 回读已匹配目标值（`mode=01 vin=00 pull=05 src=02 en=80`），`configurePmk8550SleepClk()` 直接返回 `ok=true, writesDone=0, why="already configured"`，避免冷校 Pass 1 → 任务 Pass 2 或重复重启多次触发无谓 SPMI 写；若 `!ok` 仅记日志不阻断非目标板流程。[`wifi_host.cpp`](../drivers/soc/wifi/PianoWifi/tests/wifi_host.cpp) 新增 `1b` 幂等快路径测试并重置失败路径前置状态。
2. **Level 7 入网路径纯离线对平审计（[`tools/wifi-l7-join-audit.py`](../tools/wifi-l7-join-audit.py)）**：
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
   - **已证实（`host-verified`）**：`14/14` C++ 主机单测 + `6/6` ASan/UBSan（`wmi`/`sta`/`dp`/`ba`/`qmi`/`wifi`）+ `tools/wifi-l7-join-audit.py --selftest --check` + `tools/wifi-boot85-prep-compare.py --selftest --check --check-boot85b` + `tools/wifi-flow-audit.py` 全部 PASS。
   - **尚未实机验证**：新版 KC 编译打包、默认开启 `pmkSleepClk` 在冷启校准/正常扫描的实机表现，以及 **Level 7 真实入网（Auth/Assoc/PEER_ASSOC/VDEV_UP/EAPOL/DHCP 与 `0x5005`/`0x6005` 尾字固件实收反应）**，均须待用户授权单次实机实验。

```sh
python3 tools/wifi-l7-join-audit.py --selftest --check \
  --out /Users/yujiale/muyu-private-dump/l7-join-audit.json
```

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

## 83. Pure WPA3-Only（WPA3-SAE / Group 19 NIST P-256 / PMF-Required）全栈离线实现与 Boot 88 就绪

1. **macOS `Apple80211` 能力位与认证参数核实（静态反汇编 `IO80211::Apple80211Associate2`，`0x25ed243d0`）**：
   - `WifiApple80211.h` 补齐 `kCapBits`：`kCapMfp = 48`（`handle+0x5e` bit 0）、`kCapMfpRequired = 49`（`handle+0x5e` bit 1）、`kCapWpa3Sae = 75`（`handle+0x61` bit 3）。
   - `parseAssociate()` 依据实机二进制逻辑接纳 `auth_upper & (0x1000 | 0x2000)` 发起 Pure WPA3-SAE 关联（仅允许 key cipher `10` 与 1..63 字节口令，拒绝 cipher `6` 原始 PMK）；`kCurrentNetwork` 与 `kAuthType` 按 `auth_type` 返回 `0x0400`（`3`, WPA2-PSK-SHA256）或 `0x1000`（`4`, WPA3-SAE），新增 `kRsnXe` 属性并联动扫描发布的 `"rsnxe"`（IE `244`）。
2. **内核 SAE Auth 中继、RSNXE 与 PMF-Required 联动**：
   - [PianoWifiNet.h](drivers/soc/wifi/PianoWifi/PianoWifiNet.h) 与 [WifiNet.h](drivers/soc/wifi/PianoWifi/WifiNet.h)：新增 `PIANO_WIFI_8021X_AUTH_MAX = 512`、`STATE_AUTHENTICATING = 3`、`AUTH_RX = 5`、`AUTH_TX = 21`、`AUTH_DONE = 22`、`PIANO_WIFI_AKM_SAE = 8` 与 12 字节 `struct piano_wifi_8021x_auth`；WPA3-SAE 使用 `RSN` MFPR+MFPC 与 `RSNXE` H2E 能力位 `1u << 5`。
   - [WifiSta.h](drivers/soc/wifi/PianoWifi/WifiSta.h) 与 [PianoWifi.cpp](drivers/soc/wifi/PianoWifi/PianoWifi.cpp)：新增 8000 ms `awaitAuthentication()` SAE 认证窗口、双向 Auth 帧收发队列、认证通过后复用 `generation` 切换到 `STATE_ASSOCIATED`，以及 SAE 阶段 Deauth 不盲目重试约束。
3. **`piano-wifi-supplicant` 常时间 P-256 实现与外部 Oracle 校验**：
   - 外部构建目录 `../muyu-build/boot88-wpa3-sae/piano-wifi-supplicant.c` 实现常时间 Montgomery 域 NIST P-256、无分支 40 轮 H&P 与 H2E（`HKDF-Extract/Expand` + RFC 9380 SSWU）、Anti-Clogging（status `76`：H&P 原始 token 与 H2E Container EID `255` ext `93`）、SAE Commit/Confirm（status `0/77/126` 处置、`KCK`/`PMK`/`PMKID` 及结束后清零 `rand`）以及 AKM `8` 四次握手（`desc_ver = 0`、`AES-CMAC-128`、`KDF-SHA256`、`M2 RSNXE`、`M3 IGTK`）；补充审查修复 `WifiProfile.h` 重复分支、`PianoWifi.cpp` `saeAuthRx()`/`AUTH_DONE` 竞态门控、`load_profile_state()` 缓存命中时补派 WPA2 PMK、`h.sae_h2e` 作用域约束、`say()` `-Wformat=2` 属性与 `WifiApple80211.h`/`wmi_host.cpp` codestyle 清理。
   - `--self-test` 在 C11 ASan/UBSan + `-Wformat=2 -Wunreachable-code -Wnull-dereference -Werror` 下零警告零失败通过（`PASS: 0 failure(s)`），导出的 `PT`、`PWE_H2E`、`PWE_HP`、`KCK_DET`、`PMK_DET`、`PMKID_DET` 向量与独立纯 Python P-256 / SSWU / SAE 参考脚本逐比特一致；14 组主机测试 `ALL_14_STRICT_PASS`、59 份源码风格与零双空行检查 `STYLE_OK`，Clang Static Analyzer 全扫描（14 组测试、C 源码与 supplicant，`qmi_host.cpp` 补空指针防护并清理死存储后）0 告警。
4. **`boot88-wpa3-sae` 离线镜像与脚本就绪（外部目录，未执行刷写）**：
   - `../muyu-build/boot88-wpa3-sae/piano-wifi-supplicant`（`bf626146c297f8d1d169628da24c58ddc5b87feb2dbc2b57666307c93066ae95`，`CDHash=59042b86497eddac1ec459288953d9dfbd96f658`）、`install-piano-wifi-supplicant.sh`（内嵌 base64 SHA-256 校验通过）、`apple-gpu-wifi.trustcache`（`d02ed05ff4df33de5b8ba91c7c909f875e51fd88857494cd24230f60c2a31866`）。
   - `../muyu-build/boot88-wpa3-sae-kc/kernelcollection-persistent.bin`（`0e4f700529a194d391194764b727c0699eeed9df435175f94e233e0852d93cb8`）与 `../muyu-build/boot88-wpa3-sae/image/{BOOT.BIN,esp.img,esp.simg,boot-esp-persistent.img,boot-args.txt}`（`BOOT.BIN`：`8558b61e040bb05dc2c2b8e4457469fe6b8701faa38087ee93547dea205fc292`、`esp.img`：`a25af07d938782bbcfaf4d71ae2bdd16e042034202f024f7e200bda901cd385b`、`esp.simg`：`19769f3665fa45e5a1bd227b511d9bb82a2da802c6675415d4938746dc70735a`）打包并通过 `shasum -a 256 -c SHA256SUMS` 校验，[run.zsh](file:///Users/yujiale/muyu-build/boot88-wpa3-sae/run.zsh) 语法检查通过；实机 WPA3-Only 入网待下次上机验证。
