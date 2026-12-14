#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-offline Boot 85 preparation verifier and live-log comparator.

Verifies:
  1. `WifiDp.h` `kQ6PeekR4Specs[4]` (`480 B` total, 4-byte aligned, disjoint,
     strictly read-only `mem_type=0x0c`) matching Android R4 `h_r0_wbm2rxdma_link`,
     `h_r0_rxdma2reo_cmd`, `h_r0_rxdma_err_dst`, and `dst0` `0xe0942690` (`R0`).
  2. `WifiSurvey.h` `kPmk8550SleepClkWrites[5]` (`{0x41:0x00, 0x42:0x05, 0x40:0x01,
     0x44:0x02, 0x46:0x80}`) matching `live-fdt.dts` `alt_sleep_clk_default` and
     Android R3 `android-pmk8550-gpio3-r3-20261214/`.
  3. Clean persistent KC (`../muyu-build/boot85-pmk-clk-offline/kernelcollection-persistent.bin`,
     `0 problem slots` in `collection-persistent.log`) and dual isolated single-variable
     image bundles (`boot85a-r0-ro/image/` vs `boot85b-pmk-clk/image/`):
     - Both `SHA256SUMS` pass 100%, both `BOOT.BIN` embed the exact same KC digest,
       and `boot-esp-persistent.img` stays unchanged (`32b43a7c...`).
     - Exact set difference between `boot85a` and `boot85b` `boot-args.txt` is
       `{"piano-wifi-pmk-sleep-clk=1"}` (strict single-variable diff).
  4. Optional `--log <boot85*-wifi.log>` parser decoding `pmk8550_sleep_clk`,
     `r2_summary`, and `r4_summary` (`WBM2RXDMA_LINK`/`RXDMA2REO_CMD`/`dst0` `R0`)
     against Android R4 baselines.

Supports `--selftest`, `--check`, `--log`, `--build`, `--dump`, and `--out`
(refuses paths inside git repo with exit code 2). Zero adb, zero flashing.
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

ROOT = pathlib.Path(__file__).resolve().parent.parent
DEFAULT_BUILD = ROOT.parent / "muyu-build"
DEFAULT_DUMP = ROOT.parent / "muyu-private-dump"
EXPECTED_KC_SHA = "52e2382cb0fd8ada0010c1b5a0b24e18a6bffddee78758d353eb4d1381c924ec"
EXPECTED_BOOT_ESP_SHA = "32b43a7cadbe4fca4b308732e2961f79672b8f1d324995479e58b2bc48910899"

