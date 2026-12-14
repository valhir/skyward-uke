<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# muyu 桌面拖窗帧时间

## 已有实机记录

2026-12-13 的 `usb-stage1-xnu.log` 中，WindowServer 成功打开 AGXAccelerator 的 0x4147 和 0x4148 连接。内屏使用 3200×2136、120 Hz，PianoDpu 通过 VIG0 和 VIG1 直接显示 IOSurface。一次 60 秒汇总里有 725 次新画面翻页和 1 次重复显示，没有退回启动帧缓冲。这个区间包含登录和静止画面，不能据此推算拖窗帧率。

三块固定的显示缓冲区各做了一次初始清理，后续 723 次跳过像素清理。页属性检查共用 464,560 µs，折合每次显示约 640 µs。平均等待显示控制器锁存画面的时间为 5,456 µs，其中包含等待下一次垂直同步的时间。CPU 曾达到 99.9 °C 并触发二级限频，当时 GPU 为 64.0 °C。日志没有标记拖窗动作，无法确定限频与卡顿是否同时发生。

## 本次改动

- 显示工作循环只读取最新的活动提交票号。Metal 异步提交结束后，显示线程仍在锁内收集对应的 GPU fence，并检查交换请求记录的备用 fence。
- 内屏翻页默认监听 GPU 中断。中断只唤醒等待线程，必须重新读取完成序号才能送帧。缺少中断时沿用原定时器和超时保护。启动参数 `native-gop-fence-irq=0` 可单独关闭中断唤醒。
- DPU 对已完成初始校验且仍然锁定的同一组物理页复用地址有效性检查。每帧仍检查 IOSurface 模式和每页缓存属性。替换映射、缓存属性变化或显示状态失效后重新校验。

## 实机对比

保持相同的系统负载、缩放比例、输入方式和温控参数。分别记录登录后第一次拖窗和温度稳定后的拖窗。用同一个 Finder 窗口连续左右拖动至少 25 秒，取中间完整的 10 秒区间。比较旧版和新版时都指定 `piano-dpu-status=1 piano-dpu-cadence=10`。新版在启用 DPU 状态日志时默认每 10 秒输出帧间隔统计，`piano-dpu-cadence=0` 可关闭。需要更多交换队列和复制信息时加 `native-gop-display-status=1`。

```sh
rg -a 'PianoDpu: (cadence|flips:|clean:)|NativeGopDisplay: (GPU sync|flip mode:|.*swaps from)|MuyuThermal: stage' boot-xnu.log
```

| 日志字段 | 解读 |
| --- | --- |
| `cadence … iv p50/p95` | 实际新画面的帧间隔，单位 µs。120 Hz 下一个周期约 8,333 µs。直方图按 250 µs 分桶，≥100 ms 的间隔单计入 gaps，需一并查看。 |
| `cadence … cpu` | arrive 是上次锁存到下次翻页请求的时间，work 是翻页前的 CPU 工作，已包含 clean。latch 是等待硬件锁存的时间。 |
| `GPU sync` | holds 统计等待异步提交的次数和耗时，fence waits 统计等待 GPU 完成的次数和耗时，包含立即完成的查询。IRQ changes 和 timer wakes 统计唤醒途径，不能换算成帧数。 |
| `clean: pixel-us … check-us` | 分别为像素清理和页属性检查的累计时间。用同一区间的增量除以 shown 增量比较。 |
| `MuyuThermal: stage` | 核对 CPU 与 GPU 限频发生的区间，分开比较冷机和热机结果。 |

若出现光标触发的整帧复制，单独记录该组结果，DPU 翻页统计不包含这些软件合成帧。

## 2026-12-13 首轮实机结果

复用同一时段的 USB Stage 2 启动。核对 `BOOT.BIN` 内嵌的内核集合与 GPU 测试构建逐字节一致，SHA-256 为 `45d18b02e2479c462e1fcd33f1f7d21e5fee40caab5bf28c98e0c7081739cbff`。本地归档 `gpu-drag-01-xnu.log` 与 `usb-stage2-xnu.log` 相同。此次启用 USB 主机探测，未单独标注拖动起止时刻。下表按连续画面最多的区间分析，不能据此计算单项改动带来的帧率增益。

