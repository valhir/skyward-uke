#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-offline verification for §60 (Boot 81 preparation):
  1. Verifies default-OFF `piano-wifi-fwlog` bit 0 (QMI 0x002f INI) and bit 1
     (bounded 0x1d011 / 0x1d003 WMI diag/debug payload capture) + c19c4c0 MLO fix.
  2. Parses optional live Boot 81 logs (`--log`) for `fwlog` summary/entries,
     `q6peek`, and `host_cap: ... stock_qmi=1`.
  3. Verifies offline persistent KC and dual Boot 81 image archives
     (`--kc-dir`, `--image-dir`).

Supports `--selftest`, `--check`, and `--out` (refuses paths inside the git
repository with exit code 2). Zero adb, zero flashing.
"""

from __future__ import annotations

import argparse
import datetime
import hashlib
import json
import pathlib
import re
import sys
from typing import Any

ROOT = pathlib.Path(__file__).resolve().parent.parent
WIFI_DIR = ROOT / "drivers/soc/wifi/PianoWifi"


def is_inside_repo(path: pathlib.Path, repo_root: pathlib.Path = ROOT) -> bool:
    """Return True if path resolves inside repo_root."""
    try:
        path.resolve().relative_to(repo_root.resolve())
        return True
    except ValueError:
        return False


def verify_source_invariants(wifi_dir: pathlib.Path = WIFI_DIR) -> dict[str, Any]:
    """Verify fwlog bit-1 capture, default-OFF gates, and c19c4c0 MLO fix."""
    hw_h = (wifi_dir / "WifiHw.h").read_text()
    link_h = (wifi_dir / "WifiLink.h").read_text()
    wlfw_h = (wifi_dir / "WifiWlfw.h").read_text()
    cpp = (wifi_dir / "PianoWifi.cpp").read_text()

    assert "kWmiEvtDebugMessage = 0x1d003" in hw_h
    assert "kWmiEvtDiag = 0x1d011" in hw_h

    assert "bool captureFwlog = false;" in link_h
    assert "constexpr unsigned kFwlogRingMax = 24, kFwlogWords = 8;" in link_h
    assert "recordFwlog(link, id, payload, payloadLength, nowMs);" in link_h
    # Confirm recordFwlog is invoked in BOTH kWmiEvtDiag and kWmiEvtDebugMessage.
    diag_blk = link_h[link_h.index("case kWmiEvtDiag:") : link_h.index("case kWmiEvtVdevDeleteResp:")]
    assert diag_blk.count("recordFwlog(link, id, payload, payloadLength, nowMs);") == 2, diag_blk

    assert 'bootArg("piano-wifi-fwlog", 0);' in cpp
    assert "!= 0 ? 1u : 0u;\n  gArgs.mlo" not in cpp
    assert "(gArgs.fwlog & 1u) != 0" in cpp
    assert "options.captureFwlog = (gArgs.fwlog & 2u) != 0;" in cpp
    for stage in ("before-scan", "after-scan", "fail-state"):
        assert f'if (gArgs.fwlog & 2u) dumpFwlog("{stage}");' in cpp, stage

    # Confirm c19c4c0 stockQmi MLO fix remains intact (no stockQmi ? 1 : 0 on TLV 0x26 chip[0] byte 0).
    mlo_blk = wlfw_h[wlfw_h.index("qmiTlvBegin(w, 0x26);") : wlfw_h.index("qmiTlvEnd(w);", wlfw_h.index("qmiTlvBegin(w, 0x26);"))]
    assert "stockQmi" not in mlo_blk and "qmiLe(w, 0, 1);" in mlo_blk

    return {
        "fwlog_ring_max": 24,
        "fwlog_words_cap": 8,
        "capture_default": False,
        "mlo_tlv26_stock_clean": True,
    }


def parse_boot81_log(log_text: str) -> dict[str, Any]:
    """Parse Boot 81 log for fwlog summary/entries, host_cap, and q6peek summary."""
    summaries: list[dict[str, Any]] = []
    entries: list[dict[str, Any]] = []
    q6peeks: list[dict[str, str]] = []
    host_cap: str | None = None

    sum_re = re.compile(r"fwlog\s+(\S+):\s+total\s+(\d+)\s+\(diag\s+(\d+)\s+dbg\s+(\d+)\)\s+bytes\s+(\d+)\s+range\s+(\d+)\.\.(\d+)")
    ent_re = re.compile(r"fwlog\[(\d+)\]\s+\+(\d+)ms\s+step=(\d+)\s+id=(0x[0-9a-fA-F]+)\s+bytes=(\d+)\s+tlv=(0x[0-9a-fA-F]+|0)/(\d+):(.*)")
    peek_re = re.compile(r"q6peek\s+(\S+)\s+summary:\s+r2\(([^)]+)\)\s+tp\(([^)]+)\)")

    for ln in log_text.splitlines():
        if "host_cap:" in ln:
            host_cap = ln.strip()
        elif (sm := sum_re.search(ln)):
            summaries.append({
                "stage": sm.group(1),
                "total": int(sm.group(2)),
                "diag": int(sm.group(3)),
                "dbg": int(sm.group(4)),
                "bytes": int(sm.group(5)),
                "range": f"{sm.group(6)}..{sm.group(7)}",
            })
        elif (em := ent_re.search(ln)):
            entries.append({
                "idx": int(em.group(1)),
                "at_ms": int(em.group(2)),
                "step": int(em.group(3)),
                "id": em.group(4),
                "bytes": int(em.group(5)),
                "tlv": f"{em.group(6)}/{em.group(7)}",
                "words": em.group(8).strip(),
            })
        elif (pm := peek_re.search(ln)):
            q6peeks.append({"stage": pm.group(1), "r2": pm.group(2), "tp": pm.group(3)})

    return {
        "host_capSeen": host_cap is not None,
        "host_capLine": host_cap,
        "fwlogSummaries": summaries,
        "fwlogEntryCount": len(entries),
        "q6peekSummaries": q6peeks,
    }


def sha256_file(path: pathlib.Path) -> str:
    """Compute SHA-256 hex digest of file."""
    return hashlib.sha256(path.read_bytes()).hexdigest()


def verify_kc_dir(kc_dir: pathlib.Path) -> dict[str, Any]:
    """Verify persistent KC archive digest and 0-problem-slot link log."""
    kc_bin = kc_dir / "kernelcollection-persistent.bin"
    kc_sha_txt = kc_dir / "kc-sha256.txt"
    kc_log = kc_dir / "collection-persistent.log"
    assert kc_bin.is_file() and kc_sha_txt.is_file() and kc_log.is_file(), f"Missing KC files in {kc_dir}"

    want = kc_sha_txt.read_text().split()[0]
    got = sha256_file(kc_bin)
    assert got == want, f"KC sha256 mismatch: {got} != {want}"

    log_txt = kc_log.read_text(errors="replace")
    assert "0 problem slots" in log_txt
    assert "com.unixnu.driver.PianoWifi:" in log_txt
    assert "com.unixnu.driver.PianoWifiEthernet:" in log_txt
    return {"dir": str(kc_dir), "kc_sha256": got, "size": kc_bin.stat().st_size}


def verify_image_dir(img_dir: pathlib.Path) -> dict[str, Any]:
    """Verify SHA256SUMS and boot-args in an offline image pack."""
    sums = img_dir / "SHA256SUMS"
    args_f = img_dir / "boot-args.txt"
    assert sums.is_file() and args_f.is_file(), f"Missing files in {img_dir}"
    files: dict[str, str] = {}
    for ln in sums.read_text().splitlines():
        if not ln.strip():
            continue
        want_hash, name = ln.split(None, 1)
        target = img_dir / name
        assert target.is_file(), f"Missing {target}"
        got_hash = sha256_file(target)
        assert got_hash == want_hash, f"{target} digest mismatch"
        files[name] = got_hash
    for req in ("esp.img", "esp.simg", "BOOT.BIN", "boot-esp-persistent.img", "boot-args.txt"):
        assert req in files, f"{img_dir} SHA256SUMS missing {req}"
    return {"dir": str(img_dir), "boot_args": args_f.read_text().strip(), "sha256": files}


def run_selftest() -> None:
    """Run unit tests without touching external files or tablet."""
    assert is_inside_repo(ROOT / "docs/_illegal.json") is True
    assert is_inside_repo(pathlib.Path("/tmp/boot81.json")) is False

    sample_log = "\n".join([
        "PianoWifi: level 5: host_cap: nm_modem=0x2 ddr=0x98000000+0x18010000 build=2 mlo=1 feat=0x6 qdss=1 cal_done=1 cal_pass=0 stock_qmi=1",
        "PianoWifi: level 6: q6peek after-scan summary: r2(rx1=00000038/00000000 rx0=00000030/00000000 rx3=00000038/00000000 dst0=000000c0/00000080) tp(rx0=00000020 rx1=00000000 rx3=00000000 dst0_hp=000000c0)",
        "PianoWifi: fwlog after-scan: total 2 (diag 1 dbg 1) bytes 48 range 0..2",
        "PianoWifi: fwlog[0] +12ms step=605 id=0x1d011 bytes=24 tlv=0x11/16:00000001 00000002 00000003 00000004",
        "PianoWifi: fwlog[1] +20ms step=606 id=0x1d003 bytes=24 tlv=0x11/8:deadbeef cafebabe",
    ])
    parsed = parse_boot81_log(sample_log)
    assert parsed["host_capSeen"] is True
    assert len(parsed["q6peekSummaries"]) == 1
    assert parsed["fwlogSummaries"] == [{"stage": "after-scan", "total": 2, "diag": 1, "dbg": 1, "bytes": 48, "range": "0..2"}]
    assert parsed["fwlogEntryCount"] == 2


def main() -> int:
    parser = argparse.ArgumentParser(description="§60 Boot 81 offline audit (fwlog + MLO fix + KC/image digests)")
    parser.add_argument("--selftest", action="store_true", help="Run built-in unit checks")
    parser.add_argument("--check", action="store_true", help="Verify C++ invariants and optional KC/image/log inputs")
    parser.add_argument("--log", type=pathlib.Path, default=None, help="Optional Boot 81 console log to parse")
    parser.add_argument("--kc-dir", type=pathlib.Path, default=None, help="Optional Boot 81 offline KC directory")
    parser.add_argument("--image-dir", type=pathlib.Path, action="append", default=[], help="Optional Boot 81 image/ directory")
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
    }
    if args.check:
        report["source_invariants"] = verify_source_invariants()
        summary_parts = [
            f"ring={report['source_invariants']['fwlog_ring_max']}",
            f"words={report['source_invariants']['fwlog_words_cap']}",
            "default_off=True",
            "mlo_clean=True",
        ]
        if args.kc_dir is not None:
            report["kc"] = verify_kc_dir(args.kc_dir)
            summary_parts.append(f"kc={report['kc']['kc_sha256'][:12]}")
        if args.image_dir:
            report["images"] = [verify_image_dir(d) for d in args.image_dir]
            summary_parts.append(f"images={len(report['images'])}")
        if args.log is not None:
            report["log"] = parse_boot81_log(args.log.read_text(errors="replace"))
            summary_parts.append(f"fwlog_entries={report['log']['fwlogEntryCount']}")
        print("CHECK PASS: " + ", ".join(summary_parts))

    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(report, indent=2) + "\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
