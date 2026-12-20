<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# `muyu` Wi-Fi 开机自动关联用户态方案（离线草案）

> **重要状态说明**：本目录包含离线方案、launchd plist 模板、纯 C 状态机头文件、主机可编译 Profile/CLI 契约模块与 ASan/UBSan 主机单测。**默认不接线到 `image/` 与 `trustcache`，`PIANO_WIFI_JOIN_COREWLAN` 实机连接后端未实现且默认关闭，且所有内容均未在实机验证，绝不可视作已实机通过。**

## 目录内容

- [piano-airportd-kick/piano-airportd-kick.sh](piano-airportd-kick/piano-airportd-kick.sh)：等待 `PianoWifi80211` 应答与 `airportd` 自然领养，仅在超时时执行 `launchctl kickstart`（必要时 `-k`），按 `kern.bootsessionuuid` 单次幂等记录回执，最后以无 `-k` 方式拉起 `org.muyu.piano-wifi-join`。
- [piano-airportd-kick/org.muyu.piano-airportd-kick.plist](piano-airportd-kick/org.muyu.piano-airportd-kick.plist)：`root` / `umask 077` launchd 模板。
- [piano-wifi-join/BootJoin.h](piano-wifi-join/BootJoin.h)：纯 C 开机单次关联状态机（复用 `UniXNU/onepluspad-2pro-macos` `BootJoin.h` 语义）与严格 `machdep.piano_wifi_join` `SET20` 回执解析辅助函数（拒绝前导零与畸形后缀）。
- [piano-wifi-join/profile_io.h](piano-wifi-join/profile_io.h) / [piano-wifi-join/profile_io.c](piano-wifi-join/profile_io.c)：主机可编译 Profile 与 boot marker 校验模块（父目录 `O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC` + `0700`、文件 `openat(..., O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK)` + `fstat` 严格校验属主/`0600`/`st_nlink == 1`/`1..4096` 字节、拒绝 NUL/控制字符/孤立 CR、调用 `WifiProfile.h` 解析后立即擦除明文缓冲区、仅输出长度与布尔标记摘要）。
- [piano-wifi-join/join_cli.h](piano-wifi-join/join_cli.h) / [piano-wifi-join/join_cli.c](piano-wifi-join/join_cli.c)：支持注入 `piano_boot_join_transport` 回调的主机契约入口（独立 CLI 拒绝未知参数如 `--psk` 并强制 root；不触碰 `System.keychain`；CoreWLAN 接口仅以 `#if defined(PIANO_WIFI_JOIN_COREWLAN)` 存根隔离，默认不构建不接线）。
- [piano-wifi-join/DESIGN.md](piano-wifi-join/DESIGN.md)：`piano-wifi-join` 最小设计说明、安全/隐私约束与待查项。
- [piano-wifi-join/org.muyu.piano-wifi-join.plist](piano-wifi-join/org.muyu.piano-wifi-join.plist)：`root` / `umask 077` launchd 模板（无 `RunAtLoad`，由 kick 脚本触发）。
- [piano-wifi-join/test_boot_join_host.c](piano-wifi-join/test_boot_join_host.c)：ASan/UBSan 纯 C 主机状态机与回执解析边界测试。
- [piano-wifi-join/test_profile_io_and_cli_host.c](piano-wifi-join/test_profile_io_and_cli_host.c)：`profile_io` 安全拒绝矩阵（symlink/硬链/FIFO/越权/超大/控制字符/零明文泄漏）、boot marker 与 `join_cli` 注入式契约测试。
- [run-host-tests.sh](run-host-tests.sh)：统一主机 lint/编译/契约测试入口（产物写入临时目录并在退出时自动清理，不污染仓库）。

## 与本地 `PianoWifi` 接口核对

| 接口 | 本地权威源码 | 核对结果 |
| --- | --- | --- |
| IORegistry 类名 | [PianoWifi80211.h](../../drivers/soc/wifi/PianoWifi/PianoWifi80211.h) | `PianoWifi80211`（继承 `IO80211Controller` → `PianoWifiEthernet`） |
| 应答属性 | [PianoWifi80211.h](../../drivers/soc/wifi/PianoWifi/PianoWifi80211.h) | `piano-wifi-apple80211-answering`（`OSString`，BSD 接口名） |
| 领养属性 | [PianoWifi80211.h](../../drivers/soc/wifi/PianoWifi/PianoWifi80211.h) | `piano-wifi-airportd-adopted`（32 位 `OSNumber`，`airportd` PID） |
| `machdep.piano_wifi_apple80211` | [PianoWifi.cpp](../../drivers/soc/wifi/PianoWifi/PianoWifi.cpp) | `CTLTYPE_INT \| CTLFLAG_RD`，格式 `"I"`，反映 `piano-wifi-apple80211`（默认 `0`） |
| `machdep.piano_wifi_native_boot` | [PianoWifi.cpp](../../drivers/soc/wifi/PianoWifi/PianoWifi.cpp) | `CTLTYPE_INT \| CTLFLAG_RD`，格式 `"I"`，反映 `piano-wifi-native-boot`（默认 `0`） |
| `machdep.piano_wifi_join` | [PianoWifi.cpp](../../drivers/soc/wifi/PianoWifi/PianoWifi.cpp) | `CTLTYPE_STRING \| CTLFLAG_RW`（写需 root），读返回 `"not set"` 或 `"set (generation %u): ..., source apple-set20\|file\|sysctl"` |
| `machdep.piano_wifi_join_current` | [PianoWifi.cpp](../../drivers/soc/wifi/PianoWifi/PianoWifi.cpp) | `CTLTYPE_QUAD \| CTLFLAG_RD`，格式 `"Q"`，默认由 `piano-wifi-join-current=1` 开启，返回当前待处理/已授权 Apple `SET20` 代际或 `0` |
| Profile 路径 | [WifiProfile.h](../../drivers/soc/wifi/PianoWifi/WifiProfile.h) | `/private/var/db/piano-wifi/profile`（仓库外放置，目录 `0700`、文件 `0600`） |

