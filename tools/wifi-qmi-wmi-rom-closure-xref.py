#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-offline verification for §58: Q6 QMI WLFW dispatcher (0x34/0x44/0x53/
0x55/0x57/0x5b/0x3b), complete 0x015423b4 xref, cnss2.ko + ipc_logs_pre Pass 2
11-type QMI timeline, Run 2 ROM-only WMI (0x05008/0x1c005/0x29002), and HAL_SRNG
vtable +0xa4/+0xa0 (0x014c602c).

Supports `--selftest`, `--check`, `--dump-dir`, and `--out` (refuses paths
inside the git repository with exit code 2). Zero adb, zero flashing.
"""

from __future__ import annotations

import argparse
import datetime
import json
import pathlib
import re
import struct
import subprocess
import sys
from typing import Any

ROOT = pathlib.Path(__file__).resolve().parent.parent
DEFAULT_DUMP = ROOT.parent / "muyu-private-dump"
LLVM_MC = pathlib.Path("/opt/homebrew/opt/llvm/bin/llvm-mc")
LLVM_OBJDUMP = pathlib.Path("/opt/homebrew/opt/llvm/bin/llvm-objdump")

PASS2_START_S = 16.170
PASS2_END_S = 16.515


def is_inside_repo(path: pathlib.Path, repo_root: pathlib.Path = ROOT) -> bool:
    """Return True if path resolves inside repo_root."""
    try:
        path.resolve().relative_to(repo_root.resolve())
        return True
    except ValueError:
        return False


def parse_elf32_segments(fw: bytes) -> list[dict[str, int]]:
    """Parse PT_LOAD segments from 32-bit little-endian ELF."""
    (e_phoff,) = struct.unpack_from("<I", fw, 28)
    e_phentsize, e_phnum = struct.unpack_from("<HH", fw, 42)
    segs: list[dict[str, int]] = []
    for idx in range(e_phnum):
        p_type, p_offset, p_vaddr, _, p_filesz, p_memsz, p_flags, _ = struct.unpack_from(
            "<8I", fw, e_phoff + idx * e_phentsize
        )
        if p_type == 1 and p_filesz > 0:
            segs.append(
                {
                    "idx": idx,
                    "va": p_vaddr,
                    "off": p_offset,
                    "filesz": p_filesz,
                    "memsz": p_memsz,
                    "flags": p_flags,
                }
            )
    return segs


def read_va(fw: bytes, segs: list[dict[str, int]], va: int, size: int) -> bytes:
    """Read bytes from the last matching PT_LOAD segment (selects WLAN SEG[16])."""
    matches = [s for s in segs if s["va"] <= va and va + size <= s["va"] + s["filesz"]]
    if not matches:
        raise KeyError(f"Unmapped VA {va:#x} ({size} B)")
    s = matches[-1]
    off = s["off"] + (va - s["va"])
    return fw[off : off + size]


def group_hexagon_packets(blob: bytes, base_va: int) -> list[tuple[int, list[int]]]:
    """Split 32-bit Hexagon little-endian words into packets using parse bits [15:14]."""
    packets: list[tuple[int, list[int]]] = []
    cur: list[int] = []
    cur_va = base_va
    for off in range(0, len(blob) - 3, 4):
        (word,) = struct.unpack_from("<I", blob, off)
        if not cur:
            cur_va = base_va + off
        cur.append(word)
        if ((word >> 14) & 3) in (0, 3):
            packets.append((cur_va, cur))
            cur = []
    if cur:
        packets.append((cur_va, cur))
    return packets


def disassemble_hexagon(blob: bytes, base_va: int) -> list[tuple[int, list[str]]]:
    """Disassemble Hexagon machine words via llvm-mc and rebase relative call/jump targets."""
    packets = group_hexagon_packets(blob, base_va)
    if not packets:
        return []
    hex_lines = [
        " ".join(f"0x{(w >> sft) & 0xFF:02x}" for w in words for sft in (0, 8, 16, 24))
        for _, words in packets
    ]
    proc = subprocess.run(
        [str(LLVM_MC), "--disassemble", "--triple=hexagon", "--mcpu=hexagonv68"],
        input="\n".join(hex_lines),
        text=True,
        capture_output=True,
        check=True,
    )
    blocks: list[list[str]] = []
    blk: list[str] = []
    for line in proc.stdout.splitlines():
        s = line.strip()
        if s == "{":
            blk = []
        elif s == "}":
            blocks.append(blk)
            blk = []
        elif s:
            blk.append(s)

    out: list[tuple[int, list[str]]] = []
    for idx, (pva, _) in enumerate(packets):
        insns = blocks[idx] if idx < len(blocks) else ["<err>"]
        rebased: list[str] = []
        for ins in insns:
            def _repl(m: re.Match[str]) -> str:
                op, hx = m.group(1), m.group(2)
                val = int(hx, 16)
                if val >= 0x80000000:
                    val -= 0x100000000
                return f"{op} 0x{(base_va + val) & 0xFFFFFFFF:08x}"

            rebased.append(re.sub(r"\b(call|jump(?::n?t)?)\s+0x([0-9a-f]+)", _repl, ins))
        out.append((pva, rebased))
    return out


def immext_want(target: int) -> int:
    """Return masked Hexagon immext word matching upper 26 bits of target."""
    return (((target >> 20) & 0xFFF) << 16) | ((target >> 6) & 0x3FFF)


def find_exact_imm_in_blob(blob: bytes, base_va: int, target: int) -> list[int]:
    """Find packet VAs in blob whose disassembled instructions reference ##<target>."""
    want = immext_want(target)
    candidate_vas: list[int] = []
    for off in range(0, len(blob) - 4, 4):
        (w,) = struct.unpack_from("<I", blob, off)
        if (w & 0xF0000000) == 0 and (w & 0x0000C000) != 0 and (w & 0xFFFF3FFF) == want:
            start = off
            while start > 0:
                (pw,) = struct.unpack_from("<I", blob, start - 4)
                if ((pw >> 14) & 3) in (0, 3):
                    break
                start -= 4
            end = min(len(blob), off + 16)
            pkts = disassemble_hexagon(blob[start:end], base_va + start)
            for pva, insns in pkts:
                joined = "; ".join(insns)
                if re.search(rf"##{target}\b", joined) or re.search(rf"##{target - 0x100000000}\b", joined):
                    candidate_vas.append(pva)
    # Return unique sorted packet VAs.
    return sorted(set(candidate_vas))


