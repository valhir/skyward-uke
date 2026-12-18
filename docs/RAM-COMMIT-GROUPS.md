# 纯 RAM 预检与分组提交清单

基于当前 git status --short -uall 生成，共 246 个已修改或未跟踪路径。开始审计前已有大量未提交改动。本清单不代表这些内容已审阅或已提交。提交前逐组复核暂存差异，并排除私有输入、Apple 二进制、厂商固件和无关改动。

本文只列候选路径，不执行 git add、git commit 或 git push。

## CI、社区入口与项目规则（12 项）

建议作为单独主题复核。候选路径如下。

- .github/ISSUE_TEMPLATE/boot-report.yml
- .github/ISSUE_TEMPLATE/build-problem.yml
- .github/ISSUE_TEMPLATE/config.yml
- .github/ISSUE_TEMPLATE/device-report.yml
- .github/dependabot.yml
- .github/workflows/checks.yml
- .github/workflows/dependencies.yml
- AGENTS.md
- CONTRIBUTING.md
- LICENSE
- NOTICE
- SECURITY.md

## 项目说明与审计文档（18 项）

建议作为单独主题复核。候选路径如下。

- CHANGELOG.md
- README.md
- docs/BUILDING.md
- docs/CONFIG-DRIFT-AUDIT.md
- docs/DAILY-ECOSYSTEM-GAP.md
- docs/INSTALL.md
- docs/KEYSTORE-RAM-CHECK.md
- docs/MIXED-PAGES-AUDIT.md
- docs/NAMING-CLEANUP.md
- docs/P0-AUDIT.md
- docs/PATCH-WATCHDOG-AUDIT.md
- docs/PERSIST-SAFETY-CONTRACT.md
- docs/RAM-COMMIT-GROUPS.md
- docs/RAM-REPORTS.md
- docs/UPGRADE-PLAN.md
- docs/boot-args.md
- docs/known-issues.md
- docs/wifi/wifi-history.toml

## 板级配置与启动链（5 项）

建议作为单独主题复核。候选路径如下。

- boards/muyu/board.toml
- boot/darwin/DarwinBoot/DarwinBoot.c
- boot/darwin/DarwinBoot/Entry.S
- boot/darwin/DarwinLoader.c
- boot/diagnostic/entry.S

## 固件适配（8 项）

建议作为单独主题复核。候选路径如下。

- firmware/boot-manager/ButtonsLogic.h
- firmware/boot-manager/ErhaiBootBridge.c
- firmware/boot-manager/ErhaiButtonsDxe.c
- firmware/boot-manager/LinuxFdtTransplant.h
- firmware/boot-manager/UniXNULaunchDxe.c
- firmware/diagnostic/Checkpoint.h
- firmware/ufs-loader/EspVolume.c
- firmware/ufs-loader/Transport.c

## 驱动：板级与公共组件（27 项）

建议作为单独主题复核。候选路径如下。

- drivers/board/muyu/audio/BitI2c.h
- drivers/board/muyu/audio/backend/MuyuAudioBackend.cpp
- drivers/board/muyu/audio/capture/CaptureHardware.cpp
- drivers/board/muyu/audio/capture/SoundWire.cpp
- drivers/board/muyu/audio/output/PianoAudioDevice.cpp
- drivers/board/muyu/backlight/MuyuBacklight.cpp
- drivers/board/muyu/input/PianoInput.cpp
- drivers/board/muyu/input/PianoInput.json
- drivers/board/muyu/touch/MuyuTouch.cpp
- drivers/board/muyu/touch/MuyuTouch.json
- drivers/common/block-io/BlockIOQueue.h
- drivers/common/block-io/tests/run-host-tests.sh
- drivers/common/include/CmdDb.h
- drivers/common/include/PianoDisplayFollow.h
- drivers/common/include/PianoPerfInput.h
- drivers/common/include/PianoScmLock.h
- drivers/common/include/PianoSharedI2cLock.h
- drivers/common/include/PianoSpmi.h
- drivers/common/network/PianoNullEthernet/PianoNullEthernet.cpp
- drivers/common/platform/KeyStoreStandIn.cpp
- drivers/common/platform/tests/keystore.cpp
- drivers/common/policy/PianoPolicy.cpp
- drivers/common/ramblock/DirectConcurrent.h
- drivers/common/ramblock/NativeRamBlock.cpp
- drivers/common/ramblock/VolatilePool.h
- drivers/common/smmu/DramStage1.h
- drivers/common/smmu/tests/dram_stage1.cpp

