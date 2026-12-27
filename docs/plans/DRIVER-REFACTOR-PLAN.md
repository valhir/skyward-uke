<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 驱动拆分与重构计划

本计划是离线静态审查结果。六个巨型编译单元均保持原文件名和构建入口，本轮不改驱动源码。任何 SM8635 未证实的硬件事实均须“待对照 muyu 实时 FDT/厂商模块核实”。

## 分类和优先级

| 驱动 | 主要职责边界 | 共享状态与锁 | 优先级 |
| --- | --- | --- | --- |
| `PianoWifi.cpp`（9277 行） | 参数解析、固件/WMI/MHI、DMA/SMMU 窗口、关联状态、数据路径、netif/用户控制 | `gNetLock` 关联快照、`gNetCallLock` 回调生命周期、`gTxLock` TX 队列，另有 profile 和 RX/TX 状态锁 | P1，先按协议层拆分 |
| `NativeGopDisplay.cpp`（5244 行） | GOP/Framebuffer ABI、DPU 合成、面板电源、背光/触控桥、拷贝线程和 fence | `fCopyLock` 保护 slot/busy/timeline，`fSwapWaitLock` 等待提交，IOWorkLoop gate 串行硬件 | P1，先抽取纯数据结构和诊断 |
| `PianoUsbHost.cpp`（3218 行） | xHCI MMIO、角色借用、UCSI/PMIC、端口观测、SMMU、追踪和 host nub | RX/relay 的 `IOSimpleLock`，`gLive` 生命周期状态，workloop gate 与控制器借用状态 | P2，角色切换后再拆 |
| `GpuPowerProbe.cpp`（3040 行） | GMU 电源探测、IFPC/OOB、DCVS、时钟和性能计数 | `gIfpcOobLock` IFPC OOB 事务，`gDcvsLock` DCVS 状态，GMU 时钟门控 | P2，先拆只读报告 |
| `NativeUfs.cpp`（3002 行） | root window、队列/传输、睡眠时钟、电源、块设备发布、诊断 | IRQ/timeout/CPU-QoS 多个锁，root publication 和 DMA 生命周期共享 | P2，最后拆发布层 |
| `PianoVideo.cpp`（2419 行） | Iris native session、编码、VT paravirtual、页面池、固件/IRQ、OPP | `gNativeLock` 全局状态，`gNativeOpLock` native 操作串行，SCM/SMMU 锁 | P1，先隔离 VT 合约 |

## 最小 B 类内部迁移批次

B 类只允许迁移内部声明、定义和私有头，保留 C 类契约（boot-arg、IOKit/ADT/sysctl、固件路径和已发布 bundle 名）。

1. **B1 通用只读与诊断类型**  
   从 UFS 的 root diagnostics/root layout、GPU 的 power result、Video 的 survey/geometry、GOP 的 shot diagnostics 抽取 header-only 类型。只移动无 IOKit 注册、无全局锁获取的函数。测试映射为现有 UFS、GPU、Video、GOP host tests。
2. **B2 协议状态机**  
   Wi-Fi 按 Firmware/WMI、MHI、association/net、DP 四组迁移，USB 按 UCSI/role、xHCI survey、relay 三组迁移。每组保留显式上下文对象，锁由原 owner 传入。测试映射为 `drivers/soc/wifi/PianoWifi/tests` 与 `drivers/soc/usb/host/PianoUsbHost/tests`。
3. **B3 显示与视频后台线程**  
   GOP 的 copy/fence timeline 和 Video 的 session/operation helpers 分离，线程入口保持原符号包装。先做单元测试和静态链接清单核对，再考虑跨文件移动。
4. **B4 电源与硬件适配**  
   GPU 的 IFPC/DCVS、UFS 的 clocks/power、USB 的 controller loan、Video 的 SCM/OPP 各自抽取 adapter。所有寄存器偏移、stream ID、时钟名和固件 pin 保持原值，硬件适用性待对照 muyu 实时 FDT/厂商模块核实。
5. **B5 服务发布薄层**  
   最后将 IOService start/terminate、用户客户端和块设备发布保留在原文件附近，内部调用新模块。这样可保持 collection.py、drivers.py 的目标名及测试入口稳定。

## PianoBacklight、PianoTouch 与板级关系