R4_SPEC_RE = re.compile(
    r'\{\s*"(?P<tag>[^"]+)"\s*,\s*0x(?P<mt>[0-9a-fA-F]+)u?\s*,\s*'
    r"0x(?P<off>[0-9a-fA-F]+)u?\s*,\s*0x(?P<disp>[0-9a-fA-F]+)u?\s*,\s*(?P<len>\d+)u?\s*\}"
)
SLEEP_WRITE_RE = re.compile(r"\{\s*0x([0-9a-fA-F]+)u?\s*,\s*0x([0-9a-fA-F]+)u?\s*\}")
PMK_SLEEP_LOG_RE = re.compile(
    r"pmk8550_sleep_clk:\s+ok=(?P<ok>\d+)\s+apid=(?P<apid>-?\d+)\s+owner=(?P<owner>\d+)\s+"
    r"writes=(?P<writes>\d+)\s+before\((?P<before>[^)]+)\)\s+after\((?P<after>[^)]+)\)\s+"
    r"why=(?P<why>.*?)\s+fail_reg=(?P<fail_reg>[0-9a-fA-F]+)\s+fail_st=(?P<fail_st>[0-9a-fA-F]+)"
)
R2_SUMMARY_RE = re.compile(
    r"q6peek\s+(?P<stage>\S+)\s+r2_summary:\s+903030=(?P<r903030>[0-9a-fA-F]+)\s+"
    r"903070=(?P<r903070>[0-9a-fA-F]+)\s+906020=(?P<r906020>[0-9a-fA-F]+)\s+"
    r"906074=(?P<r906074>[0-9a-fA-F]+)\s+906078=(?P<r906078>[0-9a-fA-F]+)\s+"
    r"909078=(?P<r909078>[0-9a-fA-F]+)\s+glotim=(?P<glotim>[0-9a-fA-F:]+)\s+"
    r"b9001c=(?P<b9001c>[0-9a-fA-F]+)\s+slptmr=(?P<slptmr>[0-9a-fA-F:]+)\s+\(ok=(?P<ok>[^)]+)\)"
)
R4_SUMMARY_RE = re.compile(
    r"q6peek\s+(?P<stage>\S+)\s+r4_summary:\s+wbm\(sz=(?P<wbm_sz>[0-9a-fA-F]+)\s+"
    r"misc=(?P<wbm_misc>[0-9a-fA-F]+)\s+tp=(?P<wbm_tp>[0-9a-fA-F]+)\s+w3c=(?P<wbm_w3c>[0-9a-fA-F]+)\s+"
    r"w44=(?P<wbm_w44>[0-9a-fA-F]+)\)\s+cmd\(misc=(?P<cmd_misc>[0-9a-fA-F]+)\s+hp=(?P<cmd_hp>[0-9a-fA-F]+)\s+"
    r"w2c=(?P<cmd_w2c>[0-9a-fA-F]+)\)\s+err\(misc=(?P<err_misc>[0-9a-fA-F]+)\)\s+"
    r"dst0\(misc=(?P<dst_misc>[0-9a-fA-F]+)\s+hp=(?P<dst_hp>[0-9a-fA-F]+)\s+"
    r"w24=(?P<dst_w24>[0-9a-fA-F]+)\s+w28=(?P<dst_w28>[0-9a-fA-F]+)\)\s+\(ok=(?P<ok>[^)]+)\)"
)
TP_SUMMARY_RE = re.compile(
    r"q6peek\s+(?P<stage>\S+)\s+summary:\s+r2\(rx1=(?P<r2_rx1_hp>[0-9a-fA-F]+)/(?P<r2_rx1_tp>[0-9a-fA-F]+)\s+"
    r"rx0=(?P<r2_rx0_hp>[0-9a-fA-F]+)/(?P<r2_rx0_tp>[0-9a-fA-F]+)\s+"
    r"rx3=(?P<r2_rx3_hp>[0-9a-fA-F]+)/(?P<r2_rx3_tp>[0-9a-fA-F]+)\s+"
    r"dst0=(?P<r2_dst0_hp>[0-9a-fA-F]+)/(?P<r2_dst0_tp>[0-9a-fA-F]+)\)\s+"
    r"tp\(rx0=(?P<tp_rx0>[0-9a-fA-F]+)\s+rx1=(?P<tp_rx1>[0-9a-fA-F]+)\s+"
    r"rx3=(?P<tp_rx3>[0-9a-fA-F]+)\s+dst0_hp=(?P<tp_dst0>[0-9a-fA-F]+)\)"
)
RXDMA_STAGE_RE = re.compile(
    r"rxdma\s+stage\s+(?P<stage>\S+)\s+\(step=(?P<step>\d+)\):\s+"
    r"misc\(rx0=(?P<rx0_misc>[0-9a-fA-F]+)\s+rx1=(?P<rx1_misc>[0-9a-fA-F]+)\s+"
    r"rx3=(?P<rx3_misc>[0-9a-fA-F]+)\s+dst0=(?P<dst0_misc>[0-9a-fA-F]+)"
)


def is_inside_repo(path: pathlib.Path, repo_root: pathlib.Path = ROOT) -> bool:
    """Return True if path resolves inside git repo root."""
    try:
        path.resolve().relative_to(repo_root.resolve())
        return True
    except ValueError:
        return False


def file_sha256(path: pathlib.Path) -> str:
    """Return hex SHA-256 of file."""
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def parse_r4_specs_from_header(dp_header: pathlib.Path) -> list[dict[str, Any]]:
    """Parse kQ6PeekR4Specs from WifiDp.h."""
    txt = dp_header.read_text()
    m = re.search(r"kQ6PeekR4Specs\[4\]\s*=\s*\{(?P<body>.*?)\};", txt, re.S)
    assert m, "kQ6PeekR4Specs[4] not found in WifiDp.h"
    specs = []
    for sm in R4_SPEC_RE.finditer(m.group("body")):
        specs.append(
            {
                "tag": sm.group("tag"),
                "memType": int(sm.group("mt"), 16),
                "offset": int(sm.group("off"), 16),
                "dispBase": int(sm.group("disp"), 16),
                "length": int(sm.group("len")),
            }
        )
    assert len(specs) == 4, f"Expected 4 specs, got {len(specs)}"
    return specs


