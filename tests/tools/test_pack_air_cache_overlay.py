#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host unit tests for tools/pack-air-cache-overlay.py."""
from __future__ import annotations

import hashlib
import importlib.util
from pathlib import Path
import struct
import sys
import tempfile
import unittest

REPO_ROOT = Path(__file__).resolve().parents[2]
TOOL_PATH = REPO_ROOT / "tools" / "pack-air-cache-overlay.py"
SPEC = importlib.util.spec_from_file_location("pack_air_cache_overlay", TOOL_PATH)
assert SPEC and SPEC.loader
MOD = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = MOD
SPEC.loader.exec_module(MOD)


def _make_nmir3(key_byte: int, payload: bytes = b"ir3-payload") -> bytes:
    header = bytearray(128)
    struct.pack_into("<I", header, 0, MOD.NMAC_MAGIC)
    key = bytes([key_byte]) * 32
    header[64:96] = key
    return bytes(header) + payload


class PackAirCacheOverlayTests(unittest.TestCase):
    def test_pack_is_deterministic_sorted_and_verified(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            cdir = root / "cache"
            (cdir / "b").mkdir(parents=True)
            (cdir / "a").mkdir(parents=True)
            (cdir / "b" / "z.nmir3").write_bytes(_make_nmir3(0x22, b"second"))
            (cdir / "a" / "x.nmir3").write_bytes(_make_nmir3(0x11, b"first"))

            out1 = root / "p1.nmpack"
            out2 = root / "p2.nmpack"
            n1, s1, h1 = MOD.pack_air_cache_dir(cdir, out1)
            n2, s2, h2 = MOD.pack_air_cache_dir(cdir, out2)
            self.assertEqual((n1, s1, h1), (n2, s2, h2))
            self.assertEqual(n1, 2)
            self.assertEqual(hashlib.sha256(out1.read_bytes()).hexdigest(), h1)
            self.assertEqual(MOD.verify_air_cache_pack(out1), 2)

            # Corrupt magic must fail verification.
            bad = bytearray(out1.read_bytes())
            bad[0:4] = b"NOPE"
            out_bad = root / "bad.nmpack"
            out_bad.write_bytes(bad)
            with self.assertRaises(ValueError):
                MOD.verify_air_cache_pack(out_bad)

    def test_stage_bundle_plan_a_with_pack_and_publish_marker(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            bundle = root / "NativeAdrenoMetalV2.bundle"
            (bundle / "Contents" / "MacOS").mkdir(parents=True)
            (bundle / "Contents" / "Info.plist").write_text("<plist/>")
            (bundle / "Contents" / "MacOS" / "NativeAdrenoMetalV2").write_bytes(b"bin")
            cdir = root / "cache"
            cdir.mkdir()
            (cdir / "s0.nmir3").write_bytes(_make_nmir3(0x33, b"shader"))

            overlay = root / "overlay"
            marker_rel, count = MOD.stage_bundle_overlay_dir(
                bundle, overlay, stage_dir="System/Library/Extensions", air_cache_dir=cdir
            )
            self.assertEqual(marker_rel, "System/Library/Extensions/NativeAdrenoMetalV2.publish")
            self.assertEqual(count, 1)
            self.assertTrue((overlay / marker_rel).is_file())
            pack_path = (
                overlay
                / "System/Library/Extensions/NativeAdrenoMetalV2.bundle/Contents/Resources/air-cache.nmpack"
            )
            self.assertTrue(pack_path.is_file())
            self.assertEqual(MOD.verify_air_cache_pack(pack_path), 1)

    def test_rejects_bad_stage_dir_and_duplicate_conflict(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            bundle = root / "NativeAdrenoMetalV2.bundle"
            bundle.mkdir()
            with self.assertRaises(ValueError):
                MOD.stage_bundle_overlay_dir(bundle, root / "ov", stage_dir="usr/local/bin")

            cdir = root / "cache"
            cdir.mkdir()
            (cdir / "a.nmir3").write_bytes(_make_nmir3(0x44, b"one"))
            (cdir / "b.nmir3").write_bytes(_make_nmir3(0x44, b"two"))
            with self.assertRaises(ValueError):
                MOD.pack_air_cache_dir(cdir, root / "dup.nmpack")


if __name__ == "__main__":
    unittest.main()
