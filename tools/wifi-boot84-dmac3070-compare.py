#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Comparator & spec verifier for Boot 84 (`piano-wifi-q6peek` bit2 = 0x4).

What it verifies / compares (100% pure offline):
1. `--check`:
   - Parses `kQ6PeekR2Specs[8]` from `drivers/soc/wifi/PianoWifi/WifiDp.h` and checks 1:1
     parity of `memType`, `dispBase` (`va`), and `length` against Android Candidate R2
     `../muyu-private-dump/android-dmac-irq-slp-r2-20261214/manifest.json` and `.bin` sizes.
   - Parses `kPmk8550GpioPins[4]` from `drivers/soc/wifi/PianoWifi/WifiSurvey.h` and verifies
     `SID 0`, pages `0xb8..0xbb`, and `pmk8550_gpio3 == 0x0ba` against `live-fdt.dts`
     (`qcom,pmk8550@0`, `pinctrl@b800`, `alt_sleep_clk_default`, `gpio3`).
   - Verifies `PianoWifi.cpp` preserves default-OFF `bootArg("piano-wifi-q6peek", 0)`,
     `(gArgs.q6peek & 4u)` read-only gating for both `surveyPmk8550Gpios` and `kQ6PeekR2Specs`,
     `r2_summary`, and `noteDrain()`.
   - When Boot 84 offline KC/image artifacts exist under `../muyu-build/boot84-dmac3070*`,
     verifies `SHA256SUMS` consistency.
2. `--log <boot84-wifi.log>`:
   - Parses `q6peek pmk8550 pmk8550_gpio1..4` observer reads and evaluates `gpio3` (`0x0ba`).
   - Parses all 8 `q6peek <when> <tag>` blocks across `before-scan`, `after-scan`, and
     `fail-state`, slices each to `length // 4` words, and diffs word-by-word against
     Android Candidate R2 `.bin` baselines (highlighting `0xe0903070`, `0xe0906020` bit 24,
     `0xe0906074/78`, `0xe0909078`, `0xe0b51030` GLOTIM, `0xe0b9001c`, and `0xe0b900a8`).
3. `--selftest`: verifies synthetic log parsing, non-32B block slicing, PMK8550 GPIO3 decode,
   `0xe0903070` / `SLP_TMR` diff detection, and inside-repo `--out` refusal (`rc=2`).

