<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 120 fps 拖窗基准工具（`tools/bench/`）

- `auto-window-drag.m`：窗口拖动基准源码，参数固定为 `960x680`、半径 `130.1`、圆心 `(320.0, 222.5)`、时长 `13s`、频率 `120 Hz`。
- `build.sh`：以 `arm64e` + `-fobjc-arc -O2` 编译并 `codesign --force --sign - --pagesize 4096` 签名到 `tools/bench/out/auto-window-drag`。
- `run-auto-drag.sh`：设备端单轮脚本，采集 `drag.log`、`thermal-series.txt`、`cap.{disp,gpu}.bin`、`cap.json`。
- `serialization.py`：离线解析 `ETR1` `cap.{disp,gpu}.bin`，计算 `SwapSub[N+1] - GpuRetire[N]` 的 `p50`/`p95` 与完全串行帧占比。
- `run.sh`：一键完成上传工具、等待 `load1 < 2`（超限按 `max_wait_s` 继续并打印实测 `load1`）、跑 3 轮、拉回并打印汇总表。使用 `MUYU_PASS` 环境变量传递密码（**严禁将密码提交入库**）。

## `muyu-trace` 来源与校验

- 源码：[`userland/frametrace-analyze/`](../../../userland/frametrace-analyze/)（构建目标 `muyu-trace-arm64e`）。
- 实测使用二进制 SHA-256：`18dbc286b1bcb12eb694efc4e3ba2e230a9d866b60bb76059128330cb4fb9d32`。

## `1319bd02` 与 `exact0` 原二进制（`4769181d`）差异说明

- `exact0` 原二进制 `/tmp/auto-window-drag`（SHA `4769181d36541f038f3eb79f62ac72c5bc6f53485d654e450c3c697449860eed`）位于主机 `/tmp/`，在服务重启后被系统清空且未保存源码；本目录 `auto-window-drag.m`（编出 SHA `1319bd02773415157f9532915ab0c1eedd532c7fe177c8f246ff5795197b2785`）按日志记录的精确参数重建。
- **参数等价依据**：`winF-exact0` 的 `drag.log` 记录 `AUTO_DRAG_START dur=13.00 radius=130.1 size=960x680 center=320.0,222.5`、`120 Hz` 定时器；重建版使用完全相同的窗口尺寸、圆轨半径、圆心、时长、定时器频率与输出格式（唯一已知差异是原版含可选 `iters=0` 字段与可能的角速度/背景色细节，因此对比历史 `exact0` 时应注明二进制 SHA 不同）。
