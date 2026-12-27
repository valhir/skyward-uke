<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 已知问题与验证边界

- 旧设备记录缺少成套的源码版本、镜像摘要或 UTC 时间，不能用于当前版本验收。参见 [台账](../porting.toml) 和 [Wi-Fi 归档](wifi/wifi-history.toml)。
- Linux 卷工具锁中的 APFS 补丁已经随仓库提供并逐项锁定摘要；仍需在 Linux 构建环境针对锁定提交执行 dry-run。
- 厂商输入来自官方底包提取，但没有独立开源上游发布页。`pins/firmware.lock.toml` 的 `[unverified_vendor]` 段只记录文件名，不伪造提交或 SHA-256；其他锁项按其记录提供提交或摘要。详见 [固件锁](../pins/firmware.lock.toml)。
- 旧版 `mac-address-wifi0` 的板级占位值与 `PianoWifi::boardMac()` 内建占位值不一致，缺失身份时可能被误归类为设备自身地址。当前板级配置已与两个驱动的内建占位值对齐。运行时身份来源与格式待对照 muyu 实时 FDT/厂商模块核实。真实 MAC 不得写入仓库或台账。
- 霍尔引脚待对照 muyu 实时 FDT/厂商模块核实。功放和主背光分别使用 GPIO 44/45 与 52/53，需验证并发传输、停机和恢复。
- 系统睡眠默认禁用。PSCI 空闲状态、LLCC、唤醒源、亮灭屏和降频保护待对照 muyu 实时 FDT/厂商模块核实。温控极限分支应先使用合成数据验证。
- 需回归 DPU 模式切换和带宽、GPU 双环恢复、编解码并发、ADSP 拆分后的音频与电源、USB 角色切换以及无线共存。
- daily 配置尚无设备验收。当前仅提供 [临时 RAM 引导](INSTALL.md) 流程。
- **2026-12-19 持久化实机调试发现**（12 GB `muyu`，`data-persist=2`，非纯 RAM 验收）：
  - **`macos_esp` FAT32 簇大小**：1 GiB / 4 KiB 扇区卷在 `-c 1`（默认）下出现 `EnhancedFatDxe` 静默停留，`-c 8` 因总簇数 `< 65525` 不符合 FAT32 规范导致菜单缺失 `macOS` 项；**`-c 2`（8 KiB 簇）** 为合法 FAT32 且实测可正常进桌面。
  - **DPU 硬件光标（`piano-dpu-cursor=1`、`DMA0/DMA1`）**：插 USB 鼠标移动会触发 `[with hw-cursor]` 花屏或 fault；临时设为 `piano-dpu-cursor=0` 可消除花屏，但软件光标合成会导致拖动窗口偏卡。本地（`2026-12-19`–`2026-12-20`）保留了多轮 `DMA0/DMA1` 实验镜像（含基线 `esp-c2-cursor-baseline-no-reset.img`）与部分实测文本日志（`cursor-fault-ubwc0-294c13e4.txt`、`cursor-ubwc2-c3387327.txt`、`round-a-first-fault.log`、`hw-true-test/round0-live.log`；其余轮次本地缺独立文本故障日志）：
    - **UBWC 与 `underrun` 快照**：`ubwc=0`（`cursor-fault-ubwc0-294c13e4.txt`）与 `rewrite-ctl=1`（`round-a-first-fault.log`，`A=1 B=0 C=0`）均在跨 LM 边界（`split=1`）触发 `underrun=0x14000000`（`intf1=1 intf2=1`、`fsr=0x400`），`DMA0`/`DMA1` 均见 `op=0` 与 `pixext c0=0/0/0 c1c2=0/0/0 c3=0/0/0`；`ubwc=2`（`cursor-ubwc2-c3387327.txt`）另见 `UBWC error 00ff0001` 并回退。
    - **`round0-live.log` 实测残留与 `rearm`**：`[625.937032]` 记录 `NativeGopDisplay: PianoDpu reverted (off): disabled machdep.opd2404_dpu_ubwc_scanout -> 0`（对应 [DpuFlip.h](../drivers/soc/display/PianoDpu/DpuFlip.h#L369) 在关闭光标时返回 `kPianoDpuFlipOff` 及 [NativeGopDisplay.cpp](../drivers/soc/display/NativeGopDisplay/NativeGopDisplay.cpp#L3056) 将 `ubwc && kPianoDpuFlipOff` 视为 `fatalDpu`；注：该日志未直接打印 `cursor_enabled=0`，且 `PianoDpu` 自身此时未进入 `revert()`）。此后 `cursor rearm` 两次因活跃状态延后，`[715.663481]` 触发 `underrun=0x14000000`（`dst=3072,1590`、`split=0`、`ubwc=0`）并回退（`7608 us`，无 `register readback mismatch`）；`[725.950880]` 执行 `cursor lab rearm ready` 后，`[729.998042]` 再次触发同型 `underrun=0x14000000` 并回退（`6832 us`，无 `register readback mismatch`）。两次 fault 均记录 `DMA0 lm=0 stage=6 layer=0x100002d`、`DMA1 lm=1 stage=6 layer=0x1c0002d`、`DMA0/DMA1` 均 `op=0` 与 `pixext c0=0/0/0 c1c2=0/0/0 c3=0/0/0`，以及 `VIG0`/`VIG1` 残留 `static=0xc0000101`（`src2=0`、`op=0x80000000`、`fetch=0x87`；对比 `round-a-first-fault.log` UBWC4 帧为 `static=0x40000000`、`op=0x80000001`、`fetch=0xc0087`）。本地文本日志未包含 `revert()` 读回后仍全花的视觉记录或 `register readback mismatch` 行，需后续补充实机复核。
    - **P0 诊断默认值边界**：测试基线镜像启动参数显式传入了 `piano-dpu-cursor-diagnostics=1`（及 `piano-dpu-cadence=5`）；当前工作区源码 [DpuFlip.cpp](../drivers/soc/display/PianoDpu/DpuFlip.cpp#L1055) 已将 `piano-dpu-cursor-diagnostics` 与各实验开关（`rewrite-ctl` / `copy-qos` / `full-clean` / `lab`）默认设为 `0`，推荐提交保持默认关闭（注意 `piano-dpu-flip=4` 下 `machdep.piano_dpu_cursor_*` sysctl 仍无条件注册，且 `cursorRearmPending` 在 `cursorLab=0` 时会被写回 `1` 并重复输出延后日志，见 [DpuFlip.h](../drivers/soc/display/PianoDpu/DpuFlip.h#L646)）。待排查硬件光标根因并核验 `native_gop_flip_lossless=1` / `piano_dpu_clean_threads=2`。
  - **Data 种子默认容量**：`tools/build-muyu-volumes.sh` 默认 `--data-mib 2048`（2 GiB），持久化使用时 Safari / WebKit 易触发 `disk2s1 ENOSPC`；实机通过 `--data-mib 118528`（`115.75 GiB` 稀疏种子）彻底消除。
  - **已知网络密码可跨重启，但开机自动关联不稳定**：`macos_data` 已确认正常持久化（`state 2 resumed`），启动日志可见 `apfs_keybag_init: failed to initialize volume keybag, err = 2`；该错误与自动关联不稳定的因果关系尚未证实，待进一步排查启动时序与关联链路。
  - **PMIC RTC（`piano-rtc=1`）**：须搭配本机测得的 `piano-rtc-offset=<UTC - rtc0>` 使用（已验证开机时间准确）。
  - **视频硬解固件与页表**：`piano-video=6 && sharedCore` 下已修复 [PianoVideo.cpp](../drivers/soc/video/PianoVideo/PianoVideo.cpp#L725) 的 `tablePages` 分配（否则 Stage 41 `-17`）；ESP 启动模式须放置 `EFI/UniXNU/firmware/PianoVideo/vpu30_2v.mbn`（否则 Stage 30 `-12`）。
  - **`boot_a` 默认双系统菜单**：当前 `ErhaiBootBridge.c` 在无 Stage 0 handoff 时可保留 `Android` 选项并通过冷重启回原厂 Android；但未集成/验证 Stage 0 前切勿把纯 UEFI 镜像直接刷入 `boot_a`，否则冷重启无法进入 Android。

## 2026-12-20 窗口 A/B 实测更新

> 以下为 `muyu`（12 GB，持久化测试配置 `data-persist=2`）窗口 A/B 的只读实测与排障记录；不替代 [RAM-CLOSEOUT.md](archive/RAM-CLOSEOUT.md) 纯 RAM（`data-persist=0`、`piano-nvram-log=0`）验收，`porting.toml` 等级不升级。**Stage M0 修复与离线 PR #84 均尚未实机验证**；`NativeMetal V2 0008` 暂未重种入平板。

### 显示与 GPU 性能基线及 5 个已排除假警报

- **零拷贝 UBWC flip 基线**：在 `cursor=0, ubwc=2, copy=6, clean=2, flip-lossless=1` 下达成 **100% 零拷贝 UBWC flip（`0` copied）**，拖动窗口 **`78.2–86.3 fps`**（6 s `FrameTrace` 双环 **`avg 79.8 fps`、`479` 帧、`0` 回绕**）。
- **GPU 与 DPU 耗时**：GPU 稳锁 **`950 MHz`**、`avg_busy 29.6%`、`gpu_render p50 0.98 ms`、`dpu_work p50 1.20 ms`、`tcap/pcap/ecap=0`。
- **`s400` 判读修正**：`s400` 为 **`CB_FSR FORMAT AArch64`**（bits `9..10`，`kFsrFaultMask=0xc00001feU`，见 [GpuPowerProbe.cpp](../drivers/soc/gpu/package/GpuPowerProbe.cpp#L1392-L1394)），**非 fault**。
- **5 个已排除假警报**：
  1. `swap_wait 0x2d502d5`：`2232/2232` 非阻塞轮询，`0` 阻塞。
  2. `reportTime-latch = -8356 us`：测量读早一帧。
  3. `fDefer=2`：`SHOWN->SW_PRG 123 us`。
  4. `gpu_retire_polled` `31.3%`：零丢 IRQ，系 `WaitFence` 抢锁。
  5. `gpu_hw_span_events=0`：未传 `sheng-gpu-timeline=1`。
- **真实 `241` 丢失 VSync 账本**：
  - `late_arrival_before_flpreq`：**`173`（`71.8%`）** — `ws_main_thread` `45.3%` `CGXRunOneEventPass` + `30%` 帧串行双 GPU 提交 + `finish_external_update` `50/70` `__psynch_cvwait` 等 `rt-submit` offload。
  - `dpu_work_clean`：**`63`（`26.1%`）** — `clean-skip=0` 下 `1.20 ms` `DC CVAC`。
  - 其余 `5` 帧（约 `2.1%`）待后续细化采样。
- **16 KiB 页表支持与策略**：实测 `MuyuTGran4=0`、`MuyuTGran64=0`、`MuyuTGran16=1`，SM8635 Gunyah EL1 原生支持 16 KiB 页表；已新发现 3 处 16K 硬阻断（见 [MIXED-PAGES-AUDIT.md](archive/MIXED-PAGES-AUDIT.md)），采用“先冲 120 fps、后迁 16 KiB（Stage M0→M5）”策略（Stage M0 修复尚未实机验证）。

### 双真机 FDT 与 `ramoops` `1+3 MiB` 布局

- 8 GB 与 12 GB 实机 FDT 均已确认：`ramoops_region` `0xa7000000`（`4 MiB` = `1 MiB pstore-console` + `3 MiB muyuPkg FD`）、`splash_region` `0xe3940000`（`43 MiB`）、`pmk8550@0/sdam@7100` 原厂子节点 `restart@48` / `wr_thermal-flag@58` / `alarm-log@76`。
- 高地址不可分配空洞确认按 SKU 位移；12 GB 顶部 `1 MiB` `0xafff00000..0xb00000000` 保守保留。动态内存设计及 `DARWIN_ADT_EXTRA_BYTES` / `finalize_outside()` 前置项见 [MUYU-DYNAMIC-MEMORY.md](plans/MUYU-DYNAMIC-MEMORY.md)。

### `ctkahp`、`apfs_keybag_init err=2` 与 Wi-Fi 观察

- `~/Desktop/persist-check.txt` 跨重启存活；`/chosen/unique-chip-id` 跨重启稳定且非零（`len=8`）（不记录原值）。
- 启动日志中 `apfs_keybag_init err=2` 仍见 `2–6` 次（`ctkahp`）；该错误与 Wi-Fi 开机自动关联异常之间的因果关系**尚未证实**。
- `AppleKeyStore` 实连含 `ctkd`，无 `dasd` / `ProactiveSupport` / `LockScreen.appex`。
- 窗口 B 开机 Wi-Fi 未自动关联；手动关联后 `airportd runs=1, apple-set20`，`dmesg` 滚动覆盖早期 `join-trace`。
- `NativeMetal V2 0008` 暂未重种入平板。

#### 开机 `<30s` 只读取证命令模板（脱敏）

> [!NOTE]
> 以下命令均为只读检查，不含 IP、密码、MAC、序列号或 `/chosen/unique-chip-id` 原值。排查期间**严禁**修改或清空 `System.keychain`。

```sh
# 1. 开机 <30s 执行：提取前 2 分钟 ctkahp / ctkd / airportd / keybag / AppleKeyStore 日志
log show --last 2m --style compact --info \
  --predicate '(process == "ctkahp" OR process == "ctkd" OR process == "airportd" OR eventMessage CONTAINS[c] "apfs_keybag_init" OR eventMessage CONTAINS[c] "AppleKeyStore")'

# 2. 仅核对 /chosen/unique-chip-id 字节长度与是否非零（不打印原值）
ioreg -p IODeviceTree -n chosen -r -l -a | python3 -c '
import plistlib, sys
data = plistlib.loads(sys.stdin.buffer.read())
for it in (data if isinstance(data, list) else [data]):
    v = it.get("unique-chip-id")
    if isinstance(v, (bytes, bytearray)):
        print(f"unique-chip-id: len={len(v)} nonzero={any(v)}")
'

# 3. 只读查看 ctkahp launchd 状态与 entitlements
launchctl print "system/com.apple.ctkahp" 2>/dev/null | head -n 40 || true
launchctl print "gui/$(id -u)/com.apple.ctkahp.agent" 2>/dev/null | head -n 40 || true
for p in $(ps -axo comm | awk '/ctkahp$/{print}' | sort -u); do
  echo "=== $p ==="
  codesign -d --entitlements - "$p" 2>&1 || true
done

# 4. 若驻留进程未命中，检查常见 ctkahp 可执行路径的 entitlements
for bin in \
  /System/Library/Frameworks/CryptoTokenKit.framework/ctkahp.bundle/Contents/MacOS/ctkahp \
  /System/Library/Frameworks/CryptoTokenKit.framework/PlugIns/ctkahp.appex/Contents/MacOS/ctkahp; do
  if [ -f "$bin" ]; then
    echo "=== $bin ==="
    codesign -d --entitlements - "$bin" 2>&1 || true
  fi
done
```

## 2026-12-21 120 fps 里程碑（`winW-final-12g` LKG）与已知限制

- **当前最佳状态**：持久化 12 GB 线（`winW-final-12g`，tag `v-120fps-winW`）已完成方案 A（`/System/Library/Extensions/NativeAdrenoMetalV2.bundle`，已 `git revert 1367d95`）、368 项内置只读 `air-cache.nmpack` 与 `machdep.muyu_gpu_turbo_busy_pct=70` 默认化；拖窗 3 轮均值 **`118.589 fps`**（`0.691%` 长帧），`winV` TestUFO 稳态 **`118.497–120.000 fps`**（`950 MHz`，`band=0`）。详见 [120FPS-MILESTONE.md](archive/120FPS-MILESTONE.md)。
- **已知限制**：
  1. **WindowServer 帧余量紧凑**：`SwapSub[N+1] - GpuRetire[N]` `p50 ≈ +7.2 ms`（`100.0%` 串行，GPU 约 `1.15 ms`），遇后台抢占 CPU 时易掉落一个 vsync。
  2. **冷编译大着色器峰值高**：无缓存时 `fixed_frag_lph_cpf spec=Xghfc` 在 `ir3_spill::compute_next_distance()` 峰值达 `2.20 GiB / >38 s`（`WebKit.GPU` 达 `1.98 GiB / ~45 s`）。当前靠内置 368 项 `air-cache.nmpack` 规避；根治方案见 [GPU-NATIVEMETAL-V2.md](plans/GPU-NATIVEMETAL-V2.md) 第 7 节。
  3. **Spotlight 索引期间温度偏高**：开机后 `mds`/Spotlight 活跃期（`load1=65–122`）跑 TestUFO 时 `soc` 升至 **`79.6–83.6 °C`**（温控平滑切至 `band=1/2`，帧率约 `112.3 fps`）；索引空闲后回落至 `74.5–76.5 °C`（`band=0`）。
  4. **旧 `/Library/GPUBundles` 残留遮蔽**：旧版 `macos_data` 副本会抢先遮蔽方案 A；升级须运行 [retire-legacy-gpubundles.sh](../tools/migrations/retire-legacy-gpubundles.sh)。
  5. **`wimg_cache` 运行期 fail-safe 触发**：`winW` 实测期间 `machdep.piano_dpu_wimg_cache_stats` 记录 `hits=11804 misses=4 full_scans=14 spot_checks=47217 spot_mismatches=1 invalidations=3 latched_disabled=1`，安全网自动关停缓存并退回全扫（拖窗 `dpu_work_us` 从 `14 µs` 升至 `260–271 µs`，`99.7–102.2 fps`）。需后续排查漏触发 `generation` 递增的页表重映射路径。
