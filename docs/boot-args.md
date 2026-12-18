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
| `piano-boot-args` | ADT 尾部由工具生成，请勿手工指定 |

[打包器](../tools/boot-build-kc.py) 规范化空格后为 CommandLine 保留最多 895 个 ASCII 字节。内核合并后最多 4095 字节，含两部分间的空格。可离线检查完整参数串。

```bash
python3 tools/check-boot-args.py --boot-args='-v native-ufs-root=1 data-persist=0'
```
