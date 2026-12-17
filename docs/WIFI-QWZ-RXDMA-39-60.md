# WCN7850 RXDMA：Boot 77–Boot 80 记录（第 39–60 节）

> 本文由 [主索引与兼容锚点](WIFI-QWZ-RXDMA.md) 拆分而来；章节编号与原记录保持一致。

<a id="39-主机底层-pcie-smmu-mhi-dts-纯离线深度核查host-verified2026-12-14"></a>
## 39. 主机底层 PCIe / SMMU / MHI / DTS 纯离线深度核查（`host-verified`，2026-12-14）

> 边界：`100%` 纯离线静态核对（零 `adb`、零重启、零 C++/KC/ESP 改动），对照 `../muyu-private-dump/os4040/` 下的 `live-fdt.dts`、`pci-msm-drv.ko`、`cnss2.ko`、`mhi.ko` 与 [`PianoWifi`](../drivers/soc/wifi/PianoWifi/PianoWifi.cpp) 头文件及 `boot76-wifi.log`，由 [`tools/wifi/rxdma/wifi-pcie-mhi-smmu-xref.py`](../tools/wifi/rxdma/wifi-pcie-mhi-smmu-xref.py) 全量自动验证。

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
python3 tools/wifi/rxdma/wifi-pcie-mhi-smmu-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/pcie_mhi_smmu_report.json
```

<a id="40-boot-78-离线准备799bb82-主机修复-17-块-h2-剩余-wbm-wmac-rxpcu-只读诊断与镜像归档host-verified2026-12-14"></a>
## 40. Boot 78 离线准备：`799bb82` 主机修复 + 17 块 H2 剩余 / WBM / WMAC-RXPCU 只读诊断与镜像归档（`host-verified`，2026-12-14）

> 边界：纯离线编码、回归验证、持久 KC 编译与镜像打包归档（**未刷机、未重启平板、`macos_esp` 未改动**）；新增开关 `piano-wifi-rxdmadiag` bit 2（`& 4u`）默认关闭（`0`），不改变默认启动路径。

### 40.1 新增 17 块只读 BAR0 诊断覆盖与主机回归

- **覆盖范围**：在 [`WifiDp.h`](../drivers/soc/wifi/PianoWifi/WifiDp.h#L1246-L1260) 新增独立只读表 `kBoot78H4Blocks[17]`（未改动 `kUmacH2H3Blocks[18]`），并在 [`PianoWifi.cpp`](../drivers/soc/wifi/PianoWifi/PianoWifi.cpp#L3945-L3948) 经共用辅助 `dumpUmacBlockTable` 在 `before-scan` 与 `fail-state` 输出 `level 6: h4 diag (<when>)`（共 `17` 块 / `296` 字 = `287` 次安全读 + `9` 个 `0xdeadc0de` 硬件洞 = `37` 行/阶段），精确补齐 macOS 尚未读过的全部剩余 Android 基准块：
  - **H2 剩余 4 块**：`h2_903000`（`0x00903000`, 1 洞）、`h2_9030c0`（`0x009030c0`, 8 路门控）、`h2_906000`、`h2_909000`；
  - **WBM/REO 3 块**：`a3_00c0`、`a3_4040`（5 洞）、`a3_8000`（2 洞）；
  - **双 MAC WMAC/RXPCU 10 块**：MAC0 `m0_c060/c380/c4e0/c5a0(1 洞)/ca50/cdc0` + MAC1 `m1_c060/c380/ca50/cdc0`。
- **主机测试与离线规范校验**：[`dp_host.cpp`](../drivers/soc/wifi/PianoWifi/tests/dp_host.cpp#L1515-L1563) 实测 `287` 次零写入零误读洞读取；**`14/14` 主机测试 + `4/4` ASan/UBSan（`wmi`/`sta`/`dp`/`ba`）**、`tools/wifi/firmware/wifi-flow-audit.py` 及 [`tools/wifi/boot/wifi-boot78-h4-compare.py`](../tools/wifi/boot/wifi-boot78-h4-compare.py)（`--selftest --check` 对平 H2/H4 原始二进制与 `WifiDp.h`）全部通过。

### 40.2 Boot 78 离线持久 KC 与镜像归档（待授权上机）

- **离线持久 KC（包含 `799bb82` 主机双修 + `Boot 78` 只读诊断）**：归档于 `../muyu-build/boot78-h4-rxpcu-offline/`（基于纯净 `HEAD` 分离工作树构建，未触碰主工作区其他模块改动），`78 entries and 321 private segments; all requested bundles present`，`PianoWifi`（`856 pointers`）与 `PianoWifiEthernet`（`1675 pointers`, `0 problem slots`），`kernelcollection-persistent.bin` SHA-256 为 `411d2dd5d582d3595dab8330ad6dfbada5c3fb9aa1fab9dd43e4cee58497673a`。
- **离线 `Boot 78` 镜像包**：打包归档于 `../muyu-build/boot78-h4-rxpcu/image/`（在 Boot 74b 参数上仅设 `piano-wifi-q6dump=27 piano-wifi-rxdmadiag=7`，同步复核 `0x0092123c` 在 `kStockLive[13]=2` 下的变化及 17 块 H2-rem/WBM/RXPCU），稀疏往返与 bundle 校验全通过：`esp.img` `8052cca339e4677f29db5d15f4312519f5f9f5832fff749c7ecf580113ac53fd`、`esp.simg` `098156f42d52471258e8a54e12eb42206191d23b4a7498a0a726cf9823f2a2e9`、`BOOT.BIN` `5ec1b5556b81b647f92d6e67cbef0daac3b1cc16abf0ead19998b0f198c35c2a`、`boot-esp-persistent.img` `32b43a7cadbe4fca4b308732e2961f79672b8f1d324995479e58b2bc48910899`。

```sh
python3 tools/wifi/boot/wifi-boot78-h4-compare.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/boot78_h4_spec_report.json
```

<a id="41-boot-78-实机采样结果h2-剩余-wbm-wmac-rxpcu-17-块与-799bb82-对平device-verified2026-12-14"></a>
## 41. Boot 78 实机采样结果：H2 剩余 / WBM / WMAC-RXPCU 17 块与 `799bb82` 对平（`device-verified`，2026-12-14）

> 边界：单次受控实机只读采样（`piano-wifi-q6dump=27 piano-wifi-rxdmadiag=7`，持久 KC `411d2dd5...`、`esp.img` `8052cca3...`），采后立即回刷原镜像，`macos_esp` 已恢复并实机校验为 `1928c8dca66a1eb0d6ac1bc9255853a36d8764220919cfc6de54d0f7a3342840`，平板已干净停在 Android `_a`（`sys.boot_completed=1`）。私有日志：`../muyu-private-dump/boot78-xnu.log`（`254,360 B`, `30c10808...`）与 `boot78-wifi.log`（`112,535 B`, `a0cc60d2...`）。

### 41.1 `799bb82`（`kStockLive[13]=2`）实机生效与 H2+H3（8 差）实证

- **`0x0092123c` 已彻底对齐**：[`tools/wifi/boot/wifi-boot77-umac-compare.py`](../tools/wifi/boot/wifi-boot77-umac-compare.py) 对平 `boot78-wifi.log`（`before-scan` `47` 行 / `376` 字 / `101` 洞）证实安全字匹配由 Boot 77 的 **`266/275`（9 差）** 提升至 **`267/275`（8 差）**——`0x0092123c` 已如期由 `0x00610070` 变为与 Android 一致的 **`0x00610073`**，仅余 §31 已闭环的 `8` 处非门控差异。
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
python3 tools/wifi/boot/wifi-boot78-h4-compare.py --selftest --check --log ../muyu-private-dump/boot78-wifi.log \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/boot78_h4_live_report.json
```

<a id="42-boot-78-全部-30-处硬件差集纯离线反汇编闭环host-verified2026-12-14"></a>
## 42. Boot 78 全部 30 处硬件差集纯离线反汇编闭环（`host-verified`，2026-12-14）

> 边界：`100%` 纯离线静态反汇编与表结构核对（零 `adb`、零重启、零 C++/KC/ESP 改动），围绕 [`amss20.bin`](../../muyu-private-dump/os4040/firmware/kiwi/amss20.bin)、`26` 个已归档 Q6 ROM 窗口、[`kprobe_mmio_init.txt`](../../muyu-private-dump/android-baseline-20261213/kprobe_mmio_init.txt) 与 [`boot78-wifi.log`](../../muyu-private-dump/boot78-wifi.log)，由 [`tools/wifi/boot/wifi-boot78-30diffs-xref.py`](../tools/wifi/boot/wifi-boot78-30diffs-xref.py) 自动验证。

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
python3 tools/wifi/boot/wifi-boot78-30diffs-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/boot78_30diffs_report.json
```

<a id="43-q6-tp_addr-写回通路0x0147f300-池与-r0_st-预取状态机纯离线闭环host-verified2026-12-14"></a>
## 43. Q6 `tp_addr` 写回通路、`0x0147f300` 池与 `R0_ST` 预取状态机纯离线闭环（`host-verified`，2026-12-14）

> 边界：`100%` 纯离线静态反汇编与跨启动定量分析（零 `adb`、零重启、零 C++/KC/ESP 改动），由 [`tools/wifi/firmware/wifi-q6-tp-r0st-xref.py`](../tools/wifi/firmware/wifi-q6-tp-r0st-xref.py) 自动核验，覆盖 [`amss20.bin`](../../muyu-private-dump/os4040/firmware/kiwi/amss20.bin)、Q6 ROM 窗口（`w_c94400`/`w_e54800`/`w_f2c000`/`w_1c20200`）、Android `s_rxhw.bin`/`h_r0_*.bin`/`probe_hram_tp`/`tp_t0`/`s_tp_*` 与 Boots `73/74b-r1/75/76/78` 日志。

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
python3 tools/wifi/firmware/wifi-q6-tp-r0st-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/q6_tp_r0st_report.json
```

