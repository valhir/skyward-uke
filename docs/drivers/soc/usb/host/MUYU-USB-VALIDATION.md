# muyu USB 驱动验证与迁移评估

本轮只做离线验证。保留板级 `sleep-disabled = 1`，不启用 DP 输出。原生 QMP、冷启动、角色借用和 NCM 均需显式开启。

## 参考版本与硬件边界

只读对照 [piano db63836](https://github.com/lenzhang/UniXNU-xiaomipad8pro/tree/db63836ae7da5cd70731462f93905010d8fcd364/package)、[sheng a803e96](https://github.com/UniXNU/UniXNU-sheng/tree/a803e96c429ce905c480418be9ac410f4122dc2b) 和其子模块 [QcomDwc3 f5edd26](https://github.com/UniXNU/QcomDwc3/tree/f5edd26d8c539a4faff2c6de151ba4a3c8796bde)。网络与轮询源码沿用 [原 Gadget 固定的 BSD 版本](../../../../../drivers/soc/usb/host/PianoDwc3/ORIGIN.toml)。硬件数据以本机 muyu stock DTB、gcc-cliffs.ko 和板级头文件为准。时序交叉核对 [GCC cliffs](https://github.com/OnePlusOSS/android_kernel_oneplus_sm8650/blob/oneplus/sm8650_u_14.0.0_oneplus12/drivers/clk/qcom/gcc-cliffs.c)、[QMP](https://github.com/OnePlusOSS/android_kernel_oneplus_sm8650/blob/oneplus/sm8650_u_14.0.0_oneplus12/drivers/usb/phy/phy-msm-ssusb-qmp.c)、[SNPS eUSB2](https://github.com/OnePlusOSS/android_kernel_oneplus_sm8650/blob/oneplus/sm8650_u_14.0.0_oneplus12/drivers/usb/phy/phy-msm-snps-eusb2.c) 和 [DWC3 glue](https://github.com/OnePlusOSS/android_kernel_oneplus_sm8650/blob/oneplus/sm8650_u_14.0.0_oneplus12/drivers/usb/dwc3/dwc3-msm-core.c)。

| 路径 | 板级依据与限制 |
|---|---|
| SuperSpeed | stock `ssphy@88e8000` 的 `qcom,qmp-phy-init-seq` 共 165 对，PCS +0x1c00，DP PHY +0x2a00 只观察。GCC +0x50008、+0x50000 分别对应 reset 20、22，按全局包住局部的顺序复位。PIPE mux +0x3906c，TCSR USB3 +0xb1108。要求电源轨和 PHY GDSC 已开启，DP 占用时不复位。 |
| 回退 | QSCRATCH +0x1e4 bit 5 控制 SS_DISABLE。PCS 最多轮询 500 × 100 µs。连续 Apple Host 和普通角色借用另观察 3 秒，无根端口 CCS 才重试 UTMI。任一 USB2 伴随端口已连接就保留。独立 H5 探针仅验证 PCS 超时路径。 |
| USB2 | stock `hsphy@88e3000` 是 SNPS eUSB2，范围 0x154。xo_board 76.8 MHz 经 RPMH_CXO_PAD_CLK 二分频。采用复位 15、DT 覆盖值 0 写偏移 0x58。冷启动只处理本地 GDSC、RCG、分支时钟和 PHY，依赖已有 GPLL0、外部供电、repeater 和停稳的 Device 角色。EUD 活跃、Host 占用或状态不明时拒绝接管。未实现全掉电后的 RPMh 起电或强制改角色。 |
| 端口与 DMA | PM7550BA @7 +0xfd00 仅调整并回检 repeater。SCHG_TYPE_C 只观察，GLINK、UCSI、SET_UOR 均由 MuyuPower 执行。wcd939x_i2c@e 和 gpio122 保持原配置。gpio122 是 port-select 复用脚，不能当作独立 CC 输入。角色借用依靠新鲜 UCSI 和同一连接的有效 PAN，方向冲突时拒绝。SID 0x40 只借用 PianoDwc3 的 S1，按实际分配的 bank 读 FSR。 |

## 上板前仲裁检查

- PAN 客户端每 50 ms 重试一次，最多 200 次。只重试 MuyuPower 尚未注册的返回值，停止、服务失效或注册失败时退出。
- 开启 UCSI 后，事件队列只负责唤醒和日志，方向和 mux 取自 MuyuPower 同一份快照。未连接时早到的 PAN 最多保留 3 秒等待 UCSI，确认拔线或通道重建时清除。已借用期间同代次的方向冲突最多等待 250 ms，硬件故障仍立即处理。
- USB3 和 USB3+DP 均允许 USB 数据角色。DP 四通道和隧道模式不参与借用。共享 DP 时不写方向、不复位 QMP，原生训练模式只在控制器侧选 UTMI。此路径验证扩展坞的 USB2 伴随端口，不承诺视频输出或 DP 并发 SuperSpeed。
- 实测时分别按“先插坞后上电”和“先上电后插坞”连接带视频口的 PD 扩展坞，核对同一方向的重复 PAN 不增加归还计数，真实拔线清除方向，重插后重新仲裁。

## 实机顺序

用可回退的 RAM 启动镜像，保留独立日志通道。各行单独启动，公共参数为 `muyu-power=2`。每次记录 `ioreg -r -l -c PianoUsbHost`、`ioreg -r -l -c PianoDwc3`、`ioreg -r -l -c MuyuPower`、`ioreg -p IOUSB -l` 及内核日志。借用会中断 USB 调试连接。

| 测试 | boot-args | 通过条件 |
|---|---|---|
| 供电基线 | `piano-usbhost=0 piano-usb=0`，再把 host 依次改为 1、2、3、4 | 等待电源启动延迟，确认 ADSP 与 PMIC_RTR_ADSP_APPS 上线、BATTMGR 持续更新，3 收 PAN，4 刷新 UCSI |
| Gadget | `piano-usbhost=6 piano-usb=2 piano-usb-smmu=2` | Host 降到 1，ACM 传输、拔插重枚举，电池更新不中断 |
| NCM | `piano-usbhost=1 piano-usb=2 piano-usb-net=1` | 检查两端新增接口、配置同网段地址，双向 ping 和 iperf3，断开重接后无旧帧 |
| 冷启动 | `piano-usbhost=0 piano-usb=2 piano-usb-cold=1` | 仅在满足上表供电条件且 glue 时钟关闭的现场验证。已热启动的枚举成功不能证明冷路径通过 |
| 独立 Host | `piano-usb=0 piano-usbhost=6 piano-usbhost-smmu=2 piano-usbhost-qmp-init=1 piano-usbhost-period=250` | CC1、CC2 分别接已知 USB3 设备，核对 PIPE 日志以及实际协商速率。拔插换向，另测 USB2 鼠标和无响应转接头，确认无反复重启 |
| 借用 | `piano-usb=2 piano-usb-handoff=1 piano-usb-smmu=2 piano-usbhost=4 piano-usbhost-handoff=6 piano-usbhost-smmu=2 piano-usbhost-qmp-init=1` | 先让 Gadget 枚举，再换 OTG，检查 release、repeater verified、HOST、归还和 Gadget 重枚举。再以 host=3 重复。检查 FSR 为零且无 HSE、HCE、OCC |
| PD 扩展坞 | 上行追加 `piano-usbhost-sinkhost=1 piano-usbhost-uor=1` | 先测默认拒绝受电 Host，再允许。PD 受电且对端 DFP 时观察每个连接代次至多一次 SET_UOR，只有确认对端 UFP 才接管。检查充电方向保持不变 |

使用可丢弃测试盘，先读再写并校验文件。媒体仍在服务树中时，超时、重训或睡眠应延后，安全弹出后再拔线。真实拔线、角色丢失、过流和控制器故障可能结束会话。不要用带写入的拔线测试模拟故障。若出现 held、时钟丢失或非零 FSR，保留日志并重启到 `piano-usbhost=1 piano-usb=2 piano-usb-smmu=2`，去掉所有试验开关。

休眠只验证了模拟停泊、时钟门控和重放。先验证内核支持并接受 `piano-sleep-cancel`、PM 通知顺序和唤醒源，再在单独试验镜像分别测空闲 Gadget、空闲 Host、借用和带媒体的取消场景。检查 IRQ 排空、QSCRATCH、GCTL、SID 及唤醒后重复枚举。若掉电导致角色丢失，当前代码拒绝重启控制器。独立 H5 诊断运行中请求取消睡眠。

## 架构与音频

对比本轮 desktop_collection.bin 和 kernelcollection-persistent.bin 的 MH_FILESET 条目及 __PRELINK_INFO 依赖闭包。

* **统一驱动迁移成本高。** sheng 的 QcomDwc3Nub::route() 可把 SPI 133 的所有权和角色切换集中到一个控制器。当前 KC 缺 AppleUSBXDCI 和 IOUSBDeviceFamily。迁移需要为 K27 校验 XDCI、XHCI 两套私有 ABI、实例大小、匹配和 64 位寄存器访问，重新接入共享 S1、MuyuPower、repeater、休眠与 ir1/ir2，并证明 XDCI 能保留 ACM 和 NCM。建议先在独立构建中验证 XDCI 枚举，再迁移 IRQ 路由，最后替换借用协议。两个架构不能同时匹配同一控制器。
* **USB Audio 需补齐三项 KC 依赖。** 输入有 AppleUSBAudio、AppleAudioClockLibs 和 IOAudioFamily，当前输出均缺。已有 IOAudio2Family 无法满足 IOAudioFamily 依赖。先在构建清单补齐三者，核对符号和匹配资源，再审查 AppleUSBAudio 原有 personality，按 PianoUsbHostNub 祖先限制 UAC 控制与流接口，避免宽泛匹配。仅修改 PianoUsbHostStackA2.json 不能加载缺失的可执行文件。
* **等时验收。** 记录 ir2 的 IMAN、ERDP/EHB、MFINDEX 和事件环积压。高速度微帧为 125 µs，需要结合实际服务间隔、预排 TRB 深度和最坏调度延迟验证轮询。先测 UAC1/UAC2 的 48 kHz 双向流和反馈端点，再叠加存储负载与反复插拔，检查丢帧、爆音、漂移、错误完成码和休眠前排空。现有 ir2 轮询尚未通过这些实测。