def audit_host_cap_feature_bits(insns: list[str]) -> dict[str, Any]:
    """Inspect disassembled HOST_CAP packets for which feature_list bits are tested."""
    joined = "\n".join(insns)
    checks = {
        "bit0_r0": bool(re.search(r"\btstbit\(r0,#0\)", joined)),
        "bit1_tested": bool(re.search(r"\b(?:tstbit|bitsclr)\([^,]+,#(?:1\b|2\b)", joined))
        and not re.search(r"\bbitsclr\(r\d+,#2\)", joined) is False,
        "bit2_mask4": bool(re.search(r"\bbitsclr\(r2,#4\)", joined)),
        "bit3_mask8": bool(re.search(r"\bbitsclr\(r4,#8\)", joined)),
        "bit4_r0": bool(re.search(r"\btstbit\(r0,#4\)", joined)),
    }
    tested = []
    if checks["bit0_r0"]:
        tested.append(0)
    if re.search(r"\btstbit\(r0,#1\)", joined) or re.search(r"\bbitsclr\(r\d+,#2\)", joined):
        tested.append(1)
    if checks["bit2_mask4"]:
        tested.append(2)
    if checks["bit3_mask8"]:
        tested.append(3)
    if checks["bit4_r0"]:
        tested.append(4)
    return {"tested_bits": sorted(set(tested)), "checks": checks}


def decode_vdev_set_param(words: list[int]) -> tuple[int, int, int]:
    """Decode WMI_VDEV_SET_PARAM_CMDID words: (vdev_id, param_id, param_value)."""
    assert len(words) >= 4, f"Expected >=4 words, got {len(words)}"
    return words[1], words[2], words[3]


