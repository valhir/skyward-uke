#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Adapted from yzddmr6/onepluspad-2pro-macos userland/osk/build.py
# (commit 619a2d3b81c0f02ed9cee28880305500d4e489d9).
"""Build, sign (16K default for mixed16k) and stage muyu-osk LaunchAgent."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import plistlib
import re
import shutil
import subprocess

ROOT = Path(__file__).resolve().parent
IDENTIFIER = "org.muyu.osk"
CODESIGN_PAGESIZES = (4096, 16384)


def make_entitlements() -> bytes:
    return plistlib.dumps({"com.apple.private.accessibility.visuals": True})


def sign_and_verify(binary: Path, pagesize: int, ent: Path, signer: str | None) -> dict:
    if signer and Path(signer).name != "codesign":
        subprocess.run(
            [
                signer,
                "sign",
                "--config-file",
                "/dev/null",
                "--binary-identifier",
                IDENTIFIER,
                "--pagesize",
                str(pagesize),
                "--entitlements-xml-file",
                str(ent),
                str(binary),
            ],
            check=True,
        )
        return {"signer": signer, "page_size": pagesize}

    codesign = signer or "codesign"
    subprocess.run(
        [
            codesign,
            "--force",
            "--sign",
            "-",
            "--pagesize",
            str(pagesize),
            "--identifier",
            IDENTIFIER,
            "--entitlements",
            str(ent),
            str(binary),
        ],
        check=True,
    )
    subprocess.run([codesign, "--verify", "--strict", str(binary)], check=True)
    detail = subprocess.run(
        [codesign, "--display", "--verbose=4", str(binary)],
        check=True,
        capture_output=True,
        text=True,
    ).stderr
    match = re.search(r"^CDHash=([0-9a-f]{40})$", detail, re.M)
    if not match:
        raise SystemExit("signed muyu-osk has no CDHash")
    ps_match = re.search(r"^Page size=(\d+)$", detail, re.M)
    if not ps_match or int(ps_match.group(1)) != pagesize:
        got = ps_match.group(0) if ps_match else "missing"
        raise SystemExit(f"expected codesign Page size={pagesize}, got: {got}")
    return {"cdhash": match[1], "page_size": int(ps_match.group(1))}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("target", nargs="?", choices=("macos27", "host"), default="macos27")
    parser.add_argument(
        "--codesign-pagesize",
        "--pagesize",
        dest="pagesize",
        type=int,
        choices=CODESIGN_PAGESIZES,
        default=int(os.environ.get("MUYU_PAGE_SIZE", "16384")),
        help="Codesign page size in bytes (default: 16384 for mixed16k, or $MUYU_PAGE_SIZE)",
    )
    args = parser.parse_args()

    out = args.output.resolve()
    root = out / "install"
    binary = root / "usr/local/libexec/muyu-osk"
    binary.parent.mkdir(parents=True, exist_ok=True)
    ent = out / "muyu-osk.entitlements.plist"
    ent.write_bytes(make_entitlements())

    sdk = os.environ.get("SDK") or subprocess.check_output(
        ["xcrun", "--sdk", "macosx", "--show-sdk-path"], text=True
    ).strip()
    cc = os.environ.get("CC", "clang")
    ld = os.environ.get("LD")
    signer = os.environ.get("SIGNER")

    if args.target == "macos27" and ld:
        obj = out / "muyu-osk.o"
        subprocess.run(
            [
                cc, "-target", "arm64e-apple-macos14.0", "-isysroot", sdk,
                "-Wall", "-Wextra", "-Werror", "-O2", "-fobjc-arc", "-fblocks",
                "-I", str(ROOT), "-c", str(ROOT / "muyu-osk.m"), "-o", str(obj),
            ],
            check=True,
        )
        subprocess.run(
            [
                ld, "-arch", "arm64e", "-platform_version", "macos", "14.0", "26.1",
                "-syslibroot", sdk, "-o", str(binary), str(obj),
                "-framework", "Foundation", "-framework", "CoreFoundation",
                "-framework", "IOKit", "-lobjc", "-lSystem",
            ],
            check=True,
        )
    else:
        cmd = [
            "xcrun", "--sdk", "macosx", "clang", "-isysroot", sdk,
            "-Wall", "-Wextra", "-Werror", "-O2", "-fobjc-arc", "-fblocks",
            "-I", str(ROOT),
        ]
        if args.target == "macos27":
            cmd.extend(["-target", "arm64e-apple-macos14.0"])
        cmd.extend(
            [
                str(ROOT / "muyu-osk.m"), "-o", str(binary),
                "-framework", "Foundation", "-framework", "CoreFoundation",
                "-framework", "IOKit",
            ]
        )
        subprocess.run(cmd, check=True)

    archs = subprocess.check_output(["lipo", "-archs", str(binary)], text=True).strip()
    if args.target == "macos27" and archs != "arm64e":
        raise SystemExit(f"expected arm64e binary, got: {archs}")

    sign_info = sign_and_verify(binary, args.pagesize, ent, signer)
    binary.chmod(0o755)

    launch_src = ROOT / "org.muyu.osk.plist"
    launch_dst = root / "Library/LaunchAgents/org.muyu.osk.plist"
    launch_dst.parent.mkdir(parents=True, exist_ok=True)
    plist_data = plistlib.loads(launch_src.read_bytes())
    if plist_data.get("Label") != IDENTIFIER:
        raise SystemExit(f"unexpected LaunchAgent label: {plist_data.get('Label')!r}")
    shutil.copyfile(launch_src, launch_dst)
    launch_dst.chmod(0o644)

    report = {
        "built": True,
        "target": args.target,
        "arch": archs,
        "codesign": sign_info,
        "files": {
            "usr/local/libexec/muyu-osk": hashlib.sha256(binary.read_bytes()).hexdigest(),
            "Library/LaunchAgents/org.muyu.osk.plist": hashlib.sha256(launch_dst.read_bytes()).hexdigest(),
        },
    }
    (out / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(report, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
