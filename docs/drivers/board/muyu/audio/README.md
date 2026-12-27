# muyu 内置扬声器与双麦克风（全双工 AudioReach + Core Audio）

[`MuyuAudioBackend`](../../../../../drivers/board/muyu/audio/backend/MuyuAudioBackend.cpp) 通过 `MuyuAdspCore` 的 GLINK 工作线程驱动 AudioReach、SoundWire 和 WCD9395，作为音频前端的 IOService 提供者，并由独立前端 kext [`MuyuAudioOutput`](../../../../../drivers/board/muyu/audio/output/MuyuAudioOutput.cpp)（`com.unixnu.driver.MuyuAudioOutput`）向 macOS Core Audio 发布内建扬声器 [`IOAudio2Device`](../../../../../drivers/board/muyu/audio/output/PianoAudioDevice.cpp)（`UID "Speaker"`）与内建双麦克风（`UID "Mic"`），支持立体声全双工。用仓库根目录运行以下命令生成私有配置，省略 --out-dir 可只查看摘要。

```sh
python3 tools/muyu-audio-acf.py <local-dump>/firmware/aw882xx_acf.bin --out-dir ../muyu-build/audio-muyu
```

生成的 MuyuAudioBank.h 包含原厂数据，仅放在私有构建目录。编译时将该目录和 drivers/board/muyu/audio 加入包含路径。生成器限定 OS4.0.4.0 固件摘要，保留每套配置中寄存器的原始顺序和各路监控块。监控块尚未实现运行时保护。配置表不能直接当作上电写入序列。

## 板级依据

原厂 live-fdt.dts 的 i2c4 指向 QUP1 SE11，基址 0x88c000，跨度 0x4000，SPI 585。用 sound-channel 索引设备，通过 pinctrl-0 对应的 IRQ 节点确定方位。

| 通道 | 地址 | DTS pinctrl 标签 | 横屏实测物理方位 | Reset GPIO | IRQ GPIO |
| --- | --- | --- | --- | --- | --- |
| 0 | 0x34 | top_left | 左上 | 30 | 47 |
| 1 | 0x35 | top_right | 左下 | 149 | 69 |
| 2 | 0x36 | bottom_right | 右上 | 123 | 31 |
| 3 | 0x37 | bottom_left | 右下 | 124 | 129 |

## Android 只读基线与 macOS 探测

原厂 dmesg 的 aw882xx_read_chipid 在 4-0034 至 4-0037 都报告 2113，监控头标注 AW88261。原厂驱动识别前调用 aw882xx_hw_reset。日志中 TX/RX 拓扑为 0x1000ff00/0x1000ff01，端口为 0x1007/0x1006，macOS 下已通过 `gpr_send_pkt` 对平并验证 `LPAIF_VA` 播放路径可用。

Android rpmsg 的 adsp_apps 下可见 spf_core:2:3、q6prm:2:7 和 audio-pkt:2:17。设备树 audio_gpr 声明 20 个 512 字节缓冲。以源端口 3、目标 APM 端口 1 发起 GET_SPF_STATE，已收到 macOS 实机应答。

启动参数 `muyu-audio` 默认 192，开启全双工。传 64 仅播放，传 0 关闭常规音频。USB Host 关闭时仍可使用全双工。

