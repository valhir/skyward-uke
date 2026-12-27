<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# MuyuCore Configuration (`EFI/DARWIN/config.plist`)

MuyuCore Step 1 gives Xiaomi Pad 7 Pro (`muyu`) an OpenCore-style XML `config.plist` read by
`DarwinLoader` ([`boot/darwin/DarwinLoader.c`](../../boot/darwin/DarwinLoader.c) and
[`boot/darwin/muyu/MuyuCore.c`](../../boot/darwin/muyu/MuyuCore.c)) directly from the ESP
(`EFI/DARWIN/config.plist`) before handing off to XNU. **No driver changes are required.**

## Boot Behavior & Fallback

1. On boot, `DarwinLoader` loads `EFI/DARWIN/config.plist` (max `256 KiB`).
2. If the file is missing, unreadable, oversized, or malformed/corrupt, `DarwinLoader` falls
   back gracefully to built-in defaults (`fallback_used=1`) without aborting boot and logs the
   reason to the `DBGC` mailbox.
3. Applied summary is written to IORegistry at `/chosen/muyucore-applied` and emitted as a
   concise `DBGC` checkpoint line:
   ```text
   DarwinBoot muyucore cfg=plist profile=Performance ba=+0/~0 nv=+0/-0 kp=0/0 kb=0/0 dpr=0/0 pi=idbin dp=0 kv=24.6.0
   ```
   Identity values (`ECID`, `ROM`, `Serial`, `MLB`) are never printed.

## Golden Baseline Migration

`boards/muyu/Sample.plist` is the single source of truth for golden boot-args
(`winN-final-12g-27ff`), migrated from `boards/muyu/boot-args-golden.toml`.
`tools/checks/check-boot-args-golden.py` and `tools/build --boot-recipe golden` read
`boards/muyu/Sample.plist` directly.

## Precedence Rules

### `boot-args` merge order

1. `BOOT.BIN` `CommandLine` head + `/chosen/piano-boot-args` tail
2. `NVRAM.Add.7C436110-AB2A-4BBB-A880-FE41995C9F82.boot-args` (only when `config.plist` loaded)
3. Active `Misc.Profiles.<Profile>.BootArgs` (only when `config.plist` loaded)
4. One-shot `Request->BootArgs` passed from boot manager

Same key replaces in place; new keys append; duplicate keys collapse (last wins).
`piano-boot-args` is reserved for the ADT tail and rejected if supplied inside a token list.
After merging, tokens are split into `CommandLine` head (`<= 895` ASCII bytes) and
`/chosen/piano-boot-args` tail (`<= 4095` merged bytes total).

### Identity (`PlatformInfo` vs `IDENTITY.BIN`)

- If `config.plist` provides valid field(s) under `PlatformInfo.Generic`, those values replace
  `EFI/DARWIN/IDENTITY.BIN` (`pi=plist`).
- If `config.plist` is absent, corrupt, or leaves `PlatformInfo.Generic` empty, `DarwinLoader`
  falls back to `EFI/DARWIN/IDENTITY.BIN` (`pi=idbin`).

## Complete Schema Reference

All keys introduced by MuyuCore Step 1 start with `device_verified = false` until confirmed on
real SM8635 hardware.

### `DeviceProperties.Add`

Injects typed properties directly into the Apple Device Tree (ADT) by node path before handing off
to XNU. Missing intermediate or leaf nodes are created automatically under existing ancestors with
a NUL-terminated `name` property. Each entry is atomic: invalid paths, reserved `name` keys, or
ADT space exhaustion leave the tree untouched for that entry and record a diagnostic checkpoint.

Value encoding in the ADT:

- `string`: UTF-8/ASCII bytes including trailing NUL (`<= 127` bytes) — do **not** use `<string>` for numeric properties; use `<integer>` so ADT consumers decode canonical LE integers unambiguously
- `integer`: 4-byte little-endian `uint32_t` (or 8-byte LE `uint64_t` if `> UINT32_MAX`)
- `bool`: 4-byte little-endian `uint32_t` (`0` or `1`)
- `data`: raw bytes (`<= 128` bytes)

Reserved `/chosen` keys (`Misc.Debug.DevProxy`, `devproxy`, `muyucore-applied`) and `name` on any
node are rejected (`invalid-key`) to prevent `DeviceProperties.Add` from bypassing `Misc.Debug`
gates or spoofing loader metadata.

