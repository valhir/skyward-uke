# Muyu 驱动收官 · 纯 RAM 验证

## 主机准备

在仓库根目录用 Bash 执行。要求已有匹配的只读系统卷、普通只读 UFS 构建、V2 种子和信任缓存（当前 `scratch-data-nmv2-ram.img` 已内含 `NativeAdrenoMetalV2.bundle` 与 `piano-wifi-supplicant`）。预装待测应用和已核验编码的短片到易失种子，或从局域网读取。仅用临时启动，不挂载 ESP，不启用持久 Data、诊断写窗或 NVRAM 日志。旧视频包使用过 data-persist=2，本轮不能复用。`tools/build boot` 默认设置 `vm_compression_limit=655360`（4 KiB 页下 2.5 GiB，`boards/muyu/board.toml` 另在 `/defaults` 设 `kern.maxvnodes=32768`），并在同时提供 `--data-seed` 与 `--trust-cache` 时自动附加 `piano-dpu=2 piano-dpu-flip=4 piano-dpu-ubwc=2 piano-dpu-cursor=1 piano-wifi-iova=1`，显式 `--boot-arg` 可以覆盖这些值。

```bash
set -eu
metal="$HOME/muyu-build/native-metal-v2"
inputs="$HOME/muyu-inputs"
out=$(mktemp -d "$HOME/muyu-build/closeout.XXXXXX")
echo "$out"
git rev-parse HEAD
test -s "$metal/scratch-data-nmv2-ram.img"
test -s "$metal/apple-gpu-nmv2.trustcache"
tools/build collection --output "$out" --inputs "$inputs"
for run in thermal-0 thermal-9 desktop video-vt-live video-vt-vp9 split-nousb wifi-boot87-88; do
  gpu=9
  vt=0
  vp9=0
  timeout=600
  case "$run" in
    thermal-0) gpu=0 ;;
    desktop) timeout=1500 ;;
    video-vt-live) timeout=1200; vt=6 ;;
    video-vt-vp9) timeout=1200; vt=6; vp9=1 ;;
    split-nousb) timeout=600 ;;
    wifi-boot87-88) timeout=900 ;;
  esac
  extra=()
  if [ "$run" = split-nousb ]; then
    extra=(--boot-arg piano-usbhost=0 --boot-arg muyu-power=2 --boot-arg muyu-audio=192)
  elif [ "$run" = wifi-boot87-88 ]; then
    extra=(
      --boot-arg piano-wifi=8 --boot-arg piano-wifi-country=CN --boot-arg piano-wifi-cal=1
      --boot-arg piano-wifi-qmi-stock=1 --boot-arg piano-wifi-wmiinit-ext=16
      --boot-arg piano-wifi-l6pre=9892799 --boot-arg piano-wifi-l6rxsel=2
      --boot-arg piano-wifi-rxhash=2 --boot-arg piano-wifi-rxhash-postvdev=1
      --boot-arg piano-wifi-l7=7999 --boot-arg piano-wifi-defer=3
      --boot-arg piano-wifi-apple80211=1 --boot-arg piano-wifi-sheng=511
      --boot-arg piano-wifi-native-boot=1 --boot-arg piano-wifi-phy=3
    )
  fi
  tools/build boot --output "$out" --inputs "$inputs" --reset-after "$timeout" \
    --data-seed "$metal/scratch-data-nmv2-ram.img" \
    --trust-cache "$metal/apple-gpu-nmv2.trustcache" \
    --boot-arg data-persist=0 --boot-arg piano-nvram-log=0 \
    --boot-arg "sheng-gpu-power=$gpu" \
    --boot-arg muyu-cpufreq=80 --boot-arg muyu-cpufreq-mid=70 \
    --boot-arg muyu-cpufreq-prime=72 --boot-arg muyu-cpufreq-idle=15 \
    --boot-arg muyu-thermal-off=0 --boot-arg muyu-thermal-shutdown=0 \
    --boot-arg muyu-bus-dcvs=1 --boot-arg muyu-rpmh-unproxy=2 \
    --boot-arg "piano-video=$vt" --boot-arg "piano-video-vt=$((vt / 6))" \
    --boot-arg "piano-video-vp9=$vp9" \
    --boot-arg 'k27-deny-exec2=WallpaperAerials*,WallpaperVideo*,WallpaperSonoma*,WallpaperSequoia*,WallpaperDynamic*' \
    --boot-arg piano-cpuidle=3 --boot-arg muyu-touch-irq=1 \
    --boot-arg piano-dpu-smmu=3 --boot-arg piano-dpu-clean-skip=1 \
    --boot-arg piano-dpu-clean-threads=2 --boot-arg native-gop-display-flip-lossless=1 \
    "${extra[@]}"
  cp "$out/boot.img" "$out/$run.img"
  shasum -a 256 "$out/$run.img"
done
fastboot devices
```

核对设备后设置 `MUYU_SERIAL` 为目标设备序列号，每次只执行一条。每轮导出观测再复位，重新进入 fastboot。不要循环启动。

```bash
fastboot -s "$MUYU_SERIAL" boot "$out/thermal-0.img"
fastboot -s "$MUYU_SERIAL" boot "$out/thermal-9.img"
fastboot -s "$MUYU_SERIAL" boot "$out/desktop.img"
fastboot -s "$MUYU_SERIAL" boot "$out/video-vt-live.img"
fastboot -s "$MUYU_SERIAL" boot "$out/video-vt-vp9.img"
fastboot -s "$MUYU_SERIAL" boot "$out/split-nousb.img"
fastboot -s "$MUYU_SERIAL" boot "$out/wifi-boot87-88.img"
```