> 说明：`kern.bootargs` 在参数超长时会被截断至 1024 字节，ADT 尾部参数需通过 `kern.piano_bootargs` 读取（见 [0076-k27-export-merged-piano-boot-args.patch](../../kernel/patches/xnu-12377.121.6/sm8750/k27/0076-k27-export-merged-piano-boot-args.patch)）。因此 `piano-airportd-kick.sh` 优先读取 `kern.piano_bootargs` 并以 `kern.bootargs` 回退。

## 主机校验命令

统一入口（自动在临时目录编译运行并清理产物）：

```sh
sh userland/wifi-services/run-host-tests.sh
```

该脚本依次执行 `sh -n`、`plutil -lint`、`BootJoin.h` 状态机与 `SET20` 解析单测、`profile_io` + `join_cli` ASan/UBSan 契约测试，以及关闭 `PIANO_WIFI_JOIN_COREWLAN` 的独立主机 CLI 冒烟校验。

## 当前已具备与待实机验证/待接线项

- **已具备（主机离线）**：`BootJoin.h` 单次事务与严格 `SET20` 解析、`profile_io.{h,c}` 文件/权限/控制字符/零泄漏校验、`join_cli.{h,c}` 可注入 transport 契约入口、ASan/UBSan 主机测试与 `sh -n`/`plutil -lint`。
- **尚未实现/待实机验证**：`#if defined(PIANO_WIFI_JOIN_COREWLAN)` 下的 Objective-C/CoreWLAN 实机连接后端尚未编写且默认关闭；未接入 `image/`、`muyu-offline-services.sh` 或 `trustcache`；`apfs_keybag_init err=2`、`airportd` 自然领养与纯 RAM `piano-wifi-supplicant` 握手链路均须先在实机完成排查与基线验收。

## 只读驱动审计与未采纳项记录

### 1. `PianoWifi.cpp` `psTurn()` 只读建议（未修改原文件）

在 [PianoWifi.cpp](../../drivers/soc/wifi/PianoWifi/PianoWifi.cpp#L6612-L6644) 中：

- 若 `gPs.applied == 0`，当 `gPsWanted` 先变为 `1` 时，`psTurn()` 先发送 `kWmiStaPsParamInactivityTime` 并置 `gPs.step = 1`；
- 若在下一步发送 `kWmiStaPsOn` 之前 `gPsWanted` 又回到 `0`（`!want`），第 6620 行 `if (want == gPs.applied && gPs.step == 0) return;` 不会命中，代码会落入 `else` 分支额外发送一条冗余的 `kWmiStaPsOff` 并递增 `gPs.changes`（传输繁忙时还会保留 `gPs.step = 1` 持续重试）。
- 建议后续在独立驱动修复中，于第 6619 行读取 `want` 后紧接加入：

```cpp
if (!want) gPs.step = 0;
```

（若 `gPs.applied == 1` 且 `!want`，`want != gPs.applied` 仍会正常发送 `kWmiStaPsOff` 并将 `gPs.step` 归零。）

### 2. 为何暂不将 STA PS 默认值改为 `1`

`PianoWifi.cpp:371` 当前保持 `piano-wifi-ps` 默认值为 `0`。`muyu`（WCN7850）尚未完成 STA 省电模式下的吞吐延迟、beacon-miss、断开/重连与休眠竞争实机验证，且存在上述 `psTurn()` `!want` 遗留 `gPs.step` 边界问题；因此本方案严禁修改 STA PS 默认值。

### 3. 为何不引入 `erhai-persist.sh`

`erhai` 无持久 NVRAM 控制器，故用 `erhai-persist.sh` 将 `nvram -p`（含 `preferred-networks` 等敏感项）与时钟下限落盘并在开机逐项回放，同时基于 Wi-Fi 地址改写主机名。而 `muyu` 已有：

- `piano-rtc=1` 与 `piano-rtc-offset=<UTC - rtc0>`（实机已确认开机时间准确，见 [known-issues.md](../../docs/known-issues.md)）；
- `macos_nvram` 分区与纯 RAM 收口约束（`piano-nvram-log=0`）；
- 已可跨重启保留的 `macos_data`（`state 2 resumed`）与已知网络密码。

盲目搬用会引入多余的敏感 NVRAM 落盘、策略冲突与主机名副作用，故严禁引入。

### 4. `System.keychain` 红线

严禁清空、删除或覆盖 `/Library/Keychains/System.keychain`。`muyu` 实机 `data-persist=2` 日志中出现的 `apfs_keybag_init: failed to initialize volume keybag, err = 2` 与开机自动关联不稳定的因果关系**尚未证实**，须保留现场进一步排查。
