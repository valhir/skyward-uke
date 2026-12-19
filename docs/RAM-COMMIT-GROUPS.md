# 纯 RAM 预检与分组提交清单

基于当前 git status --short -uall 生成，共 35 个已修改或未跟踪路径。本文只列候选路径，不执行 git add、git commit 或 git push。

## NativeMetal 用户态与锁文件

- userland/native-metal-v2/patches/0001-adreno735-gen71100-support.patch
- pins/native-metal-v2.lock.toml

## 仓库元数据

- .gitignore
- LICENSE
- SECURITY.md

## 内核补丁

- kernel/patches/xnu-12377.121.6/droidvm/0002-merge-our-port-diff-on-top-of-their-21-patches.patch

## 工具与离线门禁

- tools/build-support/deb_extract.py
- tools/muyu-audio-acf.py

## 引导与固件接口

- firmware/boot-manager/LinuxFdtTransplant.h

## 文档与发布清单

- README.md
- CHANGELOG.md
- docs/GPU-NATIVEMETAL-V2.md
- docs/INSTALL.md
- docs/RAM-COMMIT-GROUPS.md
- docs/known-issues.md

## 驱动与主机测试

- drivers/board/muyu/audio/MuyuAudio.h
- drivers/board/muyu/audio/PlaybackAmps.h
- drivers/board/muyu/audio/tests/audio_host.cpp
- drivers/board/muyu/audio/tests/run-host-tests.sh
- drivers/common/policy/MuyuSleep.h
- drivers/common/policy/tests/muyu_sleep_host.cpp
- drivers/common/policy/tests/run-host-tests.sh
- drivers/soc/display/NativeGopDisplay/GopPanelPower.h
- drivers/soc/display/NativeGopDisplay/NativeGopDisplay.cpp
- drivers/soc/display/NativeGopDisplay/tests/gop_host.cpp
- drivers/soc/display/PianoDpu/DpuFlip.h
- drivers/soc/display/PianoDpu/DpuRefresh.h
- drivers/soc/display/PianoDpu/DpuSlices.cpp
- drivers/soc/display/PianoDpu/tests/muyu_dpu_host.cpp
- drivers/soc/thermal/Governor.h
- drivers/soc/thermal/MuyuThermal.cpp
- drivers/soc/thermal/tests/governor_host.cpp
- drivers/soc/wifi/PianoWifi/AwdlContract.h
- drivers/soc/wifi/PianoWifi/PianoWifi80211.h
- drivers/soc/wifi/PianoWifi/tests/awdl_host.cpp