- 位 0 开启一次 ID 读取，可单用 piano-usbhost=1 muyu-audio=1。AmpBus 临时切换 GPIO44/45 为开漏模拟 I²C，读寄存器 0 后恢复引脚。BitI2c.h 来自 onepluspad-2pro-macos/drivers/soc/audio/PianoAudio/BitI2c.h。仅在总线无其他主控时启用。位 0 单独启用时不拉复位脚。成功标志为 audio I2C responded=0xf matched=0xf。
- 位 2 配合位 0 启用板级复位。muyu-audio=5 仅探测功放，7 同时开启 GPR。预检按位放行合理的 GPIO44/45 I²C mux（`<= 1`）以及 GPIO149 的 eGPIO 位（其他复位脚拒绝未知孤岛 eGPIO 占用与非 0 mux）。四路复位同时拉低 1 ms，再拉高 2 ms，释放 SDA/SCL 并确认总线空闲后才读 ID。结束时恢复引脚，复位脉冲会清除功放运行状态，仅用于启动探测。
- 位 1 需要公共 ADSP 已启动。沿用可启动 ADSP 的 USB 参数，附加 muyu-audio=2，或用 3 同时探测两项。USB 会话本身会配置 Type-C 和控制器。音频通道等待远端打开，注册后 15 秒未打开会记录超时，通道打开后允许最多 20 次 `GET_SPF_STATE` 查询。仅当 audio GPR reply 中 op=0x2001007、status=0x1、ready=1 同时成立时确认 SPF 就绪。PMIC 通道成功、通道打开或普通 ACK 均不足以证明音频服务可用。
- Stage 3 重试已确认四颗 ID 和 SPF 就绪。
- 位 6（仅播放时 `muyu-audio=64`）开启 Core Audio 内建扬声器实时播放模式（可单用，也可配合 `piano-usbhost=5/6`、`muyu-power` 或全双工 `muyu-audio=192`；传 `muyu-audio=0` 关闭）。`MuyuAudioBackend` 就绪后设置 `PlaybackTransportReady`，`MuyuAudioOutput` 发布 `IOAudio2Device`（`Speaker`，48 kHz 立体声输入在 [`SpeakerMix.h`](../../../../../drivers/board/muyu/audio/SpeakerMix.h) 按实机横屏验证槽位路由至 4 路 TDM：`slot 0/2 -> 左下 0x35 / 左上 0x34`（左声道），`slot 1/3 -> 右上 0x36 / 右下 0x37`（右声道），起播及取消静音带 96 帧 / 2 ms 线性淡入防爆音）。可用 `muyu-audio-atten` 设置 AW88261 寄存器 5 硬件衰减（默认保守值 `0x60` 即 `-12 dB`，允许调节区间 `[0x18, 0x180]` 即 `-3 dB .. -48 dB`），可用 `muyu-audio-swap-lr=1` 对调左右声道，二者均支持运行期通过 `MuyuAudioBackend` `setProperties` 动态调整。
- 主音量曲线已按 HyperOS 校准为 `-42..0 dB`，并实现独立左右声道平衡与 2 ms 平滑插值；原厂 ACF 配置 `6/10` 及 IV 运行时监控保护留作后续可选扩展。

## 2026-12-14 首次 macOS 实机探测

USB Stage 6 基线，muyu-audio=3，piano-reset-after=55。测试 ESP SHA-256 前缀 413b0d46，自动返回 Android _a 后恢复 1ace86fd 并核对全盘 SHA-256。

- ADSP 247 ms 就绪，adsp_apps up，首次 GET_SPF_STATE 的 token=1，返回 op=0x02001007 status=1 ready=1。确认 GPR 往返，尚未验证播放图和 PCM。
- AmpBus::probe 记录 GPIO44/45 ctl=0x203/0。GPIO44 的 bit 9 为 1，触发提前返回。GPIO45 尚未采样，第二个 0 是结构体初值。未改引脚，未发起 0x34～0x37 地址事务，不能判断 ACK 或芯片 ID。
- 下次先完整采集两根线的 CTL、IN、OUT 及四路复位电平，确认输出来源和总线归属，再决定如何释放线路。


## 复位探测 Stage 2

muyu-audio=7，ESP 746c7c52。GPIO44/45 均为 CTL 0x203、IO 3，GPIO30/149/123/124 的 CTL 分别为 1、0x801、1、1。GPIO149 的 eGPIO 检查导致预检退出，未发生引脚切换。此次日志中的 released SDA/SCL=0/0 为默认值。GPR token 1 仍返回 ready=1。后续日志区分预检退出与实际采样。

原厂 aw882xx_dlkm.ko 的 aw882xx_hw_reset 先写 raw 0，再写 raw 1。GPIO149 归属依据为本机设备树 aw882xx_smartpa@35 的 reset-gpio。eGPIO 输出选择参考本项目 BtBringup.h 的 GPIO156 初始化。

## Stage 3 实机重试

ESP b9eb26e8，muyu-audio=7。首次卡死后 NVRAM 与 Stage 2 完全一致，原因未定。同镜像重刷一次后取得新日志，SDA/SCL 释放后均为 1，GPIO30/149/123/124 拉高后 IO 均为 3。四个地址 0x34、0x35、0x36、0x37 均返回 0x2113，responded=0xf matched=0xf。六根 GPIO 的 CTL 和 IO 恢复读数均与初始值一致。GPR token=1 op=0x2001007 status=1 ready=1。已回 Android _a 并恢复 ESP 1ace86fd，完整 SHA-256 一致。仅一次有效成功记录，未验证长期稳定性及播放。

## 静音与测试音实机闭环（`silent1` / `silent2` / `tone1`）

