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
| VDEV 挂接时的判断 | `dp_vdev_attach_wifi3` 在 `0x17a04` 有前置分支，随后检查 cfg 的 `+0x20e/+0x210/+0x20c`。最后一项是 RX hash。只有 hash 打开时也能进入种子路径。原厂编译默认开启 hash，运行值未采集。 |
| 生成种子 | BE 操作表 `0x4e0+0x198=0x678`，`0x17abc` 间接调用 `dp_get_rx_hash_key_be`。两次 `get_random_bytes` 分别为 20 和 44 B。 |
| 分派 | `.data dp_ol_if_ops 0xf0d8+0x48` 对应 `target_if_lro_hash_config`，调用点 `0x17af4`。随后经 `wmi_unified_lro_config_cmd` 和 `.data tlv_ops 0xd948+0x260`。 |
| 编码 | `send_lro_config_cmd_tlv` 从 `0x135018` 开始，TLV 头 `0x01aa004c`，PDEV 写在 `+0x4c`，发送长度 80 B，命令号 `0x1d010`。 |

本地 [WifiSta.h](../drivers/soc/wifi/PianoWifi/WifiSta.h) 的 Peer 默认路由设置了 `kDpRxHashEnable`，没有找到对应的 WMI 种子命令。Boot 65 在创建 Peer 前已失败，Boot 63 在扫描时已失败，因此 **Peer 默认路由位本身解释不了两次故障**。若原厂在 VDEV 挂接时就配置种子，这条差异会早于两个触发点。当前所有哈希槽又都指向 SW1，缺种子对分流的影响可能很小。不能据此把它判为根因。

## 2. 从 DMA 窗口到进入扫描

| 阶段 | OpenBSD 代码 | PianoWifi 与判断 |
| --- | --- | --- |
| 映射、指针与影子寄存器 | `qwz_hal_srng_shadow_config` 跳过 DMAC/PMAC，`qwz_hal_srng_setup` 为 LMAC 分配 RDP/WRP 指针，方向依据 SRC/DST 切换 | `WifiWlfw.h` 为 UMAC/CE 生成表，Boot 63 有 34 项，64/65 为 36 项（多 CE7 两项）。`WifiHtt.h::planRing` 给每个 LMAC 环独立 HP/TP，连续存放，偏移由 HTT 明示。没有证据要求这两组指针按 OpenBSD 的分区排列。 |
| DMA 可见性 | 为 RX mbuf 做 PREREAD、POSTREAD 同步，再卸载映射 | `PianoWifi.cpp` 使用写合并别名，`WifiHtt.h` 和 `WifiDp.h` 使用 DMA 屏障，发布目的环尾前还有完整屏障。普通主机回放无法验证真机一致性。 |
| 公共环 | `qwz_dp_alloc` 先建 WBM idle/link、CC 和公共环，再分配 RXDMA。REO DST 在 WMI INIT 前另建 | `dpPlan/dpProgramRange` 在 INIT 前分两阶段完成 13 个块。两端均有 idle、SW2WBM、REO reinject/exception/cmd/status 和四条 REO DST。两端 TX 完成用 WBM2SW0/2/4，RX release 用 3。不能因 RX RBM=6 就补配 WBM2SW1。 |
| 版本与模式 | 1 个逻辑 PDEV、2 个 RXDMA。统一 READY 后请求 DBS，再发 4 B HTT 版本请求并等回复。超时失败，大版本不匹配的 ENOTSUP 被上层放行 | Boot 65 的 EXT2 已解析，服务 304 为 yes，`wmiSkipLegacyPdevSetup` 跳过旧模式和 PDEV 参数组。先发信道表再握手。版本超时也能继续，本次实收 3.129。不能照搬 DBS 命令。 |
| 目标挂接 | `qwz_dp_rx_htt_setup` 发 4 条 0x0b，再发 2 条 0x0c。普通路径 `rxdma1_enable=false`，`qwz_dp_rx_pdev_alloc` 直接返回，默认 monitor 配置发送代码在 `#if 0` 内 | Boot 65 在 627 → 628 → 631 → 607 → 608 依次完成版本、建环、选择、创建 VDEV、扫描。共 12 条 HTT（1+7+2+2）。Boot 63 为 10 条，缺最后两个 monitor 选择。每条成功提交只表明传输层接受。 |
| MAC 启动 | `qwz_mac_op_start` 发 PMF QoS、动态带宽、ARP AC、DFS PHYERR offload、PPDU 统计、mesh multicast 等，再更新信道表及哈希种子 | 本地有四个 PDEV 参数构造，但 Boot 65 的 EXT2 路径跳过这组。未找到对应的 DFS 和 HTT PPDU 请求。单 PDEV 0 下编译回放的 PPDU 请求为 `0e670211/0e670411`，均 4 B。接收到 HTT 0x30 格式事件不等于发过 0x11。PPDU 是统计订阅，暂列次要。 |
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
| qwz | 68 | 0400010c | 01240000 | 01100190（272 / 400） | 0 |
| Port72 | 72 | 1400010c | 01240000 | 01100190（272 / 400） | 0 |
| Kiwi112，Boot 65 | 112 | 0c00010c | 00200000 | 00000110（0 / 272） | 20 |
| KiwiMode4 | 112 | 0c00010c | 00200000 | 00000190（0 / 400） | 20 |

