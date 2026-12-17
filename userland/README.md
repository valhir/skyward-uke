<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 用户态图形组件

- `metal/`：较早的 Metal/图形适配补丁系列。
- `native-metal-v2/`：当前 Adreno 735 原生 Metal 调优系列；补丁顺序见其 `patches/series`，版本锁定见 `pins/native-metal-v2.lock.toml`。
- `turnip/`：Mesa Turnip/Freedreno 的 Darwin 移植与设备适配补丁。

这些目录代表不同实现层和开发线，不能仅凭目录名视为可互换的后端。开发状态与验证边界见 [Native Metal v2 路线](../docs/GPU-NATIVEMETAL-V2.md)。
