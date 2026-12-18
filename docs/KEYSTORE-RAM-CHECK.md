# KeyStore 纯 RAM 复核要点

主机测试只验证 stand-in 的权限和隔离逻辑，不能把结果升级为 `ram-verified`。用户在纯 RAM 临时启动后，应重点人工复核 secd 与钥匙串握手。

- 未注册用户袋的 `-UID` 和未解锁的 `-2` 会话都必须拒绝 wrap/unwrap。
- `applekeystored` 完成 `create_bag`、`set_system` 后，必须显式执行 `unlock_bag`，再由对应 UID 的 secd 使用 `-2` 会话进行 wrap/unwrap。
- 跨类、跨 UID 的 unwrap 必须失败，重启后的 load/set_system/unlock 顺序必须保持一致。
- 记录应只保留脱敏事件、Git SHA、镜像 SHA、原始输出摘要和 UTC 时间。启动条件固定为 `data-persist=0`、`piano-nvram-log=0`、不挂载 ESP、单次启动。
- 不记录序列号、真实 MAC、私有路径、密钥、Apple 文件或厂商固件。