def verify_amss_qmi_dispatcher(dump_dir: pathlib.Path) -> dict[str, Any]:
    """Audit amss20.bin seg[16] QMI WLFW request dispatcher and 0x015423b4 xref."""
    fw = (dump_dir / "os4040/firmware/kiwi/amss20.bin").read_bytes()
    segs = parse_elf32_segments(fw)

    disp_pkts = disassemble_hexagon(read_va(fw, segs, 0x01822C0C, 0xA00), 0x01822C0C)
    tail_pkts = disassemble_hexagon(read_va(fw, segs, 0x01823600, 0x100), 0x01823600)
    mlo_pkts = disassemble_hexagon(read_va(fw, segs, 0x01823A48, 0x68), 0x01823A48)
    qdss_pkts = disassemble_hexagon(read_va(fw, segs, 0x01A27B10, 0xC0), 0x01A27B10)
    bit2_pkts = disassemble_hexagon(read_va(fw, segs, 0x014BAAD4, 0x4C), 0x014BAAD4)

    # Extract all cmp.eq(r17,#<id>) IDs in 0x01822c0c..0x01823600.
    msg_ids: set[int] = set()
    for _, insns in disp_pkts:
        for ins in insns:
            for m in re.finditer(r"cmp\.eq\(r17,#(\d+)\)", ins):
                msg_ids.add(int(m.group(1)))
    expected_ids = {
        0x20, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x29, 0x2F, 0x30, 0x31, 0x33,
        0x34, 0x36, 0x3C, 0x40, 0x42, 0x43, 0x44, 0x45, 0x49, 0x4A, 0x4C, 0x4E,
        0x4F, 0x50, 0x53, 0x55, 0x56, 0x57, 0x59, 0x5A, 0x5B, 0x5D, 0x5E,
    }
    assert msg_ids == expected_ids, f"QMI ID mismatch: extra={msg_ids - expected_ids}, missing={expected_ids - msg_ids}"
    assert 0x3B not in msg_ids, "QMI 0x3b (59) unexpectedly present in dispatcher"

    def _joined(pkts: list[tuple[int, list[str]]], lo: int, hi: int) -> str:
        return "\n".join(f"{va:#010x}: {'; '.join(ins)}" for va, ins in pkts if lo <= va < hi)

    # Verify seg[22] restart_level string at 0x0166e270.
    s22 = read_va(fw, segs, 0x0166E270, 56)
    assert s22.startswith(b"qmi_platform.c:QMI Platform: restart level req received"), s22

    # QMI 0x0055 (#85, 0x01822ddc..0x01822e28): stores pcss_recovery to 0x015423b4 (22291380).
    h55 = _joined(disp_pkts, 0x01822DDC, 0x01822E2C)
    assert "cmp.eq(r17,#85)" in h55 and "##27673804" in h55
    assert "memw(##22291380) = r2.new" in h55 and "jump 0x0182359c" in h55
    assert not re.search(r"##-5[0-3]\d{7}|##376\d{7}", h55), "Unexpected MMIO in QMI 0x55"

    # Exhaustive ##22291380 (0x015423b4) xref across all amss20 PF_X and all 28 ROM windows.
    amss_hits: list[dict[str, Any]] = []
    for s in segs:
        if not (s["flags"] & 1):
            continue
        blob = fw[s["off"] : s["off"] + s["filesz"]]
        for pva in find_exact_imm_in_blob(blob, s["va"], 22291380):
            amss_hits.append({"seg": s["idx"], "va": f"{pva:#010x}"})
    assert [(h["seg"], h["va"]) for h in amss_hits] == [
        (7, "0x0136fbc8"),
        (16, "0x01822e18"),
        (16, "0x018997d4"),
        (16, "0x018d6428"),
    ], f"Unexpected 0x015423b4 xrefs: {amss_hits}"

    pre_assert = "\n".join(
        "; ".join(ins) for _, ins in disassemble_hexagon(read_va(fw, segs, 0x018D6428, 0x24), 0x018D6428)
    )
    assert "call 0x01279434" in pre_assert and "r0 = #392" in pre_assert

    rom_bins = sorted(dump_dir.glob("android-*/w_*.bin"))
    assert len(rom_bins) >= 28, f"Expected >=28 ROM bins, got {len(rom_bins)}"
    rom_015423b4_hits = 0
    for rp in rom_bins:
        m = re.search(r"w_([0-9a-fA-F]+)\.bin$", rp.name)
        assert m
        base = int(m.group(1), 16) | 0x01000000
        rom_015423b4_hits += len(find_exact_imm_in_blob(rp.read_bytes(), base, 22291380))
    assert rom_015423b4_hits == 0, f"Unexpected ROM hits for 0x015423b4: {rom_015423b4_hits}"

    # QMI 0x0057 (#87, 0x018231cc..0x01823228): read-only query calling 0x0196dcec -> 0x018235c4.
    h57 = _joined(disp_pkts, 0x018231CC, 0x0182322C)
    assert "cmp.eq(r17,#87)" in h57 and "call 0x0196dcec" in h57 and "jump 0x018235c4" in h57

    # QMI 0x0044 (#68, 0x01822da8..0x01822dc0): calls 0x01a27b10; verify 0x01a27b10 runs QDSS.
    h44 = _joined(disp_pkts, 0x01822DA8, 0x01822DC4)
    h44_callee = _joined(qdss_pkts, 0x01A27B10, 0x01A27BD0)
    assert "cmp.eq(r17,#68)" in h44 and "call 0x01a27b10" in h44
    assert "call 0x01a27968" in h44_callee and "call 0x01822630" in h44_callee

    # QMI 0x0034 (#52, HOST_CAP): 568 B copy, feature_list bits {0, 2, 3, 4}, bit 1 unused.
    h34_all = ["; ".join(ins) for _, ins in (tail_pkts + mlo_pkts)]
    joined34 = "\n".join(h34_all)
    assert "r2 = #568" in joined34 and "memb(r19+#176)" in joined34
    assert "call 0x014baad4" in joined34
    feat_audit = audit_host_cap_feature_bits(h34_all)
    assert feat_audit["tested_bits"] == [0, 2, 3, 4], f"Unexpected feature_list bits: {feat_audit}"
    bit2_txt = _joined(bit2_pkts, 0x014BAAD4, 0x014BAB10)
    assert "memb(##22186160) = r5" in bit2_txt and "dealloc_return" in bit2_txt

    return {
        "dispatcher_msg_count": len(msg_ids),
        "dispatcher_msg_ids_hex": sorted(hex(x) for x in msg_ids),
        "qmi_0x3b_present": 0x3B in msg_ids,
        "qmi_0x55_target_va": "0x015423b4",
        "amss_0x015423b4_hits": amss_hits,
        "rom_bins_checked": len(rom_bins),
        "rom_0x015423b4_hits": rom_015423b4_hits,
        "host_cap_struct_bytes": 568,
        "host_cap_tested_feature_bits": feat_audit["tested_bits"],
    }


