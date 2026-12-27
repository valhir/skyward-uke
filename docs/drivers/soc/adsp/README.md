<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# MuyuAdspCore

This library kext owns one ADSP worker, the firmware loader, IPCC interrupts, SMEM, SMP2P, QMP, RPMh and GLINK. Link it before MuyuPower and PianoUsbHost. The audio transport runs on the same worker as before. MuyuAudioOutput matches MuyuAudioBackend.

## Audio channel

[AudioChannel.h](../../../../drivers/soc/adsp/AudioChannel.h) binds one boot-lifetime backend to `adsp_apps`. The worker delivers OPEN, state and RX callbacks, merges playback and capture deadlines with PMIC, and drains audio before PMIC shutdown. Late registration replays an existing UP on the worker. The backend publishes both ready properties and sends a property-change notification. The frontend subscribes before reading the initial mask.

## PMIC channel

MuyuPower registers a boot-lifetime `MuyuPmicClient` through [Sm8750AdspContract.h](../../../../drivers/common/include/Sm8750AdspContract.h). The core opens `PMIC_RTR_ADSP_APPS` once. MuyuPower multiplexes UCSI, PAN and BATTMGR on the channel and publishes a read-only port snapshot to USB. The core passes the synchronous send function only during its service callback. Every attempt reaches the original requestSent state machine, including retries for unavailable intents. Charging cleanup runs after audio shutdown with the original 500 ms bound.

At host levels 5 and 6 the two services synchronize at the existing USB startup point, in either matching order. The survey-only path stays separate. With `piano-usbhost=0`, MuyuPower starts the worker independently after the configured power delay. With `muyu-power=0`, UCSI and audio can still use the link without starting BATTMGR.

## Shared source

Video uses FatVolume, QcomMdt and Sm8750Scm. Wi-Fi and Bluetooth use FatVolume. Each consumer compiles the shared files into its own kext and keeps its existing firmware state. See [UPSTREAM](../../../../drivers/soc/adsp/UPSTREAM) and [LICENSE](../../../../drivers/soc/adsp/LICENSE).
