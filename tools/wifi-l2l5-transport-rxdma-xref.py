#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-offline verification for §59: closing the remaining 5 L2-L5 transport
differences (PCIe Gen / MHI wake / MHI 10ch+4er / SMMU / MSI+wake_msi) and
the full whal_rxdma_ring_setup (0x0189be7c..0x0189c628) rx0/rx1/rx3 branches.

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
WIFI_DIR = ROOT / "drivers/soc/wifi/PianoWifi"
LLVM_MC = pathlib.Path("/opt/homebrew/opt/llvm/bin/llvm-mc")
LLVM_OBJDUMP = pathlib.Path("/opt/homebrew/opt/llvm/bin/llvm-objdump")


def is_inside_repo(path: pathlib.Path, repo_root: pathlib.Path = ROOT) -> bool:
    """Return True if path resolves inside repo_root."""
    try:
        path.resolve().relative_to(repo_root.resolve())
        return True
    except ValueError:
        return False


def parse_elf64(ko_bytes: bytes) -> dict[str, Any]:
    """Parse ELF64 sections, symbols, and SHT_RELA entries."""
    (e_shoff,) = struct.unpack_from("<Q", ko_bytes, 40)
    e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", ko_bytes, 58)
    shstr_off, shstr_sz = struct.unpack_from("<QQ", ko_bytes, e_shoff + e_shstrndx * e_shentsize + 24)
    shstr = ko_bytes[shstr_off : shstr_off + shstr_sz]
    secs: dict[str, dict[str, int]] = {}
    sec_by_idx: dict[int, dict[str, Any]] = {}
    for i in range(e_shnum):
        no, stype, sflags, _, soff, ssz, slink, sinfo, _, sentsz = struct.unpack_from(
            "<IIQQQQIIQQ", ko_bytes, e_shoff + i * e_shentsize
        )
        name = shstr[no : shstr.find(b"\x00", no)].decode("ascii", "replace")
        d = {
            "idx": i,
            "name": name,
            "type": stype,
            "flags": sflags,
            "off": soff,
            "size": ssz,
            "link": slink,
            "info": sinfo,
            "entsize": sentsz,
        }
        secs[name] = d
        sec_by_idx[i] = d

    sym_sec = secs[".symtab"]
    str_sec = secs[".strtab"]
    strb = ko_bytes[str_sec["off"] : str_sec["off"] + str_sec["size"]]
    sym_list: list[tuple[str, int, int, int]] = []
    syms: dict[str, tuple[int, int, int]] = {}
    es = sym_sec["entsize"] or 24
    for pos in range(sym_sec["off"], sym_sec["off"] + sym_sec["size"], es):
        st_name, _, _, st_shndx, st_value, st_size = struct.unpack_from("<IBBHQQ", ko_bytes, pos)
        name = strb[st_name : strb.find(b"\x00", st_name)].decode("ascii", "replace")
        sym_list.append((name, st_shndx, st_value, st_size))
        if name:
            syms[name] = (st_shndx, st_value, st_size)

    relas: dict[int, dict[int, tuple[str, int, int, int]]] = {}
    for s in secs.values():
        if s["type"] != 4:
            continue
        m = relas.setdefault(s["info"], {})
        rsz = s["entsize"] or 24
        for pos in range(s["off"], s["off"] + s["size"], rsz):
            r_off, r_info, r_add = struct.unpack_from("<QQq", ko_bytes, pos)
            sname, ssh, sval, _ = sym_list[r_info >> 32]
            m[r_off] = (sname, ssh, sval, r_add)

    return {"bytes": ko_bytes, "secs": secs, "sec_by_idx": sec_by_idx, "syms": syms, "relas": relas}


def read_elf64_cstr(elf: dict[str, Any], shndx: int, off: int) -> str:
    """Read NUL-terminated ASCII string from an ELF64 section."""
    sec = elf["sec_by_idx"][shndx]
    blob = elf["bytes"]
    p = sec["off"] + off
    end = blob.find(b"\x00", p, p + 120)
    return blob[p:end].decode("ascii", "replace") if end > p else ""


