# Xiaomi Pad 7 (uke, SM7675)

The device file is [`devices/uke.toml`](../devices/uke.toml). This page records what the tablet
needed and why each option is set the way it is, so the port can be maintained against later
stock builds.

Stock: HyperOS `OS4.0.4.0.XOZCNXM` (Android 17). The panel is 3200x2136 and scans landscape; the
tablet layout is the one the pages already have (`is_split()` takes it at 1163x776 dp).

## Display

- `max_refresh = 120`: the panel offers 50/60/90/120/144 Hz. Stock Android reads UBWC-compressed
  buffers, so 144 Hz costs it about 1.9 GB/s; a recovery hands the display uncompressed frames,
  and 144 Hz would need about 3.9 GB/s. The panel underruns every frame at that rate
  (`DSI: underrun` in the kernel log) and shows only the top band of the frame. 120 Hz is the
  panel's own preferred rate and does not underrun.
- `keep_scanout_on_blank = true`: neither resting the panel in its own low power mode nor turning
  the display off gives a picture back on this one - the backlight comes on with a black frame.
  The display is kept running behind a dark backlight instead.
- `max_brightness = 4095`: `panel0-backlight` runs to 4095, while the panel's device tree gives its
  normal maximum on a scale of its own, so the slider only reached about a tenth of the range.

## Touch

The panel is a Novatek NT36532 behind Xiaomi's touch layer (`xiaomi_touch` + `nt36532_touch`, both
loaded by `[modules]`, since the stock `vendor_boot` recovery module list does not carry them).
The controller hands 60x40 raw THP frames to the phone's own touch service,
`vendor.xiaomi.hw.touchfeature-service`, which decodes them against the OEM mapping; nothing is
reported on the kernel's direct-touch device once it runs.

- `[[service]]` starts that service after the modules, as the stock recovery does: it must not be
  started before the touch nodes exist (`/sys/class/touch/touch_dev/abnormal_event`), or its THP
  daemon gives up for good (`TpThpInitFail`).
- The image carries the touch service and its matching dependencies in
  `/skyward/touch`. Its private `lib64` directory is first on that service's
  library path. The recovery's key services keep their existing libraries,
  including the stock recovery's `libjsoncpp.so`. The panel firmware goes
  under `system/etc/firmware`, where the driver asks for both panel variants.
- `rotation = 270`: the controller reports portrait axes (X 0-21359, Y 0-31999) while the display
  scans landscape. 90 turns the picture out mirrored; 270 is right.
- `device = "Xiaomi Touch"` is kept as a fallback for a recovery where only the service's injected
  device reports touches.

## WLAN

A QCA6750 on **icnss2** (not the PCIe `cnss2` path), with its own processor at
`9bb00000.remoteproc-wpss`. Four things have to hold at once:

1. Something starts WPSS. The phone's own `/vendor/etc/init/init.vendor.wlan.rc` does exactly two
   writes, in this order, and `[wlan] writes` copies them: `wlan_en_delay = 1000`, then
   `wpss_boot = 1`.
2. The firmware has to be reachable. `[firmware] partition = "modem"` mounts the firmware partition
   where the phone's table mounts it and shows it at `/firmware`, whose `image` folder the
   recovery's own ueventd searches: `qca6750/wpss.mdt` and the rest are there. Do **not** mount
   modem through `[partitions] mounted`, and do not `unshadow` `/vendor/firmware` while doing this:
   either one leaves `/firmware/image` holding the vendor's own eleven files instead of the modem
   image's, and WPSS cannot be booted.
3. The driver's settings file has to be reachable. The host driver asks the firmware loader for
   `wlan/qca_cld/qca6750/WCNSS_qcom_cfg.ini`, but the stock recovery's init binds the modem image
   over `/vendor/firmware`, which hides the vendor partition's copy. `[wlan] firmware` places it in
   the loader's first folder, `/etc/firmware`, from `/vendor/etc/wifi/qca6750/WCNSS_qcom_cfg.ini`.
   A partition may not be named here: `vendor` is a logical partition in super, and mounting it by
   name fails with ENOENT - the file is read from the running recovery's own mount instead.
4. It only works from a cold boot: reloading `icnss2` after the fact does not bring the firmware
   handshake back, so any change here has to be checked across a reboot.

The factory address the installed system uses is in the persist partition
(`/mnt/vendor/persist/wlan/wlan_mac.bin`); `[wlan] firmware`
places it in the loader's folder as well, so the recovery's `wlan0` carries the same address as
Android's (whose per-network address is randomised). A mount name is not used for it: `persist` is
already mounted, and naming it here makes the mount fail with EBUSY and takes the whole bring-up
down with it.

`icnss2_qmi: DMS QMI connection not established` appears on the phone's own system too, twice, and
the WLAN comes up anyway: this is the Wi-Fi-only tablet without a modem subsystem, and DMS is not
there at all. It is not the reason a bring-up fails; a missing settings file (the host driver's
probe returning -1) and a WPSS nobody started are.

The running kernel's release directory on `system_dlkm` contains
`kernel/net/rfkill/rfkill.ko`. The loader uses the path in `modules.dep`,
and can find dependencies across partitions as in upstream PR #117.

## Windows in the other slot

Windows on this tablet is installed beside Android: slot B holds the Mu-Silicium UEFI payload as
its boot image (a kernel of about 2 MB where Android's is 30 MB), and the system itself lives on
the `esp` and `win` partitions. `[other_slot]` has the dual boot page list it and switch to it by
the boot control's own choice of slot, both ways, without writing any boot image - the page's own
switch would write the installed system's boot set into slot B and destroy the UEFI payload.

Note that a recovery is not reachable while slot B starts: the bootloader there starts the UEFI
payload and never looks at the recovery partition, so coming back from Windows means the Windows
side's own switch, or `fastboot set_active a`.

## Packing

Build on Linux or inside WSL's Linux filesystem, with Rust (per
`rust-toolchain.toml`), cargo-ndk, Android NDK r29, and `lz4` on PATH.
Put the matching stock `recovery.img` and the touch files from the same
device firmware in local storage. The expected touch filenames are listed
in the build script. Use the file contents from the matching stock
service, libraries and firmware. If extracting the touchscreen AIDL
library under the name `vendor.xiaomi.hw.touchfeature-V1-ndk.so`, use the
`_platform.so` filename in the input directory as required by the HAL.

```sh
export ANDROID_NDK_HOME=/path/to/android-ndk-r29
SKYWARD_BUILDER="Your build attribution" scripts/build-uke.sh \
  /path/to/recovery.img /path/to/touch-inputs /path/to/output
```

The script checks the stock image, builds and packs recovery, then writes a
checksum, ramdisk listing, and build manifest next to the image. The
attribution appears on the recovery's About page. The standard CI build skips
`uke` because this device requires stock touch files beyond `recovery.img`.

Skyward is maintained upstream by [kirklin](https://github.com/kirklin/skyward).
This port incorporates [wangmxy-design's Pad 7 work](https://github.com/bozibz/muyu)
and follow-up compatibility work in this fork.