<a id="44-boot-79-离线准备默认关闭-piano-wifi-q6peek1-与-piano-wifi-dp-full231host-verified2026-12-14"></a>
## 44. Boot 79 离线准备：默认关闭 `piano-wifi-q6peek=1` 与 `piano-wifi-dp-full23=1`（`host-verified`，2026-12-14）

> 边界：`100%` 纯离线编码、单元测试、离线持久 KC 构建与镜像打包归档（**未刷机、未重启平板、`macos_esp` 未改动**）；`piano-wifi-q6peek` 与 `piano-wifi-dp-full23` 均默认关闭（`0`），不改变默认启动路径。

### 44.1 默认关闭 `piano-wifi-q6peek=1`（`QMI 0x0030` Q6 侧实时快照）

- **动机与 `amss20` 依据**：§43 揭示 `0x014c5ca4 → 0x01564ec0` 仅由 PMM 休眠/唤醒触发，冷启 macOS RDDM 必全 0，且 PCIe BAR0 读 `R2_TP` 恒为 0；核验 [`amss20.bin`](../../muyu-private-dump/os4040/firmware/kiwi/amss20.bin) `0x018c6e68` 与 [`manifest.json`](../../muyu-private-dump/android-rxdma-hwio-20261213/manifest.json) 证实 `mem_type=0x0c` 需传 `offset=0x00943000`（Q6 `0xe0943000..7f`, `128 B`）而 `mem_type=0x25` 透传全 32 位 VA（`0x0147f300..3f`, `64 B`）。
- **状态机与采样点**：[`WifiWlfw.h`](../drivers/soc/wifi/PianoWifi/WifiWlfw.h) 新增 `wlfwStartAthdiagRead` / `wlfwCancelAthdiagRead`，并在 `wlfwReceive` 的 `kWlfwStepDone` 分支仅在 `athdiagActive` 时匹配同 `transaction` 的 `kWlfwAthdiagRead` 响应（不扰动 `step`/`error`）；[`PianoWifi.cpp`](../drivers/soc/wifi/PianoWifi/PianoWifi.cpp) 新增 `q6PeekRead` / `dumpQ6Peek`，在 `before-scan`、`after-scan` 与 `fail-state` 同步采样并输出 `summary`，可直接二分支裁定：`R2.tp != 0 && tp_area == 0`（纯 `TP_ADDR` DMA 写回阻塞） vs `R2.tp == 0 && tp_area == 0`（仅预取未退休），且在 `step 701` 无 RDDM 退出时仍可直接拿回实时 `tp_area`。

### 44.2 默认关闭 `piano-wifi-dp-full23=1`（`23` 环冷启 + `CE4_SRC=256`）与主机回归

- **冷启全环对齐**：在不改动 [`WifiHw.h`](../drivers/soc/wifi/PianoWifi/WifiHw.h) 默认常量（`kDpTclMaxRings=3`、`kDpReoDstRings=4`、`kCeHostPipes[4]=32`）及 `kShadowRingsPlanned[36]` 影子槽位表的前提下，[`WifiCe.h`](../drivers/soc/wifi/PianoWifi/WifiCe.h) 支持 `cePlan(..., ce4Full256)` 将 `CE4_SRC` 从 `32` 扩至 `256`（`0x40000`），[`WifiDp.h`](../drivers/soc/wifi/PianoWifi/WifiDp.h) 支持 `dpPlan(..., full23)` 追加 `TCL4`（`0x00a44a68/0x00a46018`, `1024` 项）、`WBM2SW5`（`0x00a35060/0x00a370f0`, `1024` 项, `rid=133`）与 `REO2SW5..8`（`0x00a386c4..882c`, `2048` 项, `rid=5..8`），补齐为 `23` 个主机 DP 环。
- **主机测试与离线验证**：[`qmi_host.cpp`](../drivers/soc/wifi/PianoWifi/tests/qmi_host.cpp)、[`dp_host.cpp`](../drivers/soc/wifi/PianoWifi/tests/dp_host.cpp) 与 [`wmi_host.cpp`](../drivers/soc/wifi/PianoWifi/tests/wmi_host.cpp) 新增端到端测试；**`14/14` 主机测试 + `4/4` ASan/UBSan（`wmi`/`sta`/`dp`/`ba`）**、`wifi-flow-audit.py`、[`tools/wifi/boot/wifi-boot79-q6peek-compare.py`](../tools/wifi/boot/wifi-boot79-q6peek-compare.py)（`--selftest --check` 对平 `amss20` `0x018c6e68`、`h_r2_b`/`s_tp_b` 与 `kprobe_mmio_init.txt` `full23_specs=7`，`--out` 拒写仓内返回 `rc=2`）与全历史 `xref` / `boot-matrix` 全部通过。

### 44.3 离线持久 KC 与 Boot 79 镜像归档（待授权上机）

- **离线持久 KC（提交 `1ecb6fb` 纯净分离工作树构建）**：归档于 `../muyu-build/boot79-q6peek-dp23-offline/`，`78 entries and 321 private segments; all requested bundles present`，`PianoWifi`（`856 pointers`）与 `PianoWifiEthernet`（`1675 pointers`, `0 problem slots`），`kernelcollection-persistent.bin` SHA-256 为 `c2e89c50ed9857c791f4cfe032e35c5d542dcb5e45a24ad581ab3f26c5a083a7`。
- **离线 `Boot 79` 镜像包**：归档于 `../muyu-build/boot79-q6peek-dp23/image/`（在 Boot 74b 参数上设 `piano-wifi-q6dump=27 piano-wifi-rxdmadiag=7 piano-wifi-q6peek=1`，默认保持 `dp-full23=0` 以单变量隔离 `q6peek`，同份 KC 已编译支持 `dp-full23=1`）；稀疏往返与 bundle 校验全通过：`esp.img` `a1b80dde0304a2d57a5975256f1a59d146433e0e816410878673589fb0f82693`、`esp.simg` `ca883889c54a88cc7e6b3074821b3b0acc34091f155fb75ce4817174e6f6c76c`、`BOOT.BIN` `ade29878a280be10ff90ad10dcef250b6d5e607a21817b1c43ec574605a2a18b`、`boot-esp-persistent.img` `32b43a7cadbe4fca4b308732e2961f79672b8f1d324995479e58b2bc48910899`。

```sh
python3 tools/wifi/boot/wifi-boot79-q6peek-compare.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/boot79_q6peek_spec_report.json
```

<a id="45-boot-79-q6peekqmi-0x0030实机采样结果与新关键反常device-verified2026-12-14"></a>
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
python3 tools/wifi/boot/wifi-boot79-q6peek-compare.py --selftest --check \
  --log ../muyu-private-dump/boot79-wifi.log \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/boot79_live_report.json