def parse_mhi_channels_and_events(elf: dict[str, Any]) -> dict[str, Any]:
    """Decode cnss_mhi_config_default, cnss_mhi_channels (10x56B), and cnss_mhi_events (4x32B)."""
    blob = elf["bytes"]
    relas = elf["relas"]
    sec_by_idx = elf["sec_by_idx"]

    cfg_sh, cfg_val, cfg_sz = elf["syms"]["cnss_mhi_config_default"]
    assert cfg_sz == 48, cfg_sz
    cfg_off = sec_by_idx[cfg_sh]["off"] + cfg_val
    max_ch, timeout_ms, buf_len, num_ch = struct.unpack_from("<IIII", blob, cfg_off)
    (num_ev,) = struct.unpack_from("<I", blob, cfg_off + 24)

    ch_sh, ch_val, ch_sz = elf["syms"]["cnss_mhi_channels"]
    assert ch_sz == 560 and num_ch == 10, (ch_sz, num_ch)
    ch_sec_off = sec_by_idx[ch_sh]["off"]
    ch_rm = relas[ch_sh]
    channels: list[dict[str, Any]] = []
    for idx in range(num_ch):
        entry_val = ch_val + idx * 56
        _, ssh, sval, r_add = ch_rm[entry_val]
        cname = read_elf64_cstr(elf, ssh, sval + r_add)
        chan_num, num_elem = struct.unpack_from("<II", blob, ch_sec_off + entry_val + 8)
        channels.append({"name": cname, "id": chan_num, "elements": num_elem})

    ev_sh, ev_val, ev_sz = elf["syms"]["cnss_mhi_events"]
    assert ev_sz == 128 and num_ev == 4, (ev_sz, num_ev)
    ev_off = sec_by_idx[ev_sh]["off"] + ev_val
    events: list[dict[str, int]] = []
    for idx in range(num_ev):
        w = struct.unpack_from("<8I", blob, ev_off + idx * 32)
        events.append({"elements": w[0], "irq_mod_ms": w[2], "irq": w[4], "priority": w[5]})

    msi_sh, msi_val, msi_sz = elf["syms"]["msi_config.llvm.2798150438302089800"]
    assert msi_sz == 16, msi_sz
    total_vectors, num_users = struct.unpack_from("<II", blob, sec_by_idx[msi_sh]["off"] + msi_val)
    users_sec = elf["secs"][".data..compoundliteral"]
    assert users_sec["size"] == 64 and num_users == 4
    users_rm = relas[users_sec["idx"]]
    msi_users: list[dict[str, Any]] = []
    for idx in range(num_users):
        u_off = idx * 16
        _, ssh, sval, r_add = users_rm[u_off]
        uname = read_elf64_cstr(elf, ssh, sval + r_add)
        nvec, base_vec = struct.unpack_from("<II", blob, users_sec["off"] + u_off + 8)
        msi_users.append({"name": uname, "vectors": nvec, "base": base_vec})

    return {
        "max_channels": max_ch,
        "timeout_ms": timeout_ms,
        "buf_len": buf_len,
        "channels": channels,
        "events": events,
        "msi_total_vectors": total_vectors,
        "msi_users": msi_users,
    }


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
    """Read bytes from highest-index PT_LOAD segment matching VA (WLAN SEG[16])."""
    matches = [s for s in segs if s["va"] <= va and va + size <= s["va"] + s["filesz"]]
    if not matches:
        raise KeyError(f"Unmapped VA {va:#x} ({size} B)")
    s = matches[-1]
    off = s["off"] + (va - s["va"])
    return fw[off : off + size]


def group_hexagon_packets(blob: bytes, base_va: int) -> list[tuple[int, list[int]]]:
    """Group 32-bit Hexagon LE instructions into packets via parse bits [15:14]."""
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
    """Disassemble Hexagon machine words via llvm-mc and rebase relative branch targets."""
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
    """Encode upper 26 bits of target into Hexagon immext match mask."""
    return (((target >> 20) & 0xFFF) << 16) | ((target >> 6) & 0x3FFF)


def find_exact_imm_in_blob(blob: bytes, base_va: int, target: int) -> list[int]:
    """Find sorted packet VAs in blob whose instructions reference exact ##<target>."""
    want = immext_want(target)
    vas: list[int] = []
    for off in range(0, len(blob) - 4, 4):
        (w,) = struct.unpack_from("<I", blob, off)
        if (w & 0xF0000000) == 0 and (w & 0x0000C000) != 0 and (w & 0xFFFF3FFF) == want:
            st = off
            while st > 0:
                (pw,) = struct.unpack_from("<I", blob, st - 4)
                if ((pw >> 14) & 3) in (0, 3):
                    break
                st -= 4
            end = min(len(blob), off + 16)
            for pva, insns in disassemble_hexagon(blob[st:end], base_va + st):
                joined = "; ".join(insns)
                if re.search(rf"##{target}\b", joined) or re.search(rf"##{target - 0x100000000}\b", joined):
                    vas.append(pva)
    return sorted(set(vas))


