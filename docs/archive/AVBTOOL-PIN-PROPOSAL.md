<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# `tools/build-support/avbtool.py` 后续引入与锁定提案

> [!IMPORTANT]
> **声明：尚未引入代码。** 截至本文档编写时，本仓库 `tools/build-support/` **不存在** `avbtool.py`，`pins/` 中亦无任何 `avbtool` 锁定条目，且本阶段**未创建、未复制、未下载**任何第三方 `avbtool.py` 源码。本文仅为后续经审批引入时的来源、许可证、哈希锁定、最小使用子集与安全校验提案；`muyu` 当前仍严格处于纯 RAM 临时启动阶段，严禁刷写 `boot_a`。

---

## 1. 背景与本仓既有 AVB 校验现状

仓库内目前涉及 AVB 的组件分工清晰，且**验证端已就绪、封包端刻意留空**：

| 组件 | 精确路径 | 当前状态 | 关键行为 |
| --- | --- | --- | --- |
| 封包调度脚本 | [boot-hook.py](../../tools/boot/boot-hook.py) | 已在树（`DEFAULT_AVBTOOL = REPO / 'tools/build-support/avbtool.py'`） | `parse_avb_footer()`（第 `254` 行）已用纯 Python 标准库实现 `AVBf`、`AVB0`、描述符表与 SHA-256/SHA-512 载荷摘要校验；`seal_boot_image()`（第 `749` 行）在封包阶段调用外部 `avbtool.py add_hash_footer` |
| 纯 C 守卫与 AVB 校验器 | [muyu_guard.h](../../boot/stage0/muyu_guard.h)、[muyu_guard.c](../../boot/stage0/muyu_guard.c) | 主机原型（**未实机验证**，freestanding C11） | `muyu_avb_verify_image()` 严格校验 64 字节 `"AVBf"` 尾、`"AVB0"` 头、防溢出边界、8 字节对齐描述符表、唯一 `AvbHashDescriptor`（tag `2`）、`img_len == original_size`、`sha256`/`sha512` 常量时间摘要比较（`muyu_ct_memeq()`）及 `partition_name == "boot"`；头文件第 `20–21` 行明确标注缺失的 `avbtool.py` 为未来独立锁定审查项 |
| 主机单元测试 | [test_muyu_guard.c](../../tests/boot/test_muyu_guard.c) | 主机测试（1103 行） | 自含 FIPS 180-4 SHA-256 回调，不依赖外部库或 `avbtool.py` |
| 产品化规范 | [PRODUCTIZATION-PLAN.md](../plans/PRODUCTIZATION-PLAN.md) | 设计规范 | 第 `1.1` / `1.3` / `4` 节要求补齐 `avbtool.py` 前须先核实 `muyu` 原厂 `boot_a` AVB 属性并完成合法来源与哈希锁定 |

> [!NOTE]
> 既有代码细节待清理：[boot-hook.py](../../tools/boot/boot-hook.py) 第 `763` 行 `salt_seed` 仍使用 `b'erhai-avb-salt\0boot\0'`。后续在 `muyu` 原厂 `boot_a` AVB 属性核实并接入锁定 `avbtool.py` 时，应一并评估是否迁移为 `muyu` 独立盐前缀并同步测试向量。

---

## 2. 官方来源与许可证合规方案

### 2.1 唯一认可的官方来源

- **上游仓库**：Android Open Source Project (AOSP) `platform/external/avb`（`https://android.googlesource.com/platform/external/avb`）
- **目标单文件**：仓库根目录下的 `avbtool.py`（不整仓导入 C 库、测试固件、示例私钥或多余脚本）。
- **禁止来源**：禁止从非官方镜像、第三方魔改移植仓库或未附完整 commit/哈希的压缩包直接复制 `avbtool.py`。

### 2.2 许可证与 `tools/checks/check-licenses.py` 对齐

