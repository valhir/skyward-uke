<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 持久化方案安全契约

## 范围

当前工程只允许纯 RAM 临时启动。本文定义未来离线预检输入的约束，不授权安装、分区写入、切槽或设备维护。`tools/checks/check-persist-plan.py` 只解析用户明确提供的本地 mock JSON，校验结构和值；它不探测磁盘，不读取板级配置，不调用外部程序，也不包含设备写入路径。

SM8635 分区表、容量、槽位与校准分区身份均须“待对照 muyu 实时 FDT/厂商模块核实”。参考工程中的 piano 分区布局不构成 muyu 证据。mock 数据只能演示格式，不能作为真实分区清单。

## 不变量

- 输入须声明 `mode: "ram-only"`，且包含硬件核实状态提示。
- 必须列出恰好 31 个受保护原厂分区，编号覆盖 1 至 31。每项包含唯一名称、槽位（`a`、`b` 或 `none`）、闭区间块范围、`protected: true` 和 `write_allowed: false`。
- 保护分区范围须在声明容量内，彼此不能重叠。槽位 B 可以作为受保护只读记录出现，但任何计划写入都不得指向 `_b` 名称或 B 槽。
- 校准分区只能被标记为受保护只读，计划写入不能标记为校准数据。
- 每个受保护分区必须有 SHA-256 备份摘要和回读摘要，二者须为 64 位小写十六进制且完全相同。此检查只比较 mock JSON 字段，不读取备份文件或设备。
- 计划目标须在容量内，互相不重叠，也不能与任何受保护范围相交。

校验成功仅说明 mock 计划满足这些结构约束，不说明任何设备事实、备份真实性或写入安全性。

## mock JSON 结构

```json
{
  "mode": "ram-only",
  "hardware_status": "待对照 muyu 实时 FDT/厂商模块核实",
  "capacity_blocks": 1000,
  "protected_partitions": [
    {
      "number": 1,
      "name": "mock-stock-01",
      "slot": "a",
      "first_block": 10,
      "last_block": 19,
      "protected": true,
      "write_allowed": false,
      "calibration": false,
      "backup": {"sha256": "<64 lowercase hex>", "readback_sha256": "<same digest>"}
    }
  ],
  "planned_extents": []
}
```

示例片段不足 31 项，不能单独通过校验。正式 mock 测试须补齐编号且使用纯合成值。

## 执行

运行正例与负例单元测试：

```sh
python3 -B tools/checks/check-persist-plan.py --self-test
```

检查一个本地 mock JSON：

```sh
python3 -B tools/checks/check-persist-plan.py /path/to/mock-plan.json
```

此工具不得被解释或扩展为 fastboot、adb、dd、块设备或分区维护工具。任何未来持久化功能须另行完成设备证据审查和安全设计。
