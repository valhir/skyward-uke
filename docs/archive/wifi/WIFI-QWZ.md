# WCN7850 连接顺序对照

2026-12-13，分支 `experiment/openbsd-qwz`。本轮只改 Level 7 指定热点诊断的启动顺序。默认关闭。主机模拟通过。Boot 65 已实测 B 组，先启动 VDEV 仍在 +7 ms 采到断言。

## 要验证的问题

Boot 63 在扫描期间止于 613。Boot 64 完成扫描，启动前已有 Peer 与 17 个 REO 队列。VDEV 启动命令发出 34 ms 后收到成功响应。以响应为零点，+2 ms BHI 正常，+7 ms 第一次采到 `014fbff9/000004d8`，驱动在 718 停止，认证帧发送数为零。RDDM 由主机随后触发，判断时序以此前的 BHI 采样为准。

如果 VDEV 启动时还没有 BSS Peer 和它的队列，同一断言特征还会出现吗？

- [OpenBSD qwz_auth](https://github.com/openbsd/src/blob/e1004a864b5a9a519eb2b0f63988b7e2184ba020/sys/dev/ic/qwz.c#L24366-L24423) 先启动 VDEV，[等待完成](https://github.com/openbsd/src/blob/e1004a864b5a9a519eb2b0f63988b7e2184ba020/sys/dev/ic/qwz.c#L21997-L22015)，再[创建 Peer 并配置数据路径](https://github.com/openbsd/src/blob/e1004a864b5a9a519eb2b0f63988b7e2184ba020/sys/dev/ic/qwz.c#L23736-L23768)。源码注释记录的故障发生在授权时，比本机的故障晚。
- [Linux 6.18 ath12k 的 WCN7850 配置](https://github.com/torvalds/linux/blob/v6.18/drivers/net/wireless/ath/ath12k/hw.c#L1405-L1437) 开启 `vdev_start_delay`。[mac.c](https://github.com/torvalds/linux/blob/v6.18/drivers/net/wireless/ath/ath12k/mac.c) 中搜索此字段可见 STA 路径允许先建 Peer，再启动 VDEV。两个项目给出了不同的做法，需在本机固件上验证。
- 本轮沿用 PianoWifi 的 IOKit、DMA、HTT、WMI 报文和速率设置。OpenBSD 的管理帧速率调整、分片处理等差异单独保留，避免混入这次比较。

## 实验设置

两组使用同一个新 KC、Boot 64 指定的同一热点和 `piano-wifi-authdelay=1`。热点标识仅保留在本地构建目录。只有 `piano-wifi=7`、非 native boot、带有效 `piano-wifi-l7target` 的诊断会进入本实验。

| 组别 | 相对 Boot 64 的参数变化 | 预期阶段 |
| --- | --- | --- |
| control | 无 | 704 → 705 → 706 → 707 → 708 → 718 → 709 |
| qwz | 增加 `piano-wifi-qwz=1` | 704 → 708 → 705 → 706 → 707 → 必要时 718 → 709 |

500 ms 是本地诊断观察期。对照组延后认证。实验组在启动成功响应后，先观察至少 500 ms 再发送 PEER_CREATE。两组均从启动响应开始校验目标 Beacon 或 Probe Response，窗口为 `piano-wifi-l7step`（默认 3000 ms）。实验组能记住提前收到的匹配帧，完成 Peer 设置后可直接进入 709。若需进一步区分观察时间和顺序的影响，可单独去掉实验组的 `piano-wifi-authdelay=1` 再比较。

## 判读

1. 两组都需完成扫描并选中同一目标。止于 613、没有目标、或未收到成功的启动响应，都不足以比较启动后的行为。
2. 检查 `kiwi VDEV bytes` 行。对照组预期 `queues 17`，实验组预期 `queues 0`。实验组还应打印 `qwz order`。阶段 705 包括观察期，只有 `qwz PEER_CREATE sent` 代表传输层已接受命令。
3. 若实验组在发 Peer 之前仍出现相同 BHI 特征，说明这次故障不需要预先创建 Peer。下一步核对公共 RXDMA / HTT 环映射。
4. 若发 Peer 后才出现异常，核对首次异常与 Peer Map、首条 REO 命令的相对时间。若仅 718 超时，先查看 `sync RX` 的目标帧计数和丢弃原因。进入 709 后以实际 TX、ACK、认证响应和关联结果分别判断。
5. 若要回到对照组，去掉 `piano-wifi-qwz` 即可。两个镜像都是实验构建，设备回退仍使用原先核验过的备份。

## 主机验证

按 [README-WIFI](../../wifi/README.md) 的主机测试段运行。新增 `tests/sta_host.cpp::testQwzOrder` 覆盖 499/500 ms 边界、早到和晚到的目标帧、启动拒绝、停止及传输阻塞、同步超时、关闭 Peer Map 或队列等分支。原有 `testJoinWpa2` 继续逐条核对默认命令顺序。模拟器无法复现闭源 Q6 固件行为。

## 本机离线归档

代码提交 `b4a177d`，基线 `d2359eb`。目录为 `../muyu-build/qwz.lUm6CFRz/`。14 组普通测试、WMI / STA / DP / BA 四组 ASan 与 UBSan、原厂流程审计、Q6 布局核查和启动日志矩阵解析均通过。KC 包含 78 个条目、321 个私有段。

| 文件 | SHA-256 |
| --- | --- |
| `kernelcollection-persistent.bin` | `fcc2cf6ddefd43da66acc8ebe9fd33f3104b9164774043b1a4d2225c4efcb97e` |
| `control/esp.img` | `3ad3532190f0c829bff6d686f703e94434882b381d2d74113560ebabff73b1bd` |
| `qwz/esp.img` | `29e31a05fd30ab97d631fc5bd3c3593cc432e6b3033dd311dea6f505a6ce9bb4` |

两个目录各有 `SHA256SUMS`。打包时已验证稀疏镜像的展开哈希。运行 `python3 ../muyu-build/qwz.lUm6CFRz/check.py` 可离线复核两个 BOOT.BIN 内的 KC、数据种子、信任缓存及参数差异。本轮只启动了 B 组，A 组保留作对照。

## Boot 65 结果

[实机日志对照](WIFI-MUYU-FLOW.md#boot-65-openbsd-qwz-b-组实机结果) 落在判读第 3 种情况。进入 705 后还在等待 500 ms 观察期结束，+7 ms 就检测到异常。没有 `qwz PEER_CREATE sent`，退出摘要确认无 Peer、无队列、无 TX。下一步优先核对扫描与启动后共用的接收环路径。默认顺序不变。
