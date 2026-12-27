<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# SoC 显示驱动

`display/` 同时保存显示服务接口和实际驱动实现。客户端头文件与实现分开，是服务边界；构建描述文件也可能由构建脚本按固定路径读取。

- [`PianoDpu/`](../../../../drivers/soc/display/PianoDpu/)：DPU 驱动本体、翻转路径、模式/刷新/面板辅助代码；板级构建描述位于 `dpu/PianoDpu.json`，由 `tools/build-support/drivers.py` 明确引用。主机测试源码位于 `PianoDpu/tests/`。
- [`NativeGopDisplay/`](../../../../drivers/soc/display/NativeGopDisplay/)：原生 GOP 显示服务与可复用合成、缩放、刷新和诊断逻辑；描述文件位于 `gop/NativeGopDisplay.json`，实现由构建支持脚本直接指定。主机测试源码位于 `NativeGopDisplay/tests/`。
- [`PianoBacklight/`](../../../../drivers/soc/display/PianoBacklight/) 与 [`PianoTouch/`](../../../../drivers/soc/display/PianoTouch/)：由板级背光、触控驱动调用的显示服务客户端接口。
- `common/`、`SwapChainTimeline.h`：共享 IRQ 与交换链时序定义（跨驱动 `PianoGpuQualificationDisplay.h` 与 `MuyuGpuUbwc.h` 已统一收归 [`drivers/common/include/`](../../../../drivers/common/include/)）。

测试目录目前没有独立运行脚本。描述文件留在 `dpu/` 和 `gop/` 是现有构建入口的路径约定，移动前需同步构建代码及外部调用者。