- **上游许可证**：`Apache-2.0`（SPDX: `Apache-2.0`），与本仓 [LICENSE](../../LICENSE) / [NOTICE](../../NOTICE) 及既有 `Apache-2.0` 组件（如 `drivers/soc/ufs`、`drivers/board/muyu/touch`）兼容。
- **必需配套文件**（参考 `tools/build-support/` 既有 sidecar 约定，如 `kdk-headers.py.license`、`openstep_parser-2.0.3-py3-none-any.whl.license`）：
  1. 在 `tools/build-support/avbtool.py.license` 记录 SPDX 标识、上游版权声明、固定 commit SHA 与源路径；
  2. 在 `tools/build-support/` 同步上游原始 `LICENSE`（若以独立子目录存放）或确认 `avbtool.py` 头部完整保留 Apache-2.0 版权与声明，并在仓库根 [NOTICE](../../NOTICE) 的 `Apache License 2.0` 节追加 `tools/build-support/avbtool.py` 条目及 AOSP `platform/external/avb` 上游 URL + 锁定 commit；
  3. 确认 [check-licenses.py](../../tools/checks/check-licenses.py)（检查非空 `NOTICE` 及所有 `LICENSE`/`LICENSE.license` 文件中存在可识别版权/许可文本）离线通过；必要时同步扩展其检查覆盖 `*.license` sidecar 完整性。

---

## 3. 钉住 commit + SHA-256 的 `pins/*.lock.toml` 契约

参考现有 [image-tools.lock.toml](../../pins/image-tools.lock.toml) 与 [check-pins.py](../../tools/checks/check-pins.py) 的校验逻辑（40 位小写十六进制 `commit`、64 位小写十六进制 `sha256`），建议采用**独立锁文件 `pins/avbtool.lock.toml`**（或经评审并入 `pins/image-tools.lock.toml`），示例契约如下（占位说明，不含伪造哈希）：

```toml
# SPDX-License-Identifier: BSD-2-Clause-Patent
# 提案格式草案：占位字段待正式审阅导入时以真实值替换，当前尚未落盘此文件。

[avbtool]
url = "https://android.googlesource.com/platform/external/avb"
commit = "<40-char-lowercase-hex-aosp-commit>"
path = "avbtool.py"
license = "Apache-2.0"
local_copy = "tools/build-support/avbtool.py"
license_file = "tools/build-support/avbtool.py.license"
sha256 = "<64-char-lowercase-hex-avbtool-py-sha256>"
allowed_subcommands = ["add_hash_footer", "info_image", "verify_image"]
```

配套门禁改动要求（在真正引入 `avbtool.py` 的同一 PR 中完成）：

1. [check-pins.py](../../tools/checks/check-pins.py) 当前在 `check()` 第 `52` 行硬编码了 `("apple", "firmware", "image-tools", "kernel", "kernel-build", "native-metal-v2")` 六份锁文件；新增 `pins/avbtool.lock.toml` 时**必须同步将其加入 `check()`** 并校验 `hashlib.sha256(local_copy).hexdigest() == sha256`。
2. 校验 `tools/build-support/avbtool.py` 不得为符号链接，且不得存在未登记的同名覆盖脚本或 `__pycache__` 入仓。
3. 执行 `python3 -B tools/checks/check-pins.py --verify-remote`（仅在联网审计环境）复核上游 AOSP commit 可达。
4. 构建期遵循全离线原则：**严禁** `boot-hook.py` 或 `tools/build` 在运行时自动联网下载 `avbtool.py`。

---

## 4. 最小使用子集与安全校验策略

### 4.1 最小允许子集

| 子命令 | 用途 | 当前调用方 | 许可与约束 |
| --- | --- | --- | --- |
| `add_hash_footer` | 为 `boot.img` 追加 `"AVBf"` + `"AVB0"` 哈希尾（当前仅无签名 `--algorithm NONE --hash_algorithm sha256`） | [boot-hook.py](../../tools/boot/boot-hook.py) `seal_boot_image()` | **必需**；限定 `--partition_name boot`、`--partition_size == board.boot_bytes`、`--algorithm NONE`、`--hash_algorithm sha256`（或原厂 `muyu` 核实后指定的算法） |
| `info_image` | 只读打印镜像 AVB footer / vbmeta / 描述符信息，用于人工核对与原厂只读比对 | 人工审计 / 对拍测试 | 可选（只读） |
| `verify_image` | 只读校验封装产物或原厂备份的 AVB 结构与摘要 | 离线对拍测试（与 `parse_avb_footer()` 及 `muyu_avb_verify_image()` 交叉验证） | 可选（只读） |

