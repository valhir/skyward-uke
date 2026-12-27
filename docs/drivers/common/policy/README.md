<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Sm8750Policy（小米平板 7 Pro / `muyu` 电源策略联动驱动）

`com.unixnu.driver.Sm8750Policy` 为纯机制协调器（无硬件寄存器访问），将 `PianoInput` 短按电源键（`< 600 ms`）、`NativeGopDisplay` 显示状态、`MuyuBacklight`（`ErhaiBacklight`）、`MuyuTouch`（`MuyuTouchHID`）与 `IOPMrootDomain` 衔接起来：

- 当系统开启 `piano-sleep=1` 时：短按电源键在亮屏下发起 `kIOPMSleepNow`，灭屏下触发 `requestUserActive`。
- 当 `sleep-disabled = 1`（`!sleepOn`）且开启 `piano-policy-blank=1` 时：短按电源键通过 `ErhaiBacklightBlank` 与 `MuyuTouchBlank` 切换实体背光熄屏与触控挂起，再按或触发表显唤醒时自动恢复。
- 长按电源键（`>= 600 ms`）及非主动模式（`piano-policy=1`）始终交回 macOS 原生关机/重启对话框。

## 启动参数（Boot-Args）

现已默认启用（`piano-policy=2`）：

- `piano-policy=0`：禁用（`probe()` 返回 `nullptr`）
- `piano-policy=1`：仅记录策略判断，`piano-policy-power-key` 返回 `kIOReturnUnsupported`
- `piano-policy=2`（默认）：启用决策执行
- `piano-policy-powerkey=0|1`（默认 `1`）：是否接管短按电源键
- `piano-policy-blank=0|1`（默认 `1`）：在无系统睡眠时是否允许切换背光+触控熄屏

## 主机单元测试

```bash
bash drivers/common/policy/tests/run-host-tests.sh
```
