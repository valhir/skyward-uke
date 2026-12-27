# SM8635 混合页与默认参数审计

> 审计日期 2026-12-18。本文主体是主机侧静态审计，未进行设备启动。2026-12-20 窗口 A/B 只读寄存器实测结果见文末 [2026-12-20 实测更新](#2026-12-20-实测更新tgran16-与迁移策略)。所有未证实的 SM8635/Cliffs 硬件缺口均待对照 muyu 实时 FDT/厂商模块核实。没有把主机测试或代码检查升级为 `ram-verified` / `installed-verified`。

## 结论摘要

当前内核采用 4 KiB 默认构建，用户空间/内核共享的 DMA 与 SMMU 路径也以 4 KiB 页表为前提。上游 sheng 的 16 KiB CPU 页、4 KiB GPU SMMU 混合模式不能直接套用到本树。最安全的迁移方向是保留 4 KiB 默认值，增加显式的 `=0` 回滚开关，并把每个固定 4096 常量分成 CPU VM 页、设备 IOMMU granule、分配对齐和协议页四类后再改动。

## 兼容矩阵

| 组件 | 当前证据（文件:行） | 4 KiB 假设 | 16K CPU + 4K GPU 风险 | 最小动作 |
|---|---|---|---|---|
| XNU 构建/启动 | `tools/build:471`, `486-505` | `vm_compression_limit=655360` 明确按 4 KiB 计算，seeded 默认带 `vm_compressor=2` | 若改 CPU `PAGE_SHIFT=14`，655360 页会膨胀到 10 GiB，且现有注释和内核构建选项不一致 | 继续使用 4K 默认；若引入 16K CPU 配置，相同预算对应 163840 页。`muyu-4k=0` 是历史提案，当前未实现 |
| 内核混合页补丁 | `kernel/patches/xnu-12377.121.6/droidvm/0002-merge...patch:2593-2600,2752-2755,2820-2941` | 已有 `FOURK_PAGE_SHIFT` 与 `SIXTEENK_PAGE_SHIFT` 分支和 4K hash-page 兼容代码 | 仅打开 16K CPU 选项不足以保证驱动 DMA 和 IOMMU 页面语义一致 | 先做配置/编译矩阵和主机合成测试，禁止以编译成功宣称实机验证 |
| NativeUfs | `drivers/soc/ufs/NativeUfs.cpp:234-249,276,310,734,752-754,834-857,954-958` | 4K 连续表、4K SMMU descriptor、`TCR` 的 4K granule 位、DMA 按 4096 步进 | CPU 16K 对 `IOBufferMemoryDescriptor` 影响有限，但 UFS SMMU 仍必须 4K。若误用 `PAGE_SIZE` 会破坏页表 | 固定设备页为 `kUfsIommuGranule=4096`，不要替换成 `PAGE_SIZE`。新增断言与对齐负例测试 |
| NativeRamBlock | `drivers/common/ramblock/NativeRamBlock.cpp:230-256,298-317,491-492,755,823-834` | volatile budget、稀疏页表和 fallback 全部以 4096 计页/分配 | 16K VM 页下预算应按 VM 页与物理 4K 子页分开，否则容量和 resident 统计错误 | 抽象 `kVmPageBytes` 与 `kDmaPageBytes`，保留 4K 默认。`data-volatile-mib` 的外部单位继续为 MiB |
| NativeGopDisplay | `drivers/soc/display/NativeGopDisplay/NativeGopDisplay.cpp:1639,2820,2941` | frame buffer 对齐 4096，pixel offset 4K 对齐检查 | CPU 16K 映射可能要求更大虚拟页，但 scanout buffer/stride 仍是硬件约束，不应直接改成 16K | 分离 allocation alignment 与 CPU VM page。以 panel stride/FDT 验证为准 |
| PianoDpu / SMMU | `drivers/soc/display/PianoDpu/DpuFlip.cpp:225-257,504-521,652,994`; `DpuSmmu.h:35,78-89` | `page_size == 4096`、`pa>>12`、4K PTE、64 MiB/2 MiB slot 以 4K 页计 | 16K CPU 页不可使 DPU 4K IOMMU 页表失效，当前检查会拒绝非 4K 页 | 保持 DPU 4K backend。`PianoDpu.cpp:12,78` 已支持 `piano-dpu-smmu=0` 跳过探测，默认 2。该参数不切换 CPU 页大小 |
| MuyuGpu / Adreno740 | `drivers/soc/gpu/drivers/Adreno740/NativeAdrenoVm.cpp:1-110`; `NativeAdrenoMemory.cpp:53-115,227-228,353-356` | `ArmSmmu4K*` API、bitmap 和 span 都按 4096 计数，对物理 segment 做 4K 对齐 | GPU 4K SMMU 可与 16K CPU 并存，但共享 buffer 若把 CPU 页当设备页会出现碎片/长度错误 | 明确 `ArmSmmu4K` 是设备粒度，保持 API 名称。所有跨域 buffer 以 4K 物理 segment 遍历 |
| PianoVideo | `drivers/soc/video/PianoVideo/PianoVideo.cpp:212-224,712-737,786-821` | 固定 4K page list、`pa>>12`、表和 arena 按 4K | 16K CPU 映射和 4K video SMMU 需要双粒度元数据，不能统一改宏 | 增加 `video-smmu-page=4k` 只读状态，先做表边界/seek 负例 |
| PianoWifi | `drivers/soc/wifi/PianoWifi/PianoWifi.cpp:686,1947-2004,2148,2612-2614,7785`; `WifiSmmuWindow.h:39,65,88-111,192-242` | 4K SMMU table、MSI sink、CB、REO pool 对齐和页数 | Wi-Fi 设备页必须保持 4K，CPU 16K 仅影响 host allocation 与 cache maintenance | 继续使用 4K SMMU window。为所有 `arenaAllocAligned` 调用记录设备粒度 |
| NativeMetal V2 | `userland/native-metal-v2/patches/0004-muyu-ubwc4-scanout-support.patch:110-120`; `0005...:76,153-154`; `0007...:266-273,900-936` | BO/UBWC/seed 元数据使用 4096 对齐 | 16K CPU 页与 GPU BO 4K 对齐的共享映射需要显式 cache/page contract | 保持 V2 零 Vulkan 路线，新增对齐契约测试，不能把 4096 机械替换为 `PAGE_SIZE` |

## 默认参数与回滚开关

- `tools/build:471` 当前把 `VM_COMPRESSION_LIMIT_4K = 655360` 固定为 4K 预算。建议新增 `--page-profile 4k|mixed16k`，默认 `4k`，并让 `mixed16k` 仅改变 CPU VM 预算与内核配置，不改变 UFS/GPU/DPU/Wi-Fi 设备页。
- 当前 seeded boot 在 `tools/build:488-505` 生成 `data-persist=0`、`data-volatile-mib=3072`、`data-volatile-reserve-mib=512`、`piano-dpu=2`、`piano-dpu-flip=4`、`piano-dpu-ubwc=2`、`piano-dpu-cursor=1`、`piano-wifi-iova=1`。这些值属于 RAM 收口方案，不能被解释成设备验证证据。
- `boards/muyu/board.toml:45-50` 设有 `sleep-disabled=1` 与 `kern.maxvnodes=32768`。这些是当前 bring-up 默认，不是 16K 页证明。建议将 `kern.maxvnodes` 与 page profile 的选择记录在生成报告中。
- `boards/muyu/board.toml:36` 的 `mac-address-wifi0` 已按方案 A 对齐两驱动的内建占位值。保留六字节属性，供 DarwinLoader 在身份有效时等长原位替换。身份缺失或无效时保留占位值。运行时身份来源与格式待对照 muyu 实时 FDT/厂商模块核实。

## `docs/RAM-CLOSEOUT.md` 参数清单建议

该文档目前包含 20 个以上手动 boot-arg。建议按四类输出到结构化报告，避免依赖人工复述。

1. 安全与持久性。`data-persist=0`、`piano-nvram-log=0`、不挂载 ESP、`piano-reset-after`。
2. 内存与页粒度。`vm_compression_limit=655360`、`vm_compressor=2`、`data-volatile-mib`、`data-volatile-reserve-mib`、`kern.maxvnodes=32768`。
3. 设备页。`piano-dpu-smmu=3`、`piano-wifi-iova=1`、`piano-dpu-*`、`native-gop-display-flip-lossless=1`。
4. 功能开关。GPU、视频、Wi-Fi、触控、电源和温控参数。

报告应记录参数来源（默认、board.toml、命令行覆盖）、最终合并值、UTC 时间、Git SHA、镜像 SHA。主机合成报告只写 `host-only`，不能写 `ram-verified`。

## 待核实 SM8635 硬件事实

以下项目没有从本仓源码得到足够证据，必须标注“待对照 muyu 实时 FDT/厂商模块核实”。

- CPU 页模式：SM8635 Gunyah EL1 已实测支持 16 KiB 页表（见下文 `MuyuTGran16=1`）；内核 `CONFIG_XNU_ARM64_16K_PAGES` 是否在目标构建启用，以及 CPU 与设备 IOMMU 混合页运行态仍待 Stage M0→M5 验证。
- UFS、DPU、GPU、Video、Wi-Fi SMMU 的 granule、IAS/OAS、stream ID、context bank 和页表 walk 参数。
- Adreno 735 的 GMU/SQE/ZAP 固件页布局、UBWC 4 scanout 约束和真实 OPP 表。
- DPU panel stride、DSC buffer 对齐、cursor/overlay 的最小物理页要求。
- NativeUfs 的实际 DMA 段长度与设备是否接受跨 4K segment。
- FDT 提供的 Wi-Fi 校准、MAC 来源、AWDL 能力和厂商模块运行时接口。

## 建议的最小后续规格

1. 新增主机矩阵测试，覆盖 4K CPU + 4K 设备、16K CPU + 4K 设备、错误的 16K 设备页配置。测试只验证参数、表大小、边界和拒绝路径。
2. 在每个设备模块导出只读 page contract，至少包含 `cpu_page_bytes`、`device_page_bytes`、`allocation_alignment` 和 `source`。
3. 在 boot 计划输出中打印 page profile、压缩上限换算和每个设备页粒度。
4. 在实时 FDT/厂商模块证据到位前，保持 4K 默认构建和所有设备页 4K。不得因 sheng/piano 的经验值直接修改 SM8635 寄存器、PDC/RPMh 映射或校准数据。

### 现有 CPU 页抽象的补充

`drivers/soc/gpu/drivers/Adreno740/NativeAdrenoMemory.h:26` 已明确区分内核页（macOS 可为 16 KiB）与 GPU 4 KiB 页，`NativeAdrenoCpu.cpp:26-68` 通过 `page_size`、`vm_map_page_size(kernel_map)` 和设备 granule 做运行时审计。这是可复用的正确边界。后续改动应沿用该接口，避免在 UFS/DPU/Video/Wi-Fi 中重新引入全局 `PAGE_SIZE` 替换。

## 2026-12-20 实测更新：TGran16 与迁移策略

> 本节为 12 GB `muyu` 窗口 A/B 持久化调试环境下的只读硬件属性读取与代码审计结论，不替代纯 RAM 验收，`porting.toml` 等级不升级。

- **SM8635 Gunyah EL1 页表粒度实测**：[MuyuGpu.cpp](../../drivers/soc/gpu/macos/MuyuGpu.cpp#L204-L215) 读取 `ID_AA64MMFR0_EL1` 后输出 **`MuyuTGran4=0`、`MuyuTGran64=0`、`MuyuTGran16=1`**，确认 SM8635 Gunyah EL1 原生支持 16 KiB 页表。
- **新发现的 3 个 16K 硬阻断**（迁移 16 KiB CPU 页前必须解除；设备侧 SMMU 仍保持 4 KiB）：
  1. [DpuFlip.cpp](../../drivers/soc/display/PianoDpu/DpuFlip.cpp#L332-L333)：`aperturePage()` 硬性要求 `page_size == 4096`，并以 `ppnum_t(pa >> 12)` 调用 `pmap_valid_page()`；
  2. [DpuFlip.cpp](../../drivers/soc/display/PianoDpu/DpuFlip.cpp#L611)：`surfaceAttributes()` 以 `ppnum_t(pa >> 12)` 调用 `pmap_cache_attributes()`；
  3. [DramStage1.h](../../drivers/common/smmu/DramStage1.h#L160)：`collectXnu()` 以 `ppnum_t(pa / kPage)`（`kPage = 1ull << 12`，见 [DramStage1.h](../../drivers/common/smmu/DramStage1.h#L15)）调用 `pmap_valid_page()`。
- **迁移策略与当前状态**：采用 **“先冲 120 fps、后迁 16 KiB（Stage M0→M5）”** 路线。当前仍保持默认 4 KiB 构建及全部设备页 4 KiB；**Stage M0 修复尚未实机验证**。
