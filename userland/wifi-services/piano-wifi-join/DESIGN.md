<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# `piano-wifi-join` 最小设计说明与安全约束

> **状态**：离线设计草案。当前目录仅包含纯 C 状态机头文件 [BootJoin.h](BootJoin.h)、主机单测 [test_boot_join_host.c](test_boot_join_host.c) 与 launchd plist 模板 [org.muyu.piano-wifi-join.plist](org.muyu.piano-wifi-join.plist)；**尚未编写 Objective-C/CoreWLAN 可执行体，未接入 `image/` 或 `trustcache`，未在实机验证。**

## 1. 目标与边界

`piano-wifi-join` 计划在 [piano-airportd-kick](../piano-airportd-kick/piano-airportd-kick.sh) 确认 `airportd` 已领养 `PianoWifi80211` 后，由 `launchctl kickstart system/org.muyu.piano-wifi-join`（不带 `-k`）按需拉起：

1. 校验原生开机模式与本次启动的 kick 回执（`/var/run/piano-airportd-kick` 与 `kern.bootsessionuuid` 精确匹配）；
2. 从 root 专属配置读取待加入网络并复用 `drivers/soc/wifi/PianoWifi/WifiProfile.h` 中的 `piano_wifi_profile_parse()` / `piano_wifi_profile_wipe()`；
3. 若原生已知网络与系统钥匙串尚未就绪，仅执行“缺失才创建”的受控补齐，绝不覆盖或清空已有凭据；
4. 若宽限期后内核仍未见任何原生或待处理关联，才通过 [BootJoin.h](BootJoin.h) 发起**至多一次** CoreWLAN 回退关联，并等待新 `SET20` 代际回执确认。

## 2. 对齐的 `PianoWifi` 接口

以下名称均与本地只读源码核对一致：

- **IORegistry 类名**：`PianoWifi80211`（继承自 `IO80211Controller` → `PianoWifiEthernet`）
- **IORegistry 属性**：
  - `piano-wifi-apple80211-answering`（`OSString`，值为 BSD 接口名 `en*`）
  - `piano-wifi-airportd-adopted`（32 位 `OSNumber`，值为已通过 `GET19` 领养接口的 `airportd` PID）
- **Sysctl 接口**：
  - `machdep.piano_wifi_apple80211`（`INT` 只读，反映 `piano-wifi-apple80211`）
  - `machdep.piano_wifi_native_boot`（`INT` 只读，反映 `piano-wifi-native-boot`）
  - `machdep.piano_wifi_join`（`STRING` 读写，写需 root；读返回 `"not set"` 或 `"set (generation %u): ..., source apple-set20|file|sysctl"`）
  - `machdep.piano_wifi_join_current`（`QUAD` 只读，默认由 `piano-wifi-join-current=1` 开启，返回当前待处理或已授权的 Apple `SET20` 代际，或 `0`）
- **Profile 路径**：`PIANO_WIFI_PROFILE_PATH` = `/private/var/db/piano-wifi/profile`（仓库外由设备所有者维护）

## 3. 安全与隐私约束（强制）

1. **Root-only**：入口校验 `geteuid() == 0`；plist 显式声明 `UserName=root`、`Umask=63`（`077`）。
2. **Profile 文件与目录校验**：
   - 父目录 `lstat()` 必须为 `S_ISDIR`、`st_uid == 0`、`(st_mode & 077) == 0`（`0700`）；
   - 文件必须用 `open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC)` 打开，并对打开的 fd 执行 `fstat()` 校验 `S_ISREG`、`st_uid == 0`、`(st_mode & 077) == 0`（`0600`）、`st_size <= 4096`；
   - 尾部必须以 `\n` 结尾（由 `piano_wifi_profile_parse()` 强制，拒绝正在写入的截断文件）；
   - 解析后立即用 `volatile` 清零原始缓冲区并在退出前调用 `piano_wifi_profile_wipe()`。
3. **零敏感日志**：禁止输出明文 SSID、PSK/口令、BSSID、MAC、IP、序列号或原始 `NSError` 描述字符串（仅记录阶段名、`errno`、`error.code`、长度与代际数字）。
4. **单次事务无重试**：`BootJoin.h` 规定 `associate()` 至多调用一次；即使 API 返回成功，也必须在 30 次轮询内看到非零且不同于 `before` 的 `SET20` 代际（未见新 `SET20` 返回 `3`）。`0` 始终视为非法/无回执（包含 `uint32_t` 回绕经过 `0` 的情况）。
5. **严禁触碰已有 `System.keychain`**：
   - **绝不清空、删除、重建或覆盖 `/Library/Keychains/System.keychain` 或已有 AirPort 凭据项**；
   - 创建凭据前须禁用交互（`SecKeychainSetUserInteractionAllowed(false)`），仅在 `errSecItemNotFound` 时执行创建；
   - 若遭遇 `errSecAuthFailed` / `errSecInteractionNotAllowed`，仅允许传 `NULL` 密码指针做元数据存在性检查，存在则返回 `SavedPreserved` 并跳过回退关联；
   - 仅通过 `posix_spawn` 子进程 + `stdin` 传递已打开校验的 fd 做 provisioning，避免 stdio 额外缓冲明文口令。
6. **回执检测优先读取 `machdep.piano_wifi_join_current`**：仅当返回 `ENOENT` 时兼容回退到 `machdep.piano_wifi_join` + `interface.ssidData.length`；其他读取错误一律保守跳过回退关联，避免打断原生连接。

## 4. 保留原生 `System.keychain` 路径待查项

- 据 [known-issues.md](../../../docs/known-issues.md)（2026-12-19 `muyu` `data-persist=2` 实机调试记录）：`macos_data` 已能跨重启持久化（`state 2 resumed`），已知网络密码可跨重启保留，但开机自动关联仍不稳定，同时启动日志可见 `apfs_keybag_init: failed to initialize volume keybag, err = 2`。
- **尚未证实** `apfs_keybag_init err = 2` 与自动关联不稳定存在因果关系。后续实现与启用 `piano-wifi-join` 前必须实机排查：
  1. `apfs_keybag_init err = 2` 的来源及是否影响 `System.keychain` 解锁或 `CWKeychainFindWiFiPassword`；
  2. `airportd` 自然领养（`piano-wifi-airportd-adopted`）与 `CoreWLAN` / `locationd` 启动时序（是否存在 `locationd` `EXC_ARM_PAC_FAIL` 重启循环）；
  3. 仅在 `machdep.piano_wifi_join_current`、`machdep.piano_wifi_join`、`piano-wifi-supplicant` 握手链路均通过纯 RAM 基线验证后，再评估是否补齐 Objective-C `piano-wifi-join` 可执行体。

## 5. 与 `piano-wifi-supplicant` 的关系

`piano-wifi-join` 不负责 WPA2/WPA3 四次握手或 SAE 协商；实际握手仍由 `piano-wifi-supplicant`（见 [docs/wifi/README.md](../../../docs/wifi/README.md)）承担。接入任何镜像前必须确保 `muyu-offline-services.sh` 能正确拉起 `piano-wifi-supplicant` 并刷新 `trustcache`（`arm64` adhoc 签名、`16 KiB` 页对齐）。
