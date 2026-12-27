<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 工具索引

## 常用构建与镜像入口

在仓库根目录运行 `python3 tools/repro.py --plan` 可预览四步流程并输出 JSON。运行 `python3 tools/repro.py verify` 可执行离线检查。参数来源与限制见[离线复现计划](../BUILDING.md#离线复现计划)。

- `build`：项目构建入口。设置 `MUYU_COMPILE_CACHE_ROOT` 可将容器的编译缓存放到该目录下的 `compile-cache/`，默认使用 `--inputs` 目录。此选项只影响编译缓存，缺失的构建输入仍需提前备齐。
- `k27/`、`k273/`：驱动胶水、默认 kext 描述符、显示 ABI 检查、KC 链接补丁及 ADT 生成器。各目录的 `ORIGIN.toml` 记录上游路径；`k27/patches/k273-kc/` 中的补丁在 builder 临时副本中生成 `kc-build273-piano.py`。
- `build-native-metal-v2.py`：构建 Native Metal v2 用户态组件。
- `build-muyu-volumes.sh`：板级系统卷构建。
- `boot-build-kc.py`、`boot-stage-darwin.py`：内核集合构建与启动阶段辅助。
- `fetch-inputs.py`：按锁文件准备外部构建输入。

## 主机测试与自动化检查

从仓库根目录使用 `tools/test-host.sh --list` 查看主机测试，`--all` 执行全套，`--run FILTER...` 按路径子串筛选。编译失败或运行失败会返回非零。入口包括独立 C/C++/Python 测试与目录运行器，覆盖 NativeGopDisplay、PianoDpu、NativeUfs、PianoWifi、MuyuThermal、MuyuGpu、PianoVideo 等。

`tools/privacy-scan.py` 检查 Git 索引中的路径、设备标识、MAC、序列号、诊断日志和固件/转储文件。用 `--diff BASE` 检查新增行与提交消息，用 `--staged` 检查暂存变更。历史命中由内容指纹记录在 `tools/privacy-baseline.txt`。扫描器自测使用 `--self-test`。

`tools/checks/check-porting.py` 校验 porting ledger 的 schema、必需区域、唯一 ID、状态、证据、来源、路径和下一步。GitHub Actions 在 `.github/workflows/checks.yml` 运行全量主机测试、隐私扫描和 ledger 校验。

## Wi-Fi 离线分析工具

Wi-Fi 专项脚本已按用途整理到 [`tools/wifi/`](wifi/README.md)。交接状态与研究记录见 [Wi-Fi 文档索引](../README.md#wifi)。

### Unified host-test and CI checks

Run `tools/test-host.sh --list` to discover suites, `tools/test-host.sh --all` to execute them all, or `tools/test-host.sh --run WIFI gpu/include` to filter entries by path substring. Any compile or runtime failure returns nonzero. The runner includes suite scripts and standalone C/C++/Python tests, including NativeGopDisplay, PianoDpu, NativeUfs, PianoWifi, MuyuThermal, MuyuGpu and PianoVideo. Platform-specific prerequisites are surfaced as failures.

`tools/privacy-scan.py` scans indexed repository content for private paths, device IDs, MAC addresses, serial-like values, raw diagnostic logs and firmware/dump artifacts. `--diff BASE` checks added lines and commit messages against a base revision. `tools/privacy-baseline.txt` stores content fingerprints for findings already present in the repository history. Review new fingerprints rather than adding them blindly.

`tools/checks/check-porting.py` checks the schema version, required Muyu areas, unique IDs, status vocabulary, evidence, source lists, paths and next actions. GitHub Actions runs those checks and the full host matrix in `.github/workflows/checks.yml`.