def verify_l2l5_transport(dump_dir: pathlib.Path) -> dict[str, Any]:
    """Audit MHI 10ch/4er, MSI 32 vectors, PCIe Gen, SMMU coherence, and wake diff."""
    cnss_path = dump_dir / "os4040/modules/wifi-ref/cnss2.ko"
    mhi_path = dump_dir / "os4040/modules/wifi-ref/mhi.ko"
    pci_path = dump_dir / "os4040/modules/wifi-ref/pci-msm-drv.ko"

    elf = parse_elf64(cnss_path.read_bytes())
    mhi_tbl = parse_mhi_channels_and_events(elf)
    assert mhi_tbl["max_channels"] == 0x48 and mhi_tbl["timeout_ms"] == 10000 and mhi_tbl["buf_len"] == 0x8000
    assert [(c["name"], c["id"]) for c in mhi_tbl["channels"]] == [
        ("LOOPBACK", 0), ("LOOPBACK", 1),
        ("DIAG", 4), ("DIAG", 5),
        ("IPCR", 20), ("IPCR", 21),
        ("ADSP_0", 50), ("ADSP_1", 51), ("ADSP_2", 70), ("ADSP_3", 71),
    ]
    assert [e["elements"] for e in mhi_tbl["events"]] == [32, 256, 32, 256]
    assert [e["irq_mod_ms"] for e in mhi_tbl["events"]] == [1, 2, 1, 2]
    assert [e["irq"] for e in mhi_tbl["events"]] == [0, 1, 2, 1]
    assert mhi_tbl["msi_total_vectors"] == 32
    assert [(u["name"], u["vectors"], u["base"]) for u in mhi_tbl["msi_users"]] == [
        ("MHI", 3, 0), ("CE", 10, 3), ("WAKE", 1, 13), ("DP", 18, 14)
    ]
    assert sum(u["vectors"] for u in mhi_tbl["msi_users"]) == 32

    mhi_init_dis = subprocess.check_output(
        [str(LLVM_OBJDUMP), "-d", "-r", "--disassemble-symbols=mhi_init_mmio", str(mhi_path)],
        text=True,
    )
    for reg_off in (0x58, 0x5C, 0x60, 0x64, 0x68, 0x6C, 0x80, 0x84, 0x88, 0x8C, 0x98, 0x9C, 0xA0, 0xA4, 0x10):
        assert f"#{reg_off:#x}" in mhi_init_dis, f"mhi_init_mmio missing reg offset {reg_off:#x}"
    assert "mhi_misc_init_mmio" in mhi_init_dis

    mhi_misc_dis = subprocess.check_output(
        [str(LLVM_OBJDUMP), "-d", "-r", "--disassemble-symbols=mhi_misc_init_mmio", str(mhi_path)],
        text=True,
    )
    for cap_id in ("mov\tw1, #0x3", "mov\tw1, #0x2", "mov\tw1, #0x6"):
        assert cap_id in mhi_misc_dis, f"mhi_misc_init_mmio missing ext cap lookup {cap_id}"

    pci_dis = subprocess.check_output([str(LLVM_OBJDUMP), "-t", str(pci_path)], text=True)
    assert "msm_pcie_cesta_map_apply" in pci_dis and "msm_pcie_config_l1ss" in pci_dis

    ipc_txt = (dump_dir / "android-baseline-20261213/ipc_logs_pre.txt").read_text(errors="replace")
    assert "cnss_mhi_bw_scale: Setting link speed:0x1, width:0x1" in ipc_txt
    assert "msm_pcie_cesta_map_apply: Current perf ol is Gen1 speed" in ipc_txt
    assert "cnss_get_msi_address: Get MSI low addr = 0x98000040, high addr = 0x0" in ipc_txt
    assert "Assign MSI to user: WAKE, num_vectors: 1, user_base_data: 13" in ipc_txt
    assert "Assign MSI to user: CE, num_vectors: 10, user_base_data: 3" in ipc_txt
    assert "Assign MSI to user: DP, num_vectors: 18, user_base_data: 14" in ipc_txt

    suspend_ts = [
        float(m.group(1))
        for ln in ipc_txt.splitlines()
        if "Setting MHI state: SUSPEND(6)" in ln and (m := re.match(r"^\s*\[\s*(\d+\.\d+)/", ln))
    ]
    assert suspend_ts and min(suspend_ts) > 1000.0, f"Unexpected early M3 suspend: {suspend_ts[:3]}"

    dts_txt = (dump_dir / "os4040/live-fdt.dts").read_text(errors="replace")
    pcie_blk = dts_txt[dts_txt.index("pcie@1c00000") : dts_txt.index("pcie@1c00000") + 3000]
    cnss_blk = dts_txt[dts_txt.index("qcom,cnss-kiwi@b0000000") : dts_txt.index("qcom,cnss-kiwi@b0000000") + 3000]
    assert "dma-coherent;" in pcie_blk
    assert "reg = <0xb0000000 0x10000>;" in cnss_blk and 'reg-names = "smmu_iova_ipa";' in cnss_blk

    b80_txt = (dump_dir / "boot80-wifi.log").read_text(errors="replace")
    for token in (
        "status 30220008 (Gen2 x2)",
        "iova: window 0x98000000 + 128 MiB",
        "sctlr 0a5f0127 tcr 00803520",
        "mair0 000000ff",
        "cap 0x50 control 010a -> 015b",
        "32 vector(s) into the sink page",
        "msi sink at mission mode: 1 word(s) changed, the first at +0 = 00004d41",
        "host_cap: nm_modem=0x2 ddr=0x98000000+0x18010000",
    ):
        assert token in b80_txt, f"boot80-wifi.log missing {token}"

    smmu_h = (WIFI_DIR / "WifiSmmuWindow.h").read_text()
    hw_h = (WIFI_DIR / "WifiHw.h").read_text()
    assert "kMair0Wb = 0x000000ffu" in smmu_h and "kTcrSh0Ish = 3u << 12" in smmu_h
    assert "kIovaDdrRangeBytes = 0x18010000u" in hw_h

    return {
        "mhi_channels": len(mhi_tbl["channels"]),
        "mhi_events": len(mhi_tbl["events"]),
        "msi_vectors": mhi_tbl["msi_total_vectors"],
        "msi_users": mhi_tbl["msi_users"],
        "android_first_m3_suspend_s": min(suspend_ts),
        "android_cold_boot_pcie": "Gen1 x1 (bw_scale 0x1/0x1)",
        "boot80_pcie": "Gen2 x2 (status 30220008)",
        "smmu_mair0": "0x000000ff",
    }


