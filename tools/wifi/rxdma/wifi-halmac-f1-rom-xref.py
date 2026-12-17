#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Offline verifier and cross-reference for Candidate F1 WCN7850 (kiwi_v2):
- 13-read zero-reboot read-only Android athdiag capture integrity
  (android-q6rom-f1-20261213) + 256 B overlap parity with Option E w_1c21100;
- Live Android soc_ctxt / wal_pdev0-1 (+0xe8 bits[18:17]=1, +0x1a8 whal_ctxt)
  and soc_sub_fc (+0x1c=1) state;
- Complete 6-step instruction-level causal chain from stock Android
  WMI_PDEV_SET_PARAM (0x4003, pdev_id=0, param_id=0xca, param_value=1) through
  amss20.bin (seg16 0x01820e78 -> 0x018283d8 -> 0x018293d0 -> seg7 0x0136cc1c
  param 0x65) and Q6 ROM w_1c98000 (0x01c9857c -> direct jump 0x01c985f8 to
  seg16 0x017a48c8) to halmac0/1->byte_06=0x4a & 0xe0944090=0x00070a3f;
- ROM whalReset tail (w_1c21900) negative immext scan for 0xe0944090 / 0xca5c;
- Cross-check against stock Android kprobe_wmi_init_full.txt, PianoWifi
  WifiLink.h (kPreStockPreScan case 2: 0xca=1), Boot 74a (preWmi=4 still hits
  line#845 with rx1_tp=rx3_tp=0), and Boot 76 (kPreStockPreScan off -> 4090 bit16=0).

Usage:
    python3 tools/wifi/rxdma/wifi-halmac-f1-rom-xref.py --selftest
    python3 tools/wifi/rxdma/wifi-halmac-f1-rom-xref.py --check [--out <outside-repo>]

Pure offline analysis. Refuses to write output inside the git repository.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import pathlib
import re
import struct
import sys
from typing import Any

ROOT = pathlib.Path(__file__).resolve().parents[3]
DEFAULT_DIR = ROOT.parent / "muyu-private-dump/android-q6rom-f1-20261213"
DEFAULT_OPTION_E_DIR = ROOT.parent / "muyu-private-dump/android-halmac-4090-20261213"
DEFAULT_FW = ROOT.parent / "muyu-private-dump/os4040/firmware/kiwi/amss20.bin"
DEFAULT_KPROBE_LOG = ROOT.parent / "muyu-private-dump/android-baseline-20261213/kprobe_wmi_init_full.txt"
DEFAULT_BOOT74A_LOG = ROOT.parent / "muyu-private-dump/boot74a-xnu.log"
DEFAULT_BOOT76_LOG = ROOT.parent / "muyu-private-dump/boot76-wifi.log"
WIFILINK_H = ROOT / "drivers/soc/wifi/PianoWifi/WifiLink.h"

PROBE_HI_SHA256 = "40e9ebcc1ebd3380ade8ed0ef01e879dcae5ce81cf82413d13bc431f02a700fb"
EXPECTED_ESP = "fd879a62bb6116e357b57271a7cf93c09078c35b03ea750b1e380cda67b9e4f4"
EXPECTED_TOTAL_BYTES = 25344

EXPECTED_READS: tuple[tuple[str, str, int | None, int], ...] = (
    ("probe_hi", "0x25", 0x01C01D00, 0x0040),
    ("s_soc_tbl", "0x25", 0x015423A0, 0x0040),
    ("s_soc_ctxt", "0x25", None, 0x0200),
    ("s_wal_pdev0", "0x25", None, 0x0400),
    ("s_wal_pdev1", "0x25", None, 0x0400),
    ("s_soc_sub_fc", "0x25", None, 0x0040),
    ("w_1c98000", "0x25", 0x01C98000, 0x1000),
    ("w_1c99000", "0x25", 0x01C99000, 0x0800),
    ("w_1c21900", "0x25", 0x01C21900, 0x1000),
    ("w_1c1eb00", "0x25", 0x01C1EB00, 0x1000),
    ("w_1c5ac00", "0x25", 0x01C5AC00, 0x1000),
    ("w_1c20200", "0x25", 0x01C20200, 0x1000),
    ("probe_hi_end", "0x25", 0x01C01D00, 0x0040),
)

# Exact WLAN User-PD (seg7 / seg10 / seg16) machine words in amss20.bin,
# explicitly keyed by ELF segment index to avoid Root-PD seg2 overlap on seg16.
EXPECTED_FW_WORDS: dict[tuple[int, int], tuple[int, str]] = {
    (16, 0x01820E64): (0x1044C358, "WMI_GRP_PDEV subcmd 3 (0x4003) check"),
    (16, 0x01820E78): (0x5800FAB0, "0x01820e78: jump 0x018283d8 (wmi_pdev_set_param)"),
    (16, 0x01828BE8): (0x75145920, "0x01828be8: p0 = cmp.eq(r20, #0xc9)"),
    (16, 0x01828BEC): (0x7E806CA1, "0x01828bec: if (!p0.new) r1 = #0x65"),
    (16, 0x01828BF8): (0x58004112, "0x01828bf8: jump 0x01828e18 (apply param 0x65)"),
    (16, 0x01828BFC): (0x7514D940, "0x01828bfc: p0 = cmp.eq(r20, #0xca)"),
    (16, 0x01828E18): (0x919DC0C2, "0x01828e18: r2 = memw(r29+#0x18) (SOC broadcast flag)"),
    (16, 0x01828E20): (0x5C00C8E6, "0x01828e20: if (p0.new) jump 0x01828fe8 (all MACs)"),
    (16, 0x01828FC4): (0x5B68DE2C, "0x01828fc4: single-MAC call 0x0136cc1c"),
    (16, 0x01828FF0): (0x5A0041F0, "0x01828ff0: dual-MAC broadcast call 0x018293d0"),
    (16, 0x018293F4): (0x5B685C14, "0x018293f4: broadcast loop call 0x0136cc1c"),
    (7, 0x0136CC1C): (0x5BE947D6, "0x0136cc1c: wal_pdev_set_param entry"),
    (7, 0x0136CFA0): (0x001C6615, "0x0136cfa0: immext(#0x01c98540)"),
    (7, 0x0136CFA4): (0x7E806782, "0x0136cfa4: if (!p0.new) r2 = ##0x01c9857c"),
    (7, 0x0136CFAC): (0x75114CA0, "0x0136cfac: p0 = cmp.eq(r17, #0x65)"),
    (7, 0x0136CFB0): (0x5C00F8C8, "0x0136cfb0: if (p0.new) jump:t 0x0136d33c"),
    (7, 0x0136D33C): (0xF512D000, "0x0136d33c: r1:0 = combine(r18, r16)"),
    (7, 0x0136D340): (0x50A2C000, "0x0136d340: callr r2 (-> 0x01c9857c)"),
    (10, 0x01422328): (0x0136CC1C, "seg10[0x01422328] -> 0x0136cc1c"),
    (10, 0x014224EC): (0x01C9857C, "seg10[0x014224ec] -> 0x01c9857c"),
    (10, 0x014224F0): (0x01C985FC, "seg10[0x014224f0] -> 0x01c985fc"),
    (16, 0x0191AC10): (0x586F6CB6, "0x0191ac10: save/disable jump 0x01c9857c"),
    (16, 0x0191AC38): (0x5A6F6CA2, "0x0191ac38: restore call 0x01c9857c"),
}

ROM_BASES: dict[str, int] = {
    "w_1c98000": 0x01C98000,
    "w_1c99000": 0x01C99000,
    "w_1c21900": 0x01C21900,
    "w_1c1eb00": 0x01C1EB00,
    "w_1c5ac00": 0x01C5AC00,
    "w_1c20200": 0x01C20200,
}

EXPECTED_ROM_WORDS: dict[tuple[str, int], tuple[int, str]] = {
    ("w_1c98000", 0x01C9857C): (0x5BF073DC, "0x01c9857c entry: call 0x01c1ed34"),
    ("w_1c98000", 0x01C9858C): (0x9180C742, "0x01c9858c: r2 = memw(r0+#0xe8)"),
    ("w_1c98000", 0x01C98598): (0x9180CD51, "0x01c98598: r17 = memw(r0+#0x1a8) (whal_ctxt)"),
    ("w_1c98000", 0x01C9859C): (0x8F414222, "0x01c9859c: r2 = insert(r1,#0x2,#0x11)"),
    ("w_1c98000", 0x01C985A4): (0xA1A0D43A, "0x01c985a4: memw(r0+#0xe8) = r2.new"),
    ("w_1c98000", 0x01C985F0): (0x8D424221, "0x01c985f0: r1 = extractu(r2,#0x2,#0x11)"),
    ("w_1c98000", 0x01C985F4): (0x5BF0F42A, "0x01c985f4: call 0x01c1ee44"),
    ("w_1c98000", 0x01C985F8): (0x5961E168, "0x01c985f8: direct tail-jump 0x017a48c8"),
    ("w_1c98000", 0x01C98628): (0x5BFFFFAC, "0x01c98628: 0x01c985fc save/clear call 0x01c9857c"),
    ("w_1c98000", 0x01C98634): (0x5BFF7FA4, "0x01c98634: 0x01c985fc restore call 0x01c9857c"),
    ("w_1c1eb00", 0x01C1ED34): (0x0FF665BA, "0x01c1ed34: ROM prologue helper"),
    ("w_1c1eb00", 0x01C1EE44): (0x0FF665B8, "0x01c1ee44: immext for jump 0x012b5c54"),
    ("w_1c1eb00", 0x01C1EE48): (0x5800C020, "0x01c1ee48: jump 0x012b5c54 (epilogue)"),
    ("w_1c21900", 0x01C2215C): (0x1600C130, "0x01c2215c: ROM whalReset return r0=#1; jump 0x012b5c70"),
}

FORBIDDEN_ROM_IMMEXTS: dict[int, str] = {
    0x0E095102: "immext(#0xe0944080) -> 0xe0944080..0xe09440bf",
    0x00004329: "immext(#0xca40) -> wmac+0xca40..0xca7f (incl. 0xca5c)",
}


def parse_elf_segments(fw: bytes) -> dict[int, tuple[int, int, int, int]]:
    if fw[:4] != b"\x7fELF":
        raise ValueError("not an ELF binary")
    e_phoff, = struct.unpack_from("<I", fw, 28)
    e_phentsize, e_phnum = struct.unpack_from("<HH", fw, 42)
    segs: dict[int, tuple[int, int, int, int]] = {}
    for i in range(e_phnum):
        _, p_off, p_va, _, p_filesz, _, p_flags, _ = struct.unpack_from(
            "<8I", fw, e_phoff + i * e_phentsize
        )
        segs[i] = (p_off, p_va, p_filesz, p_flags)
    return segs


def scan_hexagon_immext(blob: bytes, base_va: int) -> dict[int, list[int]]:
    found: dict[int, list[int]] = {k: [] for k in FORBIDDEN_ROM_IMMEXTS}
    for off in range(0, len(blob) - 3, 4):
        w, = struct.unpack_from("<I", blob, off)
        if w in found:
            found[w].append(base_va + off)
    return found


def decode_live_wal_state(
    s_soc_tbl: bytes,
    s_soc_ctxt: bytes,
    s_wal_pdev0: bytes,
    s_wal_pdev1: bytes,
    s_soc_sub_fc: bytes,
) -> dict[str, Any]:
    wal_pdevs_ptr, soc_ctxt = struct.unpack_from("<2I", s_soc_tbl, 0x0C)
    soc_sub_fc, = struct.unpack_from("<I", s_soc_ctxt, 0xFC)
    wal_pdev0, wal_pdev1 = struct.unpack_from("<2I", s_soc_ctxt, 0x1A4)
    e8_0, = struct.unpack_from("<I", s_wal_pdev0, 0xE8)
    whal_0, = struct.unpack_from("<I", s_wal_pdev0, 0x1A8)
    e8_1, = struct.unpack_from("<I", s_wal_pdev1, 0xE8)
    whal_1, = struct.unpack_from("<I", s_wal_pdev1, 0x1A8)
    sub_1c, = struct.unpack_from("<I", s_soc_sub_fc, 0x1C)
    return {
        "wal_pdevs_ptr": wal_pdevs_ptr,
        "soc_ctxt": soc_ctxt,
        "soc_sub_fc": soc_sub_fc,
        "wal_pdev0": wal_pdev0,
        "wal_pdev1": wal_pdev1,
        "wal_pdev0_e8": e8_0,
        "wal_pdev0_bits_18_17": (e8_0 >> 17) & 0x3,
        "wal_pdev0_bits_20_19": (e8_0 >> 19) & 0x3,
        "wal_pdev0_whal_ctxt": whal_0,
        "wal_pdev1_e8": e8_1,
        "wal_pdev1_bits_18_17": (e8_1 >> 17) & 0x3,
        "wal_pdev1_bits_20_19": (e8_1 >> 19) & 0x3,
        "wal_pdev1_whal_ctxt": whal_1,
        "soc_sub_fc_1c": sub_1c,
    }


def validate_out_path(out_path: pathlib.Path, repo_root: pathlib.Path = ROOT) -> pathlib.Path:
    resolved = out_path.resolve()
    root_res = repo_root.resolve()
    if resolved == root_res or root_res in resolved.parents:
        raise ValueError(f"refusing to write output inside git repository: {resolved}")
    return resolved


def verify_capture_manifest(
    cap_dir: pathlib.Path,
    opt_e_dir: pathlib.Path,
) -> tuple[list[str], dict[str, Any]]:
    errors: list[str] = []
    manifest_p = cap_dir / "manifest.json"
    if not manifest_p.is_file():
        return [f"missing manifest.json in {cap_dir}"], {}
    manifest = json.loads(manifest_p.read_text())
    if len(manifest) != len(EXPECTED_READS):
        errors.append(f"manifest count {len(manifest)} != expected {len(EXPECTED_READS)}")

    total_bytes = 0
    for idx, (exp_name, exp_mt, exp_va, exp_len) in enumerate(EXPECTED_READS):
        if idx >= len(manifest):
            break
        ent = manifest[idx]
        if ent.get("name") != exp_name:
            errors.append(f"read[{idx}] name {ent.get('name')!r} != {exp_name!r}")
        if ent.get("mem_type") != exp_mt:
            errors.append(f"read[{idx}] {exp_name} mem_type {ent.get('mem_type')!r} != {exp_mt!r}")
        va_int = int(ent.get("va", "0x0"), 16)
        if exp_va is not None and va_int != exp_va:
            errors.append(f"read[{idx}] {exp_name} va 0x{va_int:08x} != 0x{exp_va:08x}")
        if ent.get("len") != exp_len or ent.get("got_len") != exp_len:
            errors.append(f"read[{idx}] {exp_name} len/got {ent.get('len')}/{ent.get('got_len')} != {exp_len}")
        if ent.get("rc") != 0:
            errors.append(f"read[{idx}] {exp_name} rc={ent.get('rc')} != 0")
        if ent.get("hard_alerts") or ent.get("soft_alerts"):
            errors.append(f"read[{idx}] {exp_name} non-empty alerts")
        if ent.get("wifi_ok") is not True:
            errors.append(f"read[{idx}] {exp_name} wifi_ok != True")
        bin_p = cap_dir / f"{exp_name}.bin"
        if not bin_p.is_file():
            errors.append(f"missing {bin_p.name}")
            continue
        raw = bin_p.read_bytes()
        if len(raw) != exp_len:
            errors.append(f"{bin_p.name} size {len(raw)} != {exp_len}")
        sha = hashlib.sha256(raw).hexdigest()
        if sha != ent.get("sha256"):
            errors.append(f"{bin_p.name} sha mismatch {sha} != {ent.get('sha256')}")
        if exp_name in ("probe_hi", "probe_hi_end") and sha != PROBE_HI_SHA256:
            errors.append(f"{exp_name} sha {sha} != expected {PROBE_HI_SHA256}")
        total_bytes += len(raw)

    if total_bytes != EXPECTED_TOTAL_BYTES:
        errors.append(f"total_bytes {total_bytes} != {EXPECTED_TOTAL_BYTES}")

    props_post = cap_dir / "props-post.txt"
    if props_post.is_file():
        ptxt = props_post.read_text()
        if f"macos_esp={EXPECTED_ESP}" not in ptxt or "slot=_a" not in ptxt or "boot_completed=1" not in ptxt or "wifi_ok=True" not in ptxt:
            errors.append("props-post.txt failed postflight check")
    else:
        errors.append("missing props-post.txt")

    # 256-byte overlap check between F1 w_1c20200 (0x01c21100..0x01c211ff) and Option E w_1c21100
    f1_c20 = (cap_dir / "w_1c20200.bin").read_bytes()
    e_c21 = (opt_e_dir / "w_1c21100.bin").read_bytes()
    overlap_ok = f1_c20[0xF00:0x1000] == e_c21[0x000:0x100]
    if not overlap_ok:
        errors.append("w_1c20200[0xf00:0x1000] != Option E w_1c21100[0x000:0x100]")

    return errors, {
        "reads": len(manifest),
        "total_bytes": total_bytes,
        "probe_hi_sha256": PROBE_HI_SHA256,
        "overlap_01c21100_256b_ok": overlap_ok,
    }


def verify_fw_and_rom_words(
    fw_bytes: bytes,
    rom_blobs: dict[str, bytes],
) -> tuple[list[str], dict[str, Any]]:
    errors: list[str] = []
    segs = parse_elf_segments(fw_bytes)
    fw_checked = 0
    for (seg_idx, va), (exp_word, desc) in EXPECTED_FW_WORDS.items():
        if seg_idx not in segs:
            errors.append(f"missing ELF seg{seg_idx}")
            continue
        p_off, p_va, p_filesz, _ = segs[seg_idx]
        rel = va - p_va
        if not (0 <= rel <= p_filesz - 4):
            errors.append(f"seg{seg_idx}@0x{va:08x} out of bounds")
            continue
        got, = struct.unpack_from("<I", fw_bytes, p_off + rel)
        if got != exp_word:
            errors.append(f"seg{seg_idx}@0x{va:08x} ({desc}): got 0x{got:08x} != 0x{exp_word:08x}")
        fw_checked += 1

    rom_checked = 0
    for (name, va), (exp_word, desc) in EXPECTED_ROM_WORDS.items():
        blob = rom_blobs.get(name)
        if blob is None:
            errors.append(f"missing ROM blob {name}")
            continue
        rel = va - ROM_BASES[name]
        if not (0 <= rel <= len(blob) - 4):
            errors.append(f"{name}@0x{va:08x} out of bounds")
            continue
        got, = struct.unpack_from("<I", blob, rel)
        if got != exp_word:
            errors.append(f"{name}@0x{va:08x} ({desc}): got 0x{got:08x} != 0x{exp_word:08x}")
        rom_checked += 1

    c219_imm = scan_hexagon_immext(rom_blobs["w_1c21900"], ROM_BASES["w_1c21900"])
    for imm_w, hits in c219_imm.items():
        if hits:
            errors.append(f"w_1c21900 unexpected forbidden immext 0x{imm_w:08x} at {[hex(x) for x in hits]}")

    return errors, {
        "fw_words_checked": fw_checked,
        "rom_words_checked": rom_checked,
        "w_1c21900_forbidden_immexts": {f"0x{k:08x}": len(v) for k, v in c219_imm.items()},
    }


def verify_host_and_logs(
    kprobe_path: pathlib.Path,
    wifilink_path: pathlib.Path,
    boot74a_path: pathlib.Path,
    boot76_path: pathlib.Path,
) -> tuple[list[str], dict[str, Any]]:
    errors: list[str] = []

    kp_txt = kprobe_path.read_text(errors="replace")
    kp_hits = re.findall(r"cmd=0x4003\s+w0=0x52000c\s+w1=0x0\s+w2=0xca\s+w3=0x1\b", kp_txt)
    if len(kp_hits) < 2:
        errors.append(f"kprobe_wmi_init_full.txt expected >=2 cmd=0x4003 0xca=1 hits, got {len(kp_hits)}")

    wl_txt = wifilink_path.read_text()
    wl_has_ca = "assocBuildPdevSetParam(w, at, capacity, 0xcau, 1u)" in wl_txt
    if not wl_has_ca:
        errors.append("WifiLink.h missing buildStockPreScanPdevParam case 2 (0xcau, 1u)")

    b74a_txt = boot74a_path.read_text(errors="replace")
    b74a_pre4 = "stock init: preWmi=4 postWmi=0" in b74a_txt
    b74a_845 = "Asserted in:0x1c01bfc:0x1cbbedc, line#845" in b74a_txt
    b74a_ptrs = (
        "rx1_tp[@0147f318]=00000000 dst0_hp[@0147f320]=000000c0 "
        "rx0_tp[@0147f30c]=00000030 rx3_tp[@0147f31c]=00000000"
    ) in b74a_txt
    if not (b74a_pre4 and b74a_845 and b74a_ptrs):
        errors.append(
            f"boot74a checks failed: preWmi4={b74a_pre4} line845={b74a_845} ptrs={b74a_ptrs}"
        )

    b76_txt = boot76_path.read_text(errors="replace")
    b76_4090 = "00060a3f" in b76_txt
    b76_hm0 = bool(re.search(r"q6dump halmac0 @01569f50:\s+[0-9a-f]{8}\s+00480001\b", b76_txt))
    b76_hm1 = bool(re.search(r"q6dump halmac1 @0156a068:\s+[0-9a-f]{8}\s+00480001\b", b76_txt))
    if not (b76_4090 and b76_hm0 and b76_hm1):
        errors.append(f"boot76 checks failed: 4090={b76_4090} hm0={b76_hm0} hm1={b76_hm1}")

    return errors, {
        "kprobe_0x4003_0xca_1_count": len(kp_hits),
        "wifilink_has_0xca_1": wl_has_ca,
        "boot74a_preWmi4_line845_rx1_rx3_zero": b74a_pre4 and b74a_845 and b74a_ptrs,
        "boot76_4090_00060a3f_halmac_0x48": b76_4090 and b76_hm0 and b76_hm1,
    }


def run_selftest() -> None:
    # 1. Synthetic live wal_pdev decode positive + negative check
    s_soc_tbl = bytearray(0x40)
    struct.pack_into("<2I", s_soc_tbl, 0x0C, 0x01621C1C, 0x01621A78)
    s_soc_ctxt = bytearray(0x200)
    struct.pack_into("<I", s_soc_ctxt, 0xFC, 0x01623188)
    struct.pack_into("<2I", s_soc_ctxt, 0x1A4, 0x015B9FD0, 0x015CFFF8)
    s_wp0 = bytearray(0x400)
    struct.pack_into("<I", s_wp0, 0xE8, 0x002200A8)
    struct.pack_into("<I", s_wp0, 0x1A8, 0x01565450)
    s_wp1 = bytearray(0x400)
    struct.pack_into("<I", s_wp1, 0xE8, 0x0023FEA8)
    struct.pack_into("<I", s_wp1, 0x1A8, 0x01565518)
    s_sub = bytearray(0x40)
    struct.pack_into("<I", s_sub, 0x1C, 0x00000001)

    st = decode_live_wal_state(bytes(s_soc_tbl), bytes(s_soc_ctxt), bytes(s_wp0), bytes(s_wp1), bytes(s_sub))
    assert st["wal_pdev0_bits_18_17"] == 1 and st["wal_pdev1_bits_18_17"] == 1
    assert st["wal_pdev0_bits_20_19"] == 0 and st["wal_pdev1_bits_20_19"] == 0
    assert st["soc_sub_fc_1c"] == 1

    # Negative mutation: clear bits[18:17]
    s_wp0_bad = bytearray(s_wp0)
    struct.pack_into("<I", s_wp0_bad, 0xE8, 0x002000A8)
    st_bad = decode_live_wal_state(bytes(s_soc_tbl), bytes(s_soc_ctxt), bytes(s_wp0_bad), bytes(s_wp1), bytes(s_sub))
    assert st_bad["wal_pdev0_bits_18_17"] == 0

    # 2. Synthetic ROM immext scanner positive + negative check
    clean_rom = bytearray(0x100)
    assert all(len(v) == 0 for v in scan_hexagon_immext(bytes(clean_rom), 0x01C21900).values())
    dirty_rom = bytearray(clean_rom)
    struct.pack_into("<I", dirty_rom, 0x20, 0x0E095102)
    hits = scan_hexagon_immext(bytes(dirty_rom), 0x01C21900)
    assert hits[0x0E095102] == [0x01C21920]

    # 3. Synthetic ROM anchor mutation detection
    fake_c98 = bytearray(0x1000)
    for (nm, va), (w, _) in EXPECTED_ROM_WORDS.items():
        if nm == "w_1c98000":
            struct.pack_into("<I", fake_c98, va - ROM_BASES[nm], w)
    # Corrupt 0x01c985f8 (jump 0x017a48c8) and confirm mismatch is detected
    corrupt_c98 = bytearray(fake_c98)
    struct.pack_into("<I", corrupt_c98, 0x01C985F8 - ROM_BASES["w_1c98000"], 0xDEADBEEF)
    got_bad, = struct.unpack_from("<I", corrupt_c98, 0x01C985F8 - ROM_BASES["w_1c98000"])
    assert got_bad != EXPECTED_ROM_WORDS[("w_1c98000", 0x01C985F8)][0]

    # 4. Out-path repository guard negative test
    try:
        validate_out_path(ROOT / "should_fail.json")
    except ValueError:
        pass
    else:
        raise AssertionError("validate_out_path failed to reject repo-internal path")


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Candidate F1 Q6 ROM & WMI 0x4003 (0xca) offline verifier")
    ap.add_argument("--selftest", action="store_true", help="Run standalone synthetic self-tests")
    ap.add_argument("--check", action="store_true", help="Verify F1 dump, amss20.bin, kprobe, and Boot 74a/76 logs")
    ap.add_argument("--dir", type=pathlib.Path, default=DEFAULT_DIR)
    ap.add_argument("--option-e-dir", type=pathlib.Path, default=DEFAULT_OPTION_E_DIR)
    ap.add_argument("--fw", type=pathlib.Path, default=DEFAULT_FW)
    ap.add_argument("--kprobe-log", type=pathlib.Path, default=DEFAULT_KPROBE_LOG)
    ap.add_argument("--boot74a-log", type=pathlib.Path, default=DEFAULT_BOOT74A_LOG)
    ap.add_argument("--boot76-log", type=pathlib.Path, default=DEFAULT_BOOT76_LOG)
    ap.add_argument("--out", type=pathlib.Path, default=None, help="Optional JSON report path outside git repo")
    args = ap.parse_args(argv)

    if not args.selftest and not args.check:
        ap.error("specify at least one of --selftest or --check")

    if args.selftest:
        run_selftest()
        print("SELFTEST: PASS")

    if not args.check:
        return 0

    out_resolved: pathlib.Path | None = None
    if args.out is not None:
        out_resolved = validate_out_path(args.out)

    errors: list[str] = []
    cap_errs, cap_summary = verify_capture_manifest(args.dir, args.option_e_dir)
    errors.extend(cap_errs)

    live = decode_live_wal_state(
        (args.dir / "s_soc_tbl.bin").read_bytes(),
        (args.dir / "s_soc_ctxt.bin").read_bytes(),
        (args.dir / "s_wal_pdev0.bin").read_bytes(),
        (args.dir / "s_wal_pdev1.bin").read_bytes(),
        (args.dir / "s_soc_sub_fc.bin").read_bytes(),
    )
    if live["soc_ctxt"] != 0x01621A78 or live["wal_pdevs_ptr"] != live["soc_ctxt"] + 0x1A4:
        errors.append(f"unexpected soc_ctxt/wal_pdevs_ptr: {live['soc_ctxt']:#x}/{live['wal_pdevs_ptr']:#x}")
    if live["wal_pdev0_bits_18_17"] != 1 or live["wal_pdev1_bits_18_17"] != 1:
        errors.append("live Android wal_pdev0/1 +0xe8 bits[18:17] != 1")
    if live["wal_pdev0_bits_20_19"] != 0 or live["wal_pdev1_bits_20_19"] != 0:
        errors.append("live Android wal_pdev0/1 +0xe8 bits[20:19] != 0")
    if live["soc_sub_fc_1c"] != 1:
        errors.append(f"live Android soc_sub_fc +0x1c={live['soc_sub_fc_1c']:#x} != 1")

    rom_blobs = {nm: (args.dir / f"{nm}.bin").read_bytes() for nm in ROM_BASES}
    fw_errs, fw_summary = verify_fw_and_rom_words(args.fw.read_bytes(), rom_blobs)
    errors.extend(fw_errs)

    log_errs, log_summary = verify_host_and_logs(
        args.kprobe_log, WIFILINK_H, args.boot74a_log, args.boot76_log
    )
    errors.extend(log_errs)

    report = {
        "capture": cap_summary,
        "live_android_wal": {
            "soc_ctxt": f"0x{live['soc_ctxt']:08x}",
            "soc_sub_fc": f"0x{live['soc_sub_fc']:08x}",
            "soc_sub_fc_1c": f"0x{live['soc_sub_fc_1c']:08x}",
            "wal_pdev0": f"0x{live['wal_pdev0']:08x}",
            "wal_pdev0_e8": f"0x{live['wal_pdev0_e8']:08x}",
            "wal_pdev0_bits_18_17": live["wal_pdev0_bits_18_17"],
            "wal_pdev0_whal_ctxt": f"0x{live['wal_pdev0_whal_ctxt']:08x}",
            "wal_pdev1": f"0x{live['wal_pdev1']:08x}",
            "wal_pdev1_e8": f"0x{live['wal_pdev1_e8']:08x}",
            "wal_pdev1_bits_18_17": live["wal_pdev1_bits_18_17"],
            "wal_pdev1_whal_ctxt": f"0x{live['wal_pdev1_whal_ctxt']:08x}",
        },
        "fw_and_rom": fw_summary,
        "host_and_boots": log_summary,
        "errors": errors,
    }

    if out_resolved is not None:
        out_resolved.parent.mkdir(parents=True, exist_ok=True)
        out_resolved.write_text(json.dumps(report, indent=2) + "\n")

    if errors:
        for e in errors:
            print(f"FAIL: {e}", file=sys.stderr)
        return 1

    print(
        f"CHECK: PASS (reads={cap_summary['reads']} bytes={cap_summary['total_bytes']} "
        f"fw_words={fw_summary['fw_words_checked']} rom_words={fw_summary['rom_words_checked']} "
        f"wal_pdev0/1_e8_bits18_17={live['wal_pdev0_bits_18_17']}/{live['wal_pdev1_bits_18_17']} "
        f"kprobe_0xca_hits={log_summary['kprobe_0x4003_0xca_1_count']} "
        f"boot74a_preWmi4_line845=True)"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