def verify_cnss2_and_pass2_qmi(dump_dir: pathlib.Path) -> dict[str, Any]:
    """Verify cnss2.ko QMI senders, ipc_logs_pre Pass 2 timeline, and WifiWlfw.h coverage."""
    cnss_path = dump_dir / "os4040/modules/wifi-ref/cnss2.ko"
    dis_full = subprocess.check_output([str(LLVM_OBJDUMP), "-d", "-r", str(cnss_path)], text=True)

    # Collect all qmi_send_request call sites and msg IDs (w3).
    cur_fn = None
    buf: list[str] = []
    qmi_sites: dict[str, list[int | None]] = {}
    for line in dis_full.splitlines():
        fm = re.match(r"^[0-9a-f]+ <([^>]+)>:", line)
        if fm:
            cur_fn = fm.group(1)
            buf.clear()
            continue
        buf.append(line)
        if len(buf) > 25:
            buf.pop(0)
        if "R_AARCH64_CALL26" in line and line.strip().endswith("qmi_send_request"):
            w3_vals = [
                int(m.group(1), 16)
                for bl in buf[-15:]
                if (m := re.search(r"mov\s+w3,\s+#(0x[0-9a-f]+)", bl))
            ]
            assert cur_fn
            qmi_sites.setdefault(cur_fn, []).append(w3_vals[-1] if w3_vals else None)

    total_qmi_sites = sum(len(v) for v in qmi_sites.values())
    assert total_qmi_sites == 33, f"Expected 33 qmi_send_request sites, got {total_qmi_sites}"
    all_cnss_qmi_ids = {x for v in qmi_sites.values() for x in v if x is not None}
    assert 0x57 not in all_cnss_qmi_ids, "QMI 0x57 unexpectedly present in cnss2.ko"
    assert qmi_sites.get("cnss_send_subsys_restart_level_msg") == [0x55]
    assert sorted(x for x in (qmi_sites.get("cnss_wlfw_server_arrive") or []) if x is not None) == [0x20, 0x34]
    assert qmi_sites.get("cnss_wlfw_qdss_dnld_send_sync") == [0x44]
    assert qmi_sites.get("cnss_wlfw_send_pcie_gen_speed_sync") == [0x53]
    assert qmi_sites.get("cnss_wlfw_tme_patch_dnld_send_sync") == [0x5B]

    fn_blocks: dict[str, str] = {}
    cur_lines: list[str] = []
    cur_name: str | None = None
    for line in dis_full.splitlines():
        fm = re.match(r"^[0-9a-f]+ <([^>]+)>:", line)
        if fm:
            if cur_name is not None:
                fn_blocks[cur_name] = "\n".join(cur_lines)
            cur_name = fm.group(1)
            cur_lines = [line]
        elif cur_name is not None:
            cur_lines.append(line)
    if cur_name is not None:
        fn_blocks[cur_name] = "\n".join(cur_lines)

    tme_dis = fn_blocks["cnss_wlfw_tme_patch_dnld_send_sync"]
    assert "mov\tw9, #0x110e" in tme_dis and "cmp\tx8, x9" in tme_dis and "mov\tw21, wzr" in tme_dis

    pcie_dis = fn_blocks["cnss_wlfw_send_pcie_gen_speed_sync"]
    assert "ldrb\tw8, [x22, #0x10]" in pcie_dis and "cbz\tw8," in pcie_dis

    srv_dis = fn_blocks["cnss_wlfw_server_arrive"]
    assert "mov\tw2, #0x238" in srv_dis and "mov\tw3, #0x34" in srv_dis

    ssr_dis = fn_blocks["cnss_send_subsys_restart_level_msg"]
    assert "mov\tw3, #0x55" in ssr_dis and "mov\tw4, #0x4" in ssr_dis

    # Verify Android Pass 2 cold-boot timeline in ipc_logs_pre.txt.
    ipc_lines = (dump_dir / "android-baseline-20261213/ipc_logs_pre.txt").read_text(errors="replace").splitlines()
    pass2_lines: list[str] = []
    for ln in ipc_lines:
        m = re.match(r"^\s*\[\s*(\d+\.\d+)/", ln)
        if m and PASS2_START_S <= float(m.group(1)) <= PASS2_END_S:
            pass2_lines.append(ln)
    pass2_txt = "\n".join(pass2_lines)

    pass2_markers = [
        (0x20, "cnss_wlfw_ind_register_send_sync: Sending indication register message"),
        (0x34, "cnss_wlfw_host_cap_send_sync: Sending host capability message"),
        (0x36, "cnss_wlfw_respond_mem_send_sync: Sending respond memory message"),
        (0x24, "cnss_wlfw_tgt_cap_send_sync: Sending target capability message"),
        (0x25, "cnss_wlfw_bdf_dnld_send_sync: Downloading BDF: kiwi/bd_o81.elf, size: 88800"),
        (0x3C, "cnss_wlfw_m3_dnld_send_sync: Sending M3 information message"),
        (0x44, "cnss_wlfw_qdss_dnld_send_sync: Downloading QDSS: kiwi/qdss_trace_config_v2.cfg, size: 4939"),
        (0x55, "cnss_send_subsys_restart_level_msg: Sending pcss recovery status: 1"),
        (0x2F, "cnss_wlfw_ini_send_sync: Sending ini sync request, state: 0x6e20017, fw_log_mode: 1"),
        (0x23, "cnss_wlfw_wlan_cfg_send_sync: Sending WLAN config message"),
        (0x22, "cnss_wlfw_wlan_mode_send_sync: Sending mode message, mode: MISSION(0)"),
    ]
    for qid, needle in pass2_markers:
        assert needle in pass2_txt, f"Missing Pass 2 marker for QMI {qid:#04x}: {needle}"
    assert "qmi_send_wait: req 55 success" in pass2_txt
    assert "cnss_wlfw_send_pcie_gen_speed_sync: PCIE Gen speed not setup" in pass2_txt
    assert "dynamic feature" not in pass2_txt.lower()
    assert "Downloading TME" not in pass2_txt

    # Verify WifiWlfw.h implements 10/11 Pass 2 QMI request types (all except benign SSR 0x55).
    wlfw_h = (ROOT / "drivers/soc/wifi/PianoWifi/WifiWlfw.h").read_text()
    for sym in (
        "kWlfwIndRegister",
        "kWlfwHostCap",
        "kWlfwRespondMem",
        "kWlfwCap",
        "kWlfwBdfDownload",
        "kWlfwM3Info",
        "kWlfwQdssDownload",
        "kWlfwWlanIni",
        "kWlfwWlanCfg",
        "kWlfwWlanMode",
    ):
        assert sym in wlfw_h, f"WifiWlfw.h missing {sym}"

    return {
        "cnss2_qmi_send_request_sites": total_qmi_sites,
        "cnss2_has_qmi_0x57": 0x57 in all_cnss_qmi_ids,
        "pass2_qmi_types_sent": [hex(q) for q, _ in pass2_markers],
        "pass2_qmi_count": len(pass2_markers),
        "pianowifi_implemented_of_pass2": 10,
        "sole_unimplemented_pass2_qmi": "0x55 (cnss_send_subsys_restart_level_msg: pcss recovery=1)",
    }


