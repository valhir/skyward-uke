#!/usr/bin/env bash
# Build Skyward for the Xiaomi Pad 7 from local stock recovery and touch files.
set -euo pipefail

if (( $# != 3 )); then
  printf 'Usage: SKYWARD_BUILDER=<name> %s <stock-recovery.img> <touch-input-dir> <out-dir>\n' "$0" >&2
  exit 2
fi
: "${SKYWARD_BUILDER:?Set SKYWARD_BUILDER to the actual build attribution}"
export SKYWARD_BUILDER

stock=$(realpath -- "$1")
inputs=$(realpath -- "$2")
mkdir -p -- "$3"
out=$(realpath -- "$3")
cd -- "$(dirname -- "$0")/.."

config=devices/uke.toml
stock_hash=$(sed -n 's/^recovery = "\(.*\)"$/\1/p' "$config")
stock_version=$(sed -n 's/^version = "\(.*\)"$/\1/p' "$config")
printf '%s  %s\n' "$stock_hash" "$stock" | sha256sum -c -

hal=vendor.xiaomi.hw.touchfeature-service
touch_libs=(
  libandroidicu.so libicui18n.so libicuuc.so libxml2.so libc++.so
  vendor.xiaomi.hw.touchfeature-V1-ndk_platform.so libmisight.so
  android.frameworks.sensorservice@1.0.so android.hardware.sensors@2.0.so
  android.hardware.sensors@1.0.so libtouchreport.so libtouchsensor.so
  libtensorflowlite_touch_c.so
)
touch_firmware=(novatek_nt36532_o82_fw_csot.bin novatek_nt36532_o82_fw_tm.bin)
for name in "$hal" "${touch_libs[@]}" "${touch_firmware[@]}"; do
  if [[ ! -s "$inputs/$name" ]]; then
    printf 'Missing input: %s\n' "$inputs/$name" >&2
    exit 1
  fi
done

cargo ndk -t arm64-v8a --platform 30 build --locked --release -p skyward --target-dir target/android
RUSTFLAGS="-C target-feature=+crt-static" \
  cargo ndk -t arm64-v8a --platform 30 build --locked --release \
  -p skyward-system-init --target-dir target/system-init
cargo build --locked --release -p skyward-pack --target-dir target/host

temp=$(mktemp -d "$out/.uke-build.XXXXXX")
trap 'rm -rf -- "$temp"' EXIT
install -m 0755 -- "$inputs/$hal" "$temp/$hal"
extras=(--add "$temp/$hal:skyward/touch/$hal")
for name in "${touch_libs[@]}"; do
  extras+=(--add "$inputs/$name:skyward/touch/lib64/$name")
done
for name in "${touch_firmware[@]}"; do
  extras+=(--add "$inputs/$name:system/etc/firmware/$name")
done

commit=$(git rev-parse HEAD)
name="skyward-uke-$stock_version-$(git rev-parse --short HEAD).img"
pack=target/host/release/skyward-pack
binary=target/android/aarch64-linux-android/release/skyward
"$pack" recovery \
  --stock "$stock" --binary "$binary" \
  --system-init target/system-init/aarch64-linux-android/release/system-init \
  --config "$config" --font resources/fonts/MiSansVF.ttf \
  --mono resources/fonts/KirkMono-Regular.ttf --mono-license resources/fonts/KirkMono-OFL.txt \
  "${extras[@]}" --out "$temp/$name"

"$pack" list "$temp/$name" > "$temp/$name.ramdisk.txt"
"$pack" cat "$temp/$name" skyward/device.toml | cmp "$config" -
"$pack" cat "$temp/$name" system/bin/recovery | cmp "$binary" -
{
  printf 'Builder: %s\nSource commit: %s\nStock recovery SHA-256: %s\n' "$SKYWARD_BUILDER" "$commit" "$stock_hash"
  printf 'Rust: %s\n' "$(rustc --version)"
  if [[ -n "${ANDROID_NDK_HOME:-}" && -f "$ANDROID_NDK_HOME/source.properties" ]]; then
    grep '^Pkg.Revision' "$ANDROID_NDK_HOME/source.properties"
  fi
  (cd -- "$inputs" && sha256sum -- "$hal" "${touch_libs[@]}" "${touch_firmware[@]}")
} > "$temp/$name.build.txt"
(cd -- "$temp" && sha256sum -- "$name" > "$name.sha256")
mv -- "$temp/$name"{,.sha256,.ramdisk.txt,.build.txt} "$out"
(cd -- "$out" && sha256sum -c "$name.sha256")
