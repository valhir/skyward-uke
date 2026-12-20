<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 贡献指南

每个变更说明目标硬件、影响范围、失败时如何回退，以及实际执行过的检查。保留组件的版权、来源和兼容属性。新增 Python 或 Shell 工具应有 SPDX 头和离线 `--self-test`。

- 修改 [台账](porting.toml) 后运行 `python3 tools/gen-status.py`。台账中的 `review` 是 README 摘要，`next_action` 保留操作细节。归档中的历史状态沿用旧词表。
- 主机回归记录需注明版本、命令与结果。设备验收记录需给出 `image_sha256`、完整 `git_sha` 和带 Z 的 `utc` 时间字符串，说明可复现条件和观察结果。保留旧记录，但只在新证据齐全时提升等级。
- 提交前运行 `git diff --check`、`python3 tools/check-porting.py`、`python3 tools/gen-status.py --check` 和 `python3 tools/privacy-scan.py --staged`。检查 [CI 定义](.github/workflows/checks.yml) 中的其他门禁。
- **改了驱动源文件（`drivers/` 下的 `.c`/`.cpp`/`.h`/`.inc`/`.S`）必须跑 `tools/pr-check --kext-compile`**（仅 `-c` 编译 arm64e 目标，不链接、不修改已有构建目录；可用 `--kext-base <rev>` 校验 `<rev>..HEAD`、`--kext-ref <commit>` 烟测指定历史提交，或 `--kext-name <name>` 显式指定 kext）。无驱动改动时会输出 `SKIP` 并返回 0。
- 请勿提交设备标识、私有日志、校准数据、固件、系统镜像、密钥或授权材料。安全问题按 [安全报告](SECURITY.md) 处理。