- **`silent1`（`muyu-audio=14`）**：首次打开 `AR_SG_SPEAKER (0x4010)` 与 `AR_SG_PLAY (0x4001)` 播放图并在 Apps SMMU 映射 64 KiB PCM 缓冲（`bank 67 matches 3 IOVA 0x10000000 ok 1`），在 `GRAPH_START`（step 15）返回 `status=0x1`。通过 Android `gpr_send_pkt` ftrace 抓包对平后，确认原厂使用 `LPAIF_VA`（`lpaif_type=3, intf_idx=0`、`sync_mode=0`、`data_delay=1`）并修正 [`PianoAudioReach.c`](../../../../../drivers/board/muyu/audio/reach/PianoAudioReach.c)。
- **`silent2`（`muyu-audio=14`）**：`OPEN / SET_CFG / MEM_MAP / PREPARE / START` 全步 `status=0`，四路功放上电健康（`SYSST=311/311/311/311 TEMP=19/1a/1d/1d`），54 个静音 PCM 周期全部收发并无错停图（`error=0 step=-1 status=0 undo=0 sent=54 done=54 errors=0 bad=0`）。
- **`tone1`（`muyu-audio=30`）**：在 `muyu-audio=30` 下 10 个静音周期后解除功放静音输出 1 kHz 淡入淡出三角波（`play tone enabled after 10 silent completions`、`SYSST=311/311/311/311 TEMP=1b/1b/20/20`、`error=0 step=-1 status=0 undo=0 sent=54 done=54 errors=0 bad=0`）；测后已恢复原始 `macos_esp` `1ace86fd...`。

## Core Audio 驱动与实机验证（`muyu-audio=64`）

- **主机单测**：[`tests/audio_host.cpp`](../../../../../drivers/board/muyu/audio/tests/audio_host.cpp) 覆盖 `OutputVolume.h`、`SpeakerMix.h`（限幅、TDM4 正/反路由、96 帧软淡入与 `CoreAudioSessionPolicy` 调度/休眠偏移）、`AudioControl.h`、`AudioTiming.h`、`MuyuAudio.h`、`StreamMap.h` 及 `AudioSequence.c`/`PianoAudioReach.c`/`PianoGpr.c` 启停/抢占/超时序列，ASan + UBSan 全数通过（`muyu audio_host: all tests passed`）。
- **`coreaudio1` / `coreaudio2`（`muyu-audio=64`，`piano-reset-after=55`，ESP `b6d31a20...` / `bde27b1d...`）**：`./tools/build collection --persistent-data` 编译并链接 `MuyuAudioOutput`（91 个 bundle 全数就绪）后，通过 `fastboot boot` 临时引导实机验证：
  - `MuyuAudio: PCM SMMU bank 67 matches 3 IOVA 0x10000000 PA 0x8aa2ae000 bytes 65536 ok 1`
  - `PianoUsbHost: adsp: audio CoreAudio transport ready matched=0xf atten=0x60 swap=0`
  - `MuyuAudioOutput: published Speaker devices=1 stage=4`（单次发布无重复日志）
  - 完善版 `coreaudio2` 已补齐自适应 PLL 轮询等待（[`PlaybackAmps.h`](../../../../../drivers/board/muyu/audio/PlaybackAmps.h) `waitHealthy`）、快速 `StopIO -> StartIO` epoch 抢占与立即唤醒、异常停图 LPI6–9 pinmux 回收、休眠时间跳变补偿及 IORegistry 会话遥测。
  - `coreaudiod` 启动无异常、全程无 panic，55 s 后自动回到 Android `_a` 并已恢复原始 `macos_esp`（`1ace86fd9f290fe048f29134af7585a052f0a8d84e7c04eb80e38afd78cf18c7`）。