| Key | Type | Default | Valid Range / Values | Target Consumer | Device Verified |
| --- | --- | --- | --- | --- | --- |
| `DeviceProperties.Add.<path>.<key>` | `string` / `data` / `integer` / `bool` | Empty (`{}`) | Path starts with `/`, segments `1..31` ASCII chars, depth `<= 32`; key `1..31` ASCII chars (`!= "name"`); max `64` entries total | `DarwinLoader` -> ADT -> `MuyuConfig::get` | `false` |

### `NVRAM`

| Key | Type | Default | Valid Range / Values | Target Consumer | Device Verified |
| --- | --- | --- | --- | --- | --- |
| `NVRAM.Add.<GUID>.<key>` | `string` / `data` / `integer` / `bool` | Empty (golden `boot-args` in `Sample.plist`) | Valid UUID GUID; key non-empty without `=` | `/chosen/nvram-proxy-data` (`macos_nvram`) | `false` |
| `NVRAM.Add.7C436110-AB2A-4BBB-A880-FE41995C9F82.boot-args` | `string` | Golden `winN-final-12g-27ff` in `Sample.plist` | ASCII tokens, `<= 4095` B, no duplicates, no `piano-boot-args` | `args->CommandLine` + `/chosen/piano-boot-args` | `false` |
| `NVRAM.Delete.<GUID>` | `array<string>` | `[]` | Valid UUID GUID; non-empty variable names | `/chosen/nvram-proxy-data` (`macos_nvram`) — runs before `Add` | `false` |

### `Kernel.Block`

Disables specified kexts at boot in the loaded KC's `__PRELINK_INFO,__info` XML (zero-delta
in-place key rename of `IOKitPersonalities` / `IOKitPersonalities_arm64e` to
`MuyuBlocked_IOKitP` / `MuyuBlocked_IOKitP_arm64e`, preserving XML validity and Mach-O offsets).

| Key | Type | Default | Valid Range / Values | Target Consumer | Device Verified |
| --- | --- | --- | --- | --- | --- |
| `Kernel.Block[].Identifier` | `string` | *(required)* | Non-empty bundle identifier | `DarwinLoader` / `__PRELINK_INFO` | `false` |
| `Kernel.Block[].Arch` | `string` | `"Any"` | `""`, `"Any"`, `"arm64"`, `"arm64e"`, `"x86_64"` (skips non-ARM) | `DarwinLoader` | `false` |
| `Kernel.Block[].Comment` | `string` | `""` | Free-form ASCII | `DBGC` log | `false` |
| `Kernel.Block[].Enabled` | `bool` | `false` | `true` / `false` | `DarwinLoader` | `false` |
| `Kernel.Block[].MinKernel` | `string` | `""` | `""` or `X.Y.Z` (`0..255` each) | `DarwinLoader` | `false` |
| `Kernel.Block[].MaxKernel` | `string` | `""` | `""` or `X.Y.Z` (`0..255` each) | `DarwinLoader` | `false` |
| `Kernel.Block[].Strategy` | `string` | `"Disable"` | `"Disable"` \| `"Exclude"` | `DarwinLoader` | `false` |

### `Kernel.Patch`

Applies OpenCore-compatible binary patches to the loaded kernel collection RAM copy prior to
handoff. Failing or non-matching entries are skipped safely and logged to `DBGC`.