def verify_amss_wake_msi_and_rxdma_setup(dump_dir: pathlib.Path) -> dict[str, Any]:
    """Audit amss20 wake_msi (0x01533000/04) and full whal_rxdma_ring_setup branches."""
    fw = (dump_dir / "os4040/firmware/kiwi/amss20.bin").read_bytes()
    segs = parse_elf32_segments(fw)

    pro_dis = "\n".join(
        f"{va:#010x}: {'; '.join(ins)}"
        for va, ins in disassemble_hexagon(read_va(fw, segs, 0x01822C0C, 0x48), 0x01822C0C)
    )
    assert "r25 = ##22228784" in pro_dis  # 0x01532f30; +200 = 0x01532ff8

    valid_hits: list[dict[str, Any]] = []
    val_hits: list[dict[str, Any]] = []
    for s in segs:
        if not (s["flags"] & 1):
            continue
        blob = fw[s["off"] : s["off"] + s["filesz"]]
        for pva in find_exact_imm_in_blob(blob, s["va"], 0x01533000):
            valid_hits.append({"seg": s["idx"], "va": f"{pva:#010x}"})
        for pva in find_exact_imm_in_blob(blob, s["va"], 0x01533004):
            val_hits.append({"seg": s["idx"], "va": f"{pva:#010x}"})

    assert [(h["seg"], h["va"]) for h in valid_hits] == [(16, "0x018186a8")], valid_hits
    assert [(h["seg"], h["va"]) for h in val_hits] == [(16, "0x018186b4")], val_hits

    wake_dis = "\n".join(
        f"{va:#010x}: {'; '.join(ins)}"
        for va, ins in disassemble_hexagon(read_va(fw, segs, 0x018186A8, 0x20), 0x018186A8)
    )
    assert "memb(##22228992)" in wake_dis and "memw(##22228996)" in wake_dis
    assert "jump 0x0122f000" in wake_dis and "jumpr r31" in wake_dis

    # Full whal_rxdma_ring_setup (0x0189be7c..0x0189c62c): rx0, rx1, rx3 convergence to 0x0189c3d0.
    setup_pkts = disassemble_hexagon(read_va(fw, segs, 0x0189BE7C, 0x7B4), 0x0189BE7C)
    setup_txt = "\n".join(f"{va:#010x}: {'; '.join(ins)}" for va, ins in setup_pkts)

    def _slice(lo: int, hi: int) -> str:
        return "\n".join(f"{va:#010x}: {'; '.join(ins)}" for va, ins in setup_pkts if lo <= va < hi)

    assert "r25 = ##-527155200" in _slice(0x0189C010, 0x0189C048)  # 0xe0944000

    # rx0 branch (0xe0942258, 0xe0943028, 0xe094551c) -> jump convergence at 0x0189c3d0.
    rx0_b = _slice(0x0189C048, 0x0189C094) + "\n" + _slice(0x0189C1D4, 0x0189C200)
    assert "r7 = add(r25,##5404)" in rx0_b and "r9 = add(r25,#-7592)" in rx0_b
    assert "r13 = add(r25,#-4056)" in rx0_b and "jump 0x0189c3d0" in rx0_b

    # rx1 branch (0xe0943018, 0xe0942168, 0xe0945500, 0xe094673c/40) -> jump convergence at 0x0189c3d0.
    rx1_b = _slice(0x0189C0D0, 0x0189C1D4)
    for tok in (
        "r2 = ##-527159272",
        "memw(r25+#88) = r2",
        "memw(##3767822140) = r0",
        "memw(##3767822144) = r0",
        "r24 = ##-527163032",
        "r26 = ##-527149824",
        "jump 0x0189c3d0",
    ):
        assert tok in rx1_b, f"rx1 branch missing {tok}"

    # rx3 branch (0xe09424b0, 0xe0943050, 0xe0945534) -> falls through to 0x0189c3d0.
    rx3_b = _slice(0x0189C380, 0x0189C3D0)
    for tok in ("r24 = ##-527162192", "r26 = add(r25,##10036)", "r4 = ##-527159216"):
        assert tok in rx3_b, f"rx3 branch missing {tok}"

    # Shared convergence (0x0189c3d0..0x0189c4a8): rx0, rx1, rx3 share exact tp_addr alloc & HAL_SRNG dispatch.
    common_b = _slice(0x0189C3D0, 0x0189C4B0)
    for tok in ("call 0x01c9488c", "call 0x01c94858", "call 0x01f2c444", "call 0x01c9486c"):
        assert tok in common_b, f"common 0x0189c3d0 path missing {tok}"

    # rx0 filter mask 0x09249249 (h_probe).
    assert "##153391689" in _slice(0x0189C4E8, 0x0189C53C)
    assert setup_txt

    return {
        "wake_msi_valid_hits": len(valid_hits),
        "wake_msi_hits": len(val_hits),
        "wake_msi_reader": "seg[16]:0x018186a8 -> jump 0x0122f000",
        "setup_convergence_va": "0x0189c3d0",
        "setup_shared_calls": ["0x01c9488c", "0x01c94858", "0x01f2c444", "0x01c9486c"],
        "rx0_r0_r2": ["0xe0942258", "0xe0943028"],
        "rx1_r0_r2": ["0xe0942168", "0xe0943018"],
        "rx3_r0_r2": ["0xe09424b0", "0xe0943050"],
    }


