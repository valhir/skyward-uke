<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 启动参数与预算

[构建入口](../tools/build) 默认采用 `--profile bringup`。显式的 `--boot-arg KEY=VALUE` 可覆盖同名默认值。仅在提供种子和信任缓存后使用桌面启动参数。

| 参数 | 含义及限制 |
| --- | --- |
| `--profile daily` | 移除默认的 `-v`、`rootauth=0`、`acm_fastsim=1`、`panic_on_crash_disabled=1` 和 `piano-reset-after`，未在设备验证 |
| `piano-reset-after` | bringup 默认 60 秒，`--reset-after 0` 取消自动复位 |
| `data-persist=0` | 仅易失 Data，禁止在 RAM 验证中切换持久模式 |
| `muyu-audio=192` | 默认扬声器和麦克风双工，0 关闭 |
| `piano-sleep=1` | 实验性睡眠，板级默认禁用，常规验证不要开启 |
| `piano-dpu-cursor` | 默认 `0`（仅显式 `piano-dpu-cursor=1` 启用；`DpuFlip.cpp`、`boards/muyu/board.toml`、`tools/build` 与 `NativeGopDisplay.cpp` 已统一为 `0`）。硬件光标的 `PE_OVERRIDE`、`SW_PIX_EXT`、混合模式与 QoS LUT 仍待 SM8635 DPU 10.x 原厂目录核实，且当前重构未经过实机验证；关闭时返回非致命 `cursor-off`，不触发 `UBWC` 开关清零 |
| `piano-dpu-cursor-diagnostics` | 默认 `0`；`=1` 输出受限的硬件光标/回退诊断快照 |
| `piano-dpu-cursor-rewrite-ctl` | 默认 `0`；`=1` 在光标可见时重写双 LM/CTL 状态（实验开关） |
| `piano-dpu-cursor-copy-qos` | 默认 `0`；`=1` 在 DMA0/1 光标活跃期间复制主管道 QoS（实验开关） |
| `piano-dpu-cursor-full-clean` | 默认 `0`；`=1` 每次使用光标时清理整块 backing（实验开关） |
| `piano-dpu-cursor-lab` | 默认 `0`；`=1` 允许 `revert()` 完成且安全边界下的实验性 `rearm`；`machdep.piano_dpu_cursor_enabled` 仅在 `piano-dpu-flip=4` 且 `piano-dpu-cursor=1` 或 `piano-dpu-cursor-lab=1` 时注册，其余 5 个 `machdep.piano_dpu_cursor_*` sysctl 仅在 `piano-dpu-flip=4` 且 `piano-dpu-cursor-lab=1` 时注册 |
| `piano-boot-args` | ADT 尾部由工具生成，请勿手工指定 |

## muyu 持久化桌面构建的 Wi-Fi 参数

`muyu` 的持久化桌面镜像必须保留下面这组板级 Wi-Fi 参数。仅保留 `piano-wifi=8` 和
`piano-wifi-iova=1` 不足以复现已验证的启动配置，缺少校准、QMI/WMI 初始化或 native boot
参数时，`en0` 可能不出现或无法自动关联。

```text
piano-wifi=8 piano-wifi-country=CN piano-wifi-cal=1 piano-wifi-qmi-stock=1
piano-wifi-wmiinit-ext=16 piano-wifi-l6pre=9892799 piano-wifi-l6rxsel=2
piano-wifi-rxhash=2 piano-wifi-rxhash-postvdev=1 piano-wifi-l7=7999
piano-wifi-defer=3 piano-wifi-apple80211=1 piano-wifi-sheng=511
piano-wifi-native-boot=1 piano-wifi-boot-on=1 piano-wifi-phy=3
```

`piano-wifi-iova=1` 由持久化桌面启动配置一并保留。改动 boot-args 时应以现有已验证参数
为基线，只增加实验开关，不要删减这组 Wi-Fi 参数。

[打包器](../tools/boot/boot-build-kc.py) 规范化空格后为 CommandLine 保留最多 895 个 ASCII 字节。内核合并后最多 4095 字节，含两部分间的空格。可离线检查完整参数串。

```bash
python3 tools/checks/check-boot-args.py --boot-args='-v native-ufs-root=1 data-persist=0'
```