## 驱动：ADSP、蓝牙与电源（18 项）

建议作为单独主题复核。候选路径如下。

- drivers/soc/adsp/FatVolume.c
- drivers/soc/adsp/MuyuAdspGlink.cpp
- drivers/soc/adsp/QcomGlink.c
- drivers/soc/adsp/QcomGlink.h
- drivers/soc/adsp/QcomMdt.c
- drivers/soc/adsp/QcomQmp.c
- drivers/soc/adsp/QcomSmem.c
- drivers/soc/adsp/tests/adsp_parsers_host.cpp
- drivers/soc/adsp/tests/run-host-tests.sh
- drivers/soc/bluetooth/BtHw.h
- drivers/soc/bluetooth/ErhaiBtHciShim.h
- drivers/soc/bluetooth/QbtTty.c
- drivers/soc/bluetooth/Sm8750Bluetooth.cpp
- drivers/soc/bluetooth/qbt_transport.h
- drivers/soc/bluetooth/tests/h4_decoder_replay.cpp
- drivers/soc/bluetooth/tests/hci_shim.cpp
- drivers/soc/power/protocol/BatteryBattmgr.c
- drivers/soc/power/tests/battmgr_host.cpp

## 驱动：显示、GPU 与帧跟踪（33 项）

建议作为单独主题复核。候选路径如下。

- drivers/soc/display/NativeGopDisplay/GopCompose.h
- drivers/soc/display/NativeGopDisplay/NativeGopDisplay.cpp
- drivers/soc/display/NativeGopDisplay/tests/gop_host.cpp
- drivers/soc/display/PianoDpu/DpuCold.h
- drivers/soc/display/PianoDpu/DpuFlip.cpp
- drivers/soc/display/PianoDpu/DpuFlip.h
- drivers/soc/display/PianoDpu/DpuPanel.h
- drivers/soc/display/PianoDpu/DpuRefresh.h
- drivers/soc/display/PianoDpu/DpuSliceArgs.h
- drivers/soc/display/PianoDpu/DpuSlices.cpp
- drivers/soc/display/PianoDpu/DpuSlices.h
- drivers/soc/display/PianoDpu/DpuSurvey.h
- drivers/soc/display/PianoTouch/PianoTouchClient.h
- drivers/soc/frametrace/FrameTrace.h
- drivers/soc/gpu/drivers/Adreno740/NativeAdrenoBoard.cpp
- drivers/soc/gpu/drivers/Adreno740/NativeAdrenoBoard.h
- drivers/soc/gpu/drivers/Adreno740/NativeAdrenoGmuService.cpp
- drivers/soc/gpu/drivers/Adreno740/NativeAdrenoHandleIndex.h
- drivers/soc/gpu/drivers/Adreno740/NativeAdrenoMemory.cpp
- drivers/soc/gpu/drivers/Adreno740/NativeAdrenoPublish.cpp
- drivers/soc/gpu/drivers/Adreno740/NativeAdrenoService.cpp
- drivers/soc/gpu/drivers/Adreno740/NativeAdrenoSmmuService.cpp
- drivers/soc/gpu/drivers/Adreno740/NativeAdrenoSubmit.cpp
- drivers/soc/gpu/drivers/Adreno740/NativeAdrenoSubmit.h
- drivers/soc/gpu/drivers/Adreno740/NativeAdrenoUserClient.cpp
- drivers/soc/gpu/drivers/Adreno740/NativeAdrenoVm.cpp
- drivers/soc/gpu/drivers/Adreno740/NativeGpuThreadTargets.h
- drivers/soc/gpu/drivers/Adreno740/ORIGIN.toml
- drivers/soc/gpu/include/PianoExtraRamSysctl.h
- drivers/soc/gpu/include/tests/gpu_display_adversarial_host.cpp
- drivers/soc/gpu/include/tests/run.sh
- drivers/soc/gpu/macos/MuyuGpu.cpp
- drivers/soc/gpu/package/GpuPowerProbe.cpp

