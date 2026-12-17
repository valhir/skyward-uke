<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 工具索引

## 常用构建与镜像入口

- `build`：项目构建入口。
- `build-native-metal-v2.py`：构建 Native Metal v2 用户态组件。
- `build-muyu-volumes.sh`：板级系统卷构建。
- `boot-build-kc.py`、`boot-stage-darwin.py`：内核集合构建与启动阶段辅助。
- `fetch-inputs.py`：按锁文件准备外部构建输入。

## 主机测试发现

从仓库根目录运行 `tools/test-host.sh` 可列出已提供统一运行脚本的测试入口。脚本只发现路径，不执行测试，也不报告测试结果。当前入口：

- `drivers/board/muyu/audio/tests/run-host-tests.sh`：音频序列、板级生成器与主机测试；ACF 校验依赖外部固件文件时才执行。
- `drivers/board/muyu/backlight/tests/run-host-tests.sh`：背光逻辑主机测试。
- `drivers/board/muyu/input/tests/run-host-tests.sh`：按键逻辑与板级配置生成器测试。
- `drivers/board/muyu/touch/tests/run-host-tests.sh`：触控主机测试；固件二进制为可选输入。
- `drivers/common/block-io/tests/run-host-tests.sh`：块 I/O 屏障、排队与完成回调并发测试（ASan/UBSan，默认重复 3 轮）。
- `drivers/common/policy/tests/run-host-tests.sh`：电源策略主机测试。
- `drivers/soc/bluetooth/tests/run_host_tests.py`：蓝牙各主机测试。
- `drivers/soc/gpu/include/tests/run.sh`：GPU 公共逻辑主机测试。
- `drivers/soc/power/tests/run-host-tests.sh`：电源、电池与充电策略测试。
- `drivers/soc/usb/host/tests/run-host-tests.sh`：USB Host、UCSI、ADSP GLINK 等测试。

测试入口按实际覆盖关系分组。下列“有源码但无独立运行器”仅表示 `tests/` 中存在测试源码，不代表源码可以单独编译，也不代表测试已通过。

- 有独立运行器：`drivers/board/muyu/{audio,backlight,input,touch}/tests/`、`drivers/common/{block-io,policy}/tests/`、`drivers/soc/{bluetooth,power}/tests/`、`drivers/soc/gpu/include/tests/`、`drivers/soc/usb/host/tests/`。
- 由父级运行器覆盖：`drivers/soc/usb/host/PianoUsbHost/tests/`、`PianoXhciHost/tests/`、`adsp/tests/` 均由 USB Host 总运行器编译并运行；其中 USB Host 根级 `tests/` 也由同一脚本覆盖。
- 有测试源码但无独立运行器：`drivers/common/log/tests/`、`platform/tests/`、`ramblock/tests/`、`smmu/tests/`，以及 `drivers/soc/display/NativeGopDisplay/tests/`、`display/PianoDpu/tests/`、`ufs/tests/`、`wifi/PianoWifi/tests/`、`gpu/macos/tests/`、`firmware/boot-manager/tests/`、`userland/metal/tests/`。GPU 条目仅记录现状，不在本次结构整理范围内。Wi-Fi 的运行命令和历史结果见 [Wi-Fi 流程历史](../docs/WIFI-MUYU-FLOW-HISTORY.md)。
- `boot/darwin/tests/identity.c` 由启动/身份构建流程检查，未发现独立主机运行器。

目录存在测试源不表示它们都可独立运行或已经通过。测试覆盖、外部输入和运行条件以各组件文档与脚本为准。`tools/test-host.sh` 只发现运行器，不执行测试。
## Wi-Fi 离线分析工具

Wi-Fi 专项脚本已按用途整理到 [`tools/wifi/`](wifi/README.md)；旧路径保留符号链接兼容入口。交接状态与研究记录见 [Wi-Fi 文档索引](../docs/README.md#wifi)。