| 指标 | cadence 3 | cadence 4 |
| --- | ---: | ---: |
| 统计时长 | 10.008 s | 10.008 s |
| 新画面数 / ≥100 ms 间隔数 | 379 / 2 | 235 / 9 |
| 帧间隔 P50 / P95（不含长间隔） | 25.25 / 33.50 ms | 25.25 / 41.75 ms |
| 翻页请求到达 P50 | 21.50 ms | 21.00 ms |
| DPU 翻页准备 P50 / P95 | 0.25 / 0.50 ms | 0.25 / 0.25 ms |
| 相邻同步报告的待提交等待均值 | 8.54 ms | 8.90 ms |
| 相邻同步报告的 GPU fence 等待均值 | 11.32 ms | 11.78 ms |

面板实测 119.876 Hz。第 3 段约 37.9 帧/秒，377 个短间隔中只有 33 个在 9.5 ms 以内。第 3、4 段之间没有温控升档记录。首次 DPU 汇总的 716 次显示均未回退到启动帧缓冲，页检查从上一轮均摊 640 µs 降至 205 µs。全部五组同步报告的 fence 超时计数均为 0，第 2 组有一次最长 178.6 ms 的等待。

下一步应拆分 WindowServer 的编码排队、Metal 转 Vulkan、内核提交和 GPU 队列执行时间。同步报告是不同次数的等待统计，不能逐帧相加，也不能把全局 fence 等待全部归因于当前窗口。先找出哪些工作使翻页请求晚于 16.67 ms 到达，再评估能否稳定达到 60 FPS。

## 本轮离线优化（待实机对比）

针对上述全链路瓶颈完成四层离线优化，均已在主机 ASan+UBSan 单测与完整交叉构建（`/Users/yujiale/muyu-build/metal-drag.VEm4Xx`）中验证通过：

- **Metal 前端（`userland/metal/NativeMetal`）**：
  - 修复 macOS 27.3 下因 `-target arm64e-apple-macos14.0` 编译宏导致 `kSurfaceFlush` 误启用的问题（`surfaceFlushEnabled()` 按 `kern.osrelease >= 25` 自动关闭，`ca-surface-flush=0/1` 可覆盖），消除每次 `submit()`/`finish()` 对全部 IOSurface 的 `IOSurfaceGetBaseAddress`、排序与 `sys_dcache_flush` 遍历。
  - 将 WindowServer `RenderBindings` 扩展至 16 槽位（0..15 去重），为 `NBCommandBuffer::own:` 增加 4 项 MRU 指针快筛并跳过空闲 `disown` 复用污染，将 `noteFormats()` 改为热路径无锁原子计数，为 `dumpBind:` 与非 Clear 附件的 `clearColor` 读取补全按需门控。
- **Vulkan / Turnip（`userland/turnip/patches/0053-turnip-tile-cull-render-area.patch`）**：
  - 将 render-area tile culling 条件由仅 `A8XX` 放宽至 `CHIP >= A7XX`，覆盖 Adreno 735（`gen7_11_0`）满足条件的主命令缓冲局部渲染 pass。
- **Adreno KMD（`NativeAdrenoVm`）**：
  - 为 `publishMapped()`（`!distrust_write_combined_` 常规路径）和 `reassertWriteCombined()` 维护紧凑槽位列表 `publish_slots_` 与 O(1) 计数，避免每次提交在 `g.lock` 下遍历上千个已映射用户 BO。
- **显示同步（`GopFence.h` / `NativeGopDisplay.cpp`）**：
  - 在已挂接 GPU 中断等待通道（`signal.sequence != nullptr`）时将单次等待护栏由 500 µs 定时器放宽为 10 ms（`kIrqGuardNs`），消除每帧约 20 次无用定时器唤醒；保留缺失中断或 `native-gop-fence-irq=0` 时的 500 µs 回退路径。