- **`interactive1`（`muyu-audio=64`，取消自动重启，ESP `33d045e8...`）**：桌面实机听音验收通过（系统设置识别 **Speaker**、正常外放且音量/静音滑块有效），测后已回 Android `_a` 并恢复原 `macos_esp` `1ace86fd...`。日志关键证据：
  - 3 次 `StartIO`（`starts=1..3`），功放健康状态 `SYSST=311/311/311/311 TEMP=1a/1b/23/24 .. 1c/1c/21/21`；
  - 第 2 次连续播放 `21,534` 周期（约 3.6 分钟，`10,336,320` 帧，覆盖音量 `0..84` 与静音切换 `UCID 1/2`）：`error=0 step=-1 status=0 undo=0 periods=21534 zero-pad=0 missing=0 max-return-us=15794 sent=21542 done=21542`；
  - 针对实测反馈“最小音量偏小”，核对 HyperOS `/odm/etc/audio_policy_engine_stream_volumes.xml` 与 `aw882xx_acf.bin`（原厂硬增益 `reg 5 = -2.125 dB` 配合数字 `-54 dB @ 10%` .. `-12 dB @ 100%`），在保持安全硬件天花板 `reg 5 = 0x60 (-12 dB)` 的前提下将 [`OutputVolume.h`](../../../../../drivers/board/muyu/audio/output/OutputVolume.h) 数字音量曲线从 `-60..0 dB` 校准为 **`-42..0 dB`**（`0.42 dB/step`，叠合硬件衰减后有效区间 `-53.6..-12 dB`）。
- **`slottest2`（`muyu-audio=62`，四路单槽顺序位置实测，ESP `335ea939...`）**：
  - 早期 `slottest1` 在 `t=23..25 s` 与 `launchd` 早期引导高峰重叠触发了 200 ms 泵超时于 `slot=1` 中止（`sent=141 done=140 error=5`）；在 [`MuyuPlayback.inc`](../../../../../drivers/board/muyu/audio/backend/MuyuPlayback.inc) 中为 `slotTest` 增加 5 秒延迟起播、1500 ms 超时与连续泵发送循环后，`slottest2` 两轮 4 槽位全部完整播放无错（`SYSST=311/311/311/311`，`play end error=0 step=-1 status=0 undo=0 sent=1110 done=1110 errors=0 bad=0`）。
  - 实机横屏（前置摄像头居中在顶部）听音确认 `slot 0 -> 1 -> 2 -> 3` 物理顺序为 **左下 → 右上 → 左上 → 右下**（从而证明仅凭 DTS 通道标签推断的 `slot 0/1=右, 2/3=左` 会导致左右变成对角线混音），据此已在 [`SpeakerMix.h`](../../../../../drivers/board/muyu/audio/SpeakerMix.h) 修正为 **左声道 = `slot 0/2`（左下 + 左上）、右声道 = `slot 1/3`（右上 + 右下）**。
- **全面健壮性与体验修复（已并入代码并完成三轮审查收尾）**：
  - **独立左右声道平衡**：[`PianoAudioDevice.cpp`](../../../../../drivers/board/muyu/audio/output/PianoAudioDevice.cpp) 与 [`AudioControl.h`](../../../../../drivers/board/muyu/audio/output/AudioControl.h) 新增输出端 `element 1 / 2`（`UCID 3 / 4`，对应 `"piano-audio-volume-left"` / `"piano-audio-volume-right"`）并接入 `MuyuPlayback` 左右独立增益，使 macOS 系统设置可原生调节左右声道平衡；
  - **平滑音量/静音插值**：[`SpeakerMix.h`](../../../../../drivers/board/muyu/audio/SpeakerMix.h) `muyu_mix_stereo_to_tdm4_smooth` 在每个 96 帧（2 ms）窗口内做逐采样线性插值，消除音量拖动“拉链声”与按静音瞬态爆音；
  - **播放中途故障恢复与重锚**：[`PianoAudioDevice.cpp`](../../../../../drivers/board/muyu/audio/output/PianoAudioDevice.cpp) `outputReady` 支持运行期 mid-stream reanchor，[`MuyuPlayback.inc`](../../../../../drivers/board/muyu/audio/backend/MuyuPlayback.inc) 区分永久性映射错误与瞬时故障（`acquire` 失败不再永久锁死 `speakerFailed`，播放中途偶发错断允许最多 3 次自动重开图并重锚 HAL 时钟；`probeCoreReady` 支持最多 5 次、间隔 2 秒重试）；
  - **休眠/唤醒与优雅退出**：[`MuyuAudioOutput.cpp`](../../../../../drivers/board/muyu/audio/output/MuyuAudioOutput.cpp) 接入 `Sm8750PowerContract`（`setPowerState`）联动 `piano_audio_devices_power` 与 `muyuAudioPower` 停图静音/唤醒重锚并清理生命周期（去除多余 `retain()`、实现 `stop()`/`free()`）；[`MuyuAdspGlink.cpp`](../../../../../drivers/soc/adsp/MuyuAdspGlink.cpp) 在 `adspThread` 退出前先做 500 ms 优雅停图回收，且空闲期修改 `muyu-audio-atten` 立即刷新 `PlaybackAudioAtten` 属性。