## 驱动：热管理、UFS 与 USB（16 项）

建议作为单独主题复核。候选路径如下。

- drivers/soc/thermal/Governor.h
- drivers/soc/thermal/MuyuThermal.cpp
- drivers/soc/thermal/MuyuThermalGuard.h
- drivers/soc/thermal/README.md
- drivers/soc/thermal/tests/governor_host.cpp
- drivers/soc/thermal/tests/muyu_thermal_host.cpp
- drivers/soc/ufs/NativeUfs.cpp
- drivers/soc/ufs/RootCommands.h
- drivers/soc/ufs/RootPower.h
- drivers/soc/ufs/UfsAsyncQueue.h
- drivers/soc/usb/host/PianoDwc3/PianoDwc3.cpp
- drivers/soc/usb/host/PianoDwc3/PianoUsbNet.cpp
- drivers/soc/usb/host/PianoDwc3/UsbMmio.inc
- drivers/soc/usb/host/PianoUsbHost/PianoUsbHost.cpp
- drivers/soc/usb/host/board-header.py
- drivers/soc/usb/host/common/PianoIrq.h

## 驱动：视频与 Wi-Fi（21 项）

建议作为单独主题复核。候选路径如下。

- drivers/soc/video/PianoVideo/PianoVideo.cpp
- drivers/soc/video/PianoVideo/VideoDirectMode.h
- drivers/soc/video/PianoVideo/tests/upgrade_4k_host.cpp
- drivers/soc/video/PianoVideo/vt/PianoVideoVTHost.cpp
- drivers/soc/wifi/PianoWifi/PianoWifi.cpp
- drivers/soc/wifi/PianoWifi/PianoWifi80211.h
- drivers/soc/wifi/PianoWifi/PianoWifi80211Uc.h
- drivers/soc/wifi/PianoWifi/PianoWifiEthernet.cpp
- drivers/soc/wifi/PianoWifi/WifiBa.h
- drivers/soc/wifi/PianoWifi/WifiCe.h
- drivers/soc/wifi/PianoWifi/WifiChannels.h
- drivers/soc/wifi/PianoWifi/WifiDot11.h
- drivers/soc/wifi/PianoWifi/WifiPbl.h
- drivers/soc/wifi/PianoWifi/WifiProfileFile.c
- drivers/soc/wifi/PianoWifi/WifiQrtr.c
- drivers/soc/wifi/PianoWifi/WifiQrtr.h
- drivers/soc/wifi/PianoWifi/WifiSmmuWindow.h
- drivers/soc/wifi/PianoWifi/WifiSta.h
- drivers/soc/wifi/PianoWifi/WifiSurvey.h
- drivers/soc/wifi/PianoWifi/WifiWlfw.h
- drivers/soc/wifi/PianoWifi/tests/net_host.cpp

## 镜像与 APFS（10 项）

建议作为单独主题复核。候选路径如下。

- image/apfs_vm.py
- image/assemble_root.py
- image/patches/apfsprogs-root-owner.patch
- image/patches/apfsprogs-root-owner.patch.license
- image/patches/apfsprogs/0001-apfsck-weird-compressed-metadata.patch
- image/patches/apfsprogs/0001-apfsck-weird-compressed-metadata.patch.license
- image/patches/linux-apfs-rw-archive-flags.patch
- image/patches/linux-apfs-rw-archive-flags.patch.license
- image/patches/linux-apfs-rw-user-data-block-counters.patch
- image/patches/linux-apfs-rw-user-data-block-counters.patch.license

## 内核补丁及索引（5 项）

建议作为单独主题复核。候选路径如下。