交叉构建产物 SHA-256（`metal-drag.VEm4Xx`）：

- `NativeAdrenoMetal`: `cb1d8e1f838d8303c04e207d019133e23770a05627d4f5b9f4462e879ce05228`
- `libvulkan_freedreno.dylib`: `8d0e73fda0cafee448573d7a5b791c1db425aff0b779dc9db94ca48c5bf0b786`
- `muyu-metal-probe`: `425fe8b6a983bc5eaef29c154a36b00f1dd0e6de9cfb87f91833c4c7d957ab16`
- `kernelcollection-persistent.bin`: `64a5aefc92ec3f8d9cd4003235bbc8702032499aa50614f1c5a7271f8d4515d9`

## 2026-12-14 gpu-drag-02 临时内存盘实机验证

使用 `fastboot boot` 临时从 RAM 加载 `/Users/yujiale/muyu-build/metal-drag.VEm4Xx/boot-persistent.img`（`245,776,384` 字节，SHA-256 `d1474237c99633ce6722777f8866622cc2a063f60f991df1185d5ca946a84c7f`），启用 `data-persist=2 data-store-flatten=0 piano-dpu-cadence=5 piano-reset-after=120`，将新版 `NativeAdrenoMetal.bundle` 与 trustcache 注入 2 GiB 易失种子盘（`NativeRamBlock state 7 kept`，零写入 UFS 持久化盘 `seed 9cbc66bb`）。本地归档 `gpu-drag-02-xnu.log`（`163,019` 字节，SHA-256 `b6db34c961ef54c0da17caee5339dc56d888d81af77122b7c50f0eef827323b6`）。

- **稳定性与零写入验证**：0 panic、0 GPU hang/recovery、0 fence timeout，`io_coherent=1 walk=1`；581 次画面交换全部经 `PianoDpu` 直接翻页（`0 copied`，`0 back to boot framebuffer`）。
- **显示同步与 KMD 指标**：
  - `NativeGopDisplay: GPU sync` 四组统计 `timer wakes` 从 `gpu-drag-01` 的 `7,344 / 4,731` 降至 `0 / 5 / 8 / 1`（`IRQ changes` 90 / 88 / 263 / 114），`holds mean 1.23–2.30 ms`，`fence waits mean 0.89–1.45 ms`。
  - `MuyuGpu: WindowServer submits` 四组汇总（537 / 93 / 100 / 404 次提交）稳态 `lock mean 0–2 us`（WindowServer 初始化后有一组 29 us）、`dispatch mean 21–37 us`。
  - 末段 `PianoDpu: cadence 5`（24.808 s，397 flips，5 gaps）：`iv n 392 p50 8.50 ms`（120 FPS）、`p95 16.75 ms`、`mean 9.48 ms`，其中 368/392（93.9%）≤ 9.5 ms（属壁纸与系统登录动画段，尚未作为独立 25 s 连续拖窗对比基准）。
- **启动耗时说明**：内核与桌面服务启动耗时与 `gpu-drag-01` 基本一致（`MuyuGpu: publish=0` 3.65 s vs 3.74 s，`launchd` 25.28 s vs 24.20 s，`WindowServer` 31.35 s vs 30.16 s）。首帧（58.74 s，+25.66 s）与壁纸（100.33 s，+52.68 s）延后主要由易失空盘首次开机写入（31–38 s 突增 +300 MiB，120 s 累计 692 MiB）、新版 bundle 全量冷编译 Shader 及由此触发的 CPU 温控降频（93.1–99.1 °C，8 次 stage 1、1 次 stage 2）所致，至 120 s 定时重启前未能留出足够时间执行 25 s 连续拖窗。

## 2026-12-14 gpu-drag-03 300 s 临时内存盘拖窗验证