## 收尾总结（`device-verified`）

- **实机阶段完成度**：`silent2`（静音闭环）、`tone1`（1 kHz 测试音）、`coreaudio1/2`（Core Audio 协议与容错）、`interactive1`（桌面 21,534 周期约 3.6 分钟持续播放零丢帧）、`slottest2`（四声道单槽实机定位验证）与 `interactive2`（USB + 蓝牙 + 扬声器联动桌面引导）均已在 `<target-unit>` 实机验证。
- **审查与代码规范收口**：已补充 [`.clang-format`](../../../../../drivers/board/muyu/audio/.clang-format)、[`PROVENANCE.md`](PROVENANCE.md) 与自包含测试脚本 [`tests/run-host-tests.sh`](../../../../../drivers/board/muyu/audio/tests/run-host-tests.sh)，完成三轮并发/锁/休眠握手/退流/重锚/配置去重缺陷修复及 26 个文件无 Tab/无尾空格/`<= 132` 列规范检查；严格 C11 + C++17 ASan/UBSan 主机单测全过，XNU 27.3 持久内核集合（`afbb9d63...`，91 entries / 373 segments）零编译 warning 编过。
- **启用参数与后续可选抛光**：单独使用 `muyu-audio=64` 开启内建扬声器 Core Audio 播放（传 `muyu-audio=0` 关闭，传 `muyu-audio=192` 为全双工；可选 `muyu-audio-atten=0x60`（允许 `[0x18, 0x180]`）、`muyu-audio-swap-lr=0`；`muyu-audio=62` 专用于四槽位序自检）；后续如需继续完善，可在最新内核镜像上复测桌面左右平衡滑块与休眠唤醒听感，并按需接入原厂 ACF 配置 `6/10` 或 AW88261 IV 运行时保护。

## 内建双麦克风录音（WCD9395 + SoundWire v2 + AudioReach + Core Audio）

- **板级与硬件架构（[`boards/muyu/board.toml`](../../../../../boards/muyu/board.toml) `[audio.capture]` 与 [`capture/`](../../../../../drivers/board/muyu/audio/capture/)）**：
  - **电源与复位**：通过 `adsp_apps` VRM 投票请求 `bobb1` 与 `ldob7`（`1800 mV`），配置 LPI `GPIO 12` 复位 WCD9395，启用 LPASS `va_macro`（`0x06d44000`）、`tx_macro`（`0x06ae0000`）、`rx_macro`（`0x06ac0000`）与 LPI pinmux（`0x06e80000`）。
  - **SoundWire v2 与编解码链路**：[`SoundWire.cpp`](../../../../../drivers/board/muyu/audio/capture/SoundWire.cpp) 枚举 TX master（`0x06d30000`，UID `3`）与 RX master（`0x06ad0000`，UID `4`）上的 WCD9395（厂商 `0x0217`、器件 `0x010e`）；[`Wcd9395.cpp`](../../../../../drivers/board/muyu/audio/capture/Wcd9395.cpp) 在 `MICBIAS = 2750 mV`、`ADC = 12`、`Decimator = 24 dB` 下打通两路录音通路（`AMIC1 -> ADC1 -> TX_CH1 -> DEC0` 与 `AMIC5 -> ADC4 -> TX_CH4 -> DEC1`），并由 [`CaptureHardware.cpp`](../../../../../drivers/board/muyu/audio/capture/CaptureHardware.cpp) / [`HardwareJobs.cpp`](../../../../../drivers/board/muyu/audio/capture/HardwareJobs.cpp) 与 `MuyuAdspGlink.cpp` 的 `muyu_adsp_vrm_enable` / `Sm8750PowerContract` 休眠唤醒联动。
  - **AudioReach 与 Core Audio 隔离**：[`MuyuCapture.inc`](../../../../../drivers/board/muyu/audio/backend/MuyuCapture.inc) 使用独立于播放端 `(3, 7, AR_PORT_DATA)` 的 GPR 端口 `(AR_PORT_APM=1, AR_PORT_PRM=2, AR_PORT_DATA+1)`、256 KiB 对齐池的上半段 `32 KiB`（`IOVA 0x10038000`）DMA 缓冲以及 `16,384` 帧双声道 16-bit 环形缓冲，打开 `CODEC_DMA-LPAIF_RXTX-TX-3`（48 kHz 双声道）；[`AudioCapture.h`](../../../../../drivers/board/muyu/audio/output/AudioCapture.h) 提供 `-36..0 dB` 输入音量增益曲线与静音门控，通过 [`MuyuAudioOutput.cpp`](../../../../../drivers/board/muyu/audio/output/MuyuAudioOutput.cpp) 按 `publishedMask` 发布 `UID "Mic"`（`piano-audio-in`）。