| Key | Type | Default | Valid Range / Values | Target Consumer | Device Verified |
| --- | --- | --- | --- | --- | --- |
| `Kernel.Patch[].Identifier` | `string` | *(required)* | `"kernel"`, `"com.apple.kernel"`, or kext `LC_FILESET_ENTRY` ID | `DarwinLoader` | `false` |
| `Kernel.Patch[].Base` | `string` | `""` | `""`, `"SEG,SECT"` (e.g. `__TEXT_EXEC,__text`), or symbol name (`LC_SYMTAB`) | `DarwinLoader` | `false` |
| `Kernel.Patch[].Find` | `data` | `b""` | `0..64` bytes (empty allowed with `Base` for direct patch) | `DarwinLoader` | `false` |
| `Kernel.Patch[].Replace` | `data` | *(required)* | `1..64` bytes; length must match `Find` if `Find` non-empty | `DarwinLoader` | `false` |
| `Kernel.Patch[].Mask` | `data` | `b""` | Empty or length == `Find`; matches `(byte & mask) == (find & mask)` | `DarwinLoader` | `false` |
| `Kernel.Patch[].ReplaceMask` | `data` | `b""` | Empty or length == `Replace`; writes `(byte & ~rm) \| (rep & rm)` | `DarwinLoader` | `false` |
| `Kernel.Patch[].Count` | `integer` | `0` | `>= 0` (`0` = replace all matches) | `DarwinLoader` | `false` |
| `Kernel.Patch[].Limit` | `integer` | `0` | `>= 0` bytes (`0` = full target region) | `DarwinLoader` | `false` |
| `Kernel.Patch[].Skip` | `integer` | `0` | `>= 0` (skip first N matches) | `DarwinLoader` | `false` |
| `Kernel.Patch[].MinKernel` | `string` | `""` | `""` or `X.Y.Z` (`0..255` each) | `DarwinLoader` | `false` |
| `Kernel.Patch[].MaxKernel` | `string` | `""` | `""` or `X.Y.Z` (`0..255` each) | `DarwinLoader` | `false` |
| `Kernel.Patch[].Enabled` | `bool` | `false` | `true` / `false` | `DarwinLoader` | `false` |
| `Kernel.Patch[].Comment` | `string` | `""` | Free-form ASCII | `DBGC` log | `false` |
| `Kernel.Patch[].Arch` | `string` | `"Any"` | `""`, `"Any"`, `"arm64"`, `"arm64e"`, `"x86_64"` | `DarwinLoader` | `false` |

### `Misc.Boot`

| Key | Type | Default | Valid Range / Values | Target Consumer | Device Verified |
| --- | --- | --- | --- | --- | --- |
| `Misc.Boot.Profile` | `string` | `"Performance"` | Key in `Misc.Profiles` or built-in `Performance` / `Balanced` / `Battery` | `DarwinLoader` | `false` |
| `Misc.Boot.Timeout` | `integer` | `5` | `0..300` seconds | Boot manager / menu | `false` |
| `Misc.Boot.ShowPicker` | `bool` | `true` | `true` / `false` | Boot manager / menu | `false` |
| `Misc.Boot.PickerMode` | `string` | `"Builtin"` | `"Builtin"` \| `"External"` | Boot manager / menu | `false` |

### `Misc.Debug`

| Key | Type | Default | Valid Range / Values | Target Consumer | Device Verified |
| --- | --- | --- | --- | --- | --- |
| `Misc.Debug.DevProxy` | `bool` | `false` | `true` / `false` (reserved schema key for W7 DevProxy) | W7 DevProxy / `DarwinLoader` (`/chosen/muyucore-applied`) | `false` |
| `Misc.Debug.DebugLevel` | `integer` | `1` | `0..2` | `DarwinLoader` | `false` |
| `Misc.Debug.Target` | `integer` | `0` | `>= 0` (OpenCore-compatible bitmask) | `DarwinLoader` | `false` |

### `Misc.Profiles`

Three standard profiles ship built-in and in `boards/muyu/Sample.plist`:

| Profile | Label | `BootArgs` | Target Consumer | Device Verified |
| --- | --- | --- | --- | --- |
| `Performance` | 性能 | `muyu-cpufreq=65 muyu-cpufreq-perf=95 muyu-cpufreq-mid=48 muyu-cpufreq-prime=72 muyu-cpufreq-idle=15 muyu-cpufreq-hold-ms=300 muyu-thermal-performance=1` | `MuyuCpuFreq` / `MuyuThermal` | `false` |
| `Balanced` | 平衡 | `muyu-cpufreq=55 muyu-cpufreq-perf=80 muyu-cpufreq-mid=42 muyu-cpufreq-prime=60 muyu-cpufreq-idle=12 muyu-cpufreq-hold-ms=250 muyu-thermal-performance=0` | `MuyuCpuFreq` / `MuyuThermal` | `false` |
| `Battery` | 续航 | `muyu-cpufreq=40 muyu-cpufreq-perf=60 muyu-cpufreq-mid=38 muyu-cpufreq-prime=45 muyu-cpufreq-idle=10 muyu-cpufreq-hold-ms=200 muyu-thermal-performance=0` | `MuyuCpuFreq` / `MuyuThermal` | `false` |

Each profile dict supports:

- `BootArgs` (`string`, ASCII tokens, no duplicates, no `piano-boot-args`)
- `Description` (`string`)

