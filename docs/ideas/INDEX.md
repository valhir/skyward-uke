<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 奇招技术验证总索引（Ideas Index）

本表汇总奇招 #1–#10 以及 UX7 的技术验证结论与文档入口。

| 编号 | 主题 | 结论 | 文档 | 备注 |
| --- | --- | --- | --- | --- |
| #1 | 按帧截止时间调频（Frame-deadline DVFS） | **GO** | [01-deadline-dvfs.md](01-deadline-dvfs.md) | 已有 erhai 3 个 `work_interval` 补丁及 `VERSION_5`；已合入默认关闭 sysctl `machdep.muyu_cpu_deadline_dvfs` 钩子与单测（参考机制：EDF，未复制代码） |
| #2 | 以 Android 为标准答案做寄存器差分 | **GO** | [02-reg-diff.md](02-reg-diff.md) | 已合入只读 `tools/regdiff/`（74 项寄存器清单，排除 `0x17d90000`）及 Android/W7 适配器与差分生成器 |
| #3 | 整夜自动调参（Auto-tuner） | **GO** | [03-autotune.md](03-autotune.md) | 已合入 `tools/autotune/`（`optuna` 自动探测 + 零依赖 TPE 后备，fps>=118，soc<77 °C，>=78 °C 硬暂停） |
| #4 | Perfetto 统一时间线与长帧分类器 | **GO** | [04-perfetto-timeline.md](04-perfetto-timeline.md) | 已合入 `tools/trace/to_perfetto.py`（已在真实 `winV-drag-t30-r1` 冒烟通过：1108 帧、8 长帧） |
| #5 | 电脑端离线编译全部着色器 | **GO** | [05-offline-shader-compiler.md](05-offline-shader-compiler.md) | 已合入 `tools/shader-cache/nmpack_inspect.py`；验证 `mesa-host` 已具 11/11 静态库与真实 `air-cache.nmpack`（368 项） |
| #6 | Metal 录制与回放 | **GO** | [06-metal-record-replay.md](06-metal-record-replay.md) | 已合入 `tools/metal-replay/nmcap.py`（`NMCAP001` 容器/校验与 RGBA8/BGRA8 像素差分） |
| #7 | 硬件图层合成 | **已并入 V3** | [07-hw-layer-composition.md](07-hw-layer-composition.md) | 随 V3 分阶段推进（全屏直扫、YUV ViG+QSEED4、多层合成）；已核实 cursor rearm 与 fatal 判定两处前提均已在当前代码修复 |
| #8 | 144 Hz 加自适应刷新（VRR） | **GO（分阶段）** | [08-144hz-vrr.md](08-144hz-vrr.md) | 仅调研设计；真机 Android 已确认面板支持 144/120/90/60/50/48/30 Hz |
| #9 | 小米开源内核硬件信息提取管线 | **GO** | [09-micode-extraction-pipeline.md](09-micode-extraction-pipeline.md) | 洁净室设计：仅提取寄存器/DTS 元数据（禁止复制 GPL 代码）→ W7 验证 → 独立骨架 |
| #10 | 运行时加载驱动 | **GO（AuxKC/KDK-free）；NO-GO（`kextload`/DriverKit）** | [10-runtime-driver-loading.md](10-runtime-driver-loading.md) | 仅可行性论证；优先在 W6-3 验证 `AuxKC` 路线 |
| UX7 | 改做 UniXNU 设备仓（`sm8635-common`） | **NO-GO** | [UX7-unixnu-device-repo.md](UX7-unixnu-device-repo.md) | 暂缓重构：受限于闭源组件目录、非离线非容器构建驱动与 164 项补丁/SM8635 差异（迁移需 6–10 人周） |