```

<a id="46-boot-79-纯离线深度闭环src-r24-语义0x0147f300-全-16-槽与扫后-8-帧滞后-boot-79b-dp-full231-离线打包host-verified2026-12-14"></a>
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

- **全 `8/8` 扫后样本同律**：[`tools/wifi/boot/wifi-boot79-r2tp-lag-xref.py`](../tools/wifi/boot/wifi-boot79-r2tp-lag-xref.py) 核验 Boot `73b, 74a, 74b, 74b-retry1, 76, 77, 78, 79` 共 `8/8` 份 `after-scan` 快照，**无一例外**满足 `dst0.hp - dst0.tp == 0x40`（恰好 `8` 帧未由 Q6 收割）、`rx0.hp == (0x10 + dst0.tp/4) mod 0x40` 及 `rx1.hp == rx3.hp == (0x18 + dst0.tp/4) mod 0x40`（因 FW 仅在收割 `dst0` 后回补 `rx0/1/3`），且实测 `boot76/77/78/79` 上 **`0x00944078` 均在 `before-scan=0x21 → after-scan=0x01`**（bit 5 清零）。
- **Boot 79 `rx0_tp=0x20` vs `dst0_hp=0xc0` 差 `8` 帧的定性**：Boot 79 `after-scan` 无 RDDM 退出前采得 `rx0_tp = 0x20`（`= dst0.tp/4`，滞后 `dst0.hp/4 = 0x30` 整 `8` 帧 / `0x10` 字即 `rx0` 全池 8 缓冲深度）；而具有完全相同 `after-scan`（`dst0=0xc0/0x80`）的 Boot `73b`/`74a`/`74b-retry1` 及 Boot `76`（`0xd8/0x98`）进入 `VDEV_START` 后，在 **零新空口帧进入 `dst0`** 的条件下把余下 `8` 帧收割完（`dst0.tp == dst0.hp`，`4078` 恢复 `0x21`、`rx0 pf empty=1` 仅见于 `74b-r1`/`76`，Boot 75 `empty=0` 仍已更新），**`6/6` RDDM 启动中 `rx0_tp` 均追平 `dst0_hp/4`（`0x30`/`0x36`）**。同期 `rx1_tp`/`rx3_tp` 在 `after-scan`（已收割 `16` 帧）与 RDDM（全 `24/27` 帧收割完且 `4078=0x21`）**全程保持 `0x00000000`**，排除该 8 帧滞后现象为 `rx1`/`rx3` 故障机理。

### 46.4 Boot 79b (`dp-full23=1 q6peek=1`) 纯离线打包归档（`host-verified`，未上机）

- 复用 `1ecb6fb` 已验证的离线持久 KC `../muyu-build/boot79-q6peek-dp23-offline/kernelcollection-persistent.bin`（SHA-256 `c2e89c50ed9857c791f4cfe032e35c5d542dcb5e45a24ad581ab3f26c5a083a7`，免重编 KC），在 Boot 79 参数基础上仅叠加 `piano-wifi-dp-full23=1`（开齐 `23` DP 环与 `CE4_SRC=256`，保留 `q6peek=1`）离线打包归档至 `../muyu-build/boot79b-dp-full23/image/`（脚本 `pack.py`、`run.zsh`、`readlog.py` 已就位，**未触碰平板 / `macos_esp` 仍为 `1ace86fd...`**）：
  - `esp.img`: `09ac6ee883167419e64dfbee2504e29c18261aa64d54c93686eca529170bcbc8`
  - `esp.simg`: `20573898a559df9551e7b87202d4210807f2aae81a28e917f2e7f7d9d2a74596`（稀疏往返核对全一致）
  - `BOOT.BIN`: `ab92068f18ca4fca889333dc239460c723ecb0abbb3af2795f35496361d85aba`（含 `piano-wifi-q6peek=1 piano-wifi-dp-full23=1`）
  - `boot-esp-persistent.img`: `32b43a7cadbe4fca4b308732e2961f79672b8f1d324995479e58b2bc48910899`

```sh
python3 tools/wifi/boot/wifi-boot79-r2tp-lag-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/boot79-r2tp-lag-xref.json
```

<a id="47-boot-79b-dp-full231-q6peek1-实机采样结果device-verified2026-12-14"></a>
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
python3 tools/wifi/boot/wifi-boot79-q6peek-compare.py --selftest --check \
  --log ../muyu-private-dump/boot79b-wifi.log \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/boot79b_live_report.json
```

<a id="48-boot-79b-后纯离线全量收口4-处剩余-rxdma-r2-环665-项非影子-bar0-写差集qmihram-簇与下一步最小收窄host-verified2026-12-14"></a>
## 48. Boot 79b 后纯离线全量收口：4 处剩余 RXDMA R2 环、665 项非影子 BAR0 写差集、QMI/HRAM 簇与下一步最小收窄（`host-verified`，2026-12-14）

> 边界：`100%` 纯离线收口（**零 `adb`、零刷机、零重启平板、`macos_esp` 保持 `1ace86fd...` 不变**，零 C++/KC 改动），基于 [`amss20.bin`](../../muyu-private-dump/os4040/firmware/kiwi/amss20.bin)、[`w_1e53800.bin`](../../muyu-private-dump/android-q6rom-rxdma-20261213/w_1e53800.bin)、[`kprobe_mmio_init.txt`](../../muyu-private-dump/android-baseline-20261213/kprobe_mmio_init.txt)、[`ipc_logs_pre.txt`](../../muyu-private-dump/android-baseline-20261213/ipc_logs_pre.txt)、`boot76/79b-wifi.log` 与 `android-rxdma-hwio-20261213` / `android-athdiag-scan-20261213`，全部结论由 [`tools/wifi/boot/wifi-boot79b-offline-closure-xref.py`](../tools/wifi/boot/wifi-boot79b-offline-closure-xref.py) 固化验证，严格区分**已证实**与**推断 / 仍未知**。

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
python3 tools/wifi/boot/wifi-boot79b-offline-closure-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/boot79b-offline-closure-xref.json
```

<a id="49-候选-h5零重启-android-只读采集-umac_reg-0xe014wcss_reg-0xe0b4badmac_reg-0xe094b900-与-s_pmm_r2-基准及-phya0_reg-更正device-verified2026-12-14"></a>
## 49. 候选 H5：零重启 Android 只读采集 `UMAC_REG (0xe014)`、`WCSS_REG (0xe0b4..ba)`、`DMAC_REG (0xe094b/900)` 与 `s_pmm_r2` 基准及 `PHYA0_REG` 更正（`device-verified`，2026-12-14）

> 边界：经用户授权（“零重启 Android 只读采样”）在已停于 Android `_a` 的平板上通过 `/proc/cldkiwi_v2/athdiagpfs` 完成 **`20` 次**白名单只读读取（合计 **`1,740 B`**，全程零重启、零刷机、`rc=0`、`hard_alerts=0`、`soft_alerts=0`、`wifi_ok=True`、`probe_hi == probe_hi_end`、`h_probe == h_probe_end == 0x09249249`，已清理 `/data/local/tmp/athdiag` 且 `macos_esp` 保持 `07a4224c30de...` 前后完全不变）。原始二进制归档于 `../muyu-private-dump/android-wcss-umac14-h5-20261214/`，所有断言由 [`tools/wifi/rxdma/wifi-wcss-umac14-h5-xref.py`](../tools/wifi/rxdma/wifi-wcss-umac14-h5-xref.py) 固化验证。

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
python3 tools/wifi/rxdma/wifi-wcss-umac14-h5-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/h5-wcss-umac14-report.json
```

<a id="50-boot-80-离线准备默认关闭-piano-wifi-q6peek-bit1rx013-r0-0x300x4c-h5-12-域与持久-kc镜像打包host-verified2026-12-14"></a>
## 50. Boot 80 离线准备：默认关闭 `piano-wifi-q6peek` bit1（`rx0/1/3 R0 +0x30..+0x4c` + H5 12 域）与持久 KC/镜像打包（`host-verified`，2026-12-14）

> 边界：`100%` 纯离线编码、单元测试、离线持久 KC 构建与 Boot 80 镜像打包（**未刷机、未重启平板、当前设备 `macos_esp` 仍保持 `07a4224c30de...` 未触碰**）；`piano-wifi-q6peek` 默认保持 `0`，不改变默认启动路径。

### 50.1 驱动扩展与 Host / ASan 回归（已证实）

- **默认关闭 `q6peek` bit 1（仅只读 `QMI 0x0030`）**：[`WifiDp.h`](../drivers/soc/wifi/PianoWifi/WifiDp.h) 新增 `kQ6PeekH5Specs[15]`（与 §49 `H5` 清单及 `manifest.json` 1:1 绑定：`r0_rx0_30` `0x00942288`、`r0_rx1_30` `0x00942198`、`r0_rx3_30` `0x009424e0` 各 `32 B`，以及 `u14_*`/`wcss_*`/`dmac_*`/`s_pmm_r2` 共 `1,540 B`/阶段）；[`PianoWifi.cpp`](../drivers/soc/wifi/PianoWifi/PianoWifi.cpp) 将原 `r2`/`tp` 拆分至 `gArgs.q6peek & 1u`，在 `& 2u` 时顺序回读这 15 块并在 [`dp_host.cpp`](../drivers/soc/wifi/PianoWifi/tests/dp_host.cpp) 校验全表边界；[`tools/wifi/boot/wifi-boot80-q6peek-h5-compare.py`](../tools/wifi/boot/wifi-boot80-q6peek-h5-compare.py) 验证 C++ 表定义与 H5 基准精确对齐并支持 `--log` 逐字比对。
- **全量回归通过**：`14/14` 主机测试 + `4/4` ASan/UBSan（`wmi_host`、`sta_host`、`dp_host`、`ba_host`）+ `wifi-boot80-q6peek-h5-compare.py --selftest --check` + `wifi-boot79-q6peek-compare.py --selftest --check --log ../muyu-private-dump/boot79b-wifi.log` + `wifi-flow-audit.py` + `wifi-boot-matrix.py` 全过。

### 50.2 离线持久 KC 与 Boot 80 镜像包归档（待授权上机）