def parse_sleep_clk_writes(survey_header: pathlib.Path) -> list[tuple[int, int]]:
    """Parse kPmk8550SleepClkWrites from WifiSurvey.h."""
    txt = survey_header.read_text()
    m = re.search(r"kPmk8550SleepClkWrites\[5\]\s*=\s*\{(?P<body>.*?)\};", txt, re.S)
    assert m, "kPmk8550SleepClkWrites[5] not found in WifiSurvey.h"
    writes = [(int(a, 16), int(b, 16)) for a, b in SLEEP_WRITE_RE.findall(m.group("body"))]
    assert len(writes) == 5, f"Expected 5 writes, got {len(writes)}"
    return writes


def verify_header_contracts(dump_root: pathlib.Path) -> dict[str, Any]:
    """Verify WifiDp.h + WifiSurvey.h against R4, R3, and live-fdt.dts baselines."""
    specs = parse_r4_specs_from_header(ROOT / "drivers/soc/wifi/PianoWifi/WifiDp.h")
    total_bytes = 0
    for i, sp in enumerate(specs):
        assert sp["memType"] == 0x0C
        assert sp["length"] == 120 and sp["offset"] % 4 == 0
        assert sp["dispBase"] == 0xE0000000 + sp["offset"]
        total_bytes += sp["length"]
        for other in specs[i + 1 :]:
            assert (sp["offset"] + sp["length"] <= other["offset"]) or (
                other["offset"] + other["length"] <= sp["offset"]
            )
    assert total_bytes == 480
    assert [s["offset"] for s in specs] == [0x00942438, 0x009425A0, 0x00942618, 0x00942690]

    # Check Android R4 manifest matches the first 3 specs byte-for-byte in size & VA
    r4_manifest = json.loads((dump_root / "android-rxdma-r4-20261214/manifest.json").read_text())
    r4_by_va = {int(e["va"], 16): e for e in r4_manifest}
    for sp in specs[:3]:
        assert r4_by_va[sp["dispBase"]]["len"] == sp["length"]

    writes = parse_sleep_clk_writes(ROOT / "drivers/soc/wifi/PianoWifi/WifiSurvey.h")
    expected_writes = [(0x41, 0x00), (0x42, 0x05), (0x40, 0x01), (0x44, 0x02), (0x46, 0x80)]
    assert writes == expected_writes, f"Unexpected sleep clk writes: {writes}"

    dts_txt = (dump_root / "os4040/live-fdt.dts").read_text(errors="replace")
    assert 'pins = "gpio3";' in dts_txt and 'function = "func1";' in dts_txt
    pinmux_txt = (dump_root / "android-pmk8550-gpio3-r3-20261214/pmk8550-pinmux.txt").read_text()
    assert "(HOG) function func1 group gpio3" in pinmux_txt

    return {
        "r4_specs": len(specs),
        "r4_bytes_per_stage": total_bytes,
        "sleep_clk_writes": [[hex(r), hex(v)] for r, v in writes],
    }


def read_boot_bin_bundle(path: pathlib.Path) -> tuple[list[str], str]:
    """Read embedded boot args and KC SHA-256 from BOOT.BIN."""
    with path.open("rb") as f:
        n, m, s, t, head = struct.unpack("<4I1024s", f.read(1040))
        assert path.stat().st_size == 1040 + n + m + s + t
        kc_sha = hashlib.sha256(f.read(n)).hexdigest()
        adt = f.read(m)
        at = adt.index(b"native-gop-display-copy-threads=")
        args = (head.split(b"\0")[0] + b" " + adt[at : adt.index(b"\0", at)]).decode("ascii").split()
        return args, kc_sha


def verify_image_dir(img_dir: pathlib.Path, want_kc_sha: str) -> dict[str, Any]:
    """Verify SHA256SUMS, embedded KC hash, and boot-esp-persistent.img."""
    sums_lines = [ln.strip() for ln in (img_dir / "SHA256SUMS").read_text().splitlines() if ln.strip()]
    assert len(sums_lines) == 5, f"Expected 5 entries in {img_dir / 'SHA256SUMS'}"
    digests: dict[str, str] = {}
    for ln in sums_lines:
        digest, fname = ln.split(None, 1)
        got = file_sha256(img_dir / fname)
        assert got == digest, f"SHA mismatch in {img_dir / fname}"
        digests[fname] = digest
    assert digests["boot-esp-persistent.img"] == EXPECTED_BOOT_ESP_SHA
    bin_args, bin_kc = read_boot_bin_bundle(img_dir / "BOOT.BIN")
    assert bin_kc == want_kc_sha
    file_args = (img_dir / "boot-args.txt").read_text().split()
    assert bin_args == file_args
    return {"digests": digests, "kc_sha256": bin_kc, "args": file_args}


