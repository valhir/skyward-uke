<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# `erhai` `disabled-jobs`、网络文件系统 kext 与生态工具评估（`muyu` 离线规划）

> [!IMPORTANT]
> **状态声明**：本文为**纯离线评估方案，未实机验证**。本次评估未执行 `adb`/`fastboot`/`ssh`，未修改任何分区、镜像、`scratch-data-nmv2-115g.img`、`image/`、`kernel/config/`、`tools/` 或既有代码。文中关于上游 `onepluspad-2pro-macos`（`erhai`）的启动计数、崩溃频率、内核段差值与依赖闭包结论均标注为**上游提交/文档引用**，不代表 `xiaomipad7pro-macos`（`muyu`）实机测量结果；所有拟议改造均须后续独立 PR、主机校验与纯 RAM 临时启动验收后方可合入。

---

## 0. 核心结论速览

| 评估域 | 关键发现 | 对 `SHNGSEED2` / `boot-args` 影响 | ROI |
| --- | --- | --- | --- |
| `image/disabled-jobs`（`erhai` 精确 **12** 项） | `muyu` 已有 `DESKTOP_DISABLED`（**11** 项，见 [seed_settings.py](../../image/seed_settings.py#L37-L46)），但仅在 `auto_login=True` 写入且缺少跨升级双向同步；将 `k27-deny-exec` 迁往 `disabled-jobs` 可避免 `launchd` 每 10 s 重试 spawn 造成客户端阻塞与日志噪声，且 `PerfPowerServices` 应按实测评估是否恢复 | 经 **Project Overlay**（`/opt/muyu/share/disabled-jobs` + 开机同步）落地：**零改变 `seedIdentity`**，完整保留 `macos_data`；完全移除 `k27-deny-exec=...` 省 **`-99 B`**（`head` **`-99 B`**，`tail` `+0 B`，`merged` **`-99 B`**），使 `desktop+proj` / `wifi+proj` 均落入 `PROJECT_IMAGE_HEAD_CAP=780` 以内 | **高** |
| `desktop-kc-keep.txt`（`smbfs` / `nfs` / `autofs`） | 与上游 diff **仅末尾新增 3 行**（第 1–33 行零差异），且早于 `26C62` 升级；依赖闭包追加 `com.apple.kext.triggers` 与 `com.apple.kec.Compression`。但**不能只改 keep 列表**：`muyu` 的 [collection.py](../../tools/build-support/collection.py) 尚无上游 `evict()` 重定位机制来避开内核 `__TEXT_EXEC` 段重叠 | **零改变 `SHNGSEED2`**、**零增加 `boot-args`**；仅增加 `KC` / `BOOT.BIN` 体积（因本地仓不含 `26C5035r` 解压 `mac17j`，精确增量待构建容器量测） | **中** |
| `userland/thermald` | 并非独立温控调频 daemon，而是 ~216 行零轮询事件桥接（`thermal-state` → `com.apple.system.thermalpressurelevel`、`NSProcessInfo.lowPowerModeEnabled` → LPM sysctl）；核心温控/EPSS 调频已由 [MuyuThermal](../../drivers/soc/thermal/MuyuThermal.cpp) 覆盖 | 无（独立 LaunchDaemon，迁入 Project Overlay 即可）；仅需新增轻量适配桥，不可照抄 `Sm8750Thermal` 私有属性/sysctl | **中** |
| `userland/bench` | `trace` 子命令已被 [muyu-trace](../../userland/frametrace-analyze/muyu-trace.c) 覆盖（且 `muyu` 字段更丰富），`NativeGopDisplay` 已导出 `frames-shown`；但 `snapdragon-hackintosh/` 下的 `frame-pacing.html`、`native_window_drag`、`real_mouse_drag`、`cpu_mem_bw`、`gpu_microbench`、`pixel_regression` 与 `wakeup`/`stream`/`storage` 具有高回归价值 | 无；按需打入 Project Overlay 或诊断包 | **高**（通用 drag/WebGL/微基准）/ **暂不建议**（`erhai` 私有协议部分） |
| `userland/menubar` | `ErhaiStatus` 体量较大（`StatusPopoverView.m` 约 95 KB），深度绑定 `Sm8750Thermal`/`Sm8750Dpu`/`ErhaiBacklight`/`ErhaiBootMailbox`/`UpdateChecker` 等私有接口；仅适合剥离出精简状态栏壳子读取 `machdep.muyu_thermal`、`MuyuThermal` IORegistry 与 `AppleSmartBattery` | 无；依赖 `Project Overlay` 与 `org.muyu.*` 命名空间 | **低**（精简版 **中**，完整移植 **暂不建议**） |

---

## 1. `erhai` `image/disabled-jobs` 精确核查与 `muyu` 迁入评估

### 1.1 上游列表核实与 `muyu` 现有 `DESKTOP_DISABLED` 对照

只读核查参考仓 `onepluspad-2pro-macos` 的 `image/disabled-jobs`（精确 **12 项**，对应提交 `eafb14c` → `fa6702a` → `a5214df`）与本仓 [seed_settings.py](../../image/seed_settings.py#L37-L46) 的 `DESKTOP_DISABLED`（**11 项**）及 [offline-services.sh](../../image/bringup/offline-services.sh)：

- **两边共有（8 项）**：`com.apple.watchdogd`、`com.apple.AppSSODaemon`、`com.apple.msrpc.{wkssvc,netlogon,srvsvc,echosvc,lsarpc,mdssvc}`
- **仅 `erhai` `disabled-jobs`（4 项）**：`com.apple.mobileactivationd`、`com.apple.prngseedd`、`com.apple.security.xprotectd`、`com.apple.endpointsecurity.endpointsecurityd`
- **仅 `muyu` `DESKTOP_DISABLED`（3 项）**：`com.apple.PerfPowerServices`、`com.apple.PerfPowerServicesExtended`、`com.apple.security.cryptexd`（`OFFLINE_SERVICES`，另由 `org.muyu.offline-services` 启动脚本二次 `disable`/`bootout`）

### 1.2 逐项评估（`erhai` 全部 12 项）

| # | LaunchDaemon 标签 | 作用（macOS 系统语义） | `muyu` 现有状态 | `muyu` 禁用安全性 | 风险与注意事项 |
| --- | --- | --- | --- | --- | --- |
| 1 | `com.apple.watchdogd` | 硬件/软件看门狗守护进程，监控 `WindowServer`/系统心跳并在无响应时触发 panic/reboot | 已在 `DESKTOP_DISABLED` **且**在 `k27-deny-exec` | **条件安全（仅开机前生效）** | **绝不能在已运行状态下 `launchctl bootout`**（上游 `project-links.sh:46-51` 注明停止运行中的 `watchdogd` 会触发 kernel panic）；若本 boot 已启动则只 `disable`、留待下次启动生效 |
| 2 | `com.apple.mobileactivationd` | Apple 设备激活与 OIC/UIK/UCRT 证书校验（`dealwith_activation`） | **未**在 `DESKTOP_DISABLED`；在 `k27-deny-exec` **且**是 `droidvm/0035` 内核默认项 | **安全（建议禁用）** | 非 Apple 硬件无合法设备激活证书；仅靠 `k27-deny-exec` 时 `launchd` 仍保留 job 并每 10 s 重试 spawn（上游 `eafb14c` 引用：`v0.11.0` 前 10 分钟失败 68 次，致 `lskdd` 阻塞 App Store 55 s），改为 `launchd` override 禁用后服务名直接不存在，客户端立刻收到失败 |
| 3 | `com.apple.prngseedd` | 调用 `seputil` 从 Secure Enclave 重新注入 PRNG 熵种子 | 未禁用 | **安全（建议禁用）** | `muyu` 无 SEP；上游 `eafb14c` 实测 25 分钟被反复 respawn 113 次。禁用前需确认内核 CSPRNG 自身已有正常熵源（避免启动早期阻塞） |
| 4 | `com.apple.AppSSODaemon` | 企业 Kerberos / Extensible Single Sign-On 扩展管理 | 已在 `DESKTOP_DISABLED` | **安全** | 个人桌面平板无 MDM/企业 SSO 扩展依赖；不影响本地账号与钥匙串 |
| 5 | `com.apple.msrpc.wkssvc` | SMB/Active Directory 工作站 RPC 服务 | 已在 `DESKTOP_DISABLED` | **安全** | 服务端/域控 RPC，不影响客户端 `mount_smbfs` 挂载局域网共享 |
| 6 | `com.apple.msrpc.netlogon` | Windows 域登录认证 RPC 服务 | 已在 `DESKTOP_DISABLED` | **安全** | 同上，域环境专属 |
| 7 | `com.apple.msrpc.srvsvc` | SMB 服务端共享枚举 RPC 服务 | 已在 `DESKTOP_DISABLED` | **安全** | 若未来需要把平板当作 SMB 共享服务器供其他主机连接，需移除此项（客户端访问不受影响） |
| 8 | `com.apple.msrpc.echosvc` | MSRPC Echo 诊断服务 | 已在 `DESKTOP_DISABLED` | **安全** | 仅域网络诊断使用 |
| 9 | `com.apple.msrpc.lsarpc` | Windows LSA 安全策略/SID 映射 RPC 服务 | 已在 `DESKTOP_DISABLED` | **安全** | 域环境专属，不影响本地用户认证 |
| 10 | `com.apple.msrpc.mdssvc` | SMB Spotlight 远程搜索服务端 RPC | 已在 `DESKTOP_DISABLED` | **安全** | 仅远程共享服务端搜索使用；本地 Spotlight（`mds.index`/`mds.scan`）保持启用 |
| 11 | `com.apple.security.xprotectd` | XProtect 恶意软件实时监控（依赖 `EndpointSecurity` 内核驱动） | 未禁用 | **条件安全（仅缺 ES kext 时）** | 本仓 [desktop-kc-keep.txt](../../kernel/config/desktop-kc-keep.txt) 未保留 `com.apple.iokit.EndpointSecurity`；上游 `fa6702a` 引用：`v0.11.0` 25 分钟重启 140 次，且强行合入该 kext 会在约 2 分钟后触发 `mac_proc_notify_service_port_derive+0x80` 的 PAC panic（Apple `26C5035r` `mac_policy_ops` 布局与开源 XNU 不一致）。禁用前应明确：系统将无 XProtect 实时 ES 防护 |
| 12 | `com.apple.endpointsecurity.endpointsecurityd` | EndpointSecurity 用户态代理守护进程 | 未禁用 | **条件安全（同上）** | 上游 `fa6702a` 引用：`v0.11.0` 25 分钟重启 46 次；与 `xprotectd` 共享同一缺少 ES kext 的根因。若未来 XNU 与 Apple kext 的 `mac_policy_ops` ABI 对齐并引入 ES kext，必须通过 `muyu-disabled-jobs` 增量记录自动 `launchctl enable` 恢复 |

### 1.3 绝不能盲禁的敏感服务 / 扩展评估

除上游 12 项外，评估 `muyu` 现行 `k27-deny-exec` 项及关键子系统，明确以下项目**严禁盲目加入 `disabled-jobs`**：

1. **`com.apple.PerfPowerServices` 与 `com.apple.PerfPowerServicesExtended`（重点复审）**：
   - `muyu` 当前同时把 `PerfPowerServices` 放在 `k27-deny-exec` 与 `DESKTOP_DISABLED`（及 `Extended`）。
   - 但上游 `a5214df` 已将两者**从 `disabled-jobs` 移除**：去掉 `k27-deny-exec` 后在 `0.11.1` 上游实机可正常启动常驻，且它们写入的 power log 是系统设置“电池”历史曲线的数据源。
   - **对 `muyu` 结论**：暂不在离线阶段盲目启用（尚未在 `muyu` 实测其对 `MuyuPowerSource` 的兼容性与 CPU 开销），但**应列为独立纯 RAM A/B 测试项**，目标与上游一致，避免长期禁掉电源历史统计。
2. **`com.apple.watchdogd`（运行时操作红线）**：
   - 仅可在 `launchd` override 中预置并在启动时由 `launchd` 跳过加载；在同步脚本中必须检查 `launchctl print` 状态，**遇到 `state = running` 绝不调用 `launchctl bootout`**，否则立即触发内核 panic。
3. **Keychain / 凭证 / 加密相关（绝不能禁）**：
   - `com.apple.secd`、`com.apple.applekeystored`（及 `KeyStoreStandIn` 依赖链路）、`com.apple.ctkd`、`com.apple.ctkahp`：参见 [KEYSTORE-RAM-CHECK.md](../archive/KEYSTORE-RAM-CHECK.md) 与 [known-issues.md](../known-issues.md#L55-L66)，`secd` 会话与 `ctkahp`/`ctkd` 直接关系到钥匙串解锁、`System.keychain` 与 Wi-Fi 开机自动关联；盲禁会导致登录、Safari/Wi-Fi 凭据与 App 签名/权限彻底失效。
4. **蓝牙相关（绝不能禁）**：
   - `com.apple.bluetoothd` 等：直接承担经典蓝牙/BLE 配对与 HID 键盘/触控外设。另注：上游 `image/project-links.sh:54-58` 额外修改了 `com.apple.MobileBluetooth.debug`（删除 `DisableScanEnhancements` 并强制 `GATT MTU = 512` 以适配其 567 B 键盘皮套 HID report map）——该值属于 `erhai` 配件特化参数，**不可**盲搬至 `muyu`，须待 `muyu` 蓝牙外设实测确认。
5. **Wi-Fi / `airportd` 相关（绝不能禁）**：
   - `com.apple.airportd`（参见 [known-issues.md](../known-issues.md#L55) 及 [userland/wifi-services/README.md](../userland/wifi-services/README.md)）、`piano-wifi-supplicant`：负责 `IO80211`/`Skywalk` 关联与 EAPOL/SAE 握手，禁止列入 `disabled-jobs`。
6. **历史曾误禁的必需系统服务（保持启用）**：
   - [seed_settings.py](../../image/seed_settings.py#L124-L131) 已显式解禁 `com.apple.audiomxd`（Safari 默认媒体路由）、`com.apple.apsd`（推送与网络就绪后必需），默认也不禁 `com.apple.filesystems.fskitd`（内核已有 `lifs`）；本地 Spotlight `mds.index`/`mds.scan` 同样保持启用。
7. **壁纸进程（`k27-deny-exec2` 单独管理）**：
   - [RAM-CLOSEOUT.md](../archive/RAM-CLOSEOUT.md#L55) 使用的 `k27-deny-exec2=WallpaperAerials*,WallpaperVideo*,WallpaperSonoma*,WallpaperSequoia*,WallpaperDynamic*` 属于动态壁纸进程名通配过滤（约 `99 B`，含空格 `100 B`），不在 `erhai` `disabled-jobs` 范畴；若后续迁移，须先核实对应 `LaunchAgent` 标签并确认静态壁纸回退正常，不可未经验证盲塞进 `system/` `disabled-jobs`。

### 1.4 迁出 `k27-deny-exec` 的精确 `boot-args` 字节收益

基于本仓 [tools/build](../../tools/build#L522-L556)（`build_boot_args()`）与 [tools/boot/boot-build-kc.py](../../tools/boot/boot-build-kc.py#L46-L71)（`split_boot_args()`，`COMMAND_LINE_HEAD_CAP = 896`、`PROJECT_IMAGE_HEAD_CAP = 780`、merged 上限 `4095 B`）的**实跑计算结果**：

- 当前默认令牌：`k27-deny-exec=/usr/libexec/mobileactivationd,/usr/libexec/watchdogd,/usr/libexec/PerfPowerServices` = **`98 B`**（含前后分隔空格 **`99 B`**）。
- **关键内核默认陷阱**：[droidvm/0035](../../kernel/patches/xnu-12377.121.6/droidvm/0035-k27-deny-exec-exec-of-the-listed-paths-fails-with-EP.patch#L30) 与 [muyu-wave18](../../kernel/patches/xnu-12377.121.6/local/muyu-wave18-cpuidle-and-deny-exec.patch#L23) 将 `k27_deny_exec` 的**编译期默认值**硬编码为 `"/usr/libexec/mobileactivationd"`！因此：
  - 若**仅删除** `tools/build` 参数而不改内核补丁，内核仍会用默认规则拒绝 `mobileactivationd` 的 `exec`（即 `launchd` 未禁用时仍会触发 10 s 重试）；
  - 若保留补丁仅用空值覆盖 `k27-deny-exec=`（`14 B`，含空格 **`15 B`**），净省 **`-84 B`**；
  - 若同步移除 `droidvm/0035` 并清理 `muyu-wave18`/`muyu-wave21` 中的对应 hunk（如上游 `eafb14c`；注意 `muyu-wave21` 同时新增了 `k27-deny-exec2`，若仍需拦截动态壁纸须保留 `k27-deny-exec2`），可净省全量 **`-99 B`**。

由于 `k27-deny-exec` 不在 `USERLAND_BOOT_PREFIXES` 也不在 `TAIL_ONLY_BOOT_PREFIXES` 中，在触发拆分时它位于 **`head` 段**，因此节省的字节**100% 释放自 `head` 与 `merged`**（`tail` 不变）：

| 构建场景 | 当前 `merged` / `head` / `tail` | 空覆盖 `k27-deny-exec=`（`-84 B`） | 完全移除（`-99 B`） | 是否触发拆分 | 满足 `PROJECT_IMAGE_HEAD_CAP=780` |
| --- | --- | --- | --- | --- | --- |
| `seeded bringup RAM`（默认） | `592` / `592` / `0` | `508` / `508` / `0` | `493` / `493` / `0` | 否 | N/A |
| `seeded bringup RAM + project-image` | `608` / `608` / `0` | `524` / `524` / `0` | `509` / `509` / `0` | 否 | 当前已满足 |
| `seeded bringup persistent` | `560` / `560` / `0` | `476` / `476` / `0` | `461` / `461` / `0` | 否 | N/A |
| `seeded daily persistent` | `485` / `485` / `0` | `401` / `401` / `0` | `386` / `386` / `0` | 否 | N/A |
| `seeded daily persistent + project-image` | `501` / `501` / `0` | `417` / `417` / `0` | `402` / `402` / `0` | 否 | 当前已满足 |
| `RAM-CLOSEOUT desktop`（`timeout=1500`） | `1073` / `842` / `230` | `989` / `758` / `230` | `974` / `743` / `230` | 是 | N/A |
| `RAM-CLOSEOUT desktop + project-image` | `1089` / `858` / `230` | `1005` / `774` / `230` | `990` / `759` / `230` | 是 | 当前 **超限（858）** → 空覆盖/完全移除均**通过** |
| `RAM-CLOSEOUT wifi-boot87-88`（`timeout=900`） | `1393` / `855` / `537` | `1309` / `771` / `537` | `1294` / `756` / `537` | 是 | N/A |
| `RAM-CLOSEOUT wifi-boot87-88 + project-image` | `1409` / `871` / `537` | `1325` / `787` / `537` | `1310` / `772` / `537` | 是 | 当前 **超限（871）**；空覆盖仍 **超限（787）**；仅**完全移除（772）通过** |

> **关键发现**：在打开 `project-image=1` 的完整 `wifi-boot87-88` 测试命令行下，`tools/boot/boot-build-kc.py:336` 会强制校验 `len(head) <= 780`。仅靠空覆盖 `k27-deny-exec=` 仍超限 7 字节，**彻底移出 `k27-deny-exec` 是让完整 Wi-Fi + `project-image=1` 参数行落回 `780 B` 预算内的直接手段**（无需触碰 `PROJECT_IMAGE_HEAD_CAP`）。

### 1.5 后台 CPU / 崩溃噪声收益估算

- 本评估为纯离线阶段，无 `muyu` 实机基线计数，**不编造 `muyu` 实测下降百分比**。
- 参考上游实测（提交 `eafb14c`、`fa6702a`，`onepluspad-2pro-macos` `v0.11.0`）：
  - `mobileactivationd`：10 分钟失败 spawn **68 次**（`~6.8 次/分`），且导致 `lskdd` 挂起等待、阻塞 App Store **55 s**；
  - `prngseedd`：25 分钟 respawn **113 次**（`~4.5 次/分`）；
  - `xprotectd`：25 分钟重启 **140 次**（`~5.6 次/分`）；
  - `endpointsecurityd`：25 分钟重启 **46 次**（`~1.8 次/分`）。
- 上述四者合计约 **`~18.7 次/分` 的无效 `launchd` spawn/崩溃循环**（约每 3.2 秒一次进程拉起、AMFI/代码签名校验与日志写入）。迁入 `launchd` override 禁用后，job 根本不加载，既消除周期性 CPU/电源唤醒与 pstore/unified log 噪声，也让客户端 Mach lookup 在 `<1 ms` 内立即失败而非干等超时。

### 1.6 对 `SHNGSEED2` `seedIdentity` / `macos_data` 的影响（写入路径对比）

依据 [PROJECT-OVERLAY-PLAN.md](PROJECT-OVERLAY-PLAN.md#L6-L48) 与 [PRODUCTIZATION-PLAN.md](PRODUCTIZATION-PLAN.md#L126-L155)：

| 落地方式 | 写入位置 | 是否改变 `SHNGSEED2` `seedIdentity` | 对既有持久化 `macos_data`（`data-persist=2`）的影响 | 支持升级后自动恢复 `enable` |
| --- | --- | --- | --- | --- |
| **方案 1（不推荐单独采用）**：直接改写 `scratch-data.img` 的 `private/var/db/com.apple.xpc.launchd/disabled.plist` | Data seed（首段 `DBRDISK1`） | **是（必定变化！）** | `NativeRamBlock` 拒绝匹配旧 `macos_data` 指纹，导致回退易失模式或被迫清盘 | 否（只影响新装种子，不覆盖已安装 Data 卷） |
| **方案 2（推荐）**：放入只读 **Project Overlay**（`/opt/muyu/share/disabled-jobs` + `System/Library/LaunchDaemons/org.muyu.project-links.plist`） | 第二段 `DBRDISK1`（`projectImage`） | **否（完全不变）** | `ramPackedSpan()` 先剥离 `projectImage`，仅对首段 Data seed 计算 `SHNGSEED2`；日常更新只刷 `BOOT.BIN`，已有 `macos_data` 无损保留 | **是**：开机脚本比对 `/private/var/db/muyu-disabled-jobs` 与镜像清单，仅对上一版曾禁用而新版移除的项执行 `launchctl enable`，不碰用户自主关闭的服务（如远程登录、屏幕共享） |

> **实施前提**：`muyu` 当前 [seed_settings.py](../../image/seed_settings.py#L120) 仅在 `auto_login=True` 时写入 `DESKTOP_DISABLED`，且尚未在 `tools/build` 接线 `project-links.sh`。新装种子与 Project Overlay 应共用单一真源 `image/disabled-jobs`（避免漂移）；既有 `115g` Data seed 在迁移期间保持冻结不动，待 `Project Overlay` 正式接线后再由 `org.muyu.project-links` 在运行时同步。

---

## 2. `kernel/config/desktop-kc-keep.txt` 差异评估（`autofs` / `nfs` / `smbfs`）

### 2.1 精确 diff 与其他差异检查

逐行对比本仓 [desktop-kc-keep.txt](../../kernel/config/desktop-kc-keep.txt)（33 行）与参考仓 `onepluspad-2pro-macos` 同名文件（36 行）：

```diff
--- kernel/config/desktop-kc-keep.txt (muyu, 33 lines)
+++ onepluspad-2pro-macos/kernel/config/desktop-kc-keep.txt (erhai, 36 lines)
@@ -31,3 +31,6 @@
 com.apple.driver.AppleActuatorDriver
 com.apple.driver.AppleCredentialManager
 com.apple.driver.FairPlayIOKit
+com.apple.filesystems.smbfs
+com.apple.filesystems.nfs
+com.apple.filesystems.autofs
```

- **核查结论**：第 1–33 行**逐字完全一致，无任何其他增删或修改**。
- **与 `26C62` 的关系澄清**：参考仓引入这 3 行的提交 `5e80a46`（`2026-12-10`）早于其升级 `26C62` 的提交 `90c912a`（`2026-12-18`），因此这 3 项文件系统 kext **与 `26C62` 升级无关**，面向的也是 `26C5035r` 同源桌面底本（参见 [PRODUCTIZATION-PLAN.md](PRODUCTIZATION-PLAN.md#L197)）。

### 2.2 依赖链、内核段重叠与 `26C5035r` 存在性

1. **依赖闭包（`erhai` `5e80a46` 已验证）**：
   - 系统卷内已自带对应用户态组件（`mount_smbfs`、`smbutil`、NetFS 的 `smb`/`nfs` 插件、`NetAuthAgent`、`mount_nfs`、`automountd`、`autofsd`）。
   - 保留 `com.apple.filesystems.{smbfs,nfs,autofs}` 后，依赖闭包额外拉入 **`com.apple.kext.triggers`** 与 **`com.apple.kec.Compression`**。
   - **本地可核实边界**：本仓 [pins/kernel-build.lock.toml](../../pins/kernel-build.lock.toml#L37-L40) 锁存的桌面集合为 `26C5035r` 的 `kernelcache.release.mac17j`，但仓库内不包含解压后的 `mac17j` 原始二进制，因此本文未在本机重跑 `dependency_closure()` 或符号解析；需在后续构建容器阶段以 `26C5035r` 原件复核全部符号与 4 KiB 页假设（尤其是 `com.apple.kec.Compression` 与 `smbfs`/`nfs` VFS KPI）。
2. **硬前置阻塞——本仓缺少 `collection.py:evict()`**：
   - 上游提交 `219fb8a`（与 `5e80a46` 同期）明确指出：自编 XNU 内核 `__TEXT_EXEC` 比 Apple 原厂大 `0x78000` 字节，会向下覆盖紧邻内核前的保留 kext 代码段（点名 `smbfs`、`tmpfs`、`triggers`、`udf`、`webdav`），因此布局检查会直接拒绝包含它们的 keep 列表。
   - 上游为此在 `tools/build-support/collection.py` 中新增约 `193` 行 `evict()`（含 `pc_relative()`、`move_code()`、`choose_places()`、`shift_function_starts()`），在布局检查前把重叠 kext 的代码段搬移至被丢弃 kext 腾出的同页偏移空隙，并重写 `ADRP`、chained pointer、段/节表、符号表与 `LC_FUNCTION_STARTS`（并附带 `tests/collection/test_eviction.py` 单测）。
   - 对照本仓 [collection.py](../../tools/build-support/collection.py)（仅 13 KB，不含 `evict` / `move_code`）：**仅往 `desktop-kc-keep.txt` 追加 3 行会直接导致布局检查失败**，必须同步移植 `evict()` 及其单测。

### 2.3 体积、持久化、`boot-args` 与实用价值评估

| 维度 | 评估结论 |
| --- | --- |
| KC 体积增量 | **未在本地测得精确字节数**（仓库不含解压 `26C5035r` `mac17j` 二进制，**严禁猜测数字**）。从上游 `evict()` 机制看，这 5 个 kext（`smbfs`、`nfs`、`autofs`、`triggers`、`Compression`）的代码被复用放入被丢弃 kext 的空隙中；但最终 `kernelcollection.bin` 与 `BOOT.BIN`（及非 ESP `boot.img` `240 MiB` 上限、12 GB 常驻内存预算）的实际增量须在移植 `evict()` 后用构建容器实测确认 |
| `SHNGSEED2` / `macos_data` | **零影响**：文件系统 kext 位于 `KC` 内，不写入 Data seed，不改变 `seedIdentity` |
| `boot-args` | **零影响**：无需任何新增 boot-arg |
| 日常实用价值 | - **`smbfs`（高实用）**：直接用 Finder“连接服务器”或 `mount_smbfs` 挂载局域网 NAS/Mac/Windows 共享，大幅方便日常传文件、拉取测试视频与大文件，避免反复重打包 Data seed。<br>- **`nfs`（中实用）**：研发调试期间直接 `mount_nfs` 挂载主机目录运行测试或拉日志。<br>- **`autofs`（低–中实用）**：配合 `automountd`/`autofsd` 支持 `/Network` 或按需自动挂载，对仅手动 `mount_smbfs` 的用户非刚需，但与前两者一并纳入可保持 NetFS 生态完整。 |
| 风险与验证要求 | 1. `evict()` 改写 Apple 签名 kext 的 `ADRP`/链式指针/符号表，需确认不破坏本仓 `muyu` 的 KC 校验、`sandbox_sysctlbyname_slot` 及 `26C5035r` 下全部依赖。<br>2. 4 KiB 页 EL1 XNU 下须实机纯 RAM 验证 `mount_smbfs` 挂载读写、大文件拷贝稳定性与卸载（不触发 VFS panic / 页大小假设错误），并确认 `com.apple.kec.Compression` 与现有压缩栈无符号冲突。 |

---

## 3. `erhai` `userland/{thermald,bench,menubar}` 最小设计对照

### 3.1 `userland/thermald` 对照

**核心勘误与定位**：`erhai-thermald`（约 `216` 行 Objective-C + `51` 行 `ThermalNotifyMap.h` + `17` 行 LaunchDaemon plist）**并不是**用户态温控调频 governor，而是**零轮询、事件驱动的双向语义桥接器**：

1. 监听 `Sm8750Thermal` 的 IORegistry 属性 `thermal-state`（`0..3`），经 `notify_set_state` / `notify_post` 发布到 macOS 原生 `com.apple.system.thermalpressurelevel`（映射 `0→Nominal(0)`、`1→Moderate(1)`、`2→Trapping(3)`、`≥3→Sleeping(4)`），供 `Foundation ProcessInfo.thermalState` 与 `powerd` 消费。
2. 监听 `NSProcessInfoPowerStateDidChangeNotification` 读取 `NSProcessInfo.lowPowerModeEnabled`（即系统设置/控制中心中由 `powerd` 裁决的真实低电量模式），写入 `machdep.sm8750_policy_lpm`。

| 能力 | `muyu` 现状 | 结论 |
| --- | --- | --- |
| 温度采集（35 路 TSENS）、平滑/紧急降频、临界停机、EPSS 3 域调频、总线投票、GPU 协同限频 | **已覆盖**：内核常驻 [MuyuThermal.cpp](../../drivers/soc/thermal/MuyuThermal.cpp)（含 `Governor.h` / `MuyuThermalGuard.h`） | **无需重造** |
| 状态快照与观测接口 | **已覆盖**：只读 `machdep.muyu_thermal` 字符串快照（`MuyuThermal.cpp:541-559`）与 IORegistry `Cpu0/1/2{LiveMHz,RequestMHz,ClampEpisodes,BusyPct,TargetPct}`、`ThermalStage`、`SmoothBand`、`SocMaxDeciC`、`gpuCapLevel`、`PowerProfile` 等 | **无需重造** |
| 向 macOS 发布 `com.apple.system.thermalpressurelevel` | **未覆盖**：`MuyuThermal` 未发布 `thermal-state`，也无用户态桥把 `ThermalStage`/`SmoothBand` 映射到 `OSThermalPressureLevel` | **可轻量借用**（改读 `MuyuThermal` 的 `ThermalStage`/`SmoothBand`） |
| 把系统设置“低电量模式”镜像给内核温控策略 | **未覆盖**：`MuyuThermal.cpp:505` 只读 `AppleSmartBattery` 上可选的 `LowPowerMode` 属性，但 [MuyuPowerSource.cpp](../../drivers/soc/power/MuyuPowerSource.cpp) 并未从 `powerd` 回写该状态（上游提交 `86cf7b4` 曾遇到同样断链） | **可轻量借用**（在 `MuyuThermal` 增设可选可写 `machdep.muyu_lpm` sysctl，或让轻量 `muyu-thermald` 同步） |
| 上游私有协议（**禁止照抄**） | `Sm8750Thermal` 类名、`thermal-state` 属性名、`machdep.sm8750_policy_lpm`、`Sm8750Policy` | **不能照抄**，需映射到 `muyu` 自有接口 |

### 3.2 `userland/bench` 对照

参考仓 `userland/bench/` 由两部分组成：`erhai-bench.c`（C11 跨平台微基准 + `trace` CLI）与原样引入的 `snapdragon-hackintosh/` 工具集（MIT / BSD-2-Clause-Patent，含 `ORIGIN.toml` 溯源）。

| 子工具 / 子命令 | `muyu` 现状覆盖 | 复用评估 | 私有协议依赖（不可照抄） |
| --- | --- | --- | --- |
| `erhai-bench trace <on\|off\|dump\|capture\|analyze>` | **已被覆盖**：[muyu-trace.c](../../userland/frametrace-analyze/muyu-trace.c) 与 [FrameTraceAnalyze.h](../../userland/frametrace-analyze/FrameTraceAnalyze.h) 已支持双环采集、离线分析与 JSON 汇总，且比上游多了 `gpu_retire_ring0/1`、`gpu_hw_exec_ms`、`dpu_latch_us`、`dpu_work_us`、`gpu_cap_*` 统计 | **无需重造** | 注：`muyu-trace` 目前已直接沿用 `machdep.erhai_trace_{gpu,display}[_on]` sysctl 名；若上游 `FrameTrace` 二进制布局演进须核对版本兼容 |
| `erhai-bench frames [s]` | `NativeGopDisplay` **已导出** `frames-shown`（[NativeGopDisplay.cpp](../../drivers/soc/display/NativeGopDisplay/NativeGopDisplay.cpp#L1065)、[L3444](../../drivers/soc/display/NativeGopDisplay/NativeGopDisplay.cpp#L3444)） | **高 ROI（可直接复用逻辑）** | 无（仅需确认驱动导出即可） |
| `erhai-bench cpu` / `wakeup` / `stream` / `storage` | 未覆盖（仅依赖 POSIX/Mach `mach_wait_until`/`F_NOCACHE`） | **高 ROI**：非常适合用于 4 KiB vs 16 KiB、SM8635 VM/swap 补丁与 `MuyuThermal` 放宽频上限前后的量化回归 | 无（纯通用 C11） |
| `snapdragon-hackintosh/tools/frame-pacing/`（`frame-pacing.html`、`receive.py`、`report.py`、`native_window_drag.m`、`auto_safari_drag.m`） | 未覆盖（当前拖窗测试偏手工） | **高 ROI**：可标准化 120 fps 冲刺期的拖窗与 WebGL/scroll `requestAnimationFrame` 丢帧回归，配合 `muyu-trace capture` 输出可复现 JSON | 无（纯浏览器/AppKit/CoreVideo/AppleEvents；`receive.py` 需注意只绑回环或离线内网且不入库主机信息） |
| `snapdragon-hackintosh/tools/perf-suite/`（`cpu_mem_bw.c`、`gpu_microbench.mm`、`real_mouse_drag.m`） | 未覆盖 | **高 ROI**：直接量化 Metal 提交/dispatch 开销、SGEMM/模糊与 `CGEvent` 拖窗负载（`real_mouse_drag` 需辅助功能权限） | 无（纯 Metal/OpenCL/Cocoa；`cpu_mem_bw.c` 为 MIT 许可，引入须保留 `LICENSE`） |
| `snapdragon-hackintosh/tools/stage4-native-metal/probes/pixel_regression.m` | 未覆盖 | **中–高 ROI**：固定 Metal/CoreImage/CARenderer/IOSurface PNG 像素回归，适合 `NativeAdrenoMetalV2` 升级门禁 | 无 |
| `erhai-bench freq` / `telemetry` | `MuyuThermal` 已提供 `machdep.muyu_thermal` | **暂不建议照抄**：需改读 `MuyuThermal` / `MuyuPowerSource` | 依赖 `Sm8750Thermal` 的 `cpu*-levels-khz`/`cpu*-residency-ms` 与 `ErhaiPower` 的 `NetChargeCurrentUA` |
| `erhai-bench touchlat` | 未覆盖 | **暂不建议照抄**：内核触控注入协议不匹配 | 依赖 `ErhaiTouchHID`（`ErhaiTouchInjectPlayed`/`Status`）与 `machdep.erhai_touch_inject` |
| `erhai-bench modes [WxH]` | 仅使用通用 CoreGraphics 显示模式 API | **低–中 ROI** | 无（按需独立小工具即可） |

> 注：用户提及的“编译回归脚本”在 `erhai` `userland/bench/` 中**并未提供现成编译基准**（其 `build.py` 仅做交叉编译、签名与输出 `cdhash.txt`）；若需编译耗时回归，可在 `muyu` 侧自行编写独立脚本（如固定开源小型 C 仓库的 `clang` 构建时间）。

### 3.3 `userland/menubar`（`ErhaiStatus`）对照

`ErhaiStatus` 是一个 Aqua LaunchAgent 状态栏应用（6 个 `.m` 源 + `AppIcon.icns` + 中英本地化；其中仅 `StatusPopoverView.m` 即约 `95 KB`）。对照其模块依赖：

| 模块 | 通用可借用部分 | `erhai` 私有协议依赖（**禁止照抄**） |
| --- | --- | --- |
| `SystemMetrics.m` | Mach CPU 百分比、VM 内存分布（wired/app/compressed）、`NET_RT_IFLIST2` 实时网速、`kern.memorystatus_vm_pressure_level`、`kern.boottime`、`kern.osrelease`、`AppleSmartBattery` 基础电量/电压/电流/温度（[MuyuPowerSource.cpp](../../drivers/soc/power/MuyuPowerSource.cpp#L99-L198) 已导出） | `Sm8750Thermal`（`cpu*-current-khz`、`cpu*-max-khz`、`cpu*-ceiling-khz`、`cpu*-hottest-deci-c`、`hottest-cpu-deci-c`、`cpu-speed-limit`）、`kern.erhai_cpu.mode`、`machdep.sm8750_gpu_{max_available_mhz,max_mhz,irq_active}`、`Sm8750Dpu`、`ErhaiBacklight`、`Sm8750UsbHost`（`sm8750-usbhost-last-step`）、`Sm8750WifiEthernet`/`Sm8750Wifi80211` |
| `BootSwitch.m` | `loginwindow` `kAERestart` 发送逻辑 | `ErhaiBootMailbox`（`have-linux`、`have-android`、`pending-next`、`request-next`）——`muyu` 当前无此内核服务 |
| `UpdateChecker.m` | 无（当前全离线/开发态非必需） | 硬编码 `https://api.github.com/repos/yzddmr6/onepluspad-2pro-macos/releases` 与 `User-Agent: onepluspad-2pro-macos`（照抄会产生错误外网请求与品牌污染！） |
| `MenuBarRenderer.m` / `StatusPopoverView.m` / `org.erhai.status.plist` | `LSUIElement` + `LimitLoadToSessionType=Aqua` + `SuccessfulExit=false` 的 LaunchAgent 模板；精简的温频/电量状态栏渲染思路 | `org.erhai.status` 命名与大量围绕 `erhai` 私有项的弹窗卡片 |

- **最小设计建议**：不要完整搬入 `ErhaiStatus`。若日常桌面上机稳定后需要监控温频与电量，建议只写一个 `<500` 行的 `MuyuStatus` 精简菜单栏小应用（经 Project Overlay 放入 `/opt/muyu/Applications/`），数据源仅限于：
  1. `machdep.muyu_thermal`（一键拿到 3 簇 `live_MHz`/`request_MHz`/`clamp_episodes`、SoC/GPU/电池温度、`stage`/`band`/`profile`/`ac`/`percent`/`load_mW`）；
  2. `AppleSmartBattery`（电量、外接供电、充放电电流与功率）；
  3. Mach CPU/VM 通用计数与 `kern.memorystatus_vm_pressure_level`。

---

## 4. 按 ROI 排序的接入路线建议（全部离线评估，未实机验证）

### 高 ROI（优先推进，直接服务稳定性、120 fps 与 `Project Overlay`）

1. **建立单一真源 `image/disabled-jobs` 并随 `Project Overlay` 落地（同步解除 `k27-deny-exec` 对 `head` 的挤压）**
   - 前置依赖：[PROJECT-OVERLAY-PLAN.md](PROJECT-OVERLAY-PLAN.md) Step 1（`tools/boot/boot-build-kc.py` 与 `tools/build` 接线 `--project-image`、`opt/muyu` 与 `org.muyu.project-links`）。
   - 推荐动作：先合并 `muyu` 现有 `DESKTOP_DISABLED` 中的确定安全项与 `erhai` 经核实的 `mobileactivationd`、`prngseedd`、`xprotectd`、`endpointsecurityd`（维持 `PerfPowerServices*` 单独做 A/B 对照）；同步在 `/private/var/db/muyu-disabled-jobs` 维护双向恢复记录，严格保留“运行中 `watchdogd` 不 `bootout`”保护；待纯 RAM 验证 `launchd` 确实不再拉起 `mobileactivationd` 后，移除 `tools/build` 的 `k27-deny-exec` 及内核默认项（释放 **`-99 B`** `head`/`merged`，解决 `wifi-boot87-88 + project-image` 超 `780 B` 阻塞）。
   - **严禁**：此过程中改写既有持久化 `scratch-data` seed（保持 `SHNGSEED2` 不变）。
2. **借用 `snapdragon-hackintosh/` 通用压测工具 + `erhai-bench` 通用微基准**
   - 推荐动作：按原许可（含 MIT `LICENSE` 与 `ORIGIN.toml`）独立引入 `frame-pacing.html`/`report.py`/`native_window_drag.m`/`real_mouse_drag.m`、`cpu_mem_bw.c`、`gpu_microbench.mm`、`pixel_regression.m` 及 `frames`/`wakeup`/`stream`/`storage` 通用子命令，与现有 `muyu-trace` 串联，固化 120 fps 拖窗、WebGL/scroll、Metal 提交与 VM/swap 回归基线。

### 中 ROI（基础能力稳定后按需推进）

3. **移植 `collection.py:evict()` 后纳入 `smbfs` / `nfs` / `autofs`**
   - 前置依赖：在构建容器准备 `26C5035r` 解压 `mac17j` 并验证 `evict()` 对 `muyu` 的兼容与单测（对应上游 `tests/collection/test_eviction.py`），量测实际 KC 与 `BOOT.BIN` 字节增量，并复核 `com.apple.kext.triggers` 与 `com.apple.kec.Compression` 在 4 KiB 页内核下的符号与 VFS 行为。
   - 价值：日常局域网 SMB 传文件与 NFS 调试体验显著提升，且与 `26C62` 解耦、零影响 `SHNGSEED2`。
4. **轻量 `muyu-thermald`（仅 `OSThermalPressureLevel` 与 LPM 镜像桥）**
   - 推荐动作：在 `MuyuThermal` 中复核 `ThermalStage`/`SmoothBand` 到 `OSThermalPressureLevel` 的语义映射，并新增可控的低电量模式 sysctl（类似 `machdep.muyu_lpm`），再配一个 `~150–200` 行事件驱动 LaunchDaemon；与上游 `sched_perfcontrol` v5 评估（见 [UPSTREAM-PATCH-GAP.md](../archive/UPSTREAM-PATCH-GAP.md#L174-L207)）相互独立，可先行上线。
5. **纯 RAM A/B 复审 `PerfPowerServices` / `PerfPowerServicesExtended`**
   - 目标：验证放行后在 `muyu` 上是否稳定常驻且补齐系统设置“电池”历史记录，以及是否增加额外后台 CPU 开销。

### 低 ROI（日常桌面成熟后可选）

6. **从零裁剪精简版 `MuyuStatus` 菜单栏工具**
   - 仅读 `machdep.muyu_thermal`、`AppleSmartBattery` 与 Mach CPU/VM 通用指标；避免引入复杂弹窗、更新检查器与跨系统重启邮箱。
7. **独立 `modes [WxH]` 显示模式切换小工具**（纯 CoreGraphics API，仅在需要脚本化切 HiDPI 时按需添加）。

### 暂不建议（明确排除）

- **直接修改现有持久化 Data seed 的 `disabled.plist`**：破坏 `SHNGSEED2` `seedIdentity`，造成 `macos_data` 无法恢复或被迫清盘。
- **在未移植 `collection.py:evict()` 时修改 `desktop-kc-keep.txt`**：因内核 `__TEXT_EXEC` 与保留 kext 段重叠，构建布局检查必败。
- **强行保留 `com.apple.iokit.EndpointSecurity` kext**：上游已证实因 `26C5035r` `mac_policy_ops` ABI 不一致导致 PAC panic。
- **盲禁 `secd`/`applekeystored`/`ctkd`/`ctkahp`/`bluetoothd`/`airportd`/`audiomxd`/`apsd`/`fskitd`**：会破坏钥匙串、外设、Wi-Fi、音频与推送。
- **照抄 `erhai` 私有协议代码**：包括 `Sm8750Thermal`、`Sm8750Policy`、`ErhaiTouchHID`、`ErhaiPower`、`ErhaiBootMailbox`、`erhai/UpdateChecker.m`、`com.apple.MobileBluetooth.debug` 的 `MTU=512` 键盘皮套硬编码及 `erhai-persist.sh`。

---

## 5. 离线校验记录

本阶段仅新增本文档，未改动任何其他文件；以下命令须全部退出码为 `0`（具体结果见主代理汇报）：

- `python3 -B tools/checks/check-doc-links.py`
- `python3 -B tools/checks/check-local-paths.py`
- `git diff --check`
- `tools/privacy-scan.py:inspect()`（`bytes` 路径）扫描 `docs/DISABLED-JOBS-AND-ECOSYSTEM-PLAN.md` 零命中
