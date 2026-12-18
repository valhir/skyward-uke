<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# SoC Wi-Fi 驱动

- [`PianoWifi/`](PianoWifi/README.md)：WCN7850（`kiwi_v2`, PCI `17cb:1107`）控制器、固件传输、QMI/WMI、关联和数据路径（`piano-wifi=8` / `piano-wifi-en0=1` 默认开启）。
- [`include/`](include/)：Wi-Fi 驱动与其他 SoC 服务共享的 SPMI、WCN 电源轨等接口。
- `board-header.py`：从 `boards/muyu/board.toml` 生成板级 Wi-Fi 常量；生成文件写入构建临时目录。
- `PianoWifi.json` 与 `PianoWifiEthernet.json`：两个驱动描述。它们有意放在 `soc/wifi/` 包根目录，因为 `tools/build-support/drivers.py` 直接按这些路径加载；实现源码则位于 `PianoWifi/`。

Wi-Fi 主机测试源码位于 `PianoWifi/tests/`（14 项 `*_host.cpp` 测试），可由仓库统一测试入口 `tools/test-host.sh --all`（或 `tools/test-host.sh --run PianoWifi`）直接发现并编译执行。硬件 bring-up 状态和运行条件见组件 README 与 [Wi-Fi 操作与交接](../../../docs/wifi/README.md)。