`drivers/soc/display/common/PianoBacklightClient.h` 和 `drivers/soc/display/common/PianoTouchClient.h` 是跨驱动客户端接口，NativeGopDisplay 通过服务匹配和 platform function 调用它们。实现和清单在 `drivers/board/muyu/` 的板级模块中，属于 SoC 服务与板级实现的接口边界。背光的 `ErhaiBacklight*` IOKit/service 名称是 C 类契约，触控的 `PianoTouch*` service/function 名称同样保留。

## 16 个 Erhai/Sm8750 路径的分类

- **A 类**：仅文档、注释或局部变量，按单独文档批次处理。
- **B 类**：`Sm8750SmmuLock.*`、`Sm8750Scm.*`、`ErhaiAudioFrontend.h` 等内部头和实现，可在完整 include/清单闭环后迁移。
- **C 类**：蓝牙 `Sm8750Bluetooth* `、`ErhaiBtHciShim.h`、`ErhaiBtUartIrq.h`、`Sm8750BtTtyState.h` 及 boot-manager 的 `ErhaiBoot*`/`ErhaiSdam.h`。这些名称出现在 bundle、IOKit、sysctl、固件入口或生成脚本中，保留原名并提供兼容期。

## 回滚和验证

每个 B 批次使用独立分支或工作树，先保存旧的源文件清单和生成目录哈希。失败时恢复移动前路径、`tools/build-support/drivers.py` 清单和生成头，再运行静态引用扫描。不得在离线审计中编译 C/C++、内核、驱动或 Metal。验证只运行 Python 检查器和已有 host 测试脚本的清单/自测模式，实际驱动测试留待纯 RAM 启动。任何设备地址、SMMU granule、stream ID、寄存器或固件行为缺口都标注“待对照 muyu 实时 FDT/厂商模块核实”。


## 十六个遗留命名路径逐项核对

| 路径 | 分类 | 真实引用与边界 | 最小改名批次 |
| --- | --- | --- | --- |
| `drivers/board/muyu/audio/output/ErhaiAudioFrontend.h` | B | `PianoAudioDevice.cpp` include，来源记录 `PROVENANCE.md`；无独立 collection 条目 | B4 音频内部头，先加兼容 include |
| `drivers/common/smmu/Sm8750SmmuLock.cpp` | B | `drivers.py:196` 与 NativeUfs/USB 等共享编译源，头文件在 `drivers.py:37` | B2 共享锁内部符号，保持路径别名 |
| `drivers/common/smmu/Sm8750SmmuLock.h` | B | 多驱动 include，`drivers.py:37` 显式检查 | B2，先迁移实现调用点再处理文件名 |
| `drivers/soc/adsp/Sm8750Scm.c` | B/C 边界 | `drivers.py:454,541` 编译，`MuyuAdspGlink.cpp` 调用 `Sm8750Scm*` API；SCM ABI 名称保留 | B4 仅内部 wrapper，API 名称属 C |
| `drivers/soc/adsp/Sm8750Scm.h` | B/C 边界 | 被 `Sm8750Scm.c`、`MuyuAdspGlink.cpp`、PianoVideo 使用 | B4，保留公开结构和错误码兼容层 |
| `drivers/soc/bluetooth/ErhaiBtHciShim.h` | C | `Sm8750Bluetooth.cpp` 与 5 个蓝牙 host tests include，HCI 行为契约 | 不改名，C 兼容批次 |
| `drivers/soc/bluetooth/ErhaiBtUartIrq.h` | C | `Sm8750Bluetooth.cpp`、`uart_irq.cpp` include，中断/睡眠接口 | 不改名，C 兼容批次 |
| `drivers/soc/bluetooth/Sm8750Bluetooth.cpp` | C | `drivers.py:522,524` 编译，descriptor 与 collection 模块名均为 `Sm8750Bluetooth` | 不改名，发布 bundle 契约 |
| `drivers/soc/bluetooth/Sm8750Bluetooth.json` | C | `drivers.py:525` descriptor，`collection.py:22,174,178` staging 与模块顺序 | 不改名，清单契约 |
| `drivers/soc/bluetooth/Sm8750Bluetooth.json.license` | C | descriptor 许可证伴随文件，随 JSON 路径绑定 | 不改名，和 JSON 原子处理 |
| `drivers/soc/bluetooth/Sm8750BtTtyState.h` | C | `QbtTty.c` 与 `sleep_resume_host.cpp` include，sysctl/TTY 状态契约 | 不改名，保留 `machdep.sm8750_bt_*` |
| `firmware/boot-manager/ErhaiBootBridge.c` | C | `ErhaiSdam.h`/Terminal/Board include，`test_menu_watchdog.py` 作为 linked 输入，patch 索引有路径 | 不改名，固件入口契约 |
| `firmware/boot-manager/ErhaiBootTerminal.h` | C | `UniXNULaunchDxe.c`、BootBridge include，重启/VBUS 终端函数 | 不改名，固件接口契约 |
| `firmware/boot-manager/ErhaiButtonsDxe.c` | C | `ErhaiButtonsDxe.inf` 与 `tools/boot/boot-stage-darwin.py:124` 复制，包含 BootBoard | 不改名，INF/生成流程契约 |
| `firmware/boot-manager/ErhaiButtonsDxe.inf` | C | `tools/boot/boot-stage-darwin.py:124,178` 与 `muyuPkg/BootManager` 输出路径 | 不改名，固件清单契约 |
| `firmware/boot-manager/ErhaiSdam.h` | C | DarwinLoader、UniXNULaunchDxe、BootBridge 使用，提供 SDAM 读写 API | 不改名，硬件访问契约；缺口待对照 muyu 实时 FDT/厂商模块核实 |

