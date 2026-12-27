<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Wi-Fi 开机自动关联不稳定排查与重试加固

> 状态：主机代码审查 + 离线重试加固 + ASan/UBSan 单测通过；`apfs_keybag_init err=2` 的实机因果关系**尚未证实**，待按 [known-issues.md](../known-issues.md) 的开机 `<30s` 只读命令完成真机取证。

## 1. 现象与已有事实

根据 [known-issues.md](../known-issues.md)（`muyu` 12 GB，`data-persist=2` 实机调试）：
- `macos_data` 跨重启持久化正常（`state 2 resumed`），已知 Wi-Fi 密码可跨重启保留；
- 开机后 `airportd` 未稳定自动关联，但**手动触发关联后**立即可用（日志见 `airportd runs=1, apple-set20`）；
- 启动日志可见 `apfs_keybag_init: failed to initialize volume keybag, err = 2`（`2–6` 次，进程 `ctkahp`）。

## 2. `apfs_keybag_init err = 2` 核查结论（未证实关联）

核对 [`drivers/common/platform/KeyStoreStandIn.cpp`](../../drivers/common/platform/KeyStoreStandIn.cpp#L56-L66)：
- `KeyStoreStandIn` 的白名单 `kClientPolicy` 仅授权三类客户端：
  1. `com.apple.keystore.access-keychain-keys`（`secd`、`securityd_system`、`coreauthd`）
  2. `com.apple.keystore.domain.select` + `com.apple.keystore.config.set.user_uuid`（`applekeystored`）
  3. `com.apple.BluetoothServices`（`bluetoothd`）
- `apfs_keybag_init err = 2` 中的 `2` 为 `ENOENT`（SM8635 无硬件 SEP，无 APFS volume keybag），且 `ctkahp` / `APFS` 不在 `kClientPolicy` 内。
- 由于已知网络密码跨重启可保留、手动关联可读取凭据并走 `apple-set20` 完成连接，**`apfs_keybag_init err = 2` 大概率不是 `System.keychain` 无法读取的主因**；但开机早期 `ctkd`/`ctkahp` 是否延迟了 `airportd` 的首次自动关联仍**未证实**，严禁修改或清空 `/Library/Keychains/System.keychain`。

## 3. 在 `PianoWifi` 关联/重试链路中定位的 4 个确定缺陷

对照 `UniXNU/Ath12kWifi`（`aa9a1b02`：`src/nw_sta.c`、`src/nw_mainline.c`、SAE `61c3fac`）与 `UniXNU-sheng`（`b33607a`：`package/WifiScanPolicy.h`），检查 [`PianoWifi.cpp`](../../drivers/soc/wifi/PianoWifi/PianoWifi.cpp) 与 [`WifiUserControl.h`](../../drivers/soc/wifi/PianoWifi/WifiUserControl.h) 发现：

1. **首次关联失败不会触发重扫（[`PianoWifi.cpp`](../../drivers/soc/wifi/PianoWifi/PianoWifi.cpp#L8201-L8203)）**：
   旧逻辑为 `gRejoinScanCause = notOurs && gSta.disconnect ? gSta.disconnect : failedBeforeAssoc ? gRejoinScanCause : 0;`。当开机**第一次**关联在未收到 disconnect 的情况下因扫描表过期、`kStaErrNotFound`、`kStaErrNoAnswer` 或 `kStaErrTimeout` 失败时，`gRejoinScanCause` 仍为 `0`，重试会一直命中旧缓存而不执行 `scanFirst`。
2. **原生 `SET20` 重试预算过短且未区分错误类型（[`PianoWifi.cpp`](../../drivers/soc/wifi/PianoWifi/PianoWifi.cpp#L8237-L8260)）**：
   旧逻辑硬编码 `rejoinStep < 3`（退避仅 `2s + 5s + 10s = 17s`），在 AP 信标尚未稳定或 supplicant 尚未就绪时过早进入 `waiting for another SET20` 永久空闲；同时未区分临时错误与永久错误（如 `kStaErrSecurity`、`kStaErrAuthRefused`），后者盲目重试会浪费时间并可能触发 AP 认证锁定。
3. **`rearm()` 截止时间未计入退避等待（[`WifiUserControl.h`](../../drivers/soc/wifi/PianoWifi/WifiUserControl.h#L33-L39)）**：
   旧 `rearm(now, restart)` 在进入 `rejoinWait(waitMs)` 之前就把 `deadline` 设为 `now + kAcceptTimeoutMs (22s)`。当退避为 `10s` 时，留给冷扫 + 认证 + 关联 + 四次/SAE 握手的预算被压缩至 `12s`。
4. **缺少扫描新鲜度与关联稳定期节流策略**：
   已单独移植 [`WifiScanPolicy.h`](../../drivers/soc/wifi/PianoWifi/WifiScanPolicy.h)（`60s` 缓存过期、`15s` 建链稳定期抑制离信道扫描、`20s` 信道重扫冷却），为后续与 `PianoWifi80211.h` 集成做好无冲突准备。

## 4. 本次加固内容（已宿主验证）

- 新增纯 C++ 策略头 [`drivers/soc/wifi/PianoWifi/WifiRetryPolicy.h`](../../drivers/soc/wifi/PianoWifi/WifiRetryPolicy.h)：
  - `retryClassifyError()`：区分 `Permanent`（`kStaErrNoProfile` / `kStaErrSecurity` / `kStaErrAuthRefused` / `kStaErrBuild` / `kStaErrStopped`）与 `Transient`（`kStaErrNotFound` / `kStaErrTimeout` / `kStaErrNoAnswer` / `kStaErrStartRefused` / `kStaErrAssocRefused` / `kStaErrDisconnected` / `kStaErrMemory`）；
  - `retryShouldRescanBeforeJoin()`：首次关联在未关联前因 `NotFound` / `NoAnswer` / `Timeout` 失败时强制置位重扫，且保留 `gRejoinScanCause` 仅记录真实 disconnect 原因（不污染日志语义）；
  - `retryEvaluate()`：原生 `SET20` 临时错误重试上限提升至 `kRetryNativeMaxAttempts = 5`（退避 `2s / 5s / 10s / 20s / 30s`，总计 `67s`），port authorized 后归零，永久错误和用户 stop 立即停止。
- [`WifiUserControl.h`](../../drivers/soc/wifi/PianoWifi/WifiUserControl.h)：为 `WifiJoinRequest::rearm()` 增加带默认参数的 `extraWaitMs = 0`，向后兼容既有调用方；
- [`PianoWifi.cpp`](../../drivers/soc/wifi/PianoWifi/PianoWifi.cpp)：仅在 `gRejoinScanCause` 与 rejoin 决策处接入 `WifiRetryPolicy.h`（完全避开 `psTurn` / powersave 区域）；
- 宿主单测 [`drivers/soc/wifi/PianoWifi/tests/retry_policy_host.cpp`](../../drivers/soc/wifi/PianoWifi/tests/retry_policy_host.cpp) 覆盖分类、首次重扫、上限/重置、`rearm` 截止时间扩展与默认参数兼容性。

## 5. 下一步真机核对

1. 按 [known-issues.md](../known-issues.md) 开机 `<30s` 执行只读取证，确认 `ctkahp` / `ctkd` 与 `airportd` 的时序以及 `apfs_keybag_init err=2` 是否影响首次 `SET20` 下发；
2. 观察新日志行：`PianoWifiRejoinScanV1`（区分 `prior join failed before association` 与真实 disconnect）和 `waiting for another SET20 (retry=... step=... rescan=...)`。
