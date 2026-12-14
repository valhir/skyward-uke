#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Comparator & spec verifier for Boot 80 (`piano-wifi-q6peek=3`: bit0 + bit1).

What it verifies / compares:
1. `--check`:
   - Parses `kQ6PeekH5Specs[15]` from `drivers/soc/wifi/PianoWifi/WifiDp.h` and checks 1:1
     parity of `memType`, `dispBase` (`va`), and `length` against Android H5 capture
     `../muyu-private-dump/android-wcss-umac14-h5-20261214/manifest.json`.
   - Verifies `PianoWifi.cpp` preserves default-off `bootArg("piano-wifi-q6peek", 0)`,
     `gArgs.q6peek & 1u`, `gArgs.q6peek & 2u`, and `kQ6PeekH5Specs` loop.
2. `--log <boot80-wifi.log>`:
   - Parses all 15 `q6peek <when> <tag>` blocks across each stage (`before-scan`,
     `after-scan`, `fail-state`), slices each block to `length // 4` words (handling
     `u14_4020`'s 25-word non-multiple-of-8 length), compares word-by-word against
     Android H5 `.bin` baselines, and summarizes `rx0/rx1/rx3` `R0 +0x30..+0x4c`
     (including `+0x38` `cint_st` and `+0x40`).
3. `--selftest`: verifies synthetic 15-block log parsing + `u14_4020` 25-word slicing +
   diff detection + inside-repo `--out` refusal (`rc=2`).

Refuses `--out` inside the git repository with exit code 2.
"""

from __future__ import annotations

import argparse
import datetime
import json
import pathlib
import re
import struct
import sys
from typing import Any

ROOT = pathlib.Path(__file__).resolve().parent.parent
WIFI_DP_H = ROOT / "drivers/soc/wifi/PianoWifi/WifiDp.h"
PIANO_WIFI_CPP = ROOT / "drivers/soc/wifi/PianoWifi/PianoWifi.cpp"
H5_DIR = ROOT.parent / "muyu-private-dump/android-wcss-umac14-h5-20261214"

SPEC_ENTRY_RE = re.compile(
    r'\{"(?P<tag>[a-z0-9_]+)",\s*0x(?P<mt>[0-9a-fA-F]+)u,\s*0x(?P<off>[0-9a-fA-F]+)u,'
    r'\s*0x(?P<disp>[0-9a-fA-F]+)u,\s*(?P<len>\d+)u\}'
)
HDR_RE = re.compile(
    r"level 6: q6peek (?P<when>[a-z0-9-]+) (?P<tag>[a-z0-9_]+) "
    r"\(mt=0x(?P<mt>[0-9a-fA-F]+) off=(?P<off>[0-9a-fA-F]{8}) len=(?P<len>\d+)\): "
    r"rc=(?P<rc>-?\d+) got=(?P<got>\d+)"
)
ROW_RE = re.compile(
    r"level 6: q6peek (?P<when>[a-z0-9-]+) (?P<tag>[a-z0-9_]+) "
    r"@(?P<addr>[0-9a-fA-F]{8}): (?P<words>(?:[0-9a-fA-F]{8} ){7}[0-9a-fA-F]{8})"
)

TAG_TO_H5_BIN: dict[str, str] = {
    "r0_rx0_30": "h_r0_rx0_30",
    "r0_rx1_30": "h_r0_rx1_30",
    "r0_rx3_30": "h_r0_rx3_30",
}


def is_inside_repo(path: pathlib.Path, repo_root: pathlib.Path = ROOT) -> bool:
    """Return True if path resolves inside repo_root (inclusive)."""
    try:
        path.resolve().relative_to(repo_root.resolve())
        return True
    except ValueError:
        return False


def parse_cpp_specs(dp_text: str) -> list[dict[str, Any]]:
    """Extract kQ6PeekH5Specs entries from WifiDp.h."""
    m = re.search(r"inline constexpr Q6PeekH5Spec kQ6PeekH5Specs\[15\]\s*=\s*\{(.*?)\};", dp_text, re.S)
    if not m:
        raise AssertionError("Could not locate kQ6PeekH5Specs[15] in WifiDp.h")
    specs: list[dict[str, Any]] = []
    for em in SPEC_ENTRY_RE.finditer(m.group(1)):
        specs.append(
            {
                "tag": em.group("tag"),
                "mem_type": int(em.group("mt"), 16),
                "offset": int(em.group("off"), 16),
                "disp_base": int(em.group("disp"), 16),
                "length": int(em.group("len")),
            }
        )
    assert len(specs) == 15, f"Expected 15 specs, parsed {len(specs)}"
    return specs


def verify_spec_and_source() -> dict[str, Any]:
    """Verify WifiDp.h specs + PianoWifi.cpp gating against Android H5 manifest."""
    dp_text = WIFI_DP_H.read_text()
    cpp_text = PIANO_WIFI_CPP.read_text()
    specs = parse_cpp_specs(dp_text)

    manifest = json.loads((H5_DIR / "manifest.json").read_text())
    by_name = {e["name"]: e for e in manifest}

    matched: list[str] = []
    for sp in specs:
        h5_name = TAG_TO_H5_BIN.get(sp["tag"], sp["tag"])
        assert h5_name in by_name, f"Missing H5 manifest entry for {sp['tag']} ({h5_name})"
        e = by_name[h5_name]
        assert int(e["mem_type"], 16) == sp["mem_type"], (sp, e)
        assert int(e["va"], 16) == sp["disp_base"], (sp, e)
        assert int(e["len"]) == sp["length"], (sp, e)
        exp_disp = (0xE0000000 + sp["offset"]) if sp["mem_type"] == 0x0C else sp["offset"]
        assert sp["disp_base"] == exp_disp, sp
        matched.append(sp["tag"])

    for needle in (
        'bootArg("piano-wifi-q6peek", 0)',
        "gArgs.q6peek & 1u",
        "gArgs.q6peek & 2u",
        "for (unsigned i = 0; i < kQ6PeekH5SpecCount; ++i)",
        "readAndDump(sp.tag, sp.memType, sp.offset, sp.dispBase, h5Buf, sp.length, &got, &rc);",
    ):
        assert needle in cpp_text, f"Missing expected pattern in PianoWifi.cpp: {needle}"

    return {"spec_count": len(specs), "tags": matched, "total_bytes_per_stage": sum(s["length"] for s in specs)}


def load_h5_baselines() -> dict[str, list[int]]:
    """Load 15 H5 reference .bin word arrays keyed by PianoWifi spec tag."""
    specs = parse_cpp_specs(WIFI_DP_H.read_text())
    out: dict[str, list[int]] = {}
    for sp in specs:
        h5_name = TAG_TO_H5_BIN.get(sp["tag"], sp["tag"])
        raw = (H5_DIR / f"{h5_name}.bin").read_bytes()
        assert len(raw) == sp["length"]
        out[sp["tag"]] = list(struct.unpack(f"<{len(raw) // 4}I", raw))
    return out


def parse_and_compare_h5_log(text: str, baselines: dict[str, list[int]], specs: list[dict[str, Any]]) -> dict[str, Any]:
    """Parse H5 q6peek blocks from a boot log and compare against Android baselines."""
    spec_by_tag = {s["tag"]: s for s in specs}
    stages: dict[str, dict[str, Any]] = {}

    for line in text.splitlines():
        mh = HDR_RE.search(line)
        if mh:
            tag = mh.group("tag")
            if tag not in spec_by_tag:
                continue
            when = mh.group("when")
            st = stages.setdefault(when, {})
            st[tag] = {
                "rc": int(mh.group("rc")),
                "got": int(mh.group("got")),
                "len": int(mh.group("len")),
                "rows": {},
            }
            continue
        mr = ROW_RE.search(line)
        if mr:
            tag = mr.group("tag")
            if tag not in spec_by_tag:
                continue
            when = mr.group("when")
            addr = int(mr.group("addr"), 16)
            words = [int(w, 16) for w in mr.group("words").split()]
            st = stages.setdefault(when, {})
            blk = st.setdefault(tag, {"rc": 0, "got": spec_by_tag[tag]["length"], "len": spec_by_tag[tag]["length"], "rows": {}})
            blk["rows"][addr] = words

    report: dict[str, Any] = {}
    for when, st in stages.items():
        per_block: dict[str, Any] = {}
        for sp in specs:
            tag = sp["tag"]
            if tag not in st:
                continue
            blk = st[tag]
            nwords = sp["length"] // 4
            got_words: list[int] = []
            for p in range(0, sp["length"], 32):
                addr = sp["disp_base"] + p
                if addr in blk["rows"]:
                    got_words.extend(blk["rows"][addr])
            got_words = got_words[:nwords]
            base_words = baselines[tag]
            diffs = []
            if blk["rc"] == 0 and len(got_words) == nwords:
                for idx, (gv, bv) in enumerate(zip(got_words, base_words)):
                    if gv != bv:
                        diffs.append(
                            {"off": hex(idx * 4), "addr": hex(sp["disp_base"] + idx * 4), "mac": hex(gv), "and": hex(bv)}
                        )
            per_block[tag] = {
                "rc": blk["rc"],
                "got": blk["got"],
                "words_matched": nwords - len(diffs) if blk["rc"] == 0 and len(got_words) == nwords else 0,
                "words_total": nwords,
                "diffs": diffs,
            }
        r0_summary = {}
        for rt in ("r0_rx0_30", "r0_rx1_30", "r0_rx3_30"):
            if rt in st and st[rt]["rc"] == 0:
                addr = spec_by_tag[rt]["disp_base"]
                if addr in st[rt]["rows"]:
                    r0_summary[rt] = [hex(x) for x in st[rt]["rows"][addr]]
        report[when] = {"blocks_present": len(per_block), "r0_30_4c": r0_summary, "blocks": per_block}
    return report


def run_selftest() -> None:
    specs = parse_cpp_specs(WIFI_DP_H.read_text())
    # Build synthetic log matching H5 shapes except one intentional diff on r0_rx1_30 +0x10 (+0x40 of R0)
    synth_baselines: dict[str, list[int]] = {}
    lines: list[str] = []
    when = "after-scan"
    for si, sp in enumerate(specs):
        tag = sp["tag"]
        nw = sp["length"] // 4
        words = [(si << 16) | wi for wi in range(nw)]
        synth_baselines[tag] = list(words)
        mac_words = list(words)
        if tag == "r0_rx1_30":
            mac_words[4] ^= 0x1  # simulate +0x40 diff
        lines.append(
            f"PianoWifi: level 6: q6peek {when} {tag} (mt=0x{sp['mem_type']:02x} off={sp['offset']:08x} len={sp['length']}): "
            f"rc=0 got={sp['length']} elapsed=2 ms"
        )
        for p in range(0, sp["length"], 32):
            chunk = mac_words[p // 4 : p // 4 + 8]
            chunk += [0] * (8 - len(chunk))
            wstr = " ".join(f"{w:08x}" for w in chunk)
            lines.append(f"PianoWifi: level 6: q6peek {when} {tag} @{sp['disp_base'] + p:08x}: {wstr}")

    rep = parse_and_compare_h5_log("\n".join(lines), synth_baselines, specs)
    assert rep[when]["blocks_present"] == 15
    assert rep[when]["blocks"]["u14_4020"]["words_total"] == 25
    assert rep[when]["blocks"]["u14_4020"]["words_matched"] == 25
    assert len(rep[when]["blocks"]["r0_rx1_30"]["diffs"]) == 1
    assert rep[when]["blocks"]["r0_rx1_30"]["diffs"][0]["off"] == "0x10"
    assert is_inside_repo(ROOT / "tools/_refuse_boot80.json") is True
    assert is_inside_repo(pathlib.Path("/tmp/_ok_boot80.json")) is False


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--selftest", action="store_true", help="Run built-in unit self-tests")
    parser.add_argument("--check", action="store_true", help="Verify WifiDp.h specs + PianoWifi.cpp against H5 manifest")
    parser.add_argument("--log", type=pathlib.Path, help="Optional boot80-wifi.log to parse and compare against H5")
    parser.add_argument("--out", type=pathlib.Path, help="Optional JSON report path (outside repo only)")
    args = parser.parse_args()

    if args.out is not None and is_inside_repo(args.out):
        print(f"ERROR: refusing to write --out inside repository: {args.out}", file=sys.stderr)
        return 2

    if not args.selftest and not args.check and args.log is None:
        args.check = True

    summary: dict[str, Any] = {
        "generated_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
    }
    if args.selftest:
        run_selftest()
        print("SELFTEST PASS")
        summary["selftest"] = "PASS"

    if args.check:
        res = verify_spec_and_source()
        summary["spec_check"] = res
        print(f"CHECK PASS: specs={res['spec_count']}/15 bytes_per_stage={res['total_bytes_per_stage']}")

    if args.log is not None:
        specs = parse_cpp_specs(WIFI_DP_H.read_text())
        baselines = load_h5_baselines()
        log_rep = parse_and_compare_h5_log(args.log.read_text(errors="replace"), baselines, specs)
        summary["log_compare"] = log_rep
        for when, st in log_rep.items():
            matched_blocks = sum(1 for b in st["blocks"].values() if b["rc"] == 0 and not b["diffs"])
            print(f"LOG [{when}]: present={st['blocks_present']}/15 exact_match={matched_blocks}")
            for rt, vals in st["r0_30_4c"].items():
                print(f"  {rt}: {vals}")

    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(summary, indent=2) + "\n")
        print(f"Wrote JSON summary: {args.out}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