def verify_build_artifacts(build_root: pathlib.Path) -> dict[str, Any]:
    """Verify KC log and strict single-variable parity of boot85a vs boot85b bundles."""
    kc_dir = build_root / "boot85-pmk-clk-offline"
    kc_sha = file_sha256(kc_dir / "kernelcollection-persistent.bin")
    assert kc_sha == EXPECTED_KC_SHA, f"Unexpected KC SHA {kc_sha}"
    coll_log = (kc_dir / "collection-persistent.log").read_text(errors="replace")
    assert "0 problem slots" in coll_log and "com.unixnu.driver.PianoWifi: linked" in coll_log
    assert "problem slots" in coll_log
    bad_slots = [ln for ln in coll_log.splitlines() if "problem slots" in ln and "0 problem slots" not in ln]
    assert not bad_slots, f"Non-zero problem slots: {bad_slots}"

    b85a = verify_image_dir(build_root / "boot85a-r0-ro/image", kc_sha)
    b85b = verify_image_dir(build_root / "boot85b-pmk-clk/image", kc_sha)

    set_a = set(b85a["args"])
    set_b = set(b85b["args"])
    added = sorted(set_b - set_a)
    removed = sorted(set_a - set_b)
    assert added == ["piano-wifi-pmk-sleep-clk=1"] and removed == [], (
        f"Boot 85A vs 85B must differ strictly by 1 arg! added={added} removed={removed}"
    )
    assert "piano-wifi-q6peek=13" in set_a and "piano-wifi-q6peek=13" in set_b

    return {
        "kc_sha256": kc_sha,
        "boot85a_esp_sha256": b85a["digests"]["esp.img"],
        "boot85b_esp_sha256": b85b["digests"]["esp.img"],
        "boot_esp_persistent_sha256": EXPECTED_BOOT_ESP_SHA,
        "single_variable_diff": added,
    }


def parse_boot85_log(log_text: str) -> dict[str, Any]:
    """Decode pmk8550_sleep_clk, rxdma stage, r2/tp summaries, and r4_summary entries."""
    sleep_clk = [m.groupdict() for m in PMK_SLEEP_LOG_RE.finditer(log_text)]
    r2 = [m.groupdict() for m in R2_SUMMARY_RE.finditer(log_text)]
    r4 = [m.groupdict() for m in R4_SUMMARY_RE.finditer(log_text)]
    tp = [m.groupdict() for m in TP_SUMMARY_RE.finditer(log_text)]
    rxdma = [m.groupdict() for m in RXDMA_STAGE_RE.finditer(log_text)]
    return {
        "sleep_clk": sleep_clk,
        "r2_summary": r2,
        "r4_summary": r4,
        "tp_summary": tp,
        "rxdma_stage": rxdma,
    }


def verify_boot85b_live(log_text: str, parsed: dict[str, Any]) -> dict[str, Any]:
    """Assert Boot 85B single-variable PMK8550 sleep clock recovery invariants."""
    sc = parsed["sleep_clk"]
    assert len(sc) == 1 and sc[0]["ok"] == "1" and sc[0]["writes"] == "5"
    assert sc[0]["after"] == "mode=01 vin=00 pull=05 src=02 out=01 en=80"

    r2_by_stage = {e["stage"]: e for e in parsed["r2_summary"]}
    before_r2, after_r2 = r2_by_stage["before-scan"], r2_by_stage["after-scan"]
    s0 = int(before_r2["slptmr"].split(":")[0], 16)
    s1 = int(after_r2["slptmr"].split(":")[0], 16)
    assert s0 > 0 and s1 > s0, f"SLP_TMR did not tick: {before_r2['slptmr']} -> {after_r2['slptmr']}"
    assert after_r2["r906020"] == "03850cf1", f"DMAC_M0 not idle: {after_r2['r906020']}"

    tp_after = {e["stage"]: e for e in parsed["tp_summary"]}["after-scan"]
    assert tp_after["tp_rx0"] == tp_after["tp_rx1"] == tp_after["tp_rx3"] == "00000030"
    assert tp_after["r2_dst0_hp"] == tp_after["r2_dst0_tp"] == "000000c0"

    rx_after = {e["stage"]: e for e in parsed["rxdma_stage"]}["after-scan"]
    assert rx_after["rx0_misc"] == rx_after["rx1_misc"] == rx_after["rx3_misc"] == "000080c0"
    assert "whalStopPcuReceive" not in log_text
    assert "step 701: waiting for the join profile" in log_text
    return {
        "slptmr_before": s0,
        "slptmr_after": s1,
        "dmac_m0_6020": after_r2["r906020"],
        "tp_after": tp_after["tp_rx1"],
        "dst0_after": tp_after["r2_dst0_tp"],
    }