**明确排除的子命令与能力**：不使用 `make_vbmeta_image`、`make_vbmeta_image_from_chain`、`add_hashtree_footer`、`resize_image`、`erase_footer`、`extract_public_key`、`calculate_vbmeta_digest` 等非必需功能；不在仓库内保存或提交任何签名私钥。

### 4.2 引入前与运行期安全校验策略

1. **导入前人工代码审计**：
   - 核对 `avbtool.py` 仅使用 Python 标准库（无意外第三方依赖或动态 `curl`/`urllib` 下载逻辑）；
   - 记录引入时的 Python 最低版本要求（确认与容器及宿主机 Python 3.x 兼容）与无外部二进制（如 `openssl`）隐式调用风险；
   - 运行 `tools/privacy-scan.py` 确认上游脚本不含触发隐私基线异常的字面量或二进制块。
2. **双校验器交叉对拍**：
   - 每份经 `avbtool.py add_hash_footer` 封包的合成测试镜像，必须同时通过：
     1. [boot-hook.py](../../tools/boot/boot-hook.py) 的 `parse_avb_footer()`；
     2. [muyu_guard.c](../../boot/stage0/muyu_guard.c) 的 `muyu_avb_verify_image()`（编译至主机测试二进制验证）；
     3. `avbtool.py verify_image` / `info_image`。
   - 同时保留 [PRODUCTIZATION-PLAN.md](../plans/PRODUCTIZATION-PLAN.md) 第 `1.3` 节定义的全部负例矩阵（截断、magic 篡改、越界、未按 8 字节对齐、重复 `AvbHashDescriptor`、1 比特翻转、非 `"boot"` 分区名）。
3. **运行期最小权限与失败闭环**：
   - [boot-hook.py](../../tools/boot/boot-hook.py) 调用 `avbtool.py` 之前须校验 `avbtool` 路径为常规文件且 SHA-256 匹配锁文件（**防路径替换/投毒**）；
   - 使用固定参数列表 `subprocess.run([...], shell=False)`、原子临时文件 + `os.replace()`（已实现于 [boot-hook.py](../../tools/boot/boot-hook.py) 第 `783–789` 行）；
   - `muyu` 原厂 `boot_a` 的真实 AVB 属性（算法、`rollback_index` / `rollback_index_location`、`flags`、`props` 及 ABL 对无尾部 `fastboot boot` 的行为）核实完毕前，不得将任何封包产物刷入 `boot_a`。
4. **长期替代评估（可选）**：因本仓已拥有完整的 `parse_avb_footer()` 与 `muyu_avb_verify_image()`，且目前仅使用无私钥的 `--algorithm NONE` 哈希尾（`add_hash_footer`），引入后亦可评估是否保持上游锁定单文件为长期唯一封包源，以避免自研格式偏差。

---

## 5. 引入前准入清单（Gate）

- [ ] 完成 `muyu` 原厂 `boot_a` AVB 属性只读核实（算法、`rollback_index`、`flags`、`props`、分区名）。
- [ ] 从官方 AOSP `platform/external/avb` 选定单个可审计 commit，记录完整 `40` 位 commit SHA 与 `avbtool.py` `64` 位 SHA-256。
- [ ] 完成代码只读审计（无网络行为、无私钥依赖、无意外外部工具调用）。
- [ ] 创建 `pins/avbtool.lock.toml`（或合入 `pins/image-tools.lock.toml`）、`tools/build-support/avbtool.py.license`，同步 [NOTICE](../../NOTICE) 与 [check-pins.py](../../tools/checks/check-pins.py)。
- [ ] 离线跑通 `check-pins.py`、`check-licenses.py`、`privacy-scan.py`、`test_muyu_guard.c` 及三方 AVB 对拍测试。
