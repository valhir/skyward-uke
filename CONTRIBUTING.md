<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 贡献指南

每个变更说明目标硬件、影响范围、失败时如何回退，以及实际执行过的检查。保留组件的版权、来源和兼容属性。新增 Python 或 Shell 工具应有 SPDX 头和离线 `--self-test`。

- 修改 [台账](porting.toml) 后运行 `python3 tools/gen-status.py`。台账中的 `review` 是 README 摘要，`next_action` 保留操作细节。归档中的历史状态沿用旧词表。
- 主机回归记录需注明版本、命令与结果。设备验收记录需给出 `image_sha256`、完整 `git_sha` 和带 Z 的 `utc` 时间字符串，说明可复现条件和观察结果。保留旧记录，但只在新证据齐全时提升等级。
- 提交前运行 `git diff --check`、`python3 tools/check-porting.py`、`python3 tools/gen-status.py --check` 和 `python3 tools/privacy-scan.py --staged`。检查 [CI 定义](.github/workflows/checks.yml) 中的其他门禁。
- 请勿提交设备标识、私有日志、校准数据、固件、系统镜像、密钥或授权材料。安全问题按 [安全报告](SECURITY.md) 处理。
