<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 120 fps 里程碑记录（Xiaomi Pad 7 Pro / muyu）

本文汇总 `muyu`（SM8635 / Adreno 735 / `3200x2136@120Hz`）从 `winF-exact0`（`92.976 fps` / `18.407%` 长帧）到锁定 120 fps 拖窗与 TestUFO 硬件加速的关键提交与实测结果。

## 关键修复与提交

| 修复项 | 提交 | 效果 / 实测证据 |
| --- | --- | --- |
| 解除 `thermal.update(basePct)` 锁死 `dom1/dom2` 65% | `f3a843b` | 允许 P/Prime 核随负载提频，是跨过 120 fps 门槛的最大突破 |
| `gov1` 降频 8 ms 去抖 + 合成活跃期保底 | `be489bb` | 消除频率频繁跳变（默认仍保持 `gov=0`，`gov=1` 可在线切换） |
| 0009 A735 `GMEM -> SYSMEM` 带宽选择 | `269c1e2` | 引入 `NATIVE_METAL_A735_BW_SYSMEM` 自适应渲染模式 |
| 默认开启 `machdep.piano_dpu_wimg_cache` | `1ba9e93` | 减少翻页逐页属性查询开销；`spot_mismatches=0` |
| `piano-dpu-clean-skip=1` + golden boot-args 固化 | `655c84f` | `dpu_work_us p50 = 14–16 µs`（`winV` 实测） |
| 合成期稳住 `dom0/dom2` | `caa4a5c` | 降低 P 核活跃合成期间的小/超大核频率抖动 |
| Turbo 退出滞后按 `turboBusyPct` 缩放 | `11f6c5b` | 消除 GPU 在 `950 MHz` 边缘的频繁跳档 |
| 0010 `ca-free-wakeup` 前置量调至 `1000 µs` | `8b1e800` | `winR2` 3× 冷启动拖窗 `119.185 / 118.387 / 117.603 fps`（`0.291–1.480%` 长帧，`74.9–76.1 °C`，`band=0`） |
| 0011 大着色器 `ir3_spill` OOM 防护 | `0083820` | 防止 `WebKit.GPU` 在大着色器 `ir3_spill` 分配 >2 GiB OOM 循环 |
| 0012 版本号 `-nospill1` + 只读缓存优先 | `1a61fe6` | 编译器版本号变更自动淘汰旧缓存；查找顺序 `seedPack -> sysCacheDir -> seedDir -> cacheDir` |
| 方案 A：Metal bundle 迁至 `/System/Library/Extensions` | `dc5d3ac` + `7bd1199` | 对标上游 `f1fe552`；`WindowServer`/`replayd`/`WebKit.GPU` 原生通过 `WebKit.GPUProcess.sb`，并 **`git revert 1367d95`** |
| 0013 图形着色器 `no-spill-guard` W64 溢出回退 | `0b3d654` | 修复冷缓存下 `WindowServer` 在 `fixed_frag_lph_cpf spec=Xghfc` 处每 22.5 s `SIGABRT` 的回归；版本号 `-nospill2` |
| 368 项 `-nospill2` 内置只读共享着色器缓存 | `2b166e8` | `winV` 删掉三个可写缓存冷启动后 `WebKit.GPU` PID `477` 180 s 不变（`pack=192/192` in `replayd`，`62/64` in `WindowServer`） |
| `machdep.muyu_gpu_turbo_busy_pct` 默认设为 `70%` | `1fdeb33` | 避免 TestUFO 锁死超压 `1100 MHz`：`118.497 / 119.998 / 120.000 fps` @ `950 MHz`（`74.5–76.5 °C`，`9258–9299 mW`，`0/30 band>0`） |

## 串行度与帧率对比

- **`winF-exact0`（基线）**：`92.976 fps`，`18.407%` 长帧；`SwapSub[N+1] - GpuRetire[N]` `p50 = +9.885 ms`，`p95 = +13.636 ms`，完全串行 `929/929 (100.0%)`。
- **`winV-drag-t30`（3 轮）**：`118.501 / 118.924 / 117.139 fps`（均值 `118.188`），`0.722 / 0.543 / 1.085%` 长帧；`SwapSub[N+1] - GpuRetire[N]` `p50 = +7.216..+7.258 ms`（`-2.64 ms`），`p95 = +10.756..+11.436 ms`（`-2.43 ms`），完全串行 `100.0%`（GPU 仅 `1.15 ms`，留有 ~7.2 ms vsync 余量），`peak_soc = 65.4–74.5 °C`，`band=0`（`0/30`）。
- **`winW-final-12g`（LKG，冷启动验收，`turbo=70` 默认，Spotlight 开启 `load1=65.7–122.7`）**：
  - ESP：`esp-c2-winW-final.img` `eecdff0dadf5a8ee2ac114dc21240122ef6f88c117b95a0cb20d1bbbb0297fa9`
  - `BOOT.BIN`（`189,320,820` B）：`ab195daa80201facb7a9e27320b60964b0c357cdf142d2eca9f7f213265e2f31`
  - 加载器：`boot-esp-persistent.img` `5afd8a7456e6a3599a3987e4935b3d056fb99ce3a954a52b99070625e6fefe56`
  - 拖窗 3 轮：`117.578 / 118.421 / 119.768 fps`（均值 `118.589`），长帧 `1.216 / 0.760 / 0.096%`（均值 `0.691%`），`dpu_work_us p50 = 14 µs`，`r3` 回稳 `soc=74.9 °C / 7567 mW / band=0`。
  - TestUFO 3 轮（`WebKit.GPU` PID `645` 全程不变）：`48.426`（加载页）/ `112.284` / `112.272 fps`（`950 MHz`，Spotlight 并发下 `soc=79.6–83.6 °C`，温控平滑进入 `band=1/2`）。

## 遗留说明与长期 TODO

- `macos_data` 上曾残留 12 月 19 日旧版 `/Library/GPUBundles/NativeAdrenoMetalV2.bundle`（`6ea8b447...`），会抢先遮蔽 `/System/Library/Extensions/`；验证期间已可逆移入 `/Library/GPUBundles/.legacy-dec19/`。
- 长期 TODO：参考 `UniXNU-sheng` 的 `stage-priming-ios-cache.py` / `stage-quartzcore-ios-cached-image.py` 在主机侧从 seed `metallib` 离线编译生成 `air-cache.nmpack`（详见 [GPU-NATIVEMETAL-V2.md](../plans/GPU-NATIVEMETAL-V2.md) 第 7 节）。