def verify_run2_rom_wmi(dump_dir: pathlib.Path) -> dict[str, Any]:
    """Audit all 14 Run 2 ROM-only WMI cmds (0x05008/0x1c005/0x29002) and qca_cld3 callers."""
    kprobe_lines = (dump_dir / "android-baseline-20261213/kprobe_wmi_init_full.txt").read_text(
        errors="replace"
    ).splitlines()

    vdev_set_params: list[dict[str, int]] = []
    keep_alives: list[dict[str, Any]] = []
    ch_avoids: list[dict[str, Any]] = []

    for ln in kprobe_lines[997:]:
        if "pw_init_0:" not in ln:
            continue
        cm = re.search(r"cmd=(0x[0-9a-fA-F]+)", ln)
        lm = re.search(r"len=(\d+)", ln)
        if not cm or not lm:
            continue
        cid = int(cm.group(1), 16)
        length = int(lm.group(1))
        words = [int(w, 16) for _, w in sorted(
            ((int(m.group(1)), m.group(2)) for m in re.finditer(r"\bw(\d+)=(0x[0-9a-fA-F]+)", ln))
        )]
        if cid == 0x05008:
            assert length == 16 and words[0] == 0x005F000C
            vdev_id, param_id, param_val = decode_vdev_set_param(words)
            vdev_set_params.append({"vdev": vdev_id, "param_id": param_id, "val": param_val})
        elif cid == 0x1C005:
            assert length == 40 and words[0] == 0x007F0010 and all(w == 0 for w in words[6:16])
            keep_alives.append({"vdev": words[1], "method": words[2], "code": words[3], "interval_s": words[4]})
        elif cid == 0x29002:
            assert length == 4 and words[0] == 0x01140000
            ch_avoids.append({"len": length, "w0": hex(words[0])})

    assert len(vdev_set_params) == 10, f"Expected 10 0x05008 cmds, got {len(vdev_set_params)}"
    assert len(keep_alives) == 2, f"Expected 2 0x1c005 cmds, got {len(keep_alives)}"
    assert len(ch_avoids) == 2, f"Expected 2 0x29002 cmds, got {len(ch_avoids)}"

    grouped: dict[tuple[int, int], list[int]] = {}
    for item in vdev_set_params:
        grouped.setdefault((item["param_id"], item["val"]), []).append(item["vdev"])
    assert grouped == {
        (0x30, 1): [0, 1, 2],
        (0x2C, 0x21): [0, 1, 2],
        (0x81, 1): [0, 1],
        (0xBE, 4): [0, 2],
    }, f"Unexpected 0x05008 param grouping: {grouped}"

    assert keep_alives == [
        {"vdev": 0, "method": 1, "code": 1, "interval_s": 0x1E},
        {"vdev": 1, "method": 1, "code": 1, "interval_s": 0x1E},
    ]

    # Verify qca_cld3_kiwi_v2.ko exact call sites for all 4 params + keep_alive + ch_avoid.
    cld_path = dump_dir / "os4040/modules/wifi-ref/qca_cld3_kiwi_v2.ko"
    sym_checks: list[tuple[list[str], list[str]]] = [
        (
            ["--disassemble-symbols=wma_post_vdev_create_setup"],
            ["ucfg_get_enable_sifs_burst", "mov\tw2, #0x30", "wma_vdev_set_param"],
        ),
        (
            ["--start-address=0x238690", "--stop-address=0x238c00"],
            ["<hdd_vdev_create>:", "wlan_mlme_get_rtt_mac_randomization", "mov\tw1, #0x81", "mov\tw1, #0x2c", "wma_cli_set_command"],
        ),
        (
            ["--disassemble-symbols=hdd_set_vdev_phy_mode"],
            ["mov\tw1, #0xbe", "wma_cli_set_command"],
        ),
        (
            ["--disassemble-symbols=send_set_sta_keep_alive_cmd_tlv"],
            ["wmi_unified_cmd_send_fl"],
        ),
        (
            ["--disassemble-symbols=send_process_ch_avoid_update_cmd_tlv"],
            ["wmi_unified_cmd_send_fl"],
        ),
    ]
    for extra_args, must_have in sym_checks:
        out = subprocess.check_output(
            [str(LLVM_OBJDUMP), "-d", "-r", *extra_args, str(cld_path)],
            text=True,
        )
        for token in must_have:
            assert token in out, f"{extra_args} missing {token}"

    return {
        "run2_rom_wmi_total": len(vdev_set_params) + len(keep_alives) + len(ch_avoids),
        "0x05008_count": len(vdev_set_params),
        "0x05008_unique_params": {
            f"{pid:#04x}={val:#x}": vdevs for (pid, val), vdevs in sorted(grouped.items())
        },
        "0x1c005_keep_alive": keep_alives,
        "0x29002_ch_avoid_count": len(ch_avoids),
    }


