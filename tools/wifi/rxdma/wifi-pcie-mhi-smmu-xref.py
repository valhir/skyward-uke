#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-offline deep xref comparing stock Android platform drivers
(pci-msm-drv.ko, cnss2.ko, mhi.ko) and live-fdt.dts against PianoWifi
(WifiBringup.h, WifiPhySeq.h, WifiSmmuWindow.h, WifiMhi.h, WifiHw.h,
WifiChannels.h, PianoWifi.cpp) and boot76-wifi.log.

Usage:
    python3 tools/wifi/rxdma/wifi-pcie-mhi-smmu-xref.py --selftest
    python3 tools/wifi/rxdma/wifi-pcie-mhi-smmu-xref.py --check [--out <outside-repo>]
    python3 tools/wifi/rxdma/wifi-pcie-mhi-smmu-xref.py --selftest --check [--out <outside-repo>]

Refuses to write `--out` inside the git repository (exits with code 2).
"""

from __future__ import annotations

import argparse
import json
import pathlib
import re
import struct
import sys
import tempfile
from typing import Any

ROOT = pathlib.Path(__file__).resolve().parents[3]
DEFAULT_DTS = ROOT.parent / "muyu-private-dump/os4040/live-fdt.dts"
DEFAULT_MOD_DIR = ROOT.parent / "muyu-private-dump/os4040/modules/wifi-ref"
DEFAULT_BOOT76_LOG = ROOT.parent / "muyu-private-dump/boot76-wifi.log"

# Exact ELF64 binary anchors verified against stock Android OS4.0.4.0 modules.
PCI_MSM_ANCHORS: list[tuple[str, int, int, str]] = [
    (".text", 0xBAEC, 0x52800080, "mov w0, #4 (PARF_DEVICE_TYPE RC)"),
    (".text", 0xBB74, 0x5286CBC0, "mov w0, #0x365e (PARF_SYS_CTRL SM8635)"),
    (".text", 0xBB98, 0x321C0000, "orr w0, w0, #0x10 (PARF_MHI_CLOCK_RESET_CTRL +0x174)"),
    (".text", 0xBBD8, 0x529A4048, "mov w8, #0xd202 (PARF_INT_ALL_MASK lo)"),
    (".text", 0xBBE0, 0x72AFF008, "movk w8, #0x7f80, lsl #16 (PARF_INT_ALL_MASK = 0x7f80d202)"),
    (".text", 0xBC9C, 0x910D6114, "add x20, x8, #0x358 (PARF_SLV_ADDR_SPACE_SIZE)"),
    (".text", 0xBCC8, 0x32010000, "orr w0, w0, #0x80000000 (PARF_AXI_MSTR_WR_ADDR_HALT +0x1a8)"),
    (".text", 0xC4CC, 0xAA1403E1, "PARF+0x2c4 clear bit0 / set bit8 setup"),
    (".text", 0xC510, 0x321B0000, "orr w0, w0, #0x20 (DBI+0x714 GEN3_RELATED / lane skew)"),
    (".text", 0xD0DC, 0x52858009, "mov w9, #0x2c00 (PARF_BDF_TO_SID_CFG)"),
    (".text", 0xD3B4, 0x912D0114, "add x20, x8, #0xb40 (DBI_AUX_CLK_FREQ)"),
    (".text", 0xD450, 0x32000C00, "orr w0, w0, #0xf (DBI_DEVCTL err reporting enable)"),
]

CNSS2_ANCHORS: list[tuple[str, int, int, str]] = [
    (".text", 0x1DF00, 0x528220E9, "mov w9, #0x1107 (WCN7850 device ID)"),
    (".text", 0x1DF14, 0x7100055F, "cmp w10, #1 (major==1 uses no_satellite, major==2 uses default)"),
    (".text", 0x1DF4C, 0x528221C8, "mov w8, #0x110e (WCN7860 device ID)"),
    (".rodata", 0xE9E0, 0x00000048, "cnss_mhi_config_default.max_channels = 72"),
    (".rodata", 0xE9E4, 0x00002710, "cnss_mhi_config_default.timeout_ms = 10000"),
    (".rodata", 0xE9E8, 0x00008000, "cnss_mhi_config_default.buf_len = 32768"),
    (".rodata", 0xE9EC, 0x0000000A, "cnss_mhi_config_default.num_channels = 10"),
    (".rodata", 0xE9F8, 0x00000004, "cnss_mhi_config_default.num_events = 4"),
    (".data", 0x06B8, 0x00000020, "cnss_mhi_events[0].num_elements = 32"),
    (".data", 0x06D8, 0x00000100, "cnss_mhi_events[1].num_elements = 256"),
    (".data", 0x06F8, 0x00000020, "cnss_mhi_events[2].num_elements = 32"),
    (".data", 0x0718, 0x00000100, "cnss_mhi_events[3].num_elements = 256"),
]

MHI_ANCHORS: list[tuple[str, int, int, str]] = [
    (".text", 0x077C, 0x52800B09, "mov w9, #0x58 (CCABAP_LO)"),
    (".text", 0x0788, 0x52800B8A, "mov w10, #0x5c (CCABAP_HI)"),
    (".text", 0x0988, 0x52800202, "mov w2, #0x10 (MHICFG offset)"),
    (".text", 0x098C, 0x52A01FE3, "mov w3, #0xff0000 (MHICFG NER mask)"),
    (".text", 0x09A8, 0x52BFE003, "mov w3, #0xff000000 (MHICFG NHWER mask)"),
    (".text", 0x19B8, 0x91018100, "add x0, x8, #0x60 (BHIe RXVEC base)"),
    (".text", 0x19C8, 0x52800382, "mov w2, #0x1c (clear 28 B / 7 words)"),
]

EXPECTED_CNSS_CHANNELS: list[tuple[int, int, int, int]] = [
    (0, 32, 1, 1),
    (1, 32, 1, 2),
    (4, 64, 1, 1),
    (5, 64, 1, 2),
    (20, 64, 1, 1),
    (21, 64, 1, 2),
    (50, 64, 3, 0),
    (51, 64, 3, 0),
    (70, 64, 3, 0),
    (71, 64, 3, 0),
]

EXPECTED_CNSS_EVENTS: list[tuple[int, int, int, int]] = [
    (32, 0, 1, 0x00000000),
    (256, 0, 2, 0x00000000),
    (32, 0, 1, 0x00000000),
    (256, 0, 2, 0x00010100),
]


def is_inside_repo(path: pathlib.Path, repo_root: pathlib.Path = ROOT) -> bool:
    """Return True if path resolves inside repo_root (inclusive)."""
    try:
        path.resolve().relative_to(repo_root.resolve())
        return True
    except ValueError:
        return False


def parse_elf64_sections(data: bytes) -> dict[str, tuple[int, int]]:
    """Parse ELF64 little-endian section headers into {name: (file_offset, size)}."""
    if len(data) < 64 or data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        raise ValueError("not an ELF64 little-endian binary")
    e_shoff = struct.unpack_from("<Q", data, 40)[0]
    e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", data, 58)
    if e_shoff + e_shnum * e_shentsize > len(data) or e_shstrndx >= e_shnum:
        raise ValueError("corrupt ELF64 section header table")
    raw_secs: list[tuple[int, int, int]] = []
    for idx in range(e_shnum):
        off = e_shoff + idx * e_shentsize
        sh_name, _, _, _, sh_offset, sh_size = struct.unpack_from("<IIQQQQ", data, off)
        raw_secs.append((sh_name, sh_offset, sh_size))
    str_off, str_sz = raw_secs[e_shstrndx][1], raw_secs[e_shstrndx][2]
    shstr = data[str_off : str_off + str_sz]
    out: dict[str, tuple[int, int]] = {}
    for sh_name, sh_offset, sh_size in raw_secs:
        end = shstr.find(b"\0", sh_name)
        name = shstr[sh_name : end if end != -1 else len(shstr)].decode(errors="replace")
        if name and name not in out:
            out[name] = (sh_offset, sh_size)
    return out


def verify_elf_anchors(
    ko_bytes: bytes,
    anchors: list[tuple[str, int, int, str]],
    label: str,
) -> list[dict[str, Any]]:
    """Verify exact 32-bit little-endian section words against ELF64 anchors."""
    secs = parse_elf64_sections(ko_bytes)
    checked: list[dict[str, Any]] = []
    for sec, sec_off, expected, desc in anchors:
        if sec not in secs:
            raise ValueError(f"{label}: missing section {sec}")
        base_off, size = secs[sec]
        if sec_off + 4 > size:
            raise ValueError(f"{label}: offset {sec}+{sec_off:#x} exceeds section size {size:#x}")
        got = struct.unpack_from("<I", ko_bytes, base_off + sec_off)[0]
        if got != expected:
            raise AssertionError(
                f"{label} {sec}+{sec_off:#x} ({desc}): got {got:#010x}, expected {expected:#010x}"
            )
        checked.append({"section": sec, "offset": hex(sec_off), "value": hex(got), "desc": desc})
    return checked


def extract_dts_block(dts_text: str, marker: str) -> str:
    """Extract balanced {...} block starting at the first occurrence of marker."""
    idx = dts_text.find(marker)
    if idx < 0:
        raise ValueError(f"DTS marker not found: {marker}")
    brace = dts_text.find("{", idx)
    if brace < 0:
        raise ValueError(f"DTS block opening brace not found for: {marker}")
    depth = 0
    for pos in range(brace, len(dts_text)):
        ch = dts_text[pos]
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                return dts_text[idx : pos + 1]
    raise ValueError(f"unterminated DTS block: {marker}")


def parse_phy_sequence_dts(pcie_block: str) -> list[tuple[int, int, int]]:
    """Parse qcom,phy-sequence = <...> triples (offset, value, delay_us)."""
    m = re.search(r"qcom,phy-sequence\s*=\s*<([^>]+)>\s*;", pcie_block, re.S)
    if not m:
        raise ValueError("qcom,phy-sequence not found in pcie@1c00000 node")
    nums = [int(tok, 0) for tok in m.group(1).split()]
    if len(nums) % 3 != 0:
        raise ValueError(f"qcom,phy-sequence length {len(nums)} not divisible by 3")
    return [(nums[i], nums[i + 1], nums[i + 2]) for i in range(0, len(nums), 3)]


def parse_phy_sequence_hdr(hdr_text: str) -> list[tuple[int, int]]:
    """Parse kPhySequence[] {offset, value} pairs from WifiPhySeq.h."""
    return [(int(a, 16), int(b, 16)) for a, b in re.findall(r"\{(0x[0-9a-fA-F]+),\s*(0x[0-9a-fA-F]+)\}", hdr_text)]


def compare_phy_sequences(
    dts_triples: list[tuple[int, int, int]],
    hdr_pairs: list[tuple[int, int]],
) -> tuple[int, int]:
    """Return (mismatch_count, nonzero_delay_count) after length equality check."""
    if len(dts_triples) != len(hdr_pairs):
        raise AssertionError(f"PHY sequence count mismatch: DTS={len(dts_triples)} vs Hdr={len(hdr_pairs)}")
    mismatches = sum(1 for (do, dv, _), (ho, hv) in zip(dts_triples, hdr_pairs) if (do, dv) != (ho, hv))
    nonzero_delays = sum(1 for _, _, delay in dts_triples if delay != 0)
    return mismatches, nonzero_delays


def decode_cnss_mhi_tables(cnss2_bytes: bytes) -> dict[str, Any]:
    """Decode cnss_mhi_config_default, cnss_mhi_channels, and cnss_mhi_events from cnss2.ko."""
    secs = parse_elf64_sections(cnss2_bytes)
    ro_off, ro_sz = secs[".rodata"]
    da_off, da_sz = secs[".data"]
    if 0xE9E0 + 48 > ro_sz or 0xEAA0 + 560 > ro_sz or 0x06B8 + 128 > da_sz:
        raise ValueError("cnss2.ko tables extend past section bounds")
    cfg_words = struct.unpack_from("<12I", cnss2_bytes, ro_off + 0xE9E0)
    channels = []
    for idx in range(10):
        w = struct.unpack_from("<14I", cnss2_bytes, ro_off + 0xEAA0 + idx * 56)
        channels.append({"num": w[2], "elems": w[3], "er": w[5], "dir": w[6], "poll": w[8]})
    events = []
    for idx in range(4):
        w = struct.unpack_from("<8I", cnss2_bytes, da_off + 0x06B8 + idx * 32)
        events.append({"elems": w[0], "intmod_ms": w[1], "irq": w[2], "flags": w[7]})
    return {
        "config_default": {
            "max_channels": cfg_words[0],
            "timeout_ms": cfg_words[1],
            "buf_len": cfg_words[2],
            "num_channels": cfg_words[3],
            "num_events": cfg_words[6],
        },
        "channels": channels,
        "events": events,
    }


def check_dts_and_smmu(dts_path: pathlib.Path, boot76_text: str) -> dict[str, Any]:
    """Verify Layer 1: live-fdt.dts, WifiPhySeq.h, WifiSmmuWindow.h, WifiHw.h, PianoWifi.cpp, boot76."""
    dts_text = dts_path.read_text(errors="ignore")
    pcie_blk = extract_dts_block(dts_text, "qcom,pcie@1c00000 {")
    iommu_blk = extract_dts_block(dts_text, "cnss_pci_iommu_group0 {")
    cnss_blk = extract_dts_block(dts_text, "qcom,cnss-kiwi@b0000000 {")

    required_pcie_tokens = [
        "dma-coherent;",
        "qcom,smmu-sid-base = <0x1400>;",
        "iommu-map = <0x00 0x129 0x1400 0x01 0x100 0x129 0x1401 0x01>;",
        "msi-map = <0x00 0x1a9 0x1400 0x01 0x100 0x1a9 0x1401 0x01>;",
        "qcom,aux-clk-freq = <0x14>;",
        "qcom,slv-addr-space-size = <0x4000000>;",
        "qcom,pcie-phy-ver = <0x6b>;",
        "qcom,phy-status-offset = <0x214>;",
        "qcom,phy-status-bit = <0x06>;",
        "qcom,phy-power-down-offset = <0x240>;",
        "qcom,drv-supported;",
    ]
    for tok in required_pcie_tokens:
        if tok not in pcie_blk:
            raise AssertionError(f"DTS pcie@1c00000 missing token: {tok}")

    required_iommu_tokens = [
        'qcom,iommu-faults = "stall-disable", "HUPCF", "non-fatal";',
        'qcom,iommu-pagetable = "coherent";',
        'qcom,iommu-dma = "fastmap";',
        "qcom,iommu-geometry = <0x98000000 0x18010000>;",
        "qcom,iommu-dma-addr-pool = <0x98000000 0x18000000>;",
        "qcom,iommu-msi-size = <0x1000>;",
    ]
    for tok in required_iommu_tokens:
        if tok not in iommu_blk:
            raise AssertionError(f"DTS cnss_pci_iommu_group0 missing token: {tok}")
    if "qcom,wlan-ramdump-dynamic = <0x780000>;" not in cnss_blk:
        raise AssertionError("DTS qcom,cnss-kiwi missing qcom,wlan-ramdump-dynamic = <0x780000>;")

    phy_hdr = (ROOT / "drivers/soc/wifi/PianoWifi/WifiPhySeq.h").read_text()
    dts_seq = parse_phy_sequence_dts(pcie_blk)
    hdr_seq = parse_phy_sequence_hdr(phy_hdr)
    mismatches, nonzero_delays = compare_phy_sequences(dts_seq, hdr_seq)
    if len(dts_seq) != 115 or mismatches != 0 or nonzero_delays != 0:
        raise AssertionError(
            f"PHY sequence check failed: count={len(dts_seq)}, mismatches={mismatches}, nonzero_delays={nonzero_delays}"
        )

    hw_text = (ROOT / "drivers/soc/wifi/PianoWifi/WifiHw.h").read_text()
    smmu_text = (ROOT / "drivers/soc/wifi/PianoWifi/WifiSmmuWindow.h").read_text()
    cpp_text = (ROOT / "drivers/soc/wifi/PianoWifi/PianoWifi.cpp").read_text()

    for snippet, name in [
        ("kIovaWindowBase = 0x98000000u", "WifiHw.h kIovaWindowBase"),
        ("kRddmBytes = 0x780000", "WifiHw.h kRddmBytes"),
        ("kMhiSegBytes = 512 * 1024", "WifiHw.h kMhiSegBytes"),
    ]:
        if snippet not in hw_text:
            raise AssertionError(f"Missing expected constant: {name}")
    for snippet, name in [
        ("kSctlrCoherent = (2u << 26) | (2u << 24) | (1u << 22) | (1u << 20) | (0xfu << 16)", "kSctlrCoherent"),
        ("kTcrWindow = kT0sz | kTcrIrgn0WbRwa | kTcrOrgn0WbRwa | kTcrSh0Ish | (1u << 23)", "kTcrWindow"),
        ("kMair0Wb = 0x000000ffu", "kMair0Wb"),
        ("kCbarStage1 = 1u << 16 | 0xfu << 12 | 3u << 8", "kCbarStage1"),
        ("kFsrFaults = 0xc00001feu", "kFsrFaults"),
    ]:
        if snippet not in smmu_text:
            raise AssertionError(f"Missing expected SMMU setting: {name}")

    # Confirm CPU-side DMA window stays cached (matching SMMU WB coherent attributes).
    if "gDmaMap = nullptr;\n  uint8_t *va = cached;" not in cpp_text:
        raise AssertionError("PianoWifi.cpp tryAllocDmaWindow no longer assigns cached mapping to gArena")
    if "cleanToPoc(cached, size_t(bytes));" not in cpp_text:
        raise AssertionError("PianoWifi.cpp missing initial cleanToPoc(cached)")

    for line_frag in [
        "iova: window 0x98000000 + 128 MiB",
        "stream 0x1401 translates through bank 69 (smr 80001401 s2cr 00000045 sctlr 0a5f0127 tcr 00803520 tcr2 00038071 mair0 000000ff cbar 0001f300 cba2r 00000001)",
        "SMMU sCR0 00280406, global fault sGFSR 00000000",
        "SMMU bank 69 (the 32-bit window): sctlr 0a5f0127 tcr 00803520 tcr2 00038071 mair0 000000ff cbar 0001f300 cba2r 00000001 fsr 00000400",
    ]:
        if line_frag not in boot76_text:
            raise AssertionError(f"boot76-wifi.log missing SMMU/IOVA line: {line_frag}")

    return {
        "phy_sequence_count": len(dts_seq),
        "phy_sequence_mismatches": mismatches,
        "phy_sequence_nonzero_delays": nonzero_delays,
        "android_iova_pool": "0x98000000+0x18000000",
        "macos_iova_window": "0x98000000+0x08000000",
        "cpu_dma_mapping": "cached (Normal WB-Cacheable, coherent with bank 69 sctlr=0a5f0127 mair0=0xff)",
        "boot76_smmu_faults": {"sGFSR": "0x00000000", "cb69_fsr": "0x00000400 (zero fault bits)"},
    }


def check_pcie_driver_and_boot76(mod_dir: pathlib.Path, boot76_text: str) -> dict[str, Any]:
    """Verify Layer 2: pci-msm-drv.ko anchors vs WifiBringup.h and boot76-wifi.log."""
    pci_ko = (mod_dir / "pci-msm-drv.ko").read_bytes()
    anchors = verify_elf_anchors(pci_ko, PCI_MSM_ANCHORS, "pci-msm-drv.ko")

    bringup_text = (ROOT / "drivers/soc/wifi/PianoWifi/WifiBringup.h").read_text()
    hw_text = (ROOT / "drivers/soc/wifi/PianoWifi/WifiHw.h").read_text()
    for snippet, name in [
        ("kParfSysCtrlSm8635 = 0x0000365eu", "WifiHw.h kParfSysCtrlSm8635"),
        ("kParfMhiClockResetCtrlBypass = 1u << 4", "WifiHw.h kParfMhiClockResetCtrlBypass"),
        ("kParfAxiMstrWrHaltEnable = 1u << 31", "WifiHw.h kParfAxiMstrWrHaltEnable"),
        ("kAuxClkFreqMhz = 0x14u", "WifiHw.h kAuxClkFreqMhz"),
        ("kDbiLaneSkewBit = 1u << 5", "WifiHw.h kDbiLaneSkewBit"),
        ("wr(hw, kWinParf, kParfSlvSpaceHi, 0x80000000u", "WifiBringup.h PARF_SLV_SPACE_HI"),
    ]:
        if snippet not in (hw_text + "\n" + bringup_text):
            raise AssertionError(f"Missing expected PCIe bringup constant/write: {name}")

    for line_frag in [
        "PARF: device type 00000004 phy_ctrl 00000900 dbi base 60000000 atu base 60001000 slave space hi 80000000 sys 0000365e ltssm 00000100",
        "PARF/DBI SM8635: parf+0x2c4 00000068 -> 00000168, dbi+0x714 08000000 -> 08000020",
        "PARF: BDF-to-SID hash of 0x100 is 21, entry 01000100, cfg 00000000 (table)",
        "link: debug0 036ac411 (LTSSM 0x11 L0) debug1 08000010 (up) status 30220008 (Gen2 x2)",
        "dma: TLPs since the doorbell, root port: tx MRd 813 tx MWr 35 tx CplD 67237 tx Cpl 0 rx MRd 67237 rx MWr 17 rx CplD 813 rx Cpl 0 UR 0 CA 0 CTO 0",
        "dma: endpoint command/status 00100406, device control/status 00102810; AER uncorrectable 00000000 correctable 00000000",
        "dma: PARF sys 0000365e 2c4 00000168 1a8 80000014 350 60000000 358 00000000 35c 80000000 634 60001000; DBI 714 08000020",
    ]:
        if line_frag not in boot76_text:
            raise AssertionError(f"boot76-wifi.log missing PCIe parity line: {line_frag}")

    return {
        "pci_msm_anchors_verified": len(anchors),
        "harmless_host_deltas": [
            "PARF+0x358/35c: stock writes 0x04000000 (64 MiB from DT) vs PianoWifi 0/0x80000000",
            "PARF+0x22c: stock writes 0x7f80d202 IRQ mask vs polled PianoWifi leaves masked",
            "DBI+0x78 / Link speed: stock enables AER/DEVCTL[3:0] & Gen3+L1ss vs boot76 0x2810 Gen2 x2 (zero UR/CA/CTO, zero AER)",
        ],
    }


def check_mhi_drivers_and_boot76(mod_dir: pathlib.Path, boot76_text: str) -> dict[str, Any]:
    """Verify Layer 3: cnss2.ko + mhi.ko anchors/tables vs WifiMhi.h / WifiChannels.h / boot76."""
    cnss2_bytes = (mod_dir / "cnss2.ko").read_bytes()
    mhi_bytes = (mod_dir / "mhi.ko").read_bytes()

    cnss2_anchors = verify_elf_anchors(cnss2_bytes, CNSS2_ANCHORS, "cnss2.ko")
    mhi_anchors = verify_elf_anchors(mhi_bytes, MHI_ANCHORS, "mhi.ko")
    tables = decode_cnss_mhi_tables(cnss2_bytes)

    got_ch = [(c["num"], c["elems"], c["er"], c["dir"]) for c in tables["channels"]]
    if got_ch != EXPECTED_CNSS_CHANNELS:
        raise AssertionError(f"cnss_mhi_channels mismatch: {got_ch} != {EXPECTED_CNSS_CHANNELS}")
    got_ev = [(e["elems"], e["intmod_ms"], e["irq"], e["flags"]) for e in tables["events"]]
    if got_ev != EXPECTED_CNSS_EVENTS:
        raise AssertionError(f"cnss_mhi_events mismatch: {got_ev} != {EXPECTED_CNSS_EVENTS}")

    hw_text = (ROOT / "drivers/soc/wifi/PianoWifi/WifiHw.h").read_text()
    mhi_hdr = (ROOT / "drivers/soc/wifi/PianoWifi/WifiMhi.h").read_text()
    for snippet, name in [
        ("kChanIpcrOut = 20, kChanIpcrIn = 21", "WifiHw.h IPCR channels"),
        ("kIpcrElements = 64, kIpcrBufferBytes = 8 * 1024", "WifiHw.h IPCR depth"),
        ("kIpcrEventRing = 1", "WifiHw.h IPCR event ring"),
        ("kMhiCommandElements = 128", "WifiMhi.h kMhiCommandElements"),
        ("c.eventBytes[0] = 32 * kMhiElement", "WifiMhi.h ER0 32 elems"),
        ("c.eventBytes[1] = 256 * kMhiElement", "WifiMhi.h ER1 256 elems"),
        ("for (uint32_t off = kBhieRxVecAddrLo; off <= kBhieRxVecStatus; off += 4, ++n)", "WifiMhi.h 7-word RXVEC clear"),
    ]:
        if snippet not in (hw_text + "\n" + mhi_hdr):
            raise AssertionError(f"Missing expected MHI setting: {name}")

    for line_frag in [
        "level 4: BAR0 mapped (0x60400000 + 0x200000); MHIREGLEN 00000100, BHIOFF 00000100, BHIEOFF 00000224, MHISTATUS 00000000",
        "chip TCSR version 40170200 (major 2)",
        "7 receive vector words cleared",
        "level 4 (AMSS entry): BHI err cafecace (cafecace cafecace cafecace) MHISTATUS 00000201 EE AMSS (mission mode)",
    ]:
        if line_frag not in boot76_text:
            raise AssertionError(f"boot76-wifi.log missing MHI parity line: {line_frag}")

    return {
        "cnss2_anchors_verified": len(cnss2_anchors),
        "mhi_anchors_verified": len(mhi_anchors),
        "cnss_mhi_config_default": tables["config_default"],
        "cnss_mhi_channels_count": len(tables["channels"]),
        "cnss_mhi_events_count": len(tables["events"]),
    }


def run_selftest() -> None:
    """Self-test ELF parser, anchor mutation detection, PHY diffing, and --out guard."""
    # 1. --out inside repo must be refused
    inside = ROOT / "tools/_tmp_forbidden_out.json"
    if not is_inside_repo(inside):
        raise AssertionError("is_inside_repo failed on repo-internal path")
    with tempfile.TemporaryDirectory() as td:
        outside = pathlib.Path(td) / "ok.json"
        if is_inside_repo(outside):
            raise AssertionError("is_inside_repo falsely rejected temp dir outside repo")

    # 2. PHY comparison mismatch & nonzero delay detection
    m, nz = compare_phy_sequences([(0x240, 3, 0), (0x0C0, 1, 5)], [(0x240, 3), (0x0C0, 2)])
    assert (m, nz) == (1, 1), f"unexpected PHY compare result {(m, nz)}"

    # 3. Synthetic minimal ELF64 anchor verification + mutation rejection
    shstr = b"\x00.text\x00.shstrtab\x00"
    text_bytes = struct.pack("<II", 0x52800080, 0xD65F03C0)
    ehdr_size = 64
    text_off = ehdr_size
    shstr_off = text_off + len(text_bytes)
    shoff = shstr_off + len(shstr)
    ehdr = struct.pack("<16sHHIQQQIHHHHHH", b"\x7fELF\x02\x01\x01" + b"\x00" * 9, 1, 183, 1, 0, 0, shoff, 0, 64, 0, 0, 64, 3, 2)
    sh0 = struct.pack("<IIQQQQIIQQ", 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)
    sh1 = struct.pack("<IIQQQQIIQQ", 1, 1, 6, 0, text_off, len(text_bytes), 0, 0, 4, 0)
    sh2 = struct.pack("<IIQQQQIIQQ", 7, 3, 0, 0, shstr_off, len(shstr), 0, 0, 1, 0)
    elf = ehdr + text_bytes + shstr + sh0 + sh1 + sh2
    res = verify_elf_anchors(elf, [(".text", 0, 0x52800080, "synthetic mov")], "selftest")
    assert len(res) == 1
    bad_elf = elf[:text_off] + struct.pack("<I", 0x52800000) + elf[text_off + 4 :]
    failed = False
    try:
        verify_elf_anchors(bad_elf, [(".text", 0, 0x52800080, "synthetic mov")], "selftest")
    except AssertionError:
        failed = True
    assert failed, "mutated ELF64 anchor was not rejected"


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--selftest", action="store_true", help="Run built-in unit self-tests")
    ap.add_argument("--check", action="store_true", help="Run full pure-offline DTS/PCIe/SMMU/MHI xref")
    ap.add_argument("--dts", type=pathlib.Path, default=DEFAULT_DTS)
    ap.add_argument("--mod-dir", type=pathlib.Path, default=DEFAULT_MOD_DIR)
    ap.add_argument("--boot76-log", type=pathlib.Path, default=DEFAULT_BOOT76_LOG)
    ap.add_argument("--out", type=pathlib.Path, default=None)
    args = ap.parse_args()

    if args.out is not None and is_inside_repo(args.out):
        print(f"ERROR: refusing to write --out inside git repo: {args.out}", file=sys.stderr)
        return 2

    if not args.selftest and not args.check:
        ap.print_help()
        return 2

    report: dict[str, Any] = {}
    if args.selftest:
        run_selftest()
        report["selftest"] = "PASS"
        print("SELFTEST: PASS")

    if args.check:
        boot76_text = args.boot76_log.read_text(errors="ignore")
        layer1 = check_dts_and_smmu(args.dts, boot76_text)
        layer2 = check_pcie_driver_and_boot76(args.mod_dir, boot76_text)
        layer3 = check_mhi_drivers_and_boot76(args.mod_dir, boot76_text)
        report["check"] = {
            "status": "PASS",
            "layer1_dts_smmu": layer1,
            "layer2_pcie_driver": layer2,
            "layer3_mhi_driver": layer3,
        }
        print(
            "CHECK: PASS "
            f"(phy={layer1['phy_sequence_count']}/115 mismatches=0, "
            f"pci_msm_anchors={layer2['pci_msm_anchors_verified']}, "
            f"cnss2_anchors={layer3['cnss2_anchors_verified']}, "
            f"mhi_anchors={layer3['mhi_anchors_verified']}, "
            f"cnss_ch={layer3['cnss_mhi_channels_count']}, cnss_ev={layer3['cnss_mhi_events_count']})"
        )

    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