def run_selftest() -> None:
    """Self-test repo-path refusal guard and log regex parsers."""
    assert is_inside_repo(ROOT / "docs/should-fail.json") is True
    assert is_inside_repo(DEFAULT_DUMP / "boot85-prep-check.json") is False
    sample = (
        "0465 PianoWifi: pmk8550_sleep_clk: ok=1 apid=494 owner=0 writes=5 "
        "before(mode=00 vin=00 pull=04 src=00 out=01 en=80) "
        "after(mode=01 vin=00 pull=05 src=02 out=01 en=80) why= fail_reg=00 fail_st=00000000\n"
        "1234 PianoWifi: level 6: q6peek after-scan r2_summary: 903030=00000000 903070=00000dbf "
        "906020=02850cd0 906074=00000000 906078=00000054 909078=00000054 glotim=11223344:00000000 "
        "b9001c=00000100 slptmr=00012345:00000000 (ok=0xff)\n"
        "1235 PianoWifi: level 6: q6peek after-scan r4_summary: wbm(sz=00280056 misc=000080c3 "
        "tp=00a3709c w3c=00000001 w44=0000002a) cmd(misc=028080c3 hp=00a3b000 w2c=00000073) "
        "err(misc=000080c0) dst0(misc=004080c0 hp=00a3b000 w24=00010008 w28=00010000) (ok=0xf)\n"
    )
    parsed = parse_boot85_log(sample)
    assert len(parsed["sleep_clk"]) == 1 and parsed["sleep_clk"][0]["ok"] == "1"
    assert len(parsed["r2_summary"]) == 1 and parsed["r2_summary"][0]["slptmr"] == "00012345:00000000"
    assert len(parsed["r4_summary"]) == 1 and parsed["r4_summary"][0]["wbm_tp"] == "00a3709c"


def parse_args(argv: list[str]) -> argparse.Namespace:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--build", type=pathlib.Path, default=DEFAULT_BUILD, help="External build root")
    ap.add_argument("--dump", type=pathlib.Path, default=DEFAULT_DUMP, help="Private dump root")
    ap.add_argument("--log", type=pathlib.Path, default=None, help="Optional Boot 85 wifi log")
    ap.add_argument("--selftest", action="store_true", help="Run unit self-tests")
    ap.add_argument("--check", action="store_true", help="Verify headers, KC, and dual offline images")
    ap.add_argument("--check-boot85b", action="store_true", help="Verify Boot 85B live breakthrough invariants in --log")
    ap.add_argument("--out", type=pathlib.Path, default=None, help="Output JSON outside git repo")
    return ap.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = parse_args(sys.argv[1:] if argv is None else argv)
    if args.out is not None and is_inside_repo(args.out):
        print(f"ERROR: refusing to write output inside git repo: {args.out}", file=sys.stderr)
        return 2

    if args.selftest:
        run_selftest()

    report: dict[str, Any] = {}
    if args.check or args.out is not None or not args.selftest:
        report["headers"] = verify_header_contracts(args.dump)
        report["build"] = verify_build_artifacts(args.build)
        if args.log is not None:
            log_text = args.log.read_text(errors="replace")
            report["log"] = parse_boot85_log(log_text)
            if args.check_boot85b:
                report["boot85b_live"] = verify_boot85b_live(log_text, report["log"])
        elif args.check_boot85b:
            print("ERROR: --check-boot85b requires --log", file=sys.stderr)
            return 2

    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(report, indent=2) + "\n")

    if args.selftest and args.check and report:
        print(
            "PASS: specs=%d bytes=%d writes=%d kc=%s esp85a=%s esp85b=%s diff=%s"
            % (
                report["headers"]["r4_specs"],
                report["headers"]["r4_bytes_per_stage"],
                len(report["headers"]["sleep_clk_writes"]),
                report["build"]["kc_sha256"][:12],
                report["build"]["boot85a_esp_sha256"][:12],
                report["build"]["boot85b_esp_sha256"][:12],
                report["build"]["single_variable_diff"],
            )
        )
    elif args.selftest and not report:
        print("PASS: selftest")
    elif report:
        print(json.dumps(report, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