- **持久 KC（自干净分离工作树 `f74ced4` 构建）**：归档于 `../muyu-build/boot80-q6peek-h5-offline/`，`78 entries and 321 private segments; all requested bundles present`，`PianoWifi`（`871 pointers`）与 `PianoWifiEthernet`（`1675 pointers`, `0 problem slots`），`kernelcollection-persistent.bin` SHA-256 = `d8023d68d09c326003bf346ef157604428e5c56c8c246e9a9ae6f6217056e7b0`。
- **Boot 80 镜像包（`piano-wifi-q6dump=27 piano-wifi-rxdmadiag=7 piano-wifi-q6peek=3`）**：归档于 `../muyu-build/boot80-q6peek-h5/image/`，稀疏往返与 bundle 核验全过：`esp.img` `c85300474ea6cbfff069256cf241c1493b23dcf6afaca27e6a9bffbb825e64d9`、`esp.simg` `0789ab194f0f4f2949f2bd28346feea31a56aebb3f2f4fac26ae438d048545d0`、`BOOT.BIN` `96b4360bdf5b5235742f0df4ef593b4b1e20c3461086cb9c80e760f48e309259`、`boot-esp-persistent.img` `32b43a7cadbe4fca4b308732e2961f79672b8f1d324995479e58b2bc48910899`。注意实机刷入前需由用户授权并备份/确认当前平板 `macos_esp`（`07a4224c30de...`）的恢复基线。

```sh
python3 tools/wifi/boot/wifi-boot80-q6peek-h5-compare.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/boot80-q6peek-h5-spec.json
```

---

<a id="51-boot-80piano-wifi-q6peek3实机采样结果q6-侧-rx013-r0-0x300x4c-与-h5-15-块对平device-verified2026-12-14"></a>
## 51. Boot 80（`piano-wifi-q6peek=3`）实机采样结果：Q6 侧 `rx0/1/3 R0 +0x30..+0x4c` 与 H5 15 块对平（`device-verified`，2026-12-14）

> **本节核心结论**：经授权先完整备份当前 `macos_esp` 后完成单次受控 **Boot 80** 实机（`boot80-wifi.log`，`244,595 B`，SHA-256 `ab8c2b99...`，测后已立即恢复至原 `07a4224c...`）。**已证实**：`before-scan` 与 `after-scan` 两次同步取回全部 `15/15` 块（`1,540 B`、`2–3 ms`、`rc=0`），其中 `rx0/1/3` `R0 +0x30..+0x4c` 全部 **`8/8` 与 Android H5 逐位相同**，且 `u14_0000/0200/0600/4020`、`wcss_b6_0000`、`dmac_94b000/900000` 全部 `100%` 一致（`10/15` 块全等）；余 `5/15` 块差集落在 `s_pmm_r2` 与 `wcss_b5/b4/ba`。

### 51.1 构建、备份与回退验证

1. **受控镜像与日志**：备份原 `macos_esp`（`../muyu-build/boot80-q6peek-h5/backup-orig/esp.img`，SHA-256 `07a4224c30de3d8bc3a5a8c8a61381aef3023ca6a01b72701e01d58bfe0849c6`），刷入纯净持久 KC `d8023d68...` + `esp.img` `c8530047...`（`piano-wifi-q6dump=27 piano-wifi-rxdmadiag=7 piano-wifi-q6peek=3`，`dp-full23=0`、`ce4=32`），采得 `../muyu-private-dump/boot80-xnu.log`（`402,055 B`，`06749561...`）与 `boot80-wifi.log`（`244,595 B`，`ab8c2b99...`）。
2. **回退完成**：测后立即执行 `../muyu-build/boot80-q6peek-h5/run.zsh restore`，回刷原 `esp.simg` 并核对平板 `macos_esp` SHA-256 回到 `07a4224c30de3d8bc3a5a8c8a61381aef3023ca6a01b72701e01d58bfe0849c6`，干净停在 Android `_a`（`sys.boot_completed=1`）。

### 51.2 H5 15 块实机对平汇总（[`tools/wifi/boot/wifi-boot80-q6peek-h5-compare.py`](../tools/wifi/boot/wifi-boot80-q6peek-h5-compare.py)）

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

<a id="52-boot-80-后纯离线全量闭环h5-剩余-5-块-wfss_pmmwcss_b4b5bavdev-12-ms-断言与-hram-54-簇host-verified2026-12-14"></a>
## 52. Boot 80 后纯离线全量闭环：H5 剩余 5 块 `WFSS_PMM`/`wcss_b4/b5/ba`、`VDEV +12 ms` 断言与 HRAM 54 簇（`host-verified`，2026-12-14）

> 边界：`100%` 纯离线静态反汇编与跨日志核验（**零 `adb`、零刷机、零重启平板、`macos_esp` 保持 `07a4224c...` 不变**，零 C++/KC 改动），由 [`tools/wifi/boot/wifi-boot80-h5-closure-xref.py`](../tools/wifi/boot/wifi-boot80-h5-closure-xref.py)（`--selftest --check`）固化校验。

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
python3 tools/wifi/boot/wifi-boot80-h5-closure-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/boot80-h5-closure-report.json
```

---

<a id="53-纯离线闭环qmi-11-二进制审计发现并修复-stockqmi-mlo-缺陷phya0_reg48-项-int_setupmsi-与-hram-c24c37host-verified2026-12-14"></a>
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

- **已证实**：经 [`tools/wifi/rxdma/wifi-qmi-phya-intsetup-closure-xref.py`](../tools/wifi/rxdma/wifi-qmi-phya-intsetup-closure-xref.py) 全自动核验，`stockQmi` MLO 字节缺陷已修复并通过宿主测试；`QMI 0x002f`、`QMI 0x0023` CE 表/`host_version`、`PHYA0_REG`、`48` 项 SRNG `INT_SETUP`/MSI、`2` 项 TCL Bank 及 HRAM `C24..C37` 已离线闭合。
- **仍未知（未排查候选项）**：(1) 已编码但未实机验证的 `piano-wifi-qmi-stock=1`（含修复后 MLO、`feature_list=0x06`、`5.2.1.91G`）/ `piano-wifi-fwlog=1` / `QMI 0x0055/0x0057` 及 QMI `wake_msi=13`/`platform_name`/`384 MiB host_ddr_range` 实机效应；(2) `rx1_tp=rx3_tp=0` 的真正片上或尚未覆盖之数据路径/PHY/环门限机制（不作猜测）。

```sh
python3 tools/wifi/rxdma/wifi-qmi-phya-intsetup-closure-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/qmi-phya-intsetup-closure.json
```

---

<a id="54-纯离线深度逆向boot-5380-历史纠偏全-36-种-run-2-wmi83-字-wmi_init-闭环ring_misc-bit-7-与-rx0_tp-异常及全局-902-处-mmio-地图host-verified2026-12-14"></a>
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

全可执行段（按高段号去重 + 过滤 `[15:14]==0b00` 双工指令）扫描确认共 **`902` 处 `immext` 命中，跨 `46` 个 64 KiB 域**（其中 `0xe094xxxx` `130` 处/`33` 基址，`0xe0a3/a4` `115/45` 处，`0xe0b4..bb` `257` 处，`0xe102` `WCSSDBG_REG` 由 `0x01a25358` 写 `0xc5acce55` 解锁，`0xe000/0xe004` `PMAC0/1_REG` 由 `0x014c49cc/d4` 切换，`0x014c6688..0x014c6a40` 覆写 `HAL_SRNG` bit 6 使能）。全部 assertions 由 [`tools/wifi/rxdma/wifi-rxdma-deep-offline-xref.py`](../tools/wifi/rxdma/wifi-rxdma-deep-offline-xref.py) 固化验证。

- **已证实**：`WMI_INIT` `83/83`、`Run 2` `36` WMI 处理器、`rx0/1/3` `W1` 标签集、Boot 53–80 主机 `stock_qmi`/DDR 覆盖事实、两项硬件行为反常及 `902@46` 全局 MMIO 地图。
- **仍未知**：`rx1_tp=rx3_tp=0` 与 `rx0/1/3` `RING_MISC` bit 7 清零（`0x8040`）的片上直接成因（不猜测）；尚未验证的已编码开关组合为 `piano-wifi-fwlog=1` / 修复 MLO 后结合新参数或 Q6 内片上只读调试。

```sh
python3 tools/wifi/rxdma/wifi-rxdma-deep-offline-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/rxdma-deep-offline-closure.json
```

---

<a id="55-纯离线深度逆向rxdma-源环-r2_tp-0-vs-tp_addr-硬件反常hal_srng-虚表与-line845-闭环s_rxhw-920-字及-amss2028-窗-0xe0940xe090-审计host-verified2026-12-14"></a>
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

对 `amss20.bin` 全 `PF_X` 段与全部 **`28` 个 `android-*/w_*.bin` Q6 ROM 窗**合并执行双工安全 `immext` 扫描，共覆盖 **`36` 个唯一 `0xe094xxxx` 基址**（`amss20` `33` 个 + ROM 独占 `3` 个：`0xe0942400`、`0xe0942780`、`0xe094e000`）与 **`20` 个 `0xe090xxxx` 基址**。其中 `0x014be69c`/`0x014be7d8..e4` 同时向 `0xe0903084` 与 `[0x014052a0][0]` 写 `0x7fff`（UMAC 错误中断掩码，ISR 清零后变为 `0`）。全部检查固化于 [`tools/wifi/rxdma/wifi-rxdma-r2tp-srng-xref.py`](../tools/wifi/rxdma/wifi-rxdma-r2tp-srng-xref.py)。

- **已证实**：(1) Android 零 WoW 连续清醒 `12.5 s`（`11:53:22.687..37.427`）期间全 `5` 个 RXDMA SRC 环均更新 `R2_TP` 且 `rx0/1/3 RING_MISC=0x80c0`，而 macOS Boots 73–80 在 `19/19` `snap` 保持全 `5` 个 RXDMA SRC `R2_TP == 0`、`5/5` 零帧 `0x80c0`、`14/14` 收帧后 `0x8040`、`7/7` `RDDM rx0_tp == (dst0_hp/4)&0x3f`；(2) `HAL_SRNG` 软件侧对 `tp_addr` 只读，`line#845` 为 `0x01c01a5c` 因 `rx1` 空槽耗尽断言；(3) `s_rxhw` `Ring[0/2/6]` 静态零差，`rx0` 环 `32/32` 相同，合并 `amss20+28 ROM` 覆盖 `36` 组 `0xe094` 基址。
- **仍未知**：RXDMA 硬件为何只在 macOS 上令 `rx0/1/3/rxbuf_m0/rel` 的 **`R2_TP == 0`** 且 `rx1`/`rx3` 写入 `tp_addr` 停在 `0`、`rx0/1/3` `RING_MISC` bit 7 在首帧后停于 `0x8040` 的片上硬件原因（仍待核查，禁止猜测）；纯代码层尚未上机实测的组合为已修复 MLO 的 `piano-wifi-qmi-stock=1` / `piano-wifi-fwlog=1` 或进一步纯离线逆向其余 Q6 RXDMA/WMAC 初始化路径。

