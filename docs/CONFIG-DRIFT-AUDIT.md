<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Board configuration and document drift audit

Offline audit and P0 follow-up for `boards/muyu/board.toml`, the identity and Wi-Fi consumers,
the UniXNU-sheng 26C5035r fixup example, and the current `README.md`,
`docs/UPGRADE-PLAN.md`, and `porting.toml`. No device or binary inputs were
used. All SM8635 hardware facts still require “待对照 muyu 实时 FDT/厂商模块核实”.

## `mac-address-wifi0` placeholder flow

The board ADT seeds `/chosen/mac-address-wifi0` with a fixed locally
administered address. `DarwinLoader.c` replaces that property only when its
identity record parses as present. `DarwinBundle.h` says a missing or invalid
identity record leaves the ADT build placeholders intact. The property then
has two observed consumers:

- `PianoNullEthernet` accepts any six-byte nonzero unicast address, copies it
  to its interface, and logs it as the chosen address. On invalid or missing
  data it uses its own built-in fallback.
- In en0 mode without a profile override, `PianoWifi::boardMac()` classifies
  the retained placeholder as `kBoardMacPlaceholder`. A different usable address
  yields `kBoardMacOwn`. Missing or invalid property data yields `kBoardMacBuiltIn`.

The earlier board placeholder differed from the drivers' shared fallback and
could trigger `kBoardMacOwn` when identity replacement failed. The board now
uses the shared value. Keep the six-byte property in the ADT because
`set_chosen()` in `DarwinLoader.c` only overwrites an existing property of equal size.
This source review cannot establish whether a device has a valid identity.
Runtime identity source and format 待对照 muyu 实时 FDT/厂商模块核实.
Keep real MAC addresses out of the repository, logs and porting evidence.

## sheng signed-text fixups

The public reference repository `UniXNU/UniXNU-sheng`, in its root `board.toml`, carries three
`text_fixups` for macOS `27.3 (26C5035r)`: QuartzCore's
`framebuffer_pixel_format`, QuartzCore's `clone_update`, and appstoreagent's
data-volume catalog scan. Its comments associate these with exact offsets and
expected/replacement instruction bytes. This repository has generic ADT
serialization support for a `payload.text_fixups` list in
`boot/adt/unixnu/devicetree.py`, but `boards/muyu/board.toml` has no
`text_fixups` entry. Static search found no corresponding fixup declaration
or implementation of these three replacements in the current board
configuration.

| Reference fixup | Status | Applicability question |
| --- | --- | --- |
| QuartzCore `framebuffer_pixel_format` | 未启用 / 待核查 | Does the target display path reproduce the reported framebuffer format issue? |
| QuartzCore `clone_update` | 未启用 / 待核查 | Does the target use the affected clone update path and reproduce the failure? |
| appstoreagent data-volume catalog scan | 未启用 / 待核查 | Does catalog scanning fail with the target volume layout? |

For each row, require independent evidence of the failure, approved metadata
identifying the exact target build and binary, and a confirmed consumer for
`/chosen/text-fixups`. Review offset and original-byte matching, replacement
length, signature validation, rejection on mismatch and rollback separately.
The ADT serializer checks syntax only. A matching OS label alone cannot
establish applicability. No Apple executables were inspected or extracted.
SM8635 display behavior 待对照 muyu 实时 FDT/厂商模块核实.

## Original documentation findings and follow-up

| Location | Observed drift | Minimal correction to consider |
| --- | --- | --- |
| `README.md` and `docs/UPGRADE-PLAN.md` | README identifies the macOS 27.3 target and links to the plan, but the plan's status table records many recent device outcomes and detailed build identifiers. These claims are not independently established by this static audit. The plan itself distinguishes host tests from device verification inconsistently across rows. | Keep README as a short project summary. In the plan, attach each device claim to a dated evidence record and clearly identify the source revision; avoid treating old pre-split results as proof for current split drivers. |
| `docs/UPGRADE-PLAN.md` §1 / §2 | The plan describes DpuSlices as implemented and names fields awaiting hardware confirmation. Elsewhere it lists SM8750-derived and SM8635 constants. Its detail is substantial but status can become stale as code changes. | Link status claims to the current static audit and porting ledger entries; use the required hardware-gap phrase consistently. |
| `docs/UPGRADE-PLAN.md` §4 and `porting.toml` P0-2 history | Both describe the default compression limit as 655360 pages at 4 KiB and explicitly say 2.5 GiB, matching the current stated default. This is consistent with the preserved 4K behavior. | No numeric change recommended. Keep future page-profile discussion separate from the default and retain explicit units. |
| `porting.toml` | It is a chronological ledger containing historical claims, device details, and older P0 wording alongside newer work. A history entry is not necessarily the current state. | Preserve chronology. Add a newer dated correction when state changes and link the active summary to current docs rather than rewriting past entries. |
| `docs/known-issues.md` vs board/network code | The previous placeholder mismatch could cause a false device-address classification. | `mac-address-wifi0` 已按方案 A 对齐。保留六字节属性以供等长原位替换。 Runtime identity source and format 待对照 muyu 实时 FDT/厂商模块核实. |
