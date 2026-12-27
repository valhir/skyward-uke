<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# `muyu` Wi-Fi 用户态服务

本目录保留当前在用的洁净室 `piano-wifi-supplicant`（WPA2 / WPA3-SAE H2E / 802.1X Enterprise）。旧离线草案 `piano-airportd-kick` 与 `piano-wifi-join` 已被 `piano-wifi-supplicant` 取代并移除。

## 目录内容

- [piano-wifi-supplicant/](../../../userland/wifi-services/piano-wifi-supplicant/)：在用 Wi-Fi 认证守护进程源码、plist 与主机单测，通过 `tools/project_overlay.py` 打包。
- [run-host-tests.sh](../../../userland/wifi-services/run-host-tests.sh)：用户态 Wi-Fi 服务主机语法与单测入口。

## 主机校验命令

```sh
sh userland/wifi-services/run-host-tests.sh
```
