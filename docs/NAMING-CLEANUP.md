<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 遗留命名审计与迁移计划

审计范围为仓库当前工作树，搜索 `Sm8750*`、`Erhai*` 以及大小写不敏感的 `sm8750`、`erhai`。检索覆盖源码、文档、JSON、构建脚本、boot-arg、IOKit/IORegistry 属性、sysctl 名称和补丁索引。补丁正文只读，且不建议以命名清理为由改写补丁。搜索结果含大量 `porting.toml` 历史记录和日志字符串，不能把命中数当作待改名对象数。P1 修复前按 `rg -i --hidden -g '!.git' 'erhai|sm8750'` 检索，191 个文件共 1,856 行命中。按大小写区分，另有 16 个路径包含 `Sm8750` 或 `Erhai`。

## 分类原则

- **A 类**是用户可见接口之外的文档措辞、注释、仅在函数内使用的局部变量。可在单独小批次改名，前提是含义仍准确。
- **B 类**是涉及声明、定义或跨编译单元调用的内部符号、文件名、生成头文件名或构建清单中的模块标识。要连同 include、模块清单、生成路径、测试、打包和依赖检查同步更新。
- **C 类**是启动参数、IOKit 类/服务/属性、DeviceTree 属性键、sysctl、持久化字符串、固件协议名或已发布模块身份。它们构成运行时契约，先保留原名；若未来有迁移需求，需提供兼容别名及明确弃用周期。

名字带 SM8750/Erhai 只能说明历史来源或命名遗留，不能证明当前平台硬件兼容。任何尚无证据支撑的 SM8635 硬件断言应标注“待对照 muyu 实时 FDT/厂商模块核实”。

## A 类候选

- 纯说明性文档中把当前 muyu 功能简称为 Erhai 的描述，例如背光、DPU、内存工具的文字。逐处核对语义，若指的是遗留接口或上游来源则保留事实说明。
- 函数内部的局部变量、无外部引用的临时日志标签。日志若被脚本、用户报告或诊断流程解析，应按 C 类处理。
- `porting.toml` 中的旧阶段叙述是历史记录，应保留原始证据文本，不做批量替换。可在新写的摘要中使用当前项目名。

## B 类候选

| 区域 | 当前遗留标识示例 | 同步检查范围 |
| --- | --- | --- |
| 蓝牙 | `Sm8750Bluetooth.cpp/.json`、`ErhaiBtHciShim.h`、`ErhaiBtUartIrq.h`、`sm8750bt` 命名空间及辅助头文件 | `tools/build-support/collection.py` 的模块表、构建和打包路径、JSON、测试 include、链接/签名清单及日志消费者 |
| SMMU/SCM | `Sm8750SmmuLock.*`、`Sm8750Scm.*` | 所有 include、锁所有者符号、构建源列表和跨驱动共享调用点 |
| 固件/启动 | `ErhaiBootBridge.c`、`ErhaiBootTerminal.h`、`ErhaiButtonsDxe.*`、`ErhaiSdam.h`、`ErhaiMemory.h`、`ErhaiBootBoard.h` 等 | INF/DSC/FDF 清单、头文件 include、生成依赖、固件入口及 host-only 源文件列表 |
| 生成配置 | `tools/build-support/dpu_board.py` 生成 `ErhaiDpuBoard.h` | 生成头由构建时写出。同步生成器、`DpuHw.h` 的 include、主机测试和缓存输入，检查干净输出目录 |
| 其他驱动内部名称 | `ErhaiAudioFrontend.h` 及内部 C++ 类/枚举 | 所有编译单元和测试引用；若同时注册 IOKit 名称，拆分为 B 内部部分和 C 契约部分 |

改 B 类不能只做文件重命名。建议先建立完整引用清单，再安排原子改名，保证构建清单和生成器不会暂时指向缺失文件。

## C 类契约，默认保留

- 蓝牙启动参数，如 `sm8750-bt*`、`sm8750-bt-sco-mode`、`sm8750-bt-lemask`。启动脚本、用户调试命令和台账都可能使用它们。
- 背光启动参数 `erhai-backlight`，以及 `ErhaiBacklight`、`ErhaiBacklightBlank`、`ErhaiBacklightDisplay` 等 IOKit 类/服务/方法名。消费者包括 `PianoPolicy`、显示驱动及诊断代码。
- 蓝牙的 IOProvider/IOResource 匹配值 `Sm8750BluetoothStack`、`Sm8750BluetoothUnusedHardware`，IORegistry 属性 `sm8750-bt-*`、`erhai-*`，以及 `machdep.sm8750_bt_*` sysctl。构建校验器也会显式检查部分名称。
- DeviceTree/ADT 属性，如 `erhai-boot`、`erhai-torch`、以及可选的 `bt-address`。保留蓝牙双节点查询顺序，先查 `/arm-io/sm8750-bt`，再查 `/arm-io/piano-bt`。
- AVB salt 域分隔字符串 `erhai-avb-salt\0boot\0`、磁盘/镜像中的兼容路径和外部 JSON 键。即使字符串看起来只是内部名称，变更也可能影响稳定身份或已有数据。
- `Sm8750Bluetooth` 等已发布 kext bundle / module 名称及其 Info.plist 里的类身份。重命名可能影响缓存、链接和系统匹配。

## 低风险分批计划

1. **建基线**：记录全仓命中路径、构建模块清单、生成文件、公开启动参数、IOKit/IORegistry 和 sysctl 键。用静态搜索复核引用闭环，不运行构建或设备操作。
2. **A 类文档批次**：只改新说明和明确非历史、非接口的文档措辞。历史台账、上游来源描述、日志协议和证据文本保留。
3. **B 类纯内部批次**：优先处理不出现在 manifest、生成路径或其它驱动头文件中的私有符号。每组包含定义、声明、调用、源码清单和静态检查器，并保持原子一致。
4. **B 类跨构建批次**：再处理文件名、生成头文件名和模块清单。需要在支持的平台上验证构建与打包，但本审计和当前离线改进不执行编译。
5. **C 类长期兼容**：维持原契约。只有确有用户需求时，设计新名称与旧名称的别名期、优先级和移除条件；不得静默改名。

每批提交只包含一类对象，并附上旧名到新名映射、全仓残留扫描结果和相关消费者清单。扫描输出用于评审定位，不应以“零命中”为目标，因为上游出处、硬件驱动字符串、历史记录及兼容接口需要继续保留。

## 审计限制

本报告是静态命名与引用审计，不判定硬件地址、IRQ、时钟、PMIC、固件布局或寄存器值在 muyu 上是否成立。此类 SM8635 硬件事实缺口统一为“待对照 muyu 实时 FDT/厂商模块核实”。

## 需独立评审的两处差异

- `tools/boot-hook.py:29` 的默认路径 `boards/erhai/board.toml` 已不存在。评审 CLI 与两个 API 的板级配置传递、相邻 GOP 文件及覆盖顺序后再决定默认路径。
- `firmware/boot-manager/tests/test_boot_manager.c:417` 的历史样例将音量上分配给 PON、音量下分配给 GPIO，与 `boards/muyu/board.toml:175–179` 相反。保留历史样例，另行评审 muyu 解码用例。实际接线待对照 muyu 实时 FDT/厂商模块核实。
