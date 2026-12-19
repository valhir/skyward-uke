<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 仅限纯 RAM 验证

本流程只允许临时引导。确认设备确为 muyu、已授权且已有可用的只读系统卷、可恢复的原系统和匹配的输入。缺少前置条件就停止。RAM 模式仍会访问硬件，无法保证无风险。

先完成 [主机准备](BUILDING.md)。在同一 Bash 会话内设置 `MUYU_SEED` 和 `MUYU_TRUST` 为已核对的易失 Data 种子和匹配信任缓存路径。

```bash
set -eu
tools/build boot --inputs "$MUYU_INPUTS" --output "$out" --profile bringup \
  --data-seed "${MUYU_SEED:?}" --trust-cache "${MUYU_TRUST:?}" \
  --boot-arg data-persist=0 --boot-arg piano-nvram-log=0
git rev-parse HEAD
git status --short
shasum -a 256 "$out/boot.img"
date -u '+%Y-%m-%dT%H:%M:%SZ'
```

仅在已核对唯一目标、恢复路径和镜像后，手动将设备置于引导加载器模式，设置本地变量 `MUYU_SERIAL`，执行一次临时启动。

```bash
fastboot -s "${MUYU_SERIAL:?}" boot "$out/boot.img"
```

不要刷写、擦除、改分区或切换槽位，不挂载 ESP，不启用持久 Data、诊断写窗或 NVRAM 日志。失败时停止并按原厂恢复流程返回原系统，禁止循环重试。记录实际启动 UTC、镜像摘要、源码版本、工作树状态和脱敏观察。更多场景见 [RAM 回归计划](RAM-CLOSEOUT.md)。