- **启动参数（现默认 `muyu-audio=192`）**：
  - `muyu-audio=192`（默认，bit 6 + bit 7）：同时开启四扬声器播放与双麦克风录音（全双工模式；设为 `0` 完全关闭）。
  - `muyu-audio=128`：仅开启内建双麦克风 Core Audio 录音（bit 7 `0x80`）。
  - `muyu-audio-mic-test=1`：无人值守内置麦克风自测模式（不再占用 `muyu-audio=130`）。
  - `muyu-mic-adc-gain=0..31`、`muyu-mic-dec-gain=0..84`：可选启动参数及 `MuyuAudioBackend` 运行期 `setProperties` 调节 WCD9395 ADC 增益与 LPASS Decimator 数字增益（默认 `12` / `24 dB`）。
- **实机验证结果（`<target-unit>` 纯 RAM 启动）**：
  - **Stage 1/2 无人值守自测（`muyu-audio=130` 旧参数 / 现为 `muyu-audio-mic-test=1`）**：`bobb1`/`ldob7` VRM `rc=0`、Capture 图启动零欠载：`muyu mic-test: DONE returned=403 errors=0 dropped=0 frames=193440 nonzero=193251 peak=16022 clipped=0 meanSq=5305875 clkUndo=0 graphUndo=0`，`0` panic。
  - **Stage 3/4 Core Audio 全双工交互实测（`muyu-audio=192`）**：`PlaybackTransportReady` 与 `CaptureTransportReady` 同时就绪（`MuyuAudioOutput: published mask=0x3 devices=3 stage=4`）；桌面环境下 Speaker（17 次启停 `error=0 undo=0 zero-pad=0`）与 Mic（10 次启停、单次最高 `665k+` 帧、`late-periods=0`）并发工作稳定且无 panic。
- **审查、健壮性与去限制收尾**：已补齐 `HardwareJobs::cancelHardwareJobs()` 卸载同步与空指针防护、`MuyuCapture` `gAudioLock` 时序锁与唤醒重启/防空转修复、`1500 ms` 捕获泵超时、最多 3 次中流自动重连恢复（仅真正 map/PRM 不确定才锁定 `disabled`）、`captureHardwareOff()` 无论从机停流成功与否必定释放时钟与引脚、`CaptureRxAttached` 非阻塞降级记录、默认 `muyu-audio=192` 开放双麦与 `muyu-mic-adc-gain`/`muyu-mic-dec-gain` 运行期调节、`PianoAudioDevice` 输入重锚下溢修复、`MuyuMicBoard.h` 编译期不变量及 [`PROVENANCE.md`](PROVENANCE.md) 许可边界；全套风格检查、C11+C++20 主机单测及持久 KC 均已通过。

## Stage 3 纯 RAM 对照验证

使用同一 KC 的两份镜像，分别以 `piano-usbhost=6` 和 `piano-usbhost=0` 启动，保持 `muyu-audio=192`、相同的衰减和左右声道设置。在两个系统中分别运行：

```sh
sysctl -n kern.bootargs
ioreg -r -c MuyuAudioBackend -l
ioreg -r -c MuyuAudioOutput -l
```

- 确认 `PlaybackTransportReady` 和 `CaptureTransportReady` 均为真，`PublishedDirections=3`。运行期音频属性写入目标为 `MuyuAudioBackend`。
- 从低音量开始播放同一 48 kHz 左右声道分离音频，横屏确认左侧两只、右侧两只依次工作。对比静音、取消静音、暂停、续播和唤醒。
- 选 Mic 录制双通道 PCM，同时播放至少一分钟。分别检查两个通道都有非静音波形，无持续掉帧、串音异常或爆音。停止后检查 `PlaybackLastReturnedPeriods`、`CaptureReturnedPeriods`、`CaptureDroppedFIFOFrames` 和 `CaptureLastGraphError`。
- 与拆分前镜像对照时固定设备摆位、音源和外部测量麦克风增益，记录相同音量档位的各声道 RMS、频谱和削波。USB 开关对照只能检查 USB 依赖，不能单独证明音质未变。