```sh
python3 tools/wifi/rxdma/wifi-rxdma-r2tp-srng-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/rxdma-r2tp-srng-closure.json
```

---

<a id="56-纯离线闭环run-2-剩余-17-种共享rom-wmi-子处理器0xe09440xe0952-rxdma-状态机与-l2l5-冷启mission-11-对照host-verified2026-12-14"></a>
## 56. 纯离线闭环：Run 2 剩余 17 种共享/ROM WMI 子处理器、`0xe0944..0xe0952` RXDMA 状态机与 L2–L5 冷启/Mission 1:1 对照（`host-verified`，2026-12-14）

> **边界声明**：本轮为 `100%` 纯离线二进制与日志对照审计（零 `adb`、零刷机、`macos_esp` 保持在 Android `_a` 不变）。全部结论仅陈述直接观测事实，严禁猜测片上硬件因果。

### 56.1 Run 2 全部 17 种共享/ROM WMI 子处理器全量审计（`36/36` 收口，已证实）

与 §54 已审 `19` 种独立 WMI 命令严格互补（`19 + 17 = 36`，无重叠、覆盖 [`kprobe_wmi_init_full.txt`](../../muyu-private-dump/android-baseline-20261213/kprobe_wmi_init_full.txt) Run 2 全部 `195` 条命令），由 `qca_cld3_kiwi_v2.ko` 符号表与 `amss20.bin` 机器码实证：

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

- **已证实**：(1) Run 2 全部 `36/36`（`19 + 17`）WMI 命令分发已完全审计：`0x04007`/`0x04008` 为 `0x018207b4` NO-OP，除 `0x04003`（`23/23` 已齐）与 `0x13004`/`0x13005`（WoW 休眠/唤醒）外，全部可展开的 `9` 个 RAM 子处理器（含 `0x0401f`/`0x0402e`/`0x04031`/`0x04034`/`0x1d010`/`0x05001`/`0x05013`/`0x1d012`）3 跳扫描 `0` `0xe094xxxx` 写入，另 `3` 个（`0x05008`/`0x1c005`/`0x29002`）位于未进窗 Q6 ROM；(2) `0xe0944..0xe0952` `7` 组状态机基址共 `30` 处命中全数归位；(3) `cnss_pci_config_regs`/`cnss_pci_load_tme_patch` 对 `0x1107` 均 NO-OP，L2–L5 与 Android 精确存在上述 `6` 项实差。全部检查固化于 [`tools/wifi/rxdma/wifi-wmi-l2l5-offline-xref.py`](../tools/wifi/rxdma/wifi-wmi-l2l5-offline-xref.py)。
- **推断/仍未知**：RXDMA `rx1/rx3` `R2_TP == 0`、`RING_MISC` 首帧后停于 `0x8040`、及 `rx0_tp == (dst0_hp/4)&0x3f` 的确切片上原因仍未揭示（禁猜硬件）；未上机组合包含已修 MLO 的 `piano-wifi-qmi-stock=1` / `piano-wifi-fwlog=1` 与 `0x05008`/`0x1c005`/`0x29002` 三条 Q6 ROM-only 路径。

```sh
python3 tools/wifi/rxdma/wifi-wmi-l2l5-offline-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/wmi17-l2l5-closure.json
```

---

<a id="57-纯离线闭环whal_rxdma_ring_setup-0x0189be7chtt-0x0b0x0c-11-核验hal_srng_advance_tp-与-11-次实机-rx0_tp-vs-rx1rx3_tp-解耦分析host-verified2026-12-14"></a>
## 57. 纯离线闭环：`whal_rxdma_ring_setup` (`0x0189be7c`)、`HTT 0x0b/0x0c` 1:1 核验、`hal_srng_advance_tp` 与 `11` 次实机 `rx0_tp` vs `rx1/rx3_tp` 解耦分析（`host-verified`，2026-12-14）

> **边界声明**：本轮为 `100%` 纯离线二进制与日志对照审计（零 `adb`、零刷机、`macos_esp` 保持在 Android `_a` 不变）。全部结论严格区分**已证实**（直接来自固件机器码、`qca_cld3_kiwi_v2.ko` 符号/反汇编及实采日志）与**推断/仍未知**，严禁猜测未证实片上硬件因果。

### 57.1 `whal_rxdma_ring_setup` (`0x0189be7c`) 调用图、描述符编码与环表对照（已证实）

1. **`rx0`/`rx1`/`rx3`/`dst0` 固件建环调用图**：`amss20.bin` WLAN User-PD（`SEG[16]`）精确存在 `11` 条直接建环调用边：
   - `rx0_setup` (`0x0189bc40`, 由 `0x0191a6bc` 与 `0x0191ad88` 调用) → `0x0189bcec call 0x0189be7c`（`whal_rxdma_ring_setup`），配 `buf_size = 0x400`、`32` 项、初填 `8` 项（`hp = 0x10`）。
   - `rx1_rx3_dst0_setup` (`0x0189cb50`, 由 `wal_rx_ring_setup_msg_handler` `0x0189c8a4` 与 `0x018b6d70` 调用) → `0x0189cb74 call 0x0189be7c`（配 `rx1`）、`0x0189cbc0 call 0x0189c6f4`（`rx3_setup`）、`0x0189cbcc call 0x0189cbe4`（`dst0_setup`）；`rx3_setup` (`0x0189c6f4`, 亦由 `0x0191ad8c` 调用) 经 `0x0189c734 call 0x0189be7c` 配 `buf_size = 0x80`、`32` 项、初填 `12` 项（`hp = 0x18`）；`0x0189c800` 另于 `0x0189c904` 调用 `0x0189cbe4`。
2. **统一描述符格式器 `0x01e54b40`（`w_e54800.bin` `0x01e54b4c..0x01e54be4`）**：固定置位 `dword1` bit 10（`0x400`）并拼装 `(rbm << 28) | (ring_id << 23) | (cookie << 12)`。该格式器在 `amss20.bin` `rx0_setup` (`0x0189bdb0`)、`rx3_setup` (`0x0189c77c`) 与 Q6 ROM `w_c00c00.bin` 运行时 `rx1` 补环 (`0x01c01a34`) 中**完全共享**。
3. **Boot 80 RDDM vs Android 环描述符逐项对照**：
   - `rx0` (`0x01482910`) 在 Boot 80 RDDM 与 Android [`s_rx0ring.bin`](../../muyu-private-dump/android-rxdma-hwio-20261213/s_rx0ring.bin) 上 **`32/32` 项 64 位描述符逐字全等**（`8` 个 `0x400` B 槽 `0x014a2340..0x014a3f40` 严格按 `4×` 轮转）。
   - `rx1` (`0x01484aa8`, `0x3c0` B 步长) 与 `rx3` (`0x01484bb0`, `0x80` B 步长) 在 Boot 80 RDDM 中均有 **`31/32` (`[0..30]`) 已填充**（`12` 初填 + `19` 补环 → `hp = 0x3e`），仅保留硬件自由槽 `[31] == 0/0`。