W0/W5/W7/W11 为十六进制，括号内是十进制字节。MAC1 的 W0 增加 0x100。共同字段 W1=2048 B，W4=BAR，W6=0xd，W8=0x00900000，MSDU_END=0。qwz 开组播、单播和 Null Data。Boot 65 仅开单播，带有效丢弃阈值 32；另两条 MON_STATUS 选择为 1408 B，过滤全零。Port72 比 qwz 多 RXMON 位及 1 个尾字。**现有三种选择均不能逐字复现 qwz**。Kiwi 的 272 来自原厂静态路径，发送端和解析端均选了 272，现有日志未包含可直接验证实际包起点的数据帧。

## 4. 接收完成与所有权回收

对照 [qwz 的 REO 异常分支](https://github.com/openbsd/src/blob/e1004a864b5a9a519eb2b0f63988b7e2184ba020/sys/dev/ic/qwz.c#L14857-L14949)、[数据交付](https://github.com/openbsd/src/blob/e1004a864b5a9a519eb2b0f63988b7e2184ba020/sys/dev/ic/qwz.c#L15807-L15939)、[PianoWifi 的 dpPoll](../drivers/soc/wifi/PianoWifi/WifiDp.h) 与 [httTurn](../drivers/soc/wifi/PianoWifi/WifiHtt.h)。

| 环节 | qwz | PianoWifi 与离线结果 |
| --- | --- | --- |
| 首投和补充 | 只填 HOST1_TO_FW，FW 填两条 MAC 环。2 KiB、RBM 6。回收后换新 mbuf；空余多时可用 free list 补充。此版 host2rxdma 中断掩码为空，不能据此假定有独立低水位中断 | 共享环投 16383 个，MAC 环初始为空。另有每 MAC 1023 个 1408 B、RBM 8 的状态缓冲区。模拟 tail=8222 时 free=8222、待归还 0、无重投。不能只凭 tail 前进就重复提交在途缓冲区。 |
| Cookie 转换 | 每页 512 项，TX、RX 分页，RX 从第 256 页起。WBM 转换请求 GLOBAL 和 SW3。转换 VA 有 magic 和 in_use 保护 | SPT 共 65536 项，存带标签的索引。RX/TX 索引可重叠，靠环区分，状态 cookie 从 16384 开始。Boot 65 WBM 转换读回 0x1ba。REO 仍以原始地址和 cookie 为主键，转换值用于核对。不能把 qwz 的 RX 起点直接放入本地 SPT。 |
| REO | 四环各 2048，IX2/3=0x43214321，老化 40/40/40/100 ms，按中断组服务；命令状态有消费者 | 四环各 2048，IX2/3=0x11111111，老化 100/100/100/40 ms，四环共享每轮 64 个名额。REO STATUS 已建，`dpPoll` 没有相应的状态处理。两端异常环 128，SW2WBM 64，REO CMD/STATUS 256/2048。 |
| REO 正常交付 | 只放行 push reason 1，先回收所有权；支持多缓冲合并 | 字段相同的两个人工单缓冲帧，reason 0 和 1 各交付 1 次。本地未用 push reason 拦截错误。要求 first 且 last、无 continuation、Ethernet 解封装，多 MSDU 和跨缓冲帧会被丢弃。 |
| REO 异常 | 先看 SW2WBM 空位，按 link 和 RBM 选择释放动作，最后交还 link 描述符 | 人工异常含两个 MSDU，重投数增加 2，SW2WBM 生产索引仍是 0。归还了数据缓冲区，未归还 link。正常环遇到 link 也只有计数。持续异常有耗尽风险。 |
| WBM2SW3 | 1024 槽。检查类型、来源、RBM 6/8，转换条目取独立 cookie 字段 | 16384 槽。转换条目使用带标签的值。模拟地址和 cookie 正确，但类型为 link 或 RBM 为 0 的条目，分别被重投一次。需在认领前判定类型和来源，再处理合法的特殊路径。 |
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
4. **固件边界。** `wal_rx_ring_setup` 在 0x189bee8 对 idx1 特判，写 +0x3a 为 8；环 +0x40 计时器对象的回调字段 +0x54 为 0x1851318，跳向 0x1c01d2c。该目标和断言对 0x1c01bfc / 0x1cbbedc 都不在本机 AMSS ELF 的文件映射段内。0x18510dc 的循环从索引 4 走到 6，也访问上下文 +0xaf4。仅靠地址接近不能把它当作断言调用者。三次 LR 序列一致，缺少触发条件所在代码。
5. **观察盲区。** 所有 30 次扫描采样的共享 tail 为 8222，MAC HP、ERR HP、STATUS TP 均为 0。两个 MAC 预填上限合计 8190，差值 32 的去向没有逐 cookie 证据。MAC 环由固件和硬件使用，主机 HP 影子为 0 无法判定实际空满。Boot 63 的 idx4 长度与本地状态缓冲区大小不符，Boot 64/65 补发两条状态选择后已一致，仍断言。Boot 53-retry1、54、56 未开状态环也曾记录 line 845，不能把状态环当作唯一必要条件。

## 6. 排查次序与复核

1. **先补证据。** 查找健康基线中 idx1 的槽、硬件指针、对象标志、对应帧和回收记录。现有 `dst_ring[0]` 指向内部 SRAM，尚缺两个主机 ERR 环在固件侧的直接映射。不要把内部索引当成同号 HTT ID。核对 Android 在目标 VDEV 首次挂接时是否实际发过 0x1d010、使用哪个 PDEV 和返回结果。
2. **只改变一项做模拟。** 可继续离线模拟仅下发哈希种子、禁用实际 LRO 的报文，验证 PDEV 映射、时序与失败处理。另做 qwz 68 B 选择与 400 B 解包的成对回放，不能只改 W7。当前对照没有修改驱动或准备新启动镜像。
3. **独立处理回收问题。** 按归属和类型校验 WBM、拒绝 REO 错误路由、在 SW2WBM 满时保留异常条目并等待空位。加上重复归还、跨环、回绕和多缓冲测试。与断言实验分开，便于归因。

本机源码缓存位于 `../muyu-build/qwz-ref/e1004a864b5a9a519eb2b0f63988b7e2184ba020/`。也可用 `--src` 指定已有的该版本 OpenBSD `sys/dev/ic`。不提供 `--dump` 时只跑主机对照。测试日志保存在 `../muyu-build/qwz-audit.ylUb1kh8/`，原始转储留在仓库外。

```sh
python3 tools/wifi-qwz-rxdma.py --dump ../muyu-private-dump
python3 tools/wifi-qwz-rxdma.py --sanitize --dump ../muyu-private-dump
python3 tools/wifi-q6-layout.py
python3 tools/wifi-flow-audit.py
python3 tools/wifi-boot-matrix.py --check
```

普通和 ASan/UBSan 对照输出相同，原厂模块 252 个函数及 246 项调用检查通过。另按 README-WIFI 运行 14 组普通主机测试和 4 组 ASan/UBSan。这里的通过表示复现了记录的行为，不能代替硬件验证。