## 目标端只读采集

先执行 `sysctl -n kern.piano_bootargs`、`sysctl -n kern.bootargs` 与 `sysctl -n kern.maxvnodes`（当参数长度触发 `COMMAND_LINE_HEAD_CAP=896` 拆分时，`kern.bootargs` 会截断到 1024 字节以内，`kern.piano_bootargs` 才返回完整合并行），确认模式、复位秒数、`data-persist=0`、`piano-nvram-log=0`、`vm_compression_limit=655360`、`kern.maxvnodes=32768`、`piano-dpu=2`、`piano-dpu-flip=4`、`piano-dpu-ubwc=2`、`piano-dpu-cursor=1`、`piano-dpu-smmu=3`、`piano-dpu-clean-skip=1`、`piano-dpu-clean-threads=2`、`native-gop-display-flip-lossless=1`、`piano-cpuidle=3`、`muyu-touch-irq=1`、`k27-deny-exec2=...`、`piano-wifi-iova=1` 和其余参数。任何不符即停止。通过已有远程终端在主机留存输出，或拍照。下列循环在第二终端执行，Ctrl-C 停止。

```bash
while true; do
  date -u
  sysctl -n machdep.muyu_thermal
  ioreg -r -c MuyuThermal -l
  ioreg -r -n AppleSmartBattery -l | grep -E 'TelemetryValid|ExternalConnected|CurrentCapacity|Temperature'
  sleep 2
done
```

在每个场景前后采集，若 dmesg 无权限，保留可见的内核控制台输出。启动失败时优先保留完整上下文。

```bash
date -u
ioreg -r -c AGXAccelerator -l | grep -E 'MetalPluginName|IOGLBundleName|NativeSandboxGrant'
ioreg -l | grep -E 'AppleVideoToolboxParavirtualization|PianoVideo|PianoWifi'
vm_stat
sudo dmesg | grep -Ei 'Muyu|GOP|GMU|HFI|Piano|WS-Metal|SMMU|fault|timeout|panic|12910|SAE|EAPOL'
```

## 验收表

- [ ] thermal-0 / thermal-9 同亮度、供电、室温。启动 30 s 后静置、滚动、静置各 15 s。两轮均查 TSENS/EPSS 掩码 7、35 路有效、无 fallback、采样时间递增、三域请求和实测 MHz。0 要见 GPU off、合成提交与 GPU 帧事件为零，GOP 触摸仍可调频。9 要见 GMU 成功、合成计数增长。遇 HFI P6 失败单列启动失败，暂停后续 GPU 负载。
- [ ] 两轮分别亮屏、短按假息屏、唤醒各 60 s。启动前期不能误入 Park。Park 目标上限 25/20/15，禁帧升频，总线 Idle，约 1 s 仍采样。唤醒恢复交互。电量 >18% 且无低功耗限制时拔插 AC 两轮，各稳态 30 s。比对电池遥测和 PowerValid、OnAC、PowerProfile、ClampEpisodes、H/M/I、BusVoteResult 和 unproxy kr=0。只在 busy_valid=1 时判钳位。出现传感器失读、异常升温、TCS 超时或总线错误即停止，不加热试停机。
- [ ] desktop 确认 V2、gl=1 和 AppleMetalOpenGLRenderer。TestUFO 前台稳定 60 s，记录 Hz、FPS 和掉帧。Chrome 检查 chrome://gpu，分别运行 WebGL2 和 WebGPU 场景，Safari 运行 WebGPU，记录适配器与实际画面，排除软件渲染。VS Code 查看 GPU 状态，连续滚动、切窗口和缩放，检查黑屏、花屏及崩溃。
- [ ] 另计连续 10–15 分钟混合负载，建议满 15 分钟。记录起止、每分钟温度和帧率、前后及空闲后 wired 页，检查心跳、重置、卡死和持续内存增长。复位时间从启动算，余量不足单独重启。240 s 冒烟不能替代长稳。
- [ ] video 先查 VT attach result=0。QuickTime 和 Safari 各播 3840×2160 60 fps AVC、HEVC Main10 各 60 s，逐格记录 VT 硬解会话、NV12 / P010 (x420)、呈现帧率、丢帧、音画同步。前后跨关键帧拖动五次、连续 Seek 后取消或关窗并重开，查旧帧、卡死、SMMU fault、超时。缺少格式或会话证据则该项待证。用支持 VP9 的客户端确认 VT 拒绝 -12910、软件解码继续播放、再次播放 AVC 成功。只见拒绝码不能判软解通过。
- [ ] Wi-Fi 可选。仅已有易失 supplicant 时按 [Boot 88](../wifi/README.md) 核对配置，沿用本页启动方式。用 WPA2 对照和 WPA3-only AP，记录 SAE Group 19、PMF、四次握手、协商 PHY/BA/密码套件、DHCP、网关 ping、重连及双向流量。排除降级 PSK。312cac5 各项解限只计实际协商到的组合，未启用标跳过。

每轮回传 Git SHA、镜像 SHA、启动参数、UTC 操作时间线、采样和应用观测，按通过、失败、待证、跳过分别记录。可附已有 DBGC 的散列及脱敏原文，标清所属轮次。本轮关闭持久日志，旧 DBGC 不能代替现场输出。删去口令、密钥和网络标识。
