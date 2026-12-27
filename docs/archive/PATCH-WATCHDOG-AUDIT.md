# 补丁与 boot guard 审计

审计日期 2026-12-18。仅主机静态审阅，未执行设备启动。`kernel/patches/xnu-12377.121.6/series` 当前 158 项，其中通用、平台和本地修复分类由 `CLASSIFICATION.toml` 与 `tools/checks/check-patch-series.py` 维护。标记为 SM8750、erhai、oneplus 的寄存器、GPIO、PDC/RPMh、OPP 和校准内容不得直接迁移到 SM8635，缺少实时 FDT 或厂商模块证据的项目保留“待对照 muyu 实时 FDT/厂商模块核实”。

跨代命名包括 `ErhaiBacklight`、`ErhaiBtHciShim`、`Sm8750Bluetooth`、`Sm8750SmmuLock` 和 `Sm8750Scm`。迁移前需保持 IOKit 类名与 bundle ID 兼容别名，先新增 `Muyu*` 显式入口，再删除旧名。Adreno740 目录表示驱动实现族，不能据此推断 SM8635 寄存器事实。

## Watchdog 分阶段交接

1. `boot/darwin/DarwinBundle.c:374,484` 在读取期间按间隔尝试 ping。`DarwinLoader.c:340–341` 在交接前执行最后一次 ping 并记录结果。
2. XNU 补丁 `sm8750/k27/0063-*.patch:119–123,562–564` 在 `machine_routines.c` 统一管理 Gunyah watchdog。定时复位（0056）、启动保护（0063）和睡眠（0062）分别持有 RESET_AFTER、GUARD、SLEEP。释放一项时仍须检查其他持有者。
3. `tools/build:486–510` 生成参数。bringup 默认 60 秒，0 省略自动复位参数。daily 先移除该参数，再合并显式覆盖。`tools/boot/boot-build-kc.py:148–151` 另有 300 秒和 60 秒的默认路径。核查应以最终合并值为准。

**写入边界**　在 SMC 路径上，`local/muyu-sm8635-pm-audit-fixes.patch:523–538` 先处理显式 `piano-reset-to`，可写入 PMIC SDAM 重启原因，随后才判断 `piano-reset-after` 缺失或为零。关闭自动复位不能证明没有写入。纯 RAM 审阅须独立核查重启目的地和 guard 的写入路径。

## G1–G6 验收计划

| 项目 | 验收条件 |
| --- | --- |
| G1 正常启动 | 核对无参数、仅 timer、仅 guard、两者并存、非 SMC 五种情况的最终参数、`machdep.piano_boot_guard`、持有者和健康里程碑。两者并存且 timer 非零时 guard 应进入 deferred，非 SMC 时不启用 guard。 |
| G2 超时复位 | 分别记录软件定时复位、guard 失败与 watchdog 不可用时的预期和实际结果。预期复位专项单独归档，不得混入 `reboot_count=0` 的正常纯 RAM 验收。 |
| G3 panic 日志 | 明确缓冲容量、截断位置和标志，核对原始输出摘要与脱敏引用。原始日志留在私有目录。 |
| G4 ramoops | 按 `tools/build:534` 的 `ramoops_base + console_offset` 和实际容量核查 `prev_log`。超长、越界或溢出必须拒绝。第 689 行预览常量不能证明实际映射。 |
| G5 纯 RAM | 核对 `data_persist=0`、`piano_nvram_log=0`、`esp_mounted=false`，另查 SDAM 重启原因写入。 |
| G6 单次启动 | 一次启动完成目标即结束记录。超时、异常或出现意外写入时人工终止并单列故障。人工复位另记，正常样本要求 `reboot_count=0`。 |

以上为检查计划，主机合成报告标为 `host-only`。设备记录按[纯 RAM 报告规范](RAM-REPORTS.md)审阅。SM8635 的 watchdog、PSCI、ramoops、PMIC SDAM 行为均待对照 muyu 实时 FDT/厂商模块核实。