def verify_hal_srng_vtable_a0_a4(dump_dir: pathlib.Path) -> dict[str, Any]:
    """Verify HAL_SRNG vtable +0x78 / +0xa0 (0x014c602c) / +0xa4 (0x01f2c450)."""
    fw = (dump_dir / "os4040/firmware/kiwi/amss20.bin").read_bytes()
    segs = parse_elf32_segments(fw)

    vt_a0_ptr_va = 21090464  # 0x0141d0a0
    vt_a4_ptr_va = 21090468  # 0x0141d0a4
    vt_base = vt_a0_ptr_va - 0xA0  # 0x0141d000

    (slot_78,) = struct.unpack_from("<I", read_va(fw, segs, vt_base + 0x78, 4), 0)
    (slot_a0,) = struct.unpack_from("<I", read_va(fw, segs, vt_a0_ptr_va, 4), 0)
    (slot_a4,) = struct.unpack_from("<I", read_va(fw, segs, vt_a4_ptr_va, 4), 0)
    assert slot_78 == 0x01E5582C, hex(slot_78)
    assert slot_a0 == 0x014C602C, hex(slot_a0)
    assert slot_a4 == 0x01F2C450, hex(slot_a4)

    amss_a0 = "\n".join(
        f"{va:#010x}: {'; '.join(ins)}"
        for va, ins in disassemble_hexagon(read_va(fw, segs, 0x014C602C, 0x20), 0x014C602C)
    )
    assert "call 0x014c6044" in amss_a0
    assert "r2 = memw(r16+#8)" in amss_a0
    assert "memw(r2+#16) = setbit(#15)" in amss_a0
    assert "dealloc_return" in amss_a0
    assert "jump 0x01f2c348" in amss_a0

    wf_bytes = (dump_dir / "android-q6rom-20261213/w_f2c000.bin").read_bytes()
    wf_dis = "\n".join(
        f"{va:#010x}: {'; '.join(ins)}"
        for va, ins in disassemble_hexagon(wf_bytes[0x444:0x474], 0x01F2C444)
    )
    assert "r7 = memw(##21090468)" in wf_dis
    assert "r1 = add(r0,#48)" in wf_dis and "r1 = add(r0,#96)" in wf_dis
    assert "r7 = memw(##21090464)" in wf_dis

    return {
        "vt_base": f"{vt_base:#010x}",
        "slot_0x78": f"{slot_78:#010x}",
        "slot_0xa0": f"{slot_a0:#010x}",
        "slot_0xa4": f"{slot_a4:#010x}",
        "slot_0xa0_effect": "memw(memw(ring+#8)+#16) = setbit(#15) then return",
    }


