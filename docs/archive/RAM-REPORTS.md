# 纯 RAM 回归报告格式

`reports/*.json` 只保存可公开审阅的结构化元数据，不保存原始串口、完整 FD、Apple 文件、厂商固件、私有路径、序列号、MAC、密码或密钥。原始输出留在用户私有目录，由审阅者核对后只提交脱敏引用。

主机合成报告必须标记 `verification_level = "host-only"`。主机单测不能升级台账证据。

设备级台账条目只有在完整纯 RAM 实测完成后才可引用 `ram-verified`。条目必须同时提供非空 `evidence` 脱敏引用、`raw_output_sha256`、完整 `git_sha`、镜像 `image_sha256` 与 UTC 实测时间 `utc`。`utc` 是实际设备测试时间，不是镜像打包时间。纯 RAM 约束要求 `data_persist=0`、`piano-nvram-log=0`、未挂载 ESP 且 `reboot_count=0`。

建议字段如下。

```json
{"schema_version":1,"verification_level":"host-only","mode":"ram","data_persist":0,"piano_nvram_log":0,"esp_mounted":false,"reboot_count":0,"git_sha":null,"image_sha256":null,"raw_output_sha256":null,"utc":null,"evidence":["private-log://reviewed/redacted-reference"]}
```

原始输出不得进入仓库或 CI artifact。CI 只上传 JUnit 测试名称、耗时和失败类别。