- kernel/patches/xnu-12377.121.6/CLASSIFICATION.toml
- kernel/patches/xnu-12377.121.6/README.md
- kernel/patches/xnu-12377.121.6/local/muyu-deep-audit-fixes.patch
- kernel/patches/xnu-12377.121.6/local/muyu-sm8635-pm-audit-fixes.patch
- kernel/patches/xnu-12377.121.6/series

## 锁文件与移植台账（5 项）

建议作为单独主题复核。候选路径如下。

- pins/firmware.lock.toml
- pins/image-tools.lock.toml
- pins/kernel-build.lock.toml
- pins/native-metal-v2.lock.toml
- porting.toml

## 构建系统与离线工具（64 项）

建议作为单独主题复核。候选路径如下。

- tools/apple_aea.py
- tools/boot-build-kc.py
- tools/boot-hook.py
- tools/build
- tools/build-muyu-volumes.sh
- tools/build-native-metal-v2.py
- tools/build-support/collection.py
- tools/build-support/deb_extract.py
- tools/build-support/drivers.py
- tools/build-support/kdk-headers.py
- tools/build-support/kernel.py
- tools/build-support/product_cache.py
- tools/build-support/volumes.py
- tools/check-boot-args.py
- tools/check-commit-groups.py
- tools/check-doc-links.py
- tools/check-host.sh
- tools/check-licenses.py
- tools/check-page-assumptions.py
- tools/check-patch-series.py
- tools/check-persist-plan.py
- tools/check-pins.py
- tools/check-porting.py
- tools/check-repo-integrity.py
- tools/fetch-inputs.py
- tools/gen-status.py
- tools/host-tests.py
- tools/k273/compact-kc-linkedit.py
- tools/muyu-audio-acf.py
- tools/muyu-memory.py
- tools/offline_models/audio_protection_model.py
- tools/offline_models/cross_subsystem_sleep_model.py
- tools/offline_models/dpu_slices_model.py
- tools/offline_models/peripherals_usb_dp_cam_model.py
- tools/offline_models/repro_cli_bootmenu_model.py
- tools/offline_models/sleep_model.py
- tools/offline_models/tablet_ux_model.py
- tools/offline_models/test_audio_protection_model.py
- tools/offline_models/test_core_models.py
- tools/offline_models/test_cross_subsystem_sleep_model.py
- tools/offline_models/test_dpu_slices_model.py
- tools/offline_models/test_peripherals_usb_dp_cam_model.py
- tools/offline_models/test_repro_cli_bootmenu_model.py
- tools/offline_models/test_tablet_ux_model.py
- tools/offline_models/test_video_metal_budget_model.py
- tools/offline_models/test_wifi_awdl_model.py
- tools/offline_models/thermal_rtc_pd_model.py
- tools/offline_models/video_metal_budget_model.py
- tools/offline_models/wifi_awdl_model.py
- tools/privacy-scan.py
- tools/stage-metal-seed.py
- tools/test-ram-regression.py
- tools/wifi/boot/wifi-boot-matrix.py
- tools/wifi/boot/wifi-boot77-9diffs-xref.py
- tools/wifi/boot/wifi-boot79-r2tp-lag-xref.py
- tools/wifi/boot/wifi-boot79b-offline-closure-xref.py
- tools/wifi/boot/wifi-boot85-prep-compare.py
- tools/wifi/firmware/wifi-flow-audit.py
- tools/wifi/firmware/wifi-l7-join-audit.py
- tools/wifi/firmware/wifi-q6dump-compare.py
- tools/wifi/qwz/wifi-qwz-rxdma.py
- tools/wifi/rxdma/wifi-rxdma-ctl-xref.py
- tools/wifi/rxdma/wifi-rxdma-hwcfg.py
- tools/wifi/rxdma/wifi-rxdma-hwio-compare.py

## NativeMetal V2（4 项）

建议作为单独主题复核。候选路径如下。

- userland/native-metal-v2/patches/0001-adreno735-gen71100-support.patch
- userland/native-metal-v2/patches/0003-a735-ws-telemetry-and-build-parity.patch
- userland/native-metal-v2/patches/0004-muyu-ubwc4-scanout-support.patch
- userland/native-metal-v2/patches/0005-a735-unlock-gmem-vsc-msaa-ubwc.patch
