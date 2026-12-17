<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 小米平板 7 Pro Wi-Fi 操作与交接

更新时间：2026-12-17。目标设备为 `muyu`（SM8635、WCN7850 `kiwi_v2`，PCI `17cb:1107`）。命令从仓库根目录运行。本文记录当前状态和操作入口；Boot 逐轮证据见 [Wi-Fi 流程历史](docs/WIFI-MUYU-FLOW-HISTORY.md) 与 [RXDMA 章节索引](docs/WIFI-QWZ-RXDMA.md)。

## 当前状态

- **WPA2 日用路径：实机验证。** Boot 86g 完成原生 Wi-Fi 扫描、关联、WPA2 四次握手、DHCP/DNS、公网访问及 2.4/5 GHz 切换；HE 80 MHz 2×2 MIMO 实测 PHY 1201 Mbps。接收侧默认保持 `dp-full23=0`。
- **Wi-Fi 驱动与 PMF：主机验证。** RX BA 描述符、PMF/WPA2-PSK-SHA256/IGTK 及密钥安装门控已加固；已解除 PMF 受保护 BA、UTF-8/64 字节 SAE 口令、认证位掩码、128 B RSN 缓存、默认 HE (`phy=3`) 与 `rxba=3` A-MSDU、2.4 GHz HE20/HE40、GCMP-128/256 & BIP-GMAC-128/256、6 GHz 频点解析、自适应轮询与动态链路速率等多项离线限制；14 组主机测试与 supplicant 自测全部通过。
- **WPA3-SAE：离线完成，待实机验证。** 离线 Supplicant（见 `../muyu-build/native-metal-v2/wifi/piano-wifi-supplicant.c`）支持 SAE Group 19、H&P/H2E（含 status 126 自动回落）、EAPOL v1..3、UTF-8/64 字节口令、GCMP-256/BIP-GMAC-256 与四次握手。尚无 WPA3-only AP 实机结果。
- **构建产物和固件证据在仓库外。** 文档提到的 `../muyu-build/` 与 `../muyu-private-dump/` 是本机私有目录，不随仓库分发；个别历史产物已不存在，使用前需重新构建或核对。

## 操作入口

- 主机测试入口与覆盖说明：[`tools/README.md`](tools/README.md)；`tools/test-host.sh` 只列出统一运行器，不执行测试。
- 驱动流程和验证依据：[Wi-Fi 流程历史](docs/WIFI-MUYU-FLOW-HISTORY.md)。
- RXDMA 研究章节：[RXDMA 索引](docs/WIFI-QWZ-RXDMA.md)。
- 日用 WPA2 构建归档：`../muyu-build/boot87-daily-wifi/`（离线构建，未因此授权刷机）。
- 最新 WPA3 构建归档：`../muyu-build/boot88-wpa3-sae/`（离线构建，待实机验证）。

## 实机操作边界

默认只进行离线工作。更新设备分区或启动镜像前，必须在当前任务中取得明确授权；如获授权，先备份并校验 `macos_esp`，限定变更范围，并准备恢复步骤。不得刷写 Android 启动分区、切换启动槽或擦除 `macos_data`。私有日志、固件和设备身份材料留在仓库外。

## 历史记录与兼容锚点

逐轮历史见 [流程核查索引](docs/WIFI-MUYU-FLOW.md) 和 [RXDMA 索引](docs/WIFI-QWZ-RXDMA.md)。下列旧标题保留为兼容锚点，历史正文见 [Wi-Fi 流程历史](docs/WIFI-MUYU-FLOW-HISTORY.md)；Boot 88 技术记录见 [RXDMA 第 83 节](docs/WIFI-QWZ-RXDMA.md#83-pure-wpa3-only-wpa3-sae-group-19-nist-p-256-pmf-required-全栈离线实现与-boot-88-就绪)。

### Boot 59 实机对照归档

### 实机基线

### 离线操作

#### 1. 核对原厂和历史日志

#### 2. 运行 14 组主机测试

#### 3. 修改驱动后构建内核集合

### 代码与下一步

### 真机边界与交付

### Boot 88：Pure WPA3-Only（WPA3-SAE / Group 19）离线完成（待实机验证）
