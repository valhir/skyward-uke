# WCN7850 接收路径对照与断言定位：文档索引

本索引保留原始 83 个章节标题，兼容已有 `#章节锚点` 引用。章节正文已按主题拆分；实验结果与验证级别以对应章节原文为准。

## 拆分文档

- [基础与接收路径（第 1–20 节）](WIFI-QWZ-RXDMA-01-20.md)
- [固件与寄存器逆向（第 21–38 节）](WIFI-QWZ-RXDMA-21-38.md)
- [Boot 77–Boot 80 记录（第 39–60 节）](WIFI-QWZ-RXDMA-39-60.md)
- [Boot 81–Boot 88 收尾（第 61–83 节）](WIFI-QWZ-RXDMA-61-83.md)

## 原章节锚点

## 1. 两端都有、本地漏掉的 RX 哈希配置

[打开本节正文](WIFI-QWZ-RXDMA-01-20.md#1-两端都有本地漏掉的-rx-哈希配置)。

## 2. 从 DMA 窗口到进入扫描

[打开本节正文](WIFI-QWZ-RXDMA-01-20.md#2-从-dma-窗口到进入扫描)。

## 3. HTT 逐字段核对

[打开本节正文](WIFI-QWZ-RXDMA-01-20.md#3-htt-逐字段核对)。

## 4. 接收完成与所有权回收

[打开本节正文](WIFI-QWZ-RXDMA-01-20.md#4-接收完成与所有权回收)。

## 5. 三次转储能定位到哪里

[打开本节正文](WIFI-QWZ-RXDMA-01-20.md#5-三次转储能定位到哪里)。

## 6. 排查次序与本轮离线落地

[打开本节正文](WIFI-QWZ-RXDMA-01-20.md#6-排查次序与本轮离线落地)。

## 7. Android 实机冷启动基线抓包对照与新增可选开关

[打开本节正文](WIFI-QWZ-RXDMA-01-20.md#7-android-实机冷启动基线抓包对照与新增可选开关)。

## 8. `rx_ring` hw 字段与 idx0/idx1 分叉（离线）

[打开本节正文](WIFI-QWZ-RXDMA-01-20.md#8-rx_ring-hw-字段与-idx0idx1-分叉离线)。

## 9. 原厂 `athdiag` / QMI `0x0030` 离线核查

[打开本节正文](WIFI-QWZ-RXDMA-01-20.md#9-原厂-athdiag-qmi-0x0030-离线核查)。

## 10. Android 原厂运行态 `athdiag` 采样（`device-verified`，2026-12-13）

[打开本节正文](WIFI-QWZ-RXDMA-01-20.md#10-android-原厂运行态-athdiag-采样device-verified2026-12-13)。

## 11. HRAM 对象差异、环身份与激活路径（离线）

[打开本节正文](WIFI-QWZ-RXDMA-01-20.md#11-hram-对象差异环身份与激活路径离线)。

## 12. Android 已连接 vs 纯扫描态对照（device-verified，2026-12-13）

[打开本节正文](WIFI-QWZ-RXDMA-01-20.md#12-android-已连接-vs-纯扫描态对照device-verified2026-12-13)。

## 13. 线程消息 `#0x41` RX 暂停/恢复与 `rx_ctxt` 状态位（离线）

[打开本节正文](WIFI-QWZ-RXDMA-01-20.md#13-线程消息-0x41-rx-暂停恢复与-rx_ctxt-状态位离线)。

## 14. Q6 ROM 受控只读采集与 `line#845` / `rx1`/`rx3` 消费逻辑（device-verified + 离线）

[打开本节正文](WIFI-QWZ-RXDMA-01-20.md#14-q6-rom-受控只读采集与-line845-rx1rx3-消费逻辑device-verified-离线)。

## 15. RXDMA 已消费 `rx1`/`rx3` 但未写回 `TP`（离线）

[打开本节正文](WIFI-QWZ-RXDMA-01-20.md#15-rxdma-已消费-rx1rx3-但未写回-tp离线)。

## 16. Android RXDMA HWIO/HCRAM 受控只读对照（device-verified，2026-12-13）

[打开本节正文](WIFI-QWZ-RXDMA-01-20.md#16-android-rxdma-hwiohcram-受控只读对照device-verified2026-12-13)。

## 17. RXDMA 新采控制块（0xe0944000..9c / 5500..7c / 6700..5c）、RING_MISC bit7 与 HAL 虚表离线逆向（离线）

[打开本节正文](WIFI-QWZ-RXDMA-01-20.md#17-rxdma-新采控制块0xe09440009c-55007c-67005cring_misc-bit7-与-hal-虚表离线逆向离线)。

## 18. Q6 RXDMA HAL 虚表全量（88/88）只读 ROM 补采与离线闭环（device-verified + 离线）

[打开本节正文](WIFI-QWZ-RXDMA-01-20.md#18-q6-rxdma-hal-虚表全量8888只读-rom-补采与离线闭环device-verified-离线)。

## 19. Boot 76 macOS vs Android 88 字 RXDMA 控制块实机对平与唯一差异 0x00944090 bit 16（device-verified）

[打开本节正文](WIFI-QWZ-RXDMA-01-20.md#19-boot-76-macos-vs-android-88-字-rxdma-控制块实机对平与唯一差异-0x00944090-bit-16device-verified)。

## 20. 方案 E：`0xe0944090` bit 16 / `halmac0-1` / `[0x01534928-2c]` 离线全表追踪与 Android 只读实测（device-verified）

[打开本节正文](WIFI-QWZ-RXDMA-01-20.md#20-方案-e0xe0944090-bit-16-halmac0-1-0x01534928-2c-离线全表追踪与-android-只读实测device-verified)。

## 21. 候选 F1：Q6 ROM `0x01c9857c` 与 `WMI 0x4003 (param 0xca=1)` 完整因果链闭环及 Boot 74a 离线裁定（device-verified + 离线）

[打开本节正文](WIFI-QWZ-RXDMA-21-38.md#21-候选-f1q6-rom-0x01c9857c-与-wmi-0x4003-param-0xca1-完整因果链闭环及-boot-74a-离线裁定device-verified-离线)` 完整因果链闭环及 Boot 74a 离线裁定（device-verified + 离线）)。

## 22. 候选 G：纯离线跨启动取证与冷启动全栈对平（`host-verified` + 离线）

[打开本节正文](WIFI-QWZ-RXDMA-21-38.md#22-候选-g纯离线跨启动取证与冷启动全栈对平host-verified-离线)。

## 23. 候选 H1：零重启 Android 只读采集剩余 `0xe094xxxx` 寄存器基准（`device-verified`）

[打开本节正文](WIFI-QWZ-RXDMA-21-38.md#23-候选-h1零重启-android-只读采集剩余-0xe094xxxx-寄存器基准device-verified)。

## 24. 候选 I：`0xe094xxxx` 之外纯离线全量审计（`host-verified` + 离线，2026-12-13）

[打开本节正文](WIFI-QWZ-RXDMA-21-38.md#24-候选-i0xe094xxxx-之外纯离线全量审计host-verified-离线2026-12-13)。

## 25. 候选 H2：零重启 Android 只读采集 `0xe090xxxx` / `[0x014052a0]` 与运行态 `rx_ring` 基准（`device-verified`，2026-12-13）

[打开本节正文](WIFI-QWZ-RXDMA-21-38.md#25-候选-h2零重启-android-只读采集-0xe090xxxx-0x014052a0-与运行态-rx_ring-基准device-verified2026-12-13)。

## 26. 候选 J：纯离线深度审计 — HRAM `#08/#25/#27/#28`、`0xe090/0xe095`、`CE4`/QMI `0x0055` 闭环（`host-verified`，2026-12-13）

[打开本节正文](WIFI-QWZ-RXDMA-21-38.md#26-候选-j纯离线深度审计-hram-082527280xe0900xe095ce4qmi-0x0055-闭环host-verified2026-12-13)。

## 27. 候选 K：纯离线 `rx0`/`rx1`/`rx3` 描述符本体、`0x0147f300` 全部 16 槽、PMIC/PCIe 与 `0xe0xxxxxx` 外设全景审计（`host-verified`，2026-12-13）

[打开本节正文](WIFI-QWZ-RXDMA-21-38.md#27-候选-k纯离线-rx0rx1rx3-描述符本体0x0147f300-全部-16-槽pmicpcie-与-0xe0xxxxxx-外设全景审计host-verified2026-12-13)。

## 28. 候选 H3：零重启 Android 只读采集 `RXOLE (0xe091/92)`、`0xe093` 与 `0xe095` 基准（`device-verified`，2026-12-13）

[打开本节正文](WIFI-QWZ-RXDMA-21-38.md#28-候选-h3零重启-android-只读采集-rxole-0xe091920xe093-与-0xe095-基准device-verified2026-12-13)`、`0xe093` 与 `0xe095` 基准（`device-verified`，2026-12-13）)。

## 29. Boot 77 只读诊断扩展与离线比对器（`host-verified`，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-21-38.md#29-boot-77-只读诊断扩展与离线比对器host-verified2026-12-14)。

## 30. Boot 77 实机只读采样：UMAC H2+H3 266/275 一致与 9 处精确差集（`device-verified`，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-21-38.md#30-boot-77-实机只读采样umac-h2h3-266275-一致与-9-处精确差集device-verified2026-12-14)。

## 31. Boot 77 全部 9 处 UMAC/RXOLE 差异纯离线闭环与 `kStockLive[13]` 错配发现（`host-verified`，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-21-38.md#31-boot-77-全部-9-处-umacrxole-差异纯离线闭环与-kstocklive13-错配发现host-verified2026-12-14)。

## 32. 纯离线主机双项修复与 `0xe090..0xe095` 之外片上写回通路闭环审计（`host-verified`，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-21-38.md#32-纯离线主机双项修复与-0xe0900xe095-之外片上写回通路闭环审计host-verified2026-12-14)。

## 33. `0xe0a3xxxx`（WBM/REO）与 `0xe0b4..0xe0bb`（PMM/CXC）及 38 项芯片 MMIO 表纯离线闭环（`host-verified`，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-21-38.md#33-0xe0a3xxxxwbmreo与-0xe0b40xe0bbpmmcxc及-38-项芯片-mmio-表纯离线闭环host-verified2026-12-14)。

## 34. `0xe0a4xxxx`（TCL）与全 `874` 处 `0xe0xxxxxx` 收口、官方 RXDMA 环表及 `rx1`/`rx3` 消费通路纯离线闭环（`host-verified`，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-21-38.md#34-0xe0a4xxxxtcl与全-874-处-0xe0xxxxxx-收口官方-rxdma-环表及-rx1rx3-消费通路纯离线闭环host-verified2026-12-14)。

## 35. 间接寻址 WMAC/RXPCU 域（`0xe0a8xxxx`/`0xe0acxxxx`）与 RXPCU↔RXDMA 联动链纯离线闭环（`host-verified`，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-21-38.md#35-间接寻址-wmacrxpcu-域0xe0a8xxxx0xe0acxxxx与-rxpcurxdma-联动链纯离线闭环host-verified2026-12-14)。

## 36. Android Mission 建 VDEV 前全 4 层冷启动 1:1 差集闭环（`host-verified`，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-21-38.md#36-android-mission-建-vdev-前全-4-层冷启动-11-差集闭环host-verified2026-12-14)。

## 37. Q6 ROM `HAL_SRNG` 全虚表、未测 `0xe090xxxx` 基线与 `cnss2.ko`/DTS 主机平台层纯离线闭环（`host-verified`，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-21-38.md#37-q6-rom-hal_srng-全虚表未测-0xe090xxxx-基线与-cnss2kodts-主机平台层纯离线闭环host-verified2026-12-14)。

## 38. 候选 H4：零重启 Android 只读采集 `WBM/REO (0xe0a3xxxx)` 与 `WMAC/RXPCU (0xe0a8/0xe0ac)` 基准（`device-verified`，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-21-38.md#38-候选-h4零重启-android-只读采集-wbmreo-0xe0a3xxxx-与-wmacrxpcu-0xe0a80xe0ac-基准device-verified2026-12-14)` 与 `WMAC/RXPCU (0xe0a8/0xe0ac)` 基准（`device-verified`，2026-12-14）)。

## 39. 主机底层 PCIe / SMMU / MHI / DTS 纯离线深度核查（`host-verified`，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-39-60.md#39-主机底层-pcie-smmu-mhi-dts-纯离线深度核查host-verified2026-12-14)。

## 40. Boot 78 离线准备：`799bb82` 主机修复 + 17 块 H2 剩余 / WBM / WMAC-RXPCU 只读诊断与镜像归档（`host-verified`，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-39-60.md#40-boot-78-离线准备799bb82-主机修复-17-块-h2-剩余-wbm-wmac-rxpcu-只读诊断与镜像归档host-verified2026-12-14)。

## 41. Boot 78 实机采样结果：H2 剩余 / WBM / WMAC-RXPCU 17 块与 `799bb82` 对平（`device-verified`，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-39-60.md#41-boot-78-实机采样结果h2-剩余-wbm-wmac-rxpcu-17-块与-799bb82-对平device-verified2026-12-14)。

## 42. Boot 78 全部 30 处硬件差集纯离线反汇编闭环（`host-verified`，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-39-60.md#42-boot-78-全部-30-处硬件差集纯离线反汇编闭环host-verified2026-12-14)。

## 43. Q6 `tp_addr` 写回通路、`0x0147f300` 池与 `R0_ST` 预取状态机纯离线闭环（`host-verified`，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-39-60.md#43-q6-tp_addr-写回通路0x0147f300-池与-r0_st-预取状态机纯离线闭环host-verified2026-12-14)。

## 44. Boot 79 离线准备：默认关闭 `piano-wifi-q6peek=1` 与 `piano-wifi-dp-full23=1`（`host-verified`，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-39-60.md#44-boot-79-离线准备默认关闭-piano-wifi-q6peek1-与-piano-wifi-dp-full231host-verified2026-12-14)。

## 45. Boot 79 `q6peek`（`QMI 0x0030`）实机采样结果与新关键反常（`device-verified`，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-39-60.md#45-boot-79-q6peekqmi-0x0030实机采样结果与新关键反常device-verified2026-12-14)。

## 46. Boot 79 纯离线深度闭环：SRC `R2+4` 语义、`0x0147f300` 全 16 槽与扫后 8 帧滞后 + Boot 79b (`dp-full23=1`) 离线打包（`host-verified`，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-39-60.md#46-boot-79-纯离线深度闭环src-r24-语义0x0147f300-全-16-槽与扫后-8-帧滞后-boot-79b-dp-full231-离线打包host-verified2026-12-14) 离线打包（`host-verified`，2026-12-14）)。

## 47. Boot 79b (`dp-full23=1 + q6peek=1`) 实机采样结果（`device-verified`，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-39-60.md#47-boot-79b-dp-full231-q6peek1-实机采样结果device-verified2026-12-14) 实机采样结果（`device-verified`，2026-12-14）)。

## 48. Boot 79b 后纯离线全量收口：4 处剩余 RXDMA R2 环、665 项非影子 BAR0 写差集、QMI/HRAM 簇与下一步最小收窄（`host-verified`，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-39-60.md#48-boot-79b-后纯离线全量收口4-处剩余-rxdma-r2-环665-项非影子-bar0-写差集qmihram-簇与下一步最小收窄host-verified2026-12-14)。

## 49. 候选 H5：零重启 Android 只读采集 `UMAC_REG (0xe014)`、`WCSS_REG (0xe0b4..ba)`、`DMAC_REG (0xe094b/900)` 与 `s_pmm_r2` 基准及 `PHYA0_REG` 更正（`device-verified`，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-39-60.md#49-候选-h5零重启-android-只读采集-umac_reg-0xe014wcss_reg-0xe0b4badmac_reg-0xe094b900-与-s_pmm_r2-基准及-phya0_reg-更正device-verified2026-12-14)`、`WCSS_REG (0xe0b4..ba)`、`DMAC_REG (0xe094b/900)` 与 `s_pmm_r2` 基准及 `PHYA0_REG` 更正（`device-verified`，2026-12-14）)。

## 50. Boot 80 离线准备：默认关闭 `piano-wifi-q6peek` bit1（`rx0/1/3 R0 +0x30..+0x4c` + H5 12 域）与持久 KC/镜像打包（`host-verified`，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-39-60.md#50-boot-80-离线准备默认关闭-piano-wifi-q6peek-bit1rx013-r0-0x300x4c-h5-12-域与持久-kc镜像打包host-verified2026-12-14)。

## 51. Boot 80（`piano-wifi-q6peek=3`）实机采样结果：Q6 侧 `rx0/1/3 R0 +0x30..+0x4c` 与 H5 15 块对平（`device-verified`，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-39-60.md#51-boot-80piano-wifi-q6peek3实机采样结果q6-侧-rx013-r0-0x300x4c-与-h5-15-块对平device-verified2026-12-14)。

## 52. Boot 80 后纯离线全量闭环：H5 剩余 5 块 `WFSS_PMM`/`wcss_b4/b5/ba`、`VDEV +12 ms` 断言与 HRAM 54 簇（`host-verified`，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-39-60.md#52-boot-80-后纯离线全量闭环h5-剩余-5-块-wfss_pmmwcss_b4b5bavdev-12-ms-断言与-hram-54-簇host-verified2026-12-14)。

## 53. 纯离线闭环：QMI 1:1 二进制审计（发现并修复 stockQmi MLO 缺陷）、PHYA0_REG、48 项 INT_SETUP/MSI 与 HRAM C24..C37（host-verified，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-39-60.md#53-纯离线闭环qmi-11-二进制审计发现并修复-stockqmi-mlo-缺陷phya0_reg48-项-int_setupmsi-与-hram-c24c37host-verified2026-12-14)。

## 54. 纯离线深度逆向：Boot 53–80 历史纠偏、全 36 种 Run 2 WMI/83 字 WMI_INIT 闭环、`RING_MISC` bit 7 与 `rx0_tp` 异常及全局 902 处 MMIO 地图（`host-verified`，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-39-60.md#54-纯离线深度逆向boot-5380-历史纠偏全-36-种-run-2-wmi83-字-wmi_init-闭环ring_misc-bit-7-与-rx0_tp-异常及全局-902-处-mmio-地图host-verified2026-12-14)。

## 55. 纯离线深度逆向：RXDMA 源环 `R2_TP == 0` vs `tp_addr` 硬件反常、`HAL_SRNG` 虚表与 `line#845` 闭环、`s_rxhw` 920 字及 `amss20`+28 窗 `0xe094/0xe090` 审计（`host-verified`，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-39-60.md#55-纯离线深度逆向rxdma-源环-r2_tp-0-vs-tp_addr-硬件反常hal_srng-虚表与-line845-闭环s_rxhw-920-字及-amss2028-窗-0xe0940xe090-审计host-verified2026-12-14)。

## 56. 纯离线闭环：Run 2 剩余 17 种共享/ROM WMI 子处理器、`0xe0944..0xe0952` RXDMA 状态机与 L2–L5 冷启/Mission 1:1 对照（`host-verified`，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-39-60.md#56-纯离线闭环run-2-剩余-17-种共享rom-wmi-子处理器0xe09440xe0952-rxdma-状态机与-l2l5-冷启mission-11-对照host-verified2026-12-14)。

## 57. 纯离线闭环：`whal_rxdma_ring_setup` (`0x0189be7c`)、`HTT 0x0b/0x0c` 1:1 核验、`hal_srng_advance_tp` 与 `11` 次实机 `rx0_tp` vs `rx1/rx3_tp` 解耦分析（`host-verified`，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-39-60.md#57-纯离线闭环whal_rxdma_ring_setup-0x0189be7chtt-0x0b0x0c-11-核验hal_srng_advance_tp-与-11-次实机-rx0_tp-vs-rx1rx3_tp-解耦分析host-verified2026-12-14)、`HTT 0x0b/0x0c` 1:1 核验、`hal_srng_advance_tp` 与 `11` 次实机 `rx0_tp` vs `rx1/rx3_tp` 解耦分析（`host-verified`，2026-12-14）)。

## 58. 纯离线闭环：Q6 QMI WLFW 全量分发树（`0x34`/`0x44`/`0x53`/`0x55`/`0x57`/`0x5b`/`0x3b`）、Run 2 ROM 独占 WMI（`0x05008`/`0x1c005`/`0x29002`）与 `HAL_SRNG` vtable `+0xa0`（`host-verified`，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-39-60.md#58-纯离线闭环q6-qmi-wlfw-全量分发树0x340x440x530x550x570x5b0x3brun-2-rom-独占-wmi0x050080x1c0050x29002与-hal_srng-vtable-0xa0host-verified2026-12-14)。

## 59. 纯离线闭环：L2–L5 剩余 5 项传输层实差（PCIe Gen / MHI Wake / 10ch+4er / SMMU / MSI+`wake_msi`）与 `whal_rxdma_ring_setup` 全分支对照（`host-verified`，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-39-60.md#59-纯离线闭环l2l5-剩余-5-项传输层实差pcie-gen-mhi-wake-10ch4er-smmu-msiwake_msi与-whal_rxdma_ring_setup-全分支对照host-verified2026-12-14)。

## 60. 纯离线筹备：Boot 81（`c19c4c0` MLO TLV `0x26` 实机首发 + 默认关闭 `piano-wifi-fwlog` bit 1 `0x1d011`/`0x1d003` 有界捕获、干净 worktree 持久化 KC 与双镜像包，`host-verified`，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-39-60.md#60-纯离线筹备boot-81c19c4c0-mlo-tlv-0x26-实机首发-默认关闭-piano-wifi-fwlog-bit-1-0x1d0110x1d003-有界捕获干净-worktree-持久化-kc-与双镜像包host-verified2026-12-14)。

## 61. Boot 81a 实机结果（`c19c4c0` MLO TLV `0x26` 修正首发 + `piano-wifi-fwlog=0`、`q6peek=1`，`device-verified`，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-61-83.md#61-boot-81a-实机结果c19c4c0-mlo-tlv-0x26-修正首发-piano-wifi-fwlog0q6peek1device-verified2026-12-14)。

## 62. Boot 81b 实机结果（`piano-wifi-fwlog=3`：`sendIni=1` + Q6 `0x1d011` diag 有界捕获与 `q6peek=1`，`device-verified`，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-61-83.md#62-boot-81b-实机结果piano-wifi-fwlog3sendini1-q6-0x1d011-diag-有界捕获与-q6peek1device-verified2026-12-14)。

## 63. 离线参考物料归档：WoA FastConnect 7800（`1.0.4392.1500`）CAB 拆解与 `Data20.msc` ROM 诊断字典匹配（纯离线，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-61-83.md#63-离线参考物料归档woa-fastconnect-78001043921500cab-拆解与-data20msc-rom-诊断字典匹配纯离线2026-12-14)。

## 64. 零重启 HyperOS 只读补采：候选 R1 缺失 Q6 ROM 窗与 Boot 81b `0x1d011` 交叉闭环（`device-verified` 采集 + `host-verified` 离线反汇编，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-61-83.md#64-零重启-hyperos-只读补采候选-r1-缺失-q6-rom-窗与-boot-81b-0x1d011-交叉闭环device-verified-采集-host-verified-离线反汇编2026-12-14)。

## 65. 纯离线筹备：Boot 82（栈安全 `piano-wifi-fwlog` bit 2 `tlv=0x11` 全量载荷捕获、`Data20.msc` 离线解码器与持久化 KC/镜像包，`host-verified`，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-61-83.md#65-纯离线筹备boot-82栈安全-piano-wifi-fwlog-bit-2-tlv0x11-全量载荷捕获data20msc-离线解码器与持久化-kc镜像包host-verified2026-12-14)。

## 66. Boot 82 实机验证（`piano-wifi-fwlog=7` 全量 `tlv=0x11` 捕获 + 原厂 `kiwi/Data20.msc` `100%` `478/478` 解码，`device-verified` + `host-verified`，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-61-83.md#66-boot-82-实机验证piano-wifi-fwlog7-全量-tlv0x11-捕获-原厂-kiwidata20msc-100-478478-解码device-verified-host-verified2026-12-14)。

## 67. 纯离线分析与 Boot 83 筹备（Boot 82 Q6 交叉反汇编、`gDeferDropped=316` 根因修复、`64 KiB`/`48` 帧 + `noteDrain()` 持久化 KC 与离线镜像包，`host-verified`，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-61-83.md#67-纯离线分析与-boot-83-筹备boot-82-q6-交叉反汇编gdeferdropped316-根因修复64-kib48-帧-notedrain-持久化-kc-与离线镜像包host-verified2026-12-14)` 持久化 KC 与离线镜像包，`host-verified`，2026-12-14）)。

## 68. Boot 83 实机验证（无损全量 `28/28` 帧 `1608/1608` Q6 日志解码：锁定 `dst0` 中断失灵、`whalStopPcuReceive status:0x8` 与延迟排水根因，`device-verified` + `host-verified`，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-61-83.md#68-boot-83-实机验证无损全量-2828-帧-16081608-q6-日志解码锁定-dst0-中断失灵whalstoppcureceive-status0x8-与延迟排水根因device-verified-host-verified2026-12-14)。

## 69. Boot 83 Q6 固件日志纯离线交叉反汇编：whalStopPcuReceive status:0x8、DMAC_M0 中断路由与 SLP_TMR=0（host-verified，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-61-83.md#69-boot-83-q6-固件日志纯离线交叉反汇编whalstoppcureceive-status0x8dmac_m0-中断路由与-slp_tmr0host-verified2026-12-14)。

## 70. 候选 R2：HyperOS 零重启只读补采 DMAC_M0/M1 中断屏蔽、SLP_TMR 32 kHz 基准与 Q6 ROM caller 0x1c45f90/rx_suspend（device-verified + host-verified，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-61-83.md#70-候选-r2hyperos-零重启只读补采-dmac_m0m1-中断屏蔽slp_tmr-32-khz-基准与-q6-rom-caller-0x1c45f90rx_suspenddevice-verified-host-verified2026-12-14)。

## 71. 纯离线闭环：0xe0903030/3070 DMAC_CMN 总控中断、SLP_TMR 全部 5 处固件引用与 cnss2/PMK8550 时钟契约（host-verified，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-61-83.md#71-纯离线闭环0xe09030303070-dmac_cmn-总控中断slp_tmr-全部-5-处固件引用与-cnss2pmk8550-时钟契约host-verified2026-12-14)。

## 72. 纯离线筹备 Boot 84：默认关闭只读 R2 `DMAC_CMN`/`SLP_TMR` `q6peek` bit 2 与 `PMK8550` GPIO 3 SPMI 探针、`14/14` 单测、`5/5` ASan 及离线 KC/镜像（host-verified，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-61-83.md#72-纯离线筹备-boot-84默认关闭只读-r2-dmac_cmnslp_tmr-q6peek-bit-2-与-pmk8550-gpio-3-spmi-探针1414-单测55-asan-及离线-kc镜像host-verified2026-12-14)。

## 73. Boot 84 实机验证：macOS `0xe0903070=0x9`（缺 `0x0db6`）、`0xe0906040..7f`/`9040..7f` 全等与 `PMK8550` GPIO 3 未配为 `func1` / `SLP_TMR=0`（device-verified + host-verified，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-61-83.md#73-boot-84-实机验证macos-0xe09030700x9缺-0x0db60xe09060407f90407f-全等与-pmk8550-gpio-3-未配为-func1-slp_tmr0device-verified-host-verified2026-12-14)。

## 74. 纯离线闭环 Boot 84 实机差值：`0xe0903070` 的 `0x0db6`、Boot 77 `0xe0903084` 与 `0xe0906014=0x6` 归因（host-verified，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-61-83.md#74-纯离线闭环-boot-84-实机差值0xe0903070-的-0x0db6boot-77-0xe0903084-与-0xe09060140x6-归因host-verified2026-12-14)。

## 75. 候选 R3：HyperOS 零重启只读采样 `PMK8550` GPIO 3（`alt_sleep_clk`）基线与 Boot 84 对照（device-verified + host-verified，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-61-83.md#75-候选-r3hyperos-零重启只读采样-pmk8550-gpio-3alt_sleep_clk基线与-boot-84-对照device-verified-host-verified2026-12-14)。

## 76. 纯离线闭环 `DMAC_M0` `0xe0906020 / 6030 / 6034 / 603c / 6074` 与 `SLP_TMR` 耦合审计（host-verified，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-61-83.md#76-纯离线闭环-dmac_m0-0xe0906020-6030-6034-603c-6074-与-slp_tmr-耦合审计host-verified2026-12-14)。

## 77. 纯离线深挖：`HAL_SRNG` / `rx_suspend_resume_msg` 写回闭环、`rx0` vs `rx1/rx3` 8 轮实机规律与 Android H2 活态 `DMAC_M1` 对照（host-verified，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-61-83.md#77-纯离线深挖hal_srng-rx_suspend_resume_msg-写回闭环rx0-vs-rx1rx3-8-轮实机规律与-android-h2-活态-dmac_m1-对照host-verified2026-12-14)。

## 78. 候选 R4：HyperOS 零重启只读补采（突发 `t0/t1`、`WBM2RXDMA_LINK` 等 `3` 环 `R0` 与缺失 Q6 ROM `w_1c4cc00/1c4e400/1e51800`，device-verified + host-verified，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-61-83.md#78-候选-r4hyperos-零重启只读补采突发-t0t1wbm2rxdma_link-等-3-环-r0-与缺失-q6-rom-w_1c4cc001c4e4001e51800device-verified-host-verified2026-12-14)。

## 79. 纯离线筹备 Boot 85：默认关闭只读 R4 4 环 `q6peek` bit 3、可选 `PMK8550` GPIO 3 `func1` 时钟与双单变量隔离镜像包（host-verified，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-61-83.md#79-纯离线筹备-boot-85默认关闭只读-r4-4-环-q6peek-bit-3可选-pmk8550-gpio-3-func1-时钟与双单变量隔离镜像包host-verified2026-12-14)。

## 80. Boot 85B 单变量实机突破：恢复 `PMK8550` GPIO 3 `func1`（`32.768 kHz` `alt_sleep_clk`）一并修通 `SLP_TMR`、`rx1`/`rx3` `tp_addr` 回写、`DMAC_M0` 空闲与实时收帧（device-verified + host-verified，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-61-83.md#80-boot-85b-单变量实机突破恢复-pmk8550-gpio-3-func132768-khz-alt_sleep_clk一并修通-slp_tmrrx1rx3-tp_addr-回写dmac_m0-空闲与实时收帧device-verified-host-verified2026-12-14)。

## 81. 纯离线将 `PMK8550` 32.768 kHz 时钟修复并入默认初始化，并完成 Level 7 入网路径对平审计（host-verified，2026-12-14）

[打开本节正文](WIFI-QWZ-RXDMA-61-83.md#81-纯离线将-pmk8550-32768-khz-时钟修复并入默认初始化并完成-level-7-入网路径对平审计host-verified2026-12-14)。

## 82. Boot 86e–86g 通网收官与 Boot 87 离线加固（device-verified + host-verified，2026-12-15）

[打开本节正文](WIFI-QWZ-RXDMA-61-83.md#82-boot-86e86g-通网收官与-boot-87-离线加固device-verified-host-verified2026-12-15)。

## 83. Pure WPA3-Only（WPA3-SAE / Group 19 NIST P-256 / PMF-Required）全栈离线实现与 Boot 88 就绪

[打开本节正文](WIFI-QWZ-RXDMA-61-83.md#83-pure-wpa3-onlywpa3-sae-group-19-nist-p-256-pmf-required全栈离线实现与-boot-88-就绪)。

## 84. 对抗审查全量解除人为限制（`host-verified`，2026-12-17）

- **PMF/WPA3 受保护 Block Ack**：[WifiBa.h](../../../drivers/soc/wifi/PianoWifi/WifiBa.h) 与 [PianoWifi.cpp](../../../drivers/soc/wifi/PianoWifi/PianoWifi.cpp) 支持按 `gSta.pmf` 解析并回发 Protected Action 帧（含去头与保留 8 字节 CCMP/GCMP IV 头两种形式）。
- **WPA3 口令与认证掩码放行**：[WifiProfile.h](../../../drivers/soc/wifi/PianoWifi/WifiProfile.h) 与 [WifiApple80211.h](../../../drivers/soc/wifi/PianoWifi/WifiApple80211.h) 支持 1..64 字节 UTF-8 非控制字符 SAE 口令及 Transition-mode 位掩码认证标志。
- **默认能力与 2.4 GHz HE20/HE40**：[PianoWifi.cpp](../../../drivers/soc/wifi/PianoWifi/PianoWifi.cpp)、[WifiHe.h](../../../drivers/soc/wifi/PianoWifi/WifiHe.h)、[WifiWmi.h](../../../drivers/soc/wifi/PianoWifi/WifiWmi.h)、[WifiHtVht.h](../../../drivers/soc/wifi/PianoWifi/WifiHtVht.h) 默认开启 `phy=3`（HE）与 `rxba=3`（Accept A-MSDU），保留 HE A-MSDU-in-AMPDU 能力位并打通 2.4 GHz `HE20_2G`/`HE40_2G`。
- **自适应数据轮询与动态链路速率**：[PianoWifi.cpp](../../../drivers/soc/wifi/PianoWifi/PianoWifi.cpp) `waitForTx` 活跃流量期间默认 `piano-wifi-poll-us=500`（空闲回退 2000 us）；[PianoWifiEthernet.cpp](../../../drivers/soc/wifi/PianoWifi/PianoWifiEthernet.cpp) 实时上报 `piano_wifi_assoc_snapshot` 协商速率。
- **菜单能力 IE、GCMP/BIP-GMAC、候选上限与 6 GHz 解析**：内部扫描 RSN 扩至 128 B 并透传 HT/VHT/HE 能力 IE；[WifiHw.h](../../../drivers/soc/wifi/PianoWifi/WifiHw.h)、[WifiDot11.h](../../../drivers/soc/wifi/PianoWifi/WifiDot11.h)、[WifiSta.h](../../../drivers/soc/wifi/PianoWifi/WifiSta.h)、[WifiNet.h](../../../drivers/soc/wifi/PianoWifi/WifiNet.h) 支持 `GCMP-128/256`、`BIP-GMAC-128/256` 与 `kStaCandidatesMax=12`（默认 `l7cands=8`）；[WifiWmi.h](../../../drivers/soc/wifi/PianoWifi/WifiWmi.h) 与 [WifiApple80211.h](../../../drivers/soc/wifi/PianoWifi/WifiApple80211.h) 支持 6 GHz 频点换算；离线 `piano-wifi-supplicant` 同步支持 EAPOL v1..3、UTF-8/64 B 口令、GCMP-256/BIP-GMAC-256 密钥与 status `126` H&P->H2E 自动回落。