## 六个巨型驱动的真实测试映射

- `PianoWifi.cpp`：`drivers/soc/wifi/PianoWifi/tests/{apple80211,assoc,ba,bringup,dp,iouc,net,phy,profile,qmi,sta,user_control,wifi,wmi}_host.cpp`。构建入口为 `drivers.py:493-510`，collection 模块为 `PianoWifi` 与 `PianoWifiEthernet`。
- `NativeGopDisplay.cpp`：`drivers/soc/display/NativeGopDisplay/tests/gop_host.cpp` 与 `gop_shot_host.c`。构建入口为 `drivers.py:249`，collection 模块为 `NativeGopDisplay`。
- `PianoUsbHost.cpp`：`drivers/soc/usb/host/PianoUsbHost/tests/{smmu_identity,standalone_policy,ucsi,usbhost,xhcihost}_host.cpp`。构建入口为 `drivers.py:610-618`，collection 模块为 `PianoUsbHost`，另有 `PianoUsbHostStackA2`。
- `GpuPowerProbe.cpp`：host 覆盖位于 `drivers/soc/gpu/macos/tests/{muyu_gpu_dcvs,muyu_gpu_llcc,muyu_hfi_startup,muyu_ifpc_pwrup,muyu_submit_manifest}_host.cpp`。构建入口为 `drivers.py:384`，最终模块由 `MuyuGpu` 段落生成，collection 模块为 `MuyuGpu`。
- `NativeUfs.cpp`：`drivers/soc/ufs/tests/{async_queue,root_publication,sleep_clocks}.cpp`。构建入口为 `drivers.py:223`，collection 模块为 `NativeUfs`，persistent 模式特殊处理仍由 collection 保留。
- `PianoVideo.cpp`：`drivers/soc/video/PianoVideo/tests/{bringup,encode,multisession,session,stream,upgrade_4k,video,vt_4k60,vt_contract,vt,vt_surface}_host.cpp`。构建入口为 `drivers.py:446-468`，并与 `Sm8750Scm.c` 同组编译，collection 模块为 `PianoVideo`。

## 最小内部迁移和改名顺序

1. 先迁移 B 类 `Sm8750SmmuLock` 的调用封装、`Sm8750Scm` 的私有 helper、Audio frontend 的纯接口，保留旧头文件转发层。
2. 再按 Wi-Fi、GOP、USB、GPU、UFS、Video 的现有 host tests 分组移动私有状态结构。每批只移动一个锁保护域，旧文件保留包装函数。
3. 最后才评估 B 类文件名改名。必须同时更新 `drivers.py`、生成头路径和 host test include，并做全仓 `rg` 闭环。
4. C 类十一路径（蓝牙六项（含 license 与 Sm8750BtTtyState.h）+ boot-manager 五项（含 ErhaiSdam.h）= 十一项）不纳入改名批次。任何兼容别名都需保留旧 bundle、IOKit、INF、sysctl、ADT 和固件路径。

上述路径和引用均为仓内静态结果。未编译、未访问设备，SM8635 的寄存器、SCM、SDAM、SMMU 和固件适用性仍待对照 muyu 实时 FDT/厂商模块核实。