### 57.2 `qca_cld3_kiwi_v2.ko` `HTT 0x0b/0x0c` 1:1 核验、`s_rxhw` 与 `ctl88` 对平（已证实）

1. **Android 驱动符号与包长核验**：[`qca_cld3_kiwi_v2.ko`](../../muyu-private-dump/os4040/modules/wifi-ref/qca_cld3_kiwi_v2.ko) 含全部 `15` 枚已审 HTT/RXDMA/REO/MON 符号；反汇编证实 `htt_srng_setup` 通过 `mov w1, #0x38` + `skb_put` 严格构造 `56 B` 消息（类型 `0xb`），`htt_h2t_rx_ring_cfg` 通过 `mov w1, #0x70` + `skb_put` 严格构造 `112 B` 消息（类型 `0xc`），与 [`WifiHtt.h`](../drivers/soc/wifi/PianoWifi/WifiHtt.h) / [`WifiDp.h`](../drivers/soc/wifi/PianoWifi/WifiDp.h) 一致，**`rx0/1/2/3/4/dst0` 硬件配置未发现剩余主机端 `HTT` 线协议缺陷**。
2. **`s_rxhw` 与 `ctl88` 全量比对**：[`s_rxhw.bin`](../../muyu-private-dump/android-rxdma-hwio-20261213/s_rxhw.bin) 与 Boot 80 `q6dump rxhw` 的全部 `12` 个活跃槽（SRC `slot[0..9]` 查 `+0x10/+0x14/+0x18/+0x1c/+0x68/+0x70/+0x74/+0x88/+0x90`，DST `slot[14..15]` 查 `+0x18/+0x1c/+0x20/+0x40/+0x48/+0x4c/+0x60`）呈 **`0` 处静态配置差**；`fail-state` `88` 字控制块 (`h_ctl4000/4040/5500/6700`) 呈 **`87/88` 逐位全等**，唯一差异为已由 Boot 74a 排除单因的 `0x944090` bit 16（Android `0x00070a3f` vs Boot 80 `0x00060a3f`）。

### 57.3 `hal_srng_advance_tp` 与 `11` 次实机 `rx0_tp` vs `rx1/rx3_tp` 定量解耦（已证实）

| 观测对象 | 关键样本 / 阶段 | 指针与状态观测值 | 定量不变量 / 结论 |
| --- | --- | --- | --- |
| `boot74b..80` `snap` | 全 `11` 轮 `17` 处 `snap` | `rx0/1/3 R2_TP == 0`；未收帧 `misc=0x80c0`，首帧后 `0x8040` | 冷启硬件/固件均不实时写 SRC `R2_TP` |
| `boot79/79b/80` `q6peek` | `4` 处未排空 (`dst0_hp > dst0_tp`) | `boot80 b4`: `10/00 -> rx0_tp=0x00`；`79/79b after`: `c0/80 -> 0x20`；`80 after`: `d0/90 -> 0x24` | 严格服从 `rx0_tp == (dst0_tp // 4) & 0x3f`，同期 `rx0 R2_TP == 0` |
| `boot73..80` RDDM | `6` 处 `dst0` 排空态 (`dst0_hp == dst0_tp`) | `73: 20->08`, `73b/74a: c0->30`, `75: a8->2a`, `76: d8->36`, `80: d0->34` | `rx0_tp` 全部追平，而 `rx1_tp == rx3_tp == 0` 保持 `6/6` |
| `boot73` 特例 | 超时停在 `step 637` 前 | `rx1 hp=0x20 tp=0 st=00360008 misc=000080c0`; `r2000 misc=0x8082`; `dst0=20/20` | `rx1` 首补环未追尾、`misc` 保 `0x80c0`，仍已写 `rx0_tp=0x08` 且 `rx1/rx3_tp=0` |
| Android 基准 | `h_r2`, `s_tp_b -> h_r2_b` | `h_r2` 差 `(hp-tp)&0x3f` = `0x10 / 0x18 / 0x18`；`_b` 步进 `rx1/3 +0x0c (+6)`, `dst0 +0x30 (+6)`, `rx0 +0x0e (+7)` | 硬件常驻维持 `rx0/1/3` `8/12/12` 槽预取差并独立写回三个 `*tp_addr` |

- **`hal_srng_advance_tp` (`w_e54800.bin` `0x01e55820 -> vtable+0x78`, 函数体 `0x01e5582c..0x01e558f8`)**：仅当软件显式调用时才无条件写 `*tp_addr` (`0x01e558e8: 0xa1a0d200 memw(r0+#0x0) = r2.new`) 并按 `r3` 门控条件写 `R2_TP` (`0x01e558f8: 0x4482c308 if (!p0) memw(r2+#0x4) = r3`)；全量扫描 `amss20.bin` `PF_X` 与全部 `28` 个已采集 `android-*/w_*.bin` ROM 窗确认**对其直接调用点为 `0` 处**——Android 与 macOS 正常运行时三个 RXDMA SRC `*tp_addr` 的推进均来自硬件 RXDMA DMA 写回或未入窗 ROM。

- **已证实**：(1) `amss20.bin` 全部 `11` 条 RXDMA 建环调用边、`0x01e54b40` 共用描述符编码器及 Boot 80 vs Android `rx0` (`32/32` 相同) / `rx1`/`rx3` (`31/32` `[31]=0/0`) 闭环；(2) `qca_cld3_kiwi_v2.ko` `15` 符号 / `56 B HTT 0x0b` / `112 B HTT 0x0c` 与 `s_rxhw` `12` 活跃槽 (`0` 静态差)、`ctl88` (`87/88` 同) 闭环；(3) 全 `11` 次 macOS 实机（含 `4` 个未排空 `q6peek` 点与 `6` 个 RDDM 点）严守 `rx0_tp == (dst0_tp // 4) & 0x3f` 而 `rx1_tp == rx3_tp == 0`，且 `hal_srng_advance_tp` (`0x01e5582c`) 在 `amss20+28` 窗零直接调用。全部检查固化于 [`tools/wifi/rxdma/wifi-rxdma-htt-srng-setup-xref.py`](../tools/wifi/rxdma/wifi-rxdma-htt-srng-setup-xref.py)。
- **推断/仍未知**：为何同一 RXDMA 硬件引擎在 macOS 上持续向 `0x0147f30c` (`rx0_tp`) 写回且 `0` 写向同池相邻的 `0x0147f318`/`0x0147f31c` (`rx1_tp`/`rx3_tp`)，以及 QMI `0x0055`/`0x0057`、`stockQmi` 已修 MLO（`c19c4c0`）或未进窗 Q6 ROM 是否影响该硬件写回通道，仍待后续分析或授权实机验证。

```sh
python3 tools/wifi/rxdma/wifi-rxdma-htt-srng-setup-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/rxdma-htt-srng-setup-closure.json
```

---

<a id="58-纯离线闭环q6-qmi-wlfw-全量分发树0x340x440x530x550x570x5b0x3brun-2-rom-独占-wmi0x050080x1c0050x29002与-hal_srng-vtable-0xa0host-verified2026-12-14"></a>
## 58. 纯离线闭环：Q6 QMI WLFW 全量分发树（`0x34`/`0x44`/`0x53`/`0x55`/`0x57`/`0x5b`/`0x3b`）、Run 2 ROM 独占 WMI（`0x05008`/`0x1c005`/`0x29002`）与 `HAL_SRNG` vtable `+0xa0`（`host-verified`，2026-12-14）

> **边界声明**：本轮为 `100%` 纯离线二进制与日志对照审计（零 `adb`、零刷机、`macos_esp` 保持在 Android `_a` 不变、`0` 项 C++ 源码修改）。全部结论严格区分**已证实**（来自 `amss20.bin` Hexagon 反汇编、`cnss2.ko`/`qca_cld3_kiwi_v2.ko` ARM64 反汇编、`w_f2c000.bin` 与实采日志）与**推断/仍未知**。

### 58.1 Q6 QMI WLFW 全量分发树与 `cnss2.ko` / `ipc_logs_pre` 1:1 闭环（已证实）

1. **`amss20.bin` `seg[16]` QMI WLFW 请求分发器（`0x01822c0c..0x018236f8` & `0x01823a48..0x01823ab0`）**：Hexagon 分组反汇编证实共分发 **`35`** 个 `cmp.eq(r17,#<id>)` QMI 请求号（`0x20, 0x22..0x27, 0x29, 0x2f..0x31, 0x33..0x34, 0x36, 0x3c, 0x40, 0x42..0x45, 0x49..0x4a, 0x4c, 0x4e..0x50, 0x53, 0x55..0x57, 0x59..0x5b, 0x5d..0x5e`），`cmp.gt(r17,#59)` 直接二分 `<=59`（`#52/#54`）与 `>59`（`#60+`），**`QMI 0x003b`（`DYNAMIC_FEATURE_MASK`）在固件分发器中彻底缺席（`0` 命中）**。
2. **Android Pass 2 冷启实发 QMI 全序（[`ipc_logs_pre.txt`](../../muyu-private-dump/android-baseline-20261213/ipc_logs_pre.txt) `16.171s..16.513s`）与 `cnss2.ko` 逐项审计**：Android Pass 2 实际在线路发送 **`11`** 种 QMI 请求，[`WifiWlfw.h`](../drivers/soc/wifi/PianoWifi/WifiWlfw.h) 已实现其中 **`10/11`**（含常被误认为缺失的 `kWlfwQdssDownload` `0x0044` 与 `kWlfwWlanIni` `0x002f`），唯一未发送的 `0x0055` 经完整反汇编证实为纯 PCSS 崩溃恢复开关：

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