def run_selftest() -> None:
    """Run deterministic self-tests without reading external dumps."""
    assert is_inside_repo(ROOT / "docs/_illegal.json") is True
    assert is_inside_repo(pathlib.Path("/tmp/safe-s59.json")) is False

    # 1. Hexagon immext encoding helper matches 0x01533000.
    assert immext_want(0x01533000) == ((0x015 << 16) | 0x0CC0)

    # 2. Signed offset resolution sanity in whal_rxdma_ring_setup registers.
    assert (0xE0944000 - 7592) & 0xFFFFFFFF == 0xE0942258
    assert (0xE0944000 - 4056) & 0xFFFFFFFF == 0xE0943028
    assert (0xE0944000 + 10036) & 0xFFFFFFFF == 0xE0946734  # r25+#10036 in rx3 tail


def main() -> int:
    parser = argparse.ArgumentParser(description="§59 pure-offline L2-L5 & whal_rxdma_ring_setup closure verification")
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
        report["l2l5_transport"] = verify_l2l5_transport(args.dump_dir)
        report["wake_msi_and_rxdma_setup"] = verify_amss_wake_msi_and_rxdma_setup(args.dump_dir)
        print(
            "CHECK PASS: "
            f"mhi={report['l2l5_transport']['mhi_channels']}ch/{report['l2l5_transport']['mhi_events']}er, "
            f"msi={report['l2l5_transport']['msi_vectors']}vecs, "
            f"m3_first={report['l2l5_transport']['android_first_m3_suspend_s']:.1f}s, "
            f"wake_msi={report['wake_msi_and_rxdma_setup']['wake_msi_valid_hits']}/"
            f"{report['wake_msi_and_rxdma_setup']['wake_msi_hits']}@0x018186a8, "
            f"rxdma_setup_merge={report['wake_msi_and_rxdma_setup']['setup_convergence_va']}"
        )

    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(report, indent=2) + "\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
