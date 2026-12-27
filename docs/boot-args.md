<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 启动参数与预算

[构建入口](../tools/build) 默认使用 `--page-profile mixed16k`（16 KiB CPU 页表 + 4 KiB 外设 SMMU/DMA）与 `--profile bringup`。显式的 `--boot-arg KEY=VALUE` 可覆盖同名默认值。

## 常用参数

| 参数 | 默认值 / 含义 |
| --- | --- |
| `--page-profile` | 默认 `mixed16k`（未带种子时 `vm_compression_limit=163840`，即 16K 页下 2.5 GiB；带种子时改用 `vm_compressor=4`）；可选 `--page-profile 4k`（`655360`）作为回退 |
| `--profile daily` | 移除 `-v`、`rootauth=0`、`acm_fastsim=1`、`panic_on_crash_disabled=1` 和 `piano-reset-after` |
| `piano-reset-after` | bringup 默认 60 秒，`--reset-after 0` 取消自动复位 |
| `data-persist=0` | 仅易失 Data（纯 RAM 验证模式） |
| `piano-wifi-awdl` | 默认 `1`（启用原生 BSD `awdl0` / `PianoAirLink` 与 AirDrop）；传 `0` 关闭 |
| `piano-wifi-boot-on` | 原生启动默认 `0`，允许在系统 UI 中自由开关 Wi-Fi；传 `1` 强制开机上电 |
| `sm8750-bt-coex-clamp` | 默认 `1`（启用蓝牙/Wi-Fi 共存限流） |
| `sm8750-bt-le-dedup` | 默认 `1`（启用 BLE 扫描去重） |
| `muyu-audio=192` | 默认扬声器+麦克风全双工标志（`0` 关闭）；注：内置双麦因 `Wcd9395.cpp` 解耦暂返回不可用 |
| `muyu-thermal-shutdown` | 默认 `1`（≥107 °C 持续 1 s 应急关机保护）；传 `0` 仅用于调试 |
| `piano-sleep-max` | `daily-quiet.plist` 设为 `86400`（24 小时）；切勿设为 `0` |
| `piano-dpu-cursor` | 默认 `1`（硬件光标）；传 `0` 应急退回软件光标 |
| `piano-boot-args` | ADT 尾部由工具生成，请勿手工指定 |

## 持久化桌面构建的 Wi-Fi 参数组

`muyu` 桌面镜像应保留以下基线参数（改动 boot-args 时请勿删减）：

```text
piano-wifi=8 piano-wifi-country=CN piano-wifi-cal=1 piano-wifi-qmi-stock=1
piano-wifi-wmiinit-ext=16 piano-wifi-l6pre=9892799 piano-wifi-l6rxsel=2
piano-wifi-rxhash=2 piano-wifi-rxhash-postvdev=1 piano-wifi-l7=7999
piano-wifi-defer=3 piano-wifi-apple80211=1 piano-wifi-sheng=511
piano-wifi-native-boot=1 piano-wifi-phy=3 piano-wifi-iova=1
```

## 长度上限与校验

[打包器](../tools/boot/boot-build-kc.py) 规范化空格后为 `CommandLine` 保留最多 **895 ASCII 字节**，内核合并后最多 **4095 字节**。

```bash
python3 -B tools/checks/check-boot-args.py --boot-args='-v native-ufs-root=1 data-persist=0'
python3 -B tools/checks/check-bootargs-len.py
```