### `PlatformInfo.Generic`

| Key | Type | Default | Valid Range / Values | Target Consumer | Device Verified |
| --- | --- | --- | --- | --- | --- |
| `PlatformInfo.Generic.ECID` | `data` or `integer` | `b""` (fallback to `IDENTITY.BIN`) | Empty or 8-byte non-zero LE u64 | `/chosen/unique-chip-id` | `false` |
| `PlatformInfo.Generic.ROM` | `data` | `b""` (fallback to `IDENTITY.BIN`) | Empty or 6-byte unicast non-zero MAC | `/chosen/mac-address-wifi0`, NVRAM `ROM` | `false` |
| `PlatformInfo.Generic.SystemSerialNumber` | `string` | `""` (fallback to `IDENTITY.BIN`) | Empty or 10 uppercase ASCII alphanumeric chars | ADT root `/serial-number` | `false` |
| `PlatformInfo.Generic.MLB` | `string` | `""` (fallback to `IDENTITY.BIN`) | Empty or 17 uppercase ASCII alphanumeric chars | ADT root `/mlb-serial-number`, NVRAM `MLB` | `false` |

## `muyu-kfeat` Kernel Feature Bisection Bitmask

`kernel/patches/xnu-12377.121.6/local/muyu-kfeat-registry.patch` adds an early-parsed
`muyu-kfeat=<hex>` boot-arg (hex `0x...`, decimal, or octal; unknown bits masked against
`0x01ff`) so default-ON post-`winW` XNU changes can be toggled purely via
`NVRAM.Add.7C436110-AB2A-4BBB-A880-FE41995C9F82.boot-args` in `config.plist` without rebuilding
the kernel collection. Read the active mask and summary on macOS with `sysctl machdep.muyu_kfeat`
(string) or `sysctl machdep.muyu_kfeat_mask` (`uint32`). Default is `0x01ff` (preserves `winZ2`).

| Bit | Mask | Patch | Behavior when `1` (default) |
| --- | --- | --- | --- |
| 0 | `0x0001` | `#166 arm64-el0-timebase-fasttrap` | EL0 SVC #0x80 `-3`/`-4` fast-trap in `locore.s` |
| 1 | `0x0002` | `#167 kperf-timebase-scale-no-division` | Shift/inverse timebase & decrementer scaling |
| 2 | `0x0004` | `#173 native-ktrace-bg-policy` | Block background `tailspind` ktrace (`ktrace-bg=1` overrides) |
| 3 | `0x0008` | `#175 arm64-connectivity-tg-isolation` | Isolate connectivity/audio daemons in `STRICT_TIMERS` TGs |
| 4 | `0x0010` | `#176 macos-locationd-state-deadlock` | Inject `OS_ACTIVITY_MODE=off` for `locationd` (`locationd-state-fix=0` overrides) |
| 5 | `0x0020` | `#170 gpucache-system-shader-cache-view` | RO bind-mount shader cache view (`gpu-prime-system=0` overrides) |
| 6 | `0x0040` | `#177 cshash-native4k-stats` | Timing counters & touched-block bitmap (`vm.cs_native4k_stats`) |
| 7 | `0x0080` | `#174 xnuconfig-work-interval-counters` | Atomic counters in `work_interval_ctl` (`kern.work_interval_stats`) |
| 8 | `0x0100` | `#168 xnuconfig-timebase-trap-count` | Slow-path trap counter (`machdep.timebase_traps`) |

See [`docs/C1-WINZ2-DIFF-REPORT.md`](../archive/C1-WINZ2-DIFF-REPORT.md) and `tools/effective-config-report.py`
for the full `winW` vs `winZ2` diff and `config.plist` binary-search plan.

## Companion Tools

```bash
# Validate Sample.plist or a custom config.plist
python3 tools/muyu-validate boards/muyu/Sample.plist
python3 tools/muyu-validate --self-test

# Inspect / edit config.plist on macOS (mounts macos_esp, preserves config.prev.plist)
tools/muyu-config get Misc.Boot.Profile
tools/muyu-config profile list
tools/muyu-config profile Balanced        # or: 性能 / 平衡 / 续航
tools/muyu-config set Misc.Debug.DevProxy true

# Offline editing without mounting ESP
tools/muyu-config --file boards/muyu/Sample.plist get Misc.Boot.Profile
```