def run_selftest() -> None:
    """Run deterministic self-tests without touching external dump files."""
    assert is_inside_repo(ROOT / "docs/_illegal.json") is True
    assert is_inside_repo(pathlib.Path("/tmp/safe-s58.json")) is False

    # 1. Hexagon packet grouping: 2-word packet (pb=1, pb=3) + duplex (pb=0).
    synth = struct.pack("<III", 0x00004000, 0x0000C000, 0x00000000)
    pkts = group_hexagon_packets(synth, 0x01800000)
    assert pkts == [(0x01800000, [0x00004000, 0x0000C000]), (0x01800008, [0x00000000])], pkts

    # 2. WMI_VDEV_SET_PARAM_CMDID decoder.
    assert decode_vdev_set_param([0x005F000C, 2, 0xBE, 4]) == (2, 0xBE, 4)

    # 3. feature_list bit audit helper.
    fa = audit_host_cap_feature_bits([
        "p0 = tstbit(r0,#0)",
        "p0 = !tstbit(r0,#4)",
        "p0 = bitsclr(r2,#4)",
        "p1 = bitsclr(r4,#8)",
    ])
    assert fa["tested_bits"] == [0, 2, 3, 4], fa


def main() -> int:
    parser = argparse.ArgumentParser(description="§58 pure-offline QMI/WMI/SRNG closure verification")
    parser.add_argument("--selftest", action="store_true", help="Run built-in unit checks")
    parser.add_argument("--check", action="store_true", help="Run full offline binary & log verification")
    parser.add_argument("--dump-dir", type=pathlib.Path, default=DEFAULT_DUMP, help="Path to muyu-private-dump")
    parser.add_argument("--out", type=pathlib.Path, default=None, help="Write JSON report outside repo")
    args = parser.parse_args()

    if args.out is not None and is_inside_repo(args.out):
        print(f"ERROR: refusing to write report inside repository: {args.out}", file=sys.stderr)
        return 2

    if args.selftest:
        run_selftest()
        print("SELFTEST PASS")

    report: dict[str, Any] = {
        "generated_at": datetime.datetime.now(datetime.timezone.utc).isoformat(),
        "dump_dir": str(args.dump_dir),
    }
    if args.check:
        report["qmi_amss20"] = verify_amss_qmi_dispatcher(args.dump_dir)
        report["qmi_cnss2_pass2"] = verify_cnss2_and_pass2_qmi(args.dump_dir)
        report["run2_rom_wmi"] = verify_run2_rom_wmi(args.dump_dir)
        report["hal_srng_vtable"] = verify_hal_srng_vtable_a0_a4(args.dump_dir)
        print(
            "CHECK PASS: "
            f"amss_qmi={report['qmi_amss20']['dispatcher_msg_count']}, "
            f"0x015423b4={len(report['qmi_amss20']['amss_0x015423b4_hits'])}amss/0rom, "
            f"feat_bits={report['qmi_amss20']['host_cap_tested_feature_bits']}, "
            f"pass2_qmi={report['qmi_cnss2_pass2']['pass2_qmi_count']}, "
            f"run2_rom_wmi={report['run2_rom_wmi']['run2_rom_wmi_total']} "
            f"(0x5008={report['run2_rom_wmi']['0x05008_count']}/4uniq, "
            f"0x1c005=2, 0x29002=2), "
            f"vt_a0={report['hal_srng_vtable']['slot_0xa0']}"
        )

    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(report, indent=2) + "\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
