#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build, sign (16K default for mixed16k), and stage PianoVideoService.bundle.

The bundle exposes a CoreMedia .videodecoder factory that lets sandboxed
VTDecoderXPCService clients select PianoVideo's paravirtualized hardware
decoders via kVTVideoDecoderSpecification_DecoderID = "paravirtualized:<vtId>".

Decoder metadata is parsed directly from
drivers/soc/video/PianoVideo/vt/PianoVideoVTEnc.h so Info.plist generation and
unit verification stay strictly single-source-of-truth without compiling C++.
"""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import plistlib
import re
import subprocess
import sys

SOURCE = Path(__file__).resolve().parent
PROJECT = SOURCE.parents[1]
VT_ENC_HEADER = PROJECT / "drivers/soc/video/PianoVideo/vt/PianoVideoVTEnc.h"
SERVICE_MAP_HEADER = SOURCE / "PianoVideoServiceMap.h"

NAME = "PianoVideoService"
BUNDLE_REL = f"System/Library/Video/Plug-Ins/{NAME}.bundle"
BUNDLE_ID = "org.muyu.pianovideo.service"
FACTORY = "PianoVideoServiceCreateInstance"
# Strictly below PianoVideo's host inventory rating (400) so in-process clients
# that can open AppleVideoToolboxParavirtualizationDriver keep decoding directly.
RATING = 300
CODESIGN_PAGESIZES = (4096, 16384)

_SPEC_RE = re.compile(
    r'\{\s*"([a-z0-9]{4})"\s*,\s*(nullptr|"([a-z0-9]{4})")\s*,\s*"([^"]+)"\s*,\s*"([^"]+)"\s*,\s*([^}]+?)\s*\}'
)
_RATING_RE = re.compile(r"p\.integer\((\d+)\)")
_ID_SUFFIX_RE = re.compile(r"^com\.unixnu\.pianovideo\.decoder\.([a-z0-9]+)$")


def parse_host_inventory(header_path: Path = VT_ENC_HEADER) -> list[dict[str, object]]:
    """Parse PianoVideoVTEnc.h::buildDecoderInventory into canonical entries."""
    text = header_path.read_text(encoding="utf-8")
    start = text.find("buildDecoderInventory(")
    if start < 0:
        raise ValueError(f"buildDecoderInventory not found in {header_path}")
    end = text.find("\n}", start)
    if end < 0:
        raise ValueError(f"unterminated buildDecoderInventory in {header_path}")
    body = text[start:end]

    specs_start = body.find("const EntrySpec specs")
    if specs_start < 0:
        raise ValueError(f"EntrySpec specs table not found in {header_path}")
    specs_end = body.find("};", specs_start)
    if specs_end < 0:
        raise ValueError(f"unterminated EntrySpec specs table in {header_path}")
    specs_body = body[specs_start:specs_end]

    rating_match = _RATING_RE.search(body)
    if not rating_match:
        raise ValueError(f"host VTRating not found in {header_path}")
    host_rating = int(rating_match.group(1))

    inventory: list[dict[str, object]] = []
    for match in _SPEC_RE.finditer(specs_body):
        type0, _raw_type1, type1, name, decoder_id, enabled_expr = match.groups()
        suffix_match = _ID_SUFFIX_RE.match(decoder_id)
        if not suffix_match:
            raise ValueError(f"unexpected decoder id format: {decoder_id!r}")
        codec_types = [type0]
        if type1 is not None:
            codec_types.append(type1)
        inventory.append(
            {
                "Codec": suffix_match.group(1),
                "Entry": {
                    "VTCodecType": codec_types,
                    "CMClassImplementationName": name,
                    "IsPreferredInternalPlugin": False,
                    "VTRating": host_rating,
                    "CMClassImplementationID": decoder_id,
                },
                "EnabledExpr": enabled_expr.strip(),
            }
        )

    if not inventory:
        raise ValueError(f"no decoder entries parsed from {header_path}")
    return inventory


def info_plist(inventory: list[dict[str, object]]) -> dict[str, object]:
    """Build PianoVideoService.bundle/Contents/Info.plist from host inventory.

    VTAllowSandboxedDecode and CMDependencies are intentionally omitted:
    VTDecoderXPCService drops entries where VTAllowSandboxedDecode is false.
    """
    implementations = [
        {
            "CMClassID": "com.apple.videotoolbox.videodecoder",
            "CMClassImplementationID": f"{BUNDLE_ID}.{item['Codec']}",
            "CMClassImplementationName": f"{item['Entry']['CMClassImplementationName']} service",
            "CMClassImplementationVersion": 1,
            "CMExecutableArchitectures": ["arm64e"],
            "CMFactoryFunction": FACTORY,
            "CMMatchingInfo": {
                "VTCodecType": list(item["Entry"]["VTCodecType"]),
                "VTIsHardwareAccelerated": True,
                "VTRating": RATING,
            },
        }
        for item in inventory
    ]
    return {
        "CFBundleDevelopmentRegion": "en",
        "CFBundleExecutable": NAME,
        "CFBundleIdentifier": BUNDLE_ID,
        "CFBundleInfoDictionaryVersion": "6.0",
        "CFBundleName": NAME,
        "CFBundlePackageType": "BNDL",
        "CFBundleSupportedPlatforms": ["MacOSX"],
        "CMClassImplementations": implementations,
        "LSMinimumSystemVersion": "14.0",
    }


def _sign_bundle(bundle: Path, pagesize: int, signer: str | None) -> None:
    if signer and Path(signer).name != "codesign":
        subprocess.run(
            [
                signer,
                "sign",
                "--config-file",
                "/dev/null",
                "--binary-identifier",
                BUNDLE_ID,
                "--pagesize",
                str(pagesize),
                str(bundle),
            ],
            check=True,
        )
        return

    codesign = signer or "codesign"
    subprocess.run(
        [
            codesign,
            "--force",
            "--sign",
            "-",
            "--timestamp=none",
            "--pagesize",
            str(pagesize),
            "--identifier",
            BUNDLE_ID,
            str(bundle),
        ],
        check=True,
    )
    subprocess.run([codesign, "--verify", "--strict", str(bundle)], check=True)
    detail = subprocess.run(
        [codesign, "--display", "--verbose=4", str(bundle)],
        check=True,
        capture_output=True,
        text=True,
    ).stderr
    ps_match = re.search(r"^Page size=(\d+)$", detail, re.M)
    if not ps_match or int(ps_match.group(1)) != pagesize:
        got = ps_match.group(0) if ps_match else "missing"
        raise SystemExit(f"expected codesign Page size={pagesize}, got: {got}")


def build(work: Path, pagesize: int) -> Path:
    sdk = os.environ.get("SDK") or subprocess.check_output(
        ["xcrun", "--sdk", "macosx", "--show-sdk-path"], text=True
    ).strip()
    cc = os.environ.get("CC", "clang")
    ld = os.environ.get("LD")
    signer = os.environ.get("SIGNER")

    bundle = work / "install" / BUNDLE_REL
    macos_dir = bundle / "Contents/MacOS"
    macos_dir.mkdir(parents=True, exist_ok=True)
    plist_path = bundle / "Contents/Info.plist"
    plist_path.write_bytes(plistlib.dumps(info_plist(parse_host_inventory())))

    binary = macos_dir / NAME
    exported_sym = f"_{FACTORY}"
    if ld:
        obj = work / f"{NAME}.o"
        subprocess.run(
            [
                cc,
                "-target",
                "arm64e-apple-macos14.0",
                "-isysroot",
                sdk,
                "-std=c++17",
                "-fno-exceptions",
                "-fno-rtti",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-O2",
                "-I",
                str(SOURCE),
                "-c",
                str(SOURCE / f"{NAME}.cpp"),
                "-o",
                str(obj),
            ],
            check=True,
        )
        subprocess.run(
            [
                ld,
                "-arch",
                "arm64e",
                "-platform_version",
                "macos",
                "14.0",
                "26.1",
                "-syslibroot",
                sdk,
                "-bundle",
                "-exported_symbol",
                exported_sym,
                "-o",
                str(binary),
                str(obj),
                "-framework",
                "VideoToolbox",
                "-framework",
                "CoreFoundation",
                "-lSystem",
            ],
            check=True,
        )
    else:
        subprocess.run(
            [
                cc,
                "-target",
                "arm64e-apple-macos14.0",
                "-isysroot",
                sdk,
                "-std=c++17",
                "-fno-exceptions",
                "-fno-rtti",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-O2",
                "-bundle",
                f"-Wl,-exported_symbol,{exported_sym}",
                "-I",
                str(SOURCE),
                str(SOURCE / f"{NAME}.cpp"),
                "-framework",
                "VideoToolbox",
                "-framework",
                "CoreFoundation",
                "-o",
                str(binary),
            ],
            check=True,
        )

    _sign_bundle(bundle, pagesize, signer)
    binary.chmod(0o755)
    return bundle


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, nargs="?", help="Build output directory")
    parser.add_argument(
        "--codesign-pagesize",
        "--pagesize",
        dest="pagesize",
        type=int,
        choices=CODESIGN_PAGESIZES,
        default=int(os.environ.get("MUYU_PAGE_SIZE", "16384")),
        help="Codesign page size in bytes (default: 16384 for mixed16k, or $MUYU_PAGE_SIZE)",
    )
    parser.add_argument(
        "--emit-info-plist",
        type=Path,
        help="Write generated Info.plist XML to this path without compiling",
    )
    args = parser.parse_args(argv)

    if args.emit_info_plist is not None:
        args.emit_info_plist.parent.mkdir(parents=True, exist_ok=True)
        args.emit_info_plist.write_bytes(plistlib.dumps(info_plist(parse_host_inventory())))
        return 0

    if args.output is None:
        parser.error("output directory is required unless --emit-info-plist is given")

    build(args.output.resolve(), args.pagesize)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
