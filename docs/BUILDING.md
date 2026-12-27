<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 本机构建

## 离线复现计划

在仓库根目录用 Python 3.11+ 和 Git 运行 [repro.py](../tools/repro.py)。默认或加 `--dry-run`、`--plan` 时只向标准输出打印 JSON。按顺序列出的 `check-host`、`fetch-inputs`、`build` 仅供预览。单独运行 `verify` 会执行锁文件、补丁、台账与启动参数检查。

```bash
python3 tools/repro.py --plan
python3 tools/repro.py --plan --boot-arg piano-dpu-ubwc=1
python3 tools/repro.py verify
python3 tools/repro.py --self-test
```

清单记录 Git SHA、锁文件摘要和合并后的启动参数。规划器在构建默认值上显式映射板级 GPU 显示配置，再应用允许的命令行覆盖。ADT 默认值单列。清单固定为 `host-only`、`mixed16k`（16 KiB）、`data-persist=0`、`piano-nvram-log=0`，拒绝 ESP 和持久写入。实机证据按[纯 RAM 验收清单](archive/RAM-CLOSEOUT.md)另行记录。

## 构建环境与示例

在仓库根目录使用 Bash、Python 3.11+、Git、patch 和支持 linux/amd64 的 Docker。原生 Metal 与 macOS 卷制作需要 macOS 主机。依据 [构建锁](../pins/kernel-build.lock.toml) 准备合法取得的 SDK、CLTools、KDK 与内核缓存，另备匹配目标板的内存图、原厂 DTB 和厂商输入。详见 [工具索引](tools/README.md) 和 [已知问题](known-issues.md)。

以下示例使用独立的可写输入副本和全新输出目录。构建可能创建缓存或下载缺失依赖。先核对锁文件、输入许可和可用空间。

```bash
set -eu
: "${MUYU_INPUTS:?指定独立的构建输入副本}"
out=$(mktemp -d "${TMPDIR:-/tmp}/muyu.XXXXXXXX")
tools/check-host.sh --inputs "$MUYU_INPUTS"
tools/test-host.sh --all --sanitize
tools/build boot --profile bringup --inputs "$MUYU_INPUTS" --output "$out"
printf '%s\n' "$out/boot.img"
```

该命令构建基础引导镜像。桌面验证另需已经匹配的只读系统卷、Data 种子及信任缓存。按 [纯 RAM 验证](INSTALL.md) 打包，不在本流程创建或改写设备分区。

`tools/build t1` 使用相同的输入和输出参数，在固定容器内编译 PianoPolicy 对象。CI 仅允许符合条件的隔离执行器手动运行 T1，不上传产物。公共检查通过不表示完成 T1。