1. **[`kprobe_wmi_init_full.txt`](../../muyu-private-dump/android-baseline-20261213/kprobe_wmi_init_full.txt)（Run 2 `lines[997:]`）全部 `14` 条 ROM 独占命令逐条解码**，并于 [`qca_cld3_kiwi_v2.ko`](../../muyu-private-dump/os4040/modules/wifi-ref/qca_cld3_kiwi_v2.ko) 反汇编中逐一定位发送函数，证实**无一涉及 RXDMA/HWIO/SRNG 配置**：

| WMI 命令 ID | 次数 | 解析载荷（`vdev` / 字段） | `qca_cld3_kiwi_v2.ko` 精确调用点与语义 |
| --- | --- | --- | --- |
| `0x05008` (`WMI_VDEV_SET_PARAM_CMDID`) | `3` | `param=0x30 (48), val=1`, `vdev=0/1/2` | `wma_post_vdev_create_setup` (`ucfg_get_enable_sifs_burst`, `mov w2, #0x30 -> wma_vdev_set_param`, SIFS burst) |
| `0x05008` (`WMI_VDEV_SET_PARAM_CMDID`) | `3` | `param=0x2c (44), val=0x21`, `vdev=0/1/2` | `hdd_vdev_create` (`mov w1, #0x2c -> wma_cli_set_command`, RTS/CTS 门限) |
| `0x05008` (`WMI_VDEV_SET_PARAM_CMDID`) | `2` | `param=0x81 (129), val=1`, `vdev=0/1` | `hdd_vdev_create` (`wlan_mlme_get_rtt_mac_randomization`, `mov w1, #0x81 -> wma_cli_set_command`, RTT MAC 随机化) |
| `0x05008` (`WMI_VDEV_SET_PARAM_CMDID`) | `2` | `param=0xbe (190), val=4`, `vdev=0/2` | `hdd_set_vdev_phy_mode` (`mov w1, #0xbe -> wma_cli_set_command`, VDEV PHY 模式) |
| `0x1c005` (`WMI_STA_KEEP_ALIVE_CMDID`) | `2` | `len=40`, `vdev=0/1`, `method=1`, `interval=0x1e (30 s)` | `send_set_sta_keep_alive_cmd_tlv`（STA ARP 保活开关，`w6..w15==0`） |
| `0x29002` (`WMI_CH_AVOID_UPDATE_CMDID`) | `2` | `len=4`, `w0=0x01140000`（空 TLV） | `send_process_ch_avoid_update_cmd_tlv`（LTE/BT 信道避让通知） |

### 58.3 `HAL_SRNG` vtable (`0x0141d000`) `+0xa4` / `+0xa0` (`0x014c602c`) 闭环（已证实）

1. **`whal_rxdma_ring_setup` (`0x0189be7c`) 收尾分发链闭合**：[`w_f2c000.bin`](../../muyu-private-dump/android-q6rom-20261213/w_f2c000.bin) `0x01f2c444` 从表基址 `0x0141d000`（`+0x78=0x01e5582c`）加载 `+0xa4` (`0x0141d0a4 -> 0x01f2c450`) 校验环参数（`+0x30` / `+0x60`），随后经 `+0xa0` (`0x0141d0a0 -> 0x014c602c`) 进入 `amss20.bin` `0x014c602c..0x014c6048`：`call 0x014c6044 (jump 0x01f2c348)` 并执行 `r2 = memw(r16+#8); memw(r2+#16) = setbit(#15); dealloc_return`（置位结构 `+0x10` bit 15）。

- **已证实**：(1) `amss20.bin` `seg[16]` QMI 分发器全 `35` ID、`0x003b` 缺席、`0x0057` 只读、`0x0034` `568 B`/`feature_list` 仅测 bit `{0,2,3,4}`、`0x0055`（Android Pass 2 实发 `req 55` `pcss=1`）仅写 `0x015423b4`（`amss20` `4` 处/`28` ROM 窗 `0` 处、`0` MMIO）且 `cnss2.ko` 对 `0x0053`/`0x005b` 均早退、`WifiWlfw.h` 已覆 `10/11` Pass 2 QMI；(2) Run 2 ROM 独占 `14` 条 WMI（`0x05008 ×10` `4` 类 param、`0x1c005 ×2`、`0x29002 ×2`）全解码至 `qca_cld3_kiwi_v2.ko` 语义调用点；(3) `HAL_SRNG` vtable `+0xa4`/`+0xa0` (`0x014c602c`) 闭环。全部核验固化于 [`tools/wifi/rxdma/wifi-qmi-wmi-rom-closure-xref.py`](../tools/wifi/rxdma/wifi-qmi-wmi-rom-closure-xref.py)。
- **推断/仍未知**：主线主机协议（PCIe L2–L5 QMI 已知消息及 `stockQmi` 外差异、WMI Run 2 全 `36` 种、HTT `0x0b`/`0x0c` 与已知 DP MMIO）现已 **100% 离线核查闭环**；`rx1_tp == rx3_tp == 0` 剩余待验证项已精准收敛至两类：**已编码未实机测的 `c19c4c0` MLO 修正（`stockQmi=1`）或 `0x01c00000..0x01f80000` 未进窗 Q6 ROM（可于授权后通过 `fwlog=1` 或针对性 `q6peek` / 单变量实机确认）**。

```sh
python3 tools/wifi/rxdma/wifi-qmi-wmi-rom-closure-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/qmi-wmi-rom-closure.json
```

---

<a id="59-纯离线闭环l2l5-剩余-5-项传输层实差pcie-gen-mhi-wake-10ch4er-smmu-msiwake_msi与-whal_rxdma_ring_setup-全分支对照host-verified2026-12-14"></a>
## 59. 纯离线闭环：L2–L5 剩余 5 项传输层实差（PCIe Gen / MHI Wake / 10ch+4er / SMMU / MSI+`wake_msi`）与 `whal_rxdma_ring_setup` 全分支对照（`host-verified`，2026-12-14）

> **边界声明**：本轮为 `100%` 纯离线二进制与日志对照审计（零 `adb`、零刷机、`macos_esp` 保持在 Android `_a` 不变、`0` 项 C++ 源码修改）。全部结论严格区分**已证实**（来自 [`cnss2.ko`](../../muyu-private-dump/os4040/modules/wifi-ref/cnss2.ko)、[`mhi.ko`](../../muyu-private-dump/os4040/modules/wifi-ref/mhi.ko)、[`pci-msm-drv.ko`](../../muyu-private-dump/os4040/modules/wifi-ref/pci-msm-drv.ko)、[`live-fdt.dts`](../../muyu-private-dump/os4040/live-fdt.dts)、[`amss20.bin`](../../muyu-private-dump/os4040/firmware/kiwi/amss20.bin) 与实采日志）与**推断/仍未知**。

### 59.1 L2–L5 剩余 `5` 项传输层实差逐项关闭（已证实）