使用 `fastboot boot` 临时从 RAM 加载 `/Users/yujiale/muyu-build/metal-drag.VEm4Xx/boot-persistent.img`（`245,776,384` 字节，SHA-256 `72ebfab296624e1735775cd0d08dc2ec9e5d65a01d10307053b377cbbe3c3939`），启用 `data-persist=2 data-store-flatten=0 piano-dpu-cadence=10 piano-reset-after=300`（`NativeRamBlock state 7 kept`，UFS 持久化盘 `seed 9cbc66bb` 零写入）。本地归档 `gpu-drag-03-xnu.log`（`217,958` 字节，SHA-256 `0bbe88d728c50a1462347ad3b67c74d0ae45df76b4df05694ee988a4e05b46db`）与 `gpu-drag-03-display.log`。`macos_nvram` 记录至约 192 s（`H192`，覆盖 `cadence 1..8`、`1,366` 次翻页及 `MuyuTouch: frames=6000 downs=32 ups=32 sent=2871 err=0`），设备在 `fastboot boot` 约 4 分 06 秒后回到 Android。

- **稳定性与视觉确认**：0 panic、0 GPU hang/recovery、0 fence timeout，`io_coherent=1 walk=1`；全部 `1,366` 次画面交换均经 `PianoDpu` 直接翻页（`0 copied`）。实机目测确认**无花屏/残影，液态玻璃渲染正常，但拖窗观感上疑似缺少垂直同步（需后续核查 DPU 锁存时机与面板 VSync/TE 同步关系）**。
- **对比结果（`gpu-drag-01` 暖盘 `cadence 3/4` vs `gpu-drag-03` 易失冷盘 `cadence 6/7/8` 及末段）**：

| 指标 | `gpu-drag-01`（`cadence 3 / 4`） | `gpu-drag-03`（`cadence 6 / 7 / 8` + 末段） | 说明 |
| --- | ---: | ---: | --- |
| `GPU sync timer wakes` | `7,344 / 4,731` 次 | `205 / 90 / 191 / 57` 次 | 高负载下定时唤醒减少约 95%–97% |
| `WindowServer submits` | 未开启 | `lock mean 6–43 us`，`dispatch mean 57–71 us` | KMD 提交与 VM 发布已非瓶颈 |
| ≤ 9.5 ms 单周期帧占比 | 8.8% (`33/377`) / 6.6% (`15/226`) | `cadence 6`: 29.0% (`99/341`)；`7/8`: 0% / 15.3% | 峰值单秒达 `85 FPS`（`cadence 6→7`）及末段 `63 FPS` |
| 持续交互帧率 / `iv P50` / `P95` | `37.8 / 23.4 FPS`，`25.25 / 33.50–41.75 ms` | `34.1 / 19.7 / 19.8 FPS`，`25.00–25.25 / 41.75–50.00 ms` | 持续拖窗中位间隔仍停留在 ~25 ms |
| 翻页请求到达 `arrive P50` | `21.50 / 21.00 ms` | `18.00 / 21.25 / 21.00 ms` | WindowServer 到帧仍明显大于 16.67 ms |
| 提交持有 `holds mean` | `8.54 / 8.90 ms` | `11.16 / 7.08 / 9.00 / 7.44 ms` | 异步提交票据持有时间未降 |
| GPU fence 等待 `fence waits mean` | `11.32 / 11.78 ms` | `12.08 / 6.22 / 11.69 / 7.27 ms` | 单帧 GPU 执行与等完成仍占 6–12 ms |
| 温控降频 `stage 0->1` 次数 | 全程 2 次 | 全程 20 次（93–98 °C，`cpuPct=65% gpuCap=7`） | 易失冷盘热负载明显高于 `drag-01` 暖盘 |

- **剩余瓶颈与下一步方向**：
  1. **拆解 `7–11 ms` `holds` 与 `6–12 ms` GPU `fence waits`**：定位 `NativeBridgeMetalFrontend` / `metal2vulkan` 异步提交前持票据阶段及 Turnip / Adreno 735 单帧耗时热点。
  2. **核查垂直同步与撕裂感**：对比 `PianoDpu` `ctl0 flush`/锁存窗口与面板实际刷新周期（VSync/TE），排查高负载下非整周期呈像导致的观感撕裂。