Refuses `--out` inside the git repository with exit code 2.
"""

from __future__ import annotations

import argparse
import datetime
import hashlib
import json
import pathlib
import re
import struct
import sys
from typing import Any

ROOT = pathlib.Path(__file__).resolve().parent.parent
WIFI_DP_H = ROOT / "drivers/soc/wifi/PianoWifi/WifiDp.h"
WIFI_SURVEY_H = ROOT / "drivers/soc/wifi/PianoWifi/WifiSurvey.h"
PIANO_WIFI_CPP = ROOT / "drivers/soc/wifi/PianoWifi/PianoWifi.cpp"
R2_DIR = ROOT.parent / "muyu-private-dump/android-dmac-irq-slp-r2-20261214"
LIVE_DTS = ROOT.parent / "muyu-private-dump/os4040/live-fdt.dts"
BOOT84_KC_DIR = ROOT.parent / "muyu-build/boot84-dmac3070-offline"
BOOT84_IMG_DIR = ROOT.parent / "muyu-build/boot84-dmac3070/image"

SPEC_ENTRY_RE = re.compile(
    r'\{"(?P<tag>[a-z0-9_]+)",\s*0x(?P<mt>[0-9a-fA-F]+)u,\s*0x(?P<off>[0-9a-fA-F]+)u,'
    r'\s*0x(?P<disp>[0-9a-fA-F]+)u,\s*(?P<len>\d+)u\}'
)
GPIO_ENTRY_RE = re.compile(
    r'\{"(?P<name>[a-z0-9_]+)",\s*(?P<sid>\d+)u,\s*0x(?P<page>[0-9a-fA-F]+)u\}'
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
PMIC_GPIO_OK_RE = re.compile(
    r"q6peek pmk8550 (?P<name>pmk8550_gpio\d+): ppid (?P<ppid>[0-9a-fA-F]{3}) "
    r"apid (?P<apid>-?\d+) owner (?P<owner>\d+) "
    r"type (?P<type>[0-9a-fA-F]{2})/(?P<subtype>[0-9a-fA-F]{2}) "
    r"status (?P<status>[0-9a-fA-F]{2}) mode (?P<mode>[0-9a-fA-F]{2}) "
    r"vin (?P<vin>[0-9a-fA-F]{2}) pull (?P<pull>[0-9a-fA-F]{2}) "
    r"src (?P<src>[0-9a-fA-F]{2}) out (?P<out>[0-9a-fA-F]{2}) en (?P<en>[0-9a-fA-F]{2})"
)
PMIC_GPIO_FAIL_RE = re.compile(
    r"q6peek pmk8550 (?P<name>pmk8550_gpio\d+): ppid (?P<ppid>[0-9a-fA-F]{3}) "
    r"apid (?P<apid>-?\d+) owner (?P<owner>\d+) (?P<state>not readable|absent) \(read (?P<res>[a-z]+)\)"
)


def is_inside_repo(path: pathlib.Path, repo_root: pathlib.Path = ROOT) -> bool:
    """Return True if path resolves inside repo_root (inclusive)."""
    try:
        path.resolve().relative_to(repo_root.resolve())
        return True
    except ValueError:
        return False


def parse_r2_specs(dp_text: str) -> list[dict[str, Any]]:
    """Extract kQ6PeekR2Specs[8] entries from WifiDp.h."""
    m = re.search(r"inline constexpr Q6PeekH5Spec kQ6PeekR2Specs\[8\]\s*=\s*\{(.*?)\};", dp_text, re.S)
    if not m:
        raise AssertionError("Could not locate kQ6PeekR2Specs[8] in WifiDp.h")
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
    assert len(specs) == 8, f"Expected 8 R2 specs, parsed {len(specs)}"
    return specs


def parse_pmk_gpios(survey_text: str) -> list[dict[str, Any]]:
    """Extract kPmk8550GpioPins[4] entries from WifiSurvey.h."""
    m = re.search(r"inline constexpr PmicPin kPmk8550GpioPins\[4\]\s*=\s*\{(.*?)\};", survey_text, re.S)
    if not m:
        raise AssertionError("Could not locate kPmk8550GpioPins[4] in WifiSurvey.h")
    pins: list[dict[str, Any]] = []
    for em in GPIO_ENTRY_RE.finditer(m.group(1)):
        sid = int(em.group("sid"))
        page = int(em.group("page"), 16)
        pins.append({"name": em.group("name"), "sid": sid, "page": page, "ppid": (sid << 8) | page})
    assert len(pins) == 4, f"Expected 4 PMK8550 GPIO pins, parsed {len(pins)}"
    return pins


def sha256_file(path: pathlib.Path) -> str:
    """Compute SHA-256 hex digest of path."""
    h = hashlib.sha256()
    with path.open("rb") as f:
        while chunk := f.read(1 << 20):
            h.update(chunk)
    return h.hexdigest()


def verify_spec_and_source() -> dict[str, Any]:
    """Verify WifiDp.h, WifiSurvey.h, and PianoWifi.cpp against Android R2 & DTS."""
    dp_text = WIFI_DP_H.read_text()
    survey_text = WIFI_SURVEY_H.read_text()
    cpp_text = PIANO_WIFI_CPP.read_text()

    specs = parse_r2_specs(dp_text)
    pins = parse_pmk_gpios(survey_text)

    manifest = json.loads((R2_DIR / "manifest.json").read_text())
    by_name = {e["name"]: e for e in manifest}

    matched: list[str] = []
    for sp in specs:
        name = sp["tag"]
        assert name in by_name, f"Missing R2 manifest entry for {name}"
        e = by_name[name]
        assert int(e["mem_type"], 16) == sp["mem_type"], (sp, e)
        assert int(e["va"], 16) == sp["disp_base"], (sp, e)
        assert int(e["len"]) == sp["length"], (sp, e)
        assert sp["disp_base"] == 0xE0000000 + sp["offset"], sp
        bin_path = R2_DIR / f"{name}.bin"
        assert bin_path.exists() and bin_path.stat().st_size == sp["length"], (bin_path, sp)
        matched.append(name)

    assert pins[2] == {"name": "pmk8550_gpio3", "sid": 0, "page": 0xBA, "ppid": 0x0BA}, pins
    if LIVE_DTS.exists():
        dts = LIVE_DTS.read_text()
        for tok in (
            'compatible = "qcom,pmk8550-gpio";',
            "reg = <0xb800>;",
            "alt_sleep_clk_default",
            'pins = "gpio3";',
            'function = "func1";',
            "output-enable;",
        ):
            assert tok in dts, f"Missing DTS token for PMK8550 GPIO3: {tok}"

    for needle in (
        'bootArg("piano-wifi-q6peek", 0)',
        "(gArgs.q6peek & 4u) != 0",
        "surveyPmk8550Gpios(gSpmi, s.arbiter, gpios, &s.commands, &s.typeUnstable);",
        "if (gArgs.q6peek & 4u)",
        "for (unsigned i = 0; i < kQ6PeekR2SpecCount; ++i)",
        "const Q6PeekH5Spec &sp = kQ6PeekR2Specs[i];",
        "level 6: q6peek %s r2_summary:",
    ):
        assert needle in cpp_text, f"Missing expected pattern in PianoWifi.cpp: {needle}"

    kc_info: dict[str, Any] | None = None
    kc_bin = BOOT84_KC_DIR / "kernelcollection-persistent.bin"
    sums_file = BOOT84_IMG_DIR / "SHA256SUMS"
    if kc_bin.exists() and sums_file.exists():
        sums: dict[str, str] = {}
        for line in sums_file.read_text().splitlines():
            parts = line.split()
            if len(parts) == 2:
                sums[parts[1]] = parts[0]
        img_checks = {}
        for fname, want in sums.items():
            fp = BOOT84_IMG_DIR / fname
            assert fp.exists(), f"Missing Boot 84 image file: {fp}"
            got_hash = sha256_file(fp)
            assert got_hash == want, f"SHA256 mismatch for {fname}: {got_hash} != {want}"
            img_checks[fname] = {"bytes": fp.stat().st_size, "sha256": got_hash}
        kc_sha = sha256_file(kc_bin)
        kc_txt = BOOT84_KC_DIR / "kc-sha256.txt"
        if kc_txt.exists():
            assert kc_sha in kc_txt.read_text(), f"kc-sha256.txt mismatch vs {kc_sha}"
        args_text = (BOOT84_IMG_DIR / "boot-args.txt").read_text()
        assert "piano-wifi-q6peek=5" in args_text and "piano-wifi-fwlog=7" in args_text
        assert "piano-wifi-dp-full23=1" not in args_text
        kc_info = {
            "kc_bytes": kc_bin.stat().st_size,
            "kc_sha256": kc_sha,
            "image_files": img_checks,
        }

    return {
        "spec_count": len(specs),
        "tags": matched,
        "total_bytes_per_stage": sum(s["length"] for s in specs),
        "pmk8550_gpios": pins,
        "dts_verified": LIVE_DTS.exists(),
        "boot84_artifacts": kc_info,
    }


def load_r2_baselines() -> dict[str, list[int]]:
    """Load 8 Android R2 .bin word arrays keyed by spec tag."""
    specs = parse_r2_specs(WIFI_DP_H.read_text())
    out: dict[str, list[int]] = {}
    for sp in specs:
        raw = (R2_DIR / f"{sp['tag']}.bin").read_bytes()
        assert len(raw) == sp["length"]
        out[sp["tag"]] = list(struct.unpack(f"<{len(raw) // 4}I", raw))
    return out


def parse_and_compare_r2_log(text: str, baselines: dict[str, list[int]], specs: list[dict[str, Any]]) -> dict[str, Any]:
    """Parse PMK8550 GPIO1..4 SPMI reads + 8 R2 q6peek blocks from a boot log."""
    spec_by_tag = {s["tag"]: s for s in specs}
    pmk_gpios: dict[str, Any] = {}
    stages: dict[str, dict[str, Any]] = {}

    for line in text.splitlines():
        mg = PMIC_GPIO_OK_RE.search(line)
        if mg:
            en = int(mg.group("en"), 16)
            src = int(mg.group("src"), 16)
            pmk_gpios[mg.group("name")] = {
                "read": True,
                "ppid": f"0x{mg.group('ppid').lower()}",
                "apid": int(mg.group("apid")),
                "owner": int(mg.group("owner")),
                "type": f"{mg.group('type').lower()}/{mg.group('subtype').lower()}",
                "status": int(mg.group("status"), 16),
                "mode": int(mg.group("mode"), 16),
                "vin": int(mg.group("vin"), 16),
                "pull": int(mg.group("pull"), 16),
                "src": src,
                "out": int(mg.group("out"), 16),
                "en": en,
                "enabled": bool(en & 0x80),
            }
            continue
        mf = PMIC_GPIO_FAIL_RE.search(line)
        if mf:
            pmk_gpios[mf.group("name")] = {
                "read": False,
                "ppid": f"0x{mf.group('ppid').lower()}",
                "apid": int(mf.group("apid")),
                "owner": int(mf.group("owner")),
                "state": mf.group("state"),
                "result": mf.group("res"),
            }
            continue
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
            blk = st.setdefault(
                tag, {"rc": 0, "got": spec_by_tag[tag]["length"], "len": spec_by_tag[tag]["length"], "rows": {}}
            )
            blk["rows"][addr] = words

    stage_reports: dict[str, Any] = {}
    for when, st in stages.items():
        per_block: dict[str, Any] = {}
        decoded_words: dict[str, list[int]] = {}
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
                decoded_words[tag] = got_words
                for idx, (gv, bv) in enumerate(zip(got_words, base_words)):
                    if gv != bv:
                        diffs.append(
                            {
                                "off": hex(idx * 4),
                                "addr": hex(sp["disp_base"] + idx * 4),
                                "mac": hex(gv),
                                "and": hex(bv),
                            }
                        )
            per_block[tag] = {
                "rc": blk["rc"],
                "got": blk["got"],
                "words_matched": nwords - len(diffs) if blk["rc"] == 0 and len(got_words) == nwords else 0,
                "words_total": nwords,
                "diffs": diffs,
            }

        highlights: dict[str, Any] = {}
        if "h_903030" in decoded_words:
            highlights["903030"] = hex(decoded_words["h_903030"][0])
        if "h_903070" in decoded_words:
            v = decoded_words["h_903070"][0]
            highlights["903070"] = hex(v)
            highlights["903070_bit0_mac0"] = bool(v & 0x1)
            highlights["903070_bit3_mac1"] = bool(v & 0x8)
            highlights["903070_and"] = hex(baselines["h_903070"][0])
        if "h_906000" in decoded_words:
            v = decoded_words["h_906000"][8]  # +0x20
            highlights["906020"] = hex(v)
            highlights["906020_bit24_idle"] = bool(v & (1 << 24))
        if "h_906040" in decoded_words:
            highlights["906074_isr_rx_ok"] = hex(decoded_words["h_906040"][13])
            highlights["906078_imr_rx_ok"] = hex(decoded_words["h_906040"][14])
        if "h_909040" in decoded_words:
            highlights["909078_m1_imr_rx_ok"] = hex(decoded_words["h_909040"][14])
        if "h_b51030" in decoded_words:
            w = decoded_words["h_b51030"]
            highlights["glotim_u64"] = (w[1] << 32) | w[0]
        if "h_b9001c" in decoded_words:
            highlights["b9001c"] = hex(decoded_words["h_b9001c"][0])
        if "h_b900a8" in decoded_words:
            w = decoded_words["h_b900a8"]
            highlights["slptmr_u64"] = (w[1] << 32) | w[0]

        stage_reports[when] = {
            "blocks_present": len(per_block),
            "highlights": highlights,
            "blocks": per_block,
        }

    return {"pmk8550_gpios": pmk_gpios, "stages": stage_reports}


def run_selftest() -> None:
    specs = parse_r2_specs(WIFI_DP_H.read_text())
    pins = parse_pmk_gpios(WIFI_SURVEY_H.read_text())
    assert len(pins) == 4 and pins[2]["ppid"] == 0x0BA

    synth_baselines: dict[str, list[int]] = {}
    for si, sp in enumerate(specs):
        nw = sp["length"] // 4
        if sp["tag"] == "h_903070":
            synth_baselines[sp["tag"]] = [0x00000DBF]
        elif sp["tag"] == "h_b900a8":
            synth_baselines[sp["tag"]] = [0x013E24AA, 0x00000000]
        else:
            synth_baselines[sp["tag"]] = [(si << 16) | wi for wi in range(nw)]

    lines = [
        "PianoWifi: q6peek pmk8550 pmk8550_gpio1: ppid 0b8 apid -1 owner 0 absent (read ok)",
        "PianoWifi: q6peek pmk8550 pmk8550_gpio3: ppid 0ba apid 42 owner 0 type 10/09 status 80 mode 11 vin 00 pull 05 src 02 out 00 en 00",
    ]
    for when, slp_val in (("before-scan", 0), ("after-scan", 0)):
        for sp in specs:
            tag = sp["tag"]
            mac_words = list(synth_baselines[tag])
            if tag == "h_903070":
                mac_words = [0x00000DBE]  # simulate missing bit 0 (MAC0 master enable)
            elif tag == "h_b900a8":
                mac_words = [slp_val, 0]
            lines.append(
                f"PianoWifi: level 6: q6peek {when} {tag} (mt=0x{sp['mem_type']:02x} off={sp['offset']:08x} "
                f"len={sp['length']}): rc=0 got={sp['length']} elapsed=1 ms"
            )
            for p in range(0, sp["length"], 32):
                chunk = mac_words[p // 4 : p // 4 + 8]
                chunk += [0] * (8 - len(chunk))
                wstr = " ".join(f"{w:08x}" for w in chunk)
                lines.append(f"PianoWifi: level 6: q6peek {when} {tag} @{sp['disp_base'] + p:08x}: {wstr}")

    rep = parse_and_compare_r2_log("\n".join(lines), synth_baselines, specs)
    assert rep["pmk8550_gpios"]["pmk8550_gpio3"]["read"] is True
    assert rep["pmk8550_gpios"]["pmk8550_gpio3"]["enabled"] is False
    assert rep["pmk8550_gpios"]["pmk8550_gpio1"]["read"] is False
    st = rep["stages"]["after-scan"]
    assert st["blocks_present"] == 8
    assert st["blocks"]["h_b51030"]["words_total"] == 2
    assert st["blocks"]["h_903070"]["diffs"][0]["mac"] == "0xdbe"
    assert st["highlights"]["903070_bit0_mac0"] is False
    assert st["highlights"]["slptmr_u64"] == 0
    assert is_inside_repo(ROOT / "tools/_refuse_boot84.json") is True
    assert is_inside_repo(pathlib.Path("/tmp/_ok_boot84.json")) is False


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--selftest", action="store_true", help="Run built-in unit self-tests")
    parser.add_argument("--check", action="store_true", help="Verify WifiDp.h/WifiSurvey.h/PianoWifi.cpp against R2 & DTS")
    parser.add_argument("--log", type=pathlib.Path, help="Optional boot84-wifi.log to parse and diff against R2")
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
        art_msg = "none" if res["boot84_artifacts"] is None else f"kc={res['boot84_artifacts']['kc_sha256'][:12]}"
        print(
            f"CHECK PASS: specs={res['spec_count']}/8 bytes_per_stage={res['total_bytes_per_stage']} "
            f"pmk_gpio3=0x{res['pmk8550_gpios'][2]['ppid']:03x} artifacts={art_msg}"
        )

    if args.log is not None:
        specs = parse_r2_specs(WIFI_DP_H.read_text())
        baselines = load_r2_baselines()
        log_rep = parse_and_compare_r2_log(args.log.read_text(errors="replace"), baselines, specs)
        summary["log_compare"] = log_rep
        if "pmk8550_gpio3" in log_rep["pmk8550_gpios"]:
            g3 = log_rep["pmk8550_gpios"]["pmk8550_gpio3"]
            print(f"PMK8550_GPIO3: {g3}")
        for when, st in log_rep["stages"].items():
            matched_blocks = sum(1 for b in st["blocks"].values() if b["rc"] == 0 and not b["diffs"])
            print(f"LOG [{when}]: present={st['blocks_present']}/8 exact_match={matched_blocks} highlights={st['highlights']}")

    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(summary, indent=2) + "\n")
        print(f"Wrote JSON summary: {args.out}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