| 差集项 | Android 基线实测 / 模块定义 | macOS Boot 80 实测 / 代码配置 | 二进制 / 日志关闭依据 |
| --- | --- | --- | --- |
| PCIe 链路速率 | 冷启 `cnss_mhi_bw_scale: Setting link speed:0x1, width:0x1` + `Gen1 speed` | `status 30220008 (Gen2 x2)`（大于或高于基线速率） | Android 冷启与建环扫描本身跑在 `Gen1 x1`，macOS `Gen2 x2` 不欠带宽 |
| MHI Wake / 电源态 | 首条 `SUSPEND(6)` 发生在 `1015.841s`（QMI/WMI/扫描全程未入 `M3`） | Mission 后拉高 `dev_wake`（chan `127`）阻止芯片进 `M1/M3` | 冷启扫描期 Android 同样保持常醒，与空闲 `M3` 休眠无关 |
| MHI `10ch/4er` vs `2ch/2er` | [`cnss2.ko`](../../muyu-private-dump/os4040/modules/wifi-ref/cnss2.ko) `cnss_mhi_channels` (`560 B`)：`LOOPBACK(0/1)`、`DIAG(4/5)`、`IPCR(20/21)`、`ADSP_0..3(50/51/70/71)`；`cnss_mhi_events` (`4×32 B`, elems `[32,256,32,256]`, `irq [0,1,2,1]`, `irq_mod [1,2,1,2]`) | [`WifiMhi.h`](../drivers/soc/wifi/PianoWifi/WifiMhi.h) 启用 `IPCR(20/21)` + `2` 个事件环 | [`amss20.bin`](../../muyu-private-dump/os4040/firmware/kiwi/amss20.bin) 全串无 `"LOOPBACK"`，仅含 `ADSP crash`；多出 8 通道为 BT/音频离线通道与诊断/回环，零 RXDMA 依赖 |
| SMMU / DMA 一致性 / `ddr_range` | [`live-fdt.dts`](../../muyu-private-dump/os4040/live-fdt.dts) `dma-coherent;`、`smmu_iova_ipa = <0xb0000000 0x10000>`；`cnss2` IOVA 窗口 `0x98000000+0x18010000` | `iova: window 0x98000000 + 128 MiB`, `sctlr 0a5f0127`, `tcr 00803520` (`kTcrSh0Ish`), `mair0 000000ff` (`kMair0Wb`), `HOST_CAP` 上报 `0x18010000` | 同域全等一致属性，且与 `rx1/rx3` 相邻同池的 `rx0` 及 `dst0` 均正常 DMA 读写无故障 |
| MSI 与 QMI `wake_msi` | `msi_users[4]`：`MHI(3@0)`/`CE(10@3)`/`WAKE(1@13)`/`DP(18@14)` 共 `32` 向量写 `0x98000040` | `cap 0x50 010a->015b`, `32` 向量入 `0x98f01000`（实测写回 `+0=00004d41`），未写 `WAKE MSI=13` | 全量扫 `amss20` `PF_X` 证 `HOST_CAP` copy 基址 `0x01532f30+200=0x01532ff8` 中 **`wake_msi_valid (0x01533000)`/`wake_msi (0x01533004)` 仅 `seg[16]:0x018186a8 -> jump 0x0122f000` 唯一读点**（纯 WoW 唤醒中断，零 RXDMA） |

- **补充核验**：[`mhi.ko`](../../muyu-private-dump/os4040/modules/wifi-ref/mhi.ko) `mhi_init_mmio` 初始化标准寄存器组 (`0x58..0x6c, 0x80..0x8c, 0x98..0xa4, 0x10`) 后调 `mhi_misc_init_mmio` 查询可选扩展能力 `2/3/6`；[`pci-msm-drv.ko`](../../muyu-private-dump/os4040/modules/wifi-ref/pci-msm-drv.ko) 含 `msm_pcie_cesta_map_apply` 与 `msm_pcie_config_l1ss`。

### 59.2 `whal_rxdma_ring_setup` (`0x0189be7c..0x0189c628`) `rx0`/`rx1`/`rx3` 全分支对照（已证实）

1. **三环同汇同一公共建环尾部 `0x0189c3d0`**：以基址 `r25 = 0xe0944000`（`##-527155200`）分发后：
   - **`rx0` 分支 (`0x0189c048..c090`, `0x0189c1d4..c1fc`)**：`r9 = 0xe0942258` (`rx0 R0`), `r13 = 0xe0943028` (`rx0 R2`), `r7 = 0xe094551c` → `jump 0x0189c3d0`。
   - **`rx1` 分支 (`0x0189c0d0..c1d0`)**：`r24 = 0xe0942168` (`rx1 R0`), `r2 = 0xe0943018` (`rx1 R2`), `r26 = 0xe0945500`，写 `0xe0944058` (`memw(r25+#88)`)、`0xe094673c`/`0xe0946740` → `jump 0x0189c3d0`。
   - **`rx3` 分支 (`0x0189c380..c3cc`)**：`r24 = 0xe09424b0` (`rx3 R0`), `r4 = 0xe0943050` (`rx3 R2`), `r26 = 0xe0946734` (`add(r25,##10036)`) → 顺序落入 `0x0189c3d0`。
2. **共有段 (`0x0189c3d0..0x0189c4a4`) 与 `rx0` 独有掩码**：三环共同执行 `call 0x01c9488c`（`tp_addr` 槽分配）、`call 0x01c94858`、`call 0x01f2c444`、`call 0x01c9486c`、`call 0x01f2c444`；`rx0` 另有 `0x0189c4f0..c538` 安装 `0x09249249`（`##153391689`）`h_probe` 过滤掩码（仅影响入环帧类，不改变写回路径）。

- **已证实**：(1) §56 遗留的 L2–L5 全部 `5` 项传输层实差（PCIe Gen、MHI `dev_wake`、`10ch/4er`、SMMU/`ddr_range`、`32` 向量 MSI 与 `wake_msi` 唯一读者 `0x018186a8`）均**已由原厂二进制与日志闭环排除为 `rx1_tp=rx3_tp=0` 门槛**；(2) `whal_rxdma_ring_setup` 完整反汇编证实 `rx0`/`rx1`/`rx3` 共享完全相同的 `0x0189c3d0` `tp_addr`/虚表收尾段。至此，**全部已知主机端 L2–L6 静态与协议层已 `100%` 离线核查闭环**，全部核验固化于 [`tools/wifi/rxdma/wifi-l2l5-transport-rxdma-xref.py`](../tools/wifi/rxdma/wifi-l2l5-transport-rxdma-xref.py)。
- **推断/仍未知**：主机端已无已知待查协议项；剩余验证入口严格收敛为**已合入但尚未实机跑过的 `c19c4c0` MLO 修正（`stockQmi=1`）+ `fwlog=1` 实机回读 Q6 日志，或对未入窗 Q6 ROM（含 `0x01f2c348` 等）进行只读补采**。

```sh
python3 tools/wifi/rxdma/wifi-l2l5-transport-rxdma-xref.py --selftest --check \
  --out /Users/yujiale/.gemini/antigravity/brain/1b559962-ad0a-4b6e-b9a7-b3513f109b3d/scratch/l2l5-transport-rxdma-closure.json
```

---

<a id="60-纯离线筹备boot-81c19c4c0-mlo-tlv-0x26-实机首发-默认关闭-piano-wifi-fwlog-bit-1-0x1d0110x1d003-有界捕获干净-worktree-持久化-kc-与双镜像包host-verified2026-12-14"></a>
## 60. 纯离线筹备：Boot 81（`c19c4c0` MLO TLV `0x26` 实机首发 + 默认关闭 `piano-wifi-fwlog` bit 1 `0x1d011`/`0x1d003` 有界捕获、干净 worktree 持久化 KC 与双镜像包，`host-verified`，2026-12-14）

在 §58–§59 将已知主机端 L2–L6 静态与协议层全部离线闭环后，本节以 **`100%` 纯离线**方式完成下一阶段实机验证所需全部代码、持久化 KernelCollection 与双路径刷机镜像筹备（**零 `adb`、零刷机、`macos_esp` 保持 `07a4224c30de3d8bc3a5a8c8a61381aef3023ca6a01b72701e01d58bfe0849c6` 于 Android `_a` 原封不动**）。

### 60.1 代码新增与单元测试（本地提交 `1847fba`，`host-verified`）

- [`WifiLink.h`](../drivers/soc/wifi/PianoWifi/WifiLink.h)：新增 `LinkOptions::captureFwlog = false`（默认关闭）、`kFwlogRingMax = 24`、`kFwlogWords = 8`、`FwlogEntry` 与 `Link` 环形计数（`fwlogRing` / `fwlogHead` / `fwlogCount` / `fwlogTotal` / `fwlogDropped` / `fwlogEpochMs`），抽出统一助手 `linkdetail::recordFwlog` 并在 `onEvent` 的 `kWmiEvtDiag` (`0x1d011`) 与 `kWmiEvtDebugMessage` (`0x1d003`) 两条事件分支共享调用。
- [`PianoWifi.cpp`](../drivers/soc/wifi/PianoWifi/PianoWifi.cpp)：`gArgs.fwlog = bootArg("piano-wifi-fwlog", 0);`（bit 0 控制 `wlfwStart` 的 `sendIni`，bit 1 控制 `options.captureFwlog`）；新增有界只读转储 `dumpFwlog(const char *when)`，仅当 `(gArgs.fwlog & 2u)` 置位时于 `before-scan` / `after-scan` / `fail-state` 输出最近至多 `24` 条、`每条 <= 8` 个 `uint32_t` 的日志。
- [`wmi_host.cpp`](../drivers/soc/wifi/PianoWifi/tests/wmi_host.cpp) 与 [`tools/wifi/boot/wifi-boot81-fwlog-audit.py`](../tools/wifi/boot/wifi-boot81-fwlog-audit.py)：新增并注册 `testFwlogCapture()`（验证默认 OFF 零记录、非扫描阶段开启后可捕获、截断 TLV 安全、`kFwlogWords=8` 上限与超过 `24` 条滚动覆盖）；新增审计脚本固化上述源码不变量及 `boot81a/81b` 工件校验（`--out` 拒写仓内，`rc=2`）。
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
python3 tools/wifi/boot/wifi-boot81-fwlog-audit.py --selftest --check \
  --kc-dir ../muyu-build/boot81-mlo-fwlog-offline \
  --image-dir ../muyu-build/boot81a-mlo-fix/image \
  --image-dir ../muyu-build/boot81b-fwlog/image
```

---
