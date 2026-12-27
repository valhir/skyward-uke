#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-Python contract tests for userland/video-service (no C/C++ compile)."""
from __future__ import annotations

from pathlib import Path
import plistlib
import re
import runpy
import shutil
import subprocess
import sys
import tempfile
import unittest

SOURCE = Path(__file__).resolve().parents[1]
REPO_ROOT = SOURCE.parents[1]
BUILD = runpy.run_path(str(SOURCE / "build.py"))
VT_HOST_CPP = REPO_ROOT / "drivers/soc/video/PianoVideo/vt/PianoVideoVTHost.cpp"
VT_ENC_H = REPO_ROOT / "drivers/soc/video/PianoVideo/vt/PianoVideoVTEnc.h"
SERVICE_CPP = SOURCE / "PianoVideoService.cpp"
SERVICE_MAP_H = SOURCE / "PianoVideoServiceMap.h"


class PianoVideoServiceTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.inventory = BUILD["parse_host_inventory"](VT_ENC_H)
        cls.plist = BUILD["info_plist"](cls.inventory)
        cls.entries = cls.plist["CMClassImplementations"]

    def test_one_entry_per_host_decoder_and_matches_vthost(self) -> None:
        self.assertEqual(len(self.inventory), 4)
        self.assertEqual(
            [e["CMClassImplementationID"] for e in self.entries],
            [f"org.muyu.pianovideo.service.{c}" for c in ("avc", "hevc", "av1", "vp9")],
        )
        expected_fourccs = {
            "avc": ["avc1"],
            "hevc": ["hvc1", "hev1"],
            "av1": ["av01"],
            "vp9": ["vp09"],
        }
        host_src = VT_HOST_CPP.read_text(encoding="utf-8")
        for entry, host in zip(self.entries, self.inventory):
            codec = host["Codec"]
            self.assertEqual(entry["CMMatchingInfo"]["VTCodecType"], expected_fourccs[codec])
            self.assertEqual(entry["CMMatchingInfo"]["VTCodecType"], host["Entry"]["VTCodecType"])
            decoder_id = host["Entry"]["CMClassImplementationID"]
            self.assertIn(f'"{decoder_id}"', host_src)

    def test_in_process_clients_keep_host_decoder(self) -> None:
        for entry, host in zip(self.entries, self.inventory):
            self.assertLess(entry["CMMatchingInfo"]["VTRating"], host["Entry"]["VTRating"])
            self.assertEqual(entry["CMMatchingInfo"]["VTRating"], 300)
            self.assertEqual(host["Entry"]["VTRating"], 400)

    def test_decode_service_may_select_it(self) -> None:
        self.assertEqual(self.plist["CFBundleIdentifier"], "org.muyu.pianovideo.service")
        self.assertEqual(self.plist["CFBundleExecutable"], "PianoVideoService")
        self.assertEqual(self.plist["CFBundlePackageType"], "BNDL")
        for entry in self.entries:
            self.assertEqual(entry["CMClassID"], "com.apple.videotoolbox.videodecoder")
            self.assertEqual(entry["CMExecutableArchitectures"], ["arm64e"])
            self.assertNotIn("VTAllowSandboxedDecode", entry["CMMatchingInfo"])
            self.assertNotIn("CMDependencies", entry)
            self.assertIs(entry["CMMatchingInfo"]["VTIsHardwareAccelerated"], True)

    def test_factory_symbol_and_fail_closed_contract(self) -> None:
        source = SERVICE_CPP.read_text(encoding="utf-8")
        self.assertIn('SPDX-License-Identifier: BSD-2-Clause-Patent', source)
        body = source[source.index('extern "C" {'):]
        for entry in self.entries:
            self.assertRegex(body, r"\nOSStatus " + re.escape(entry["CMFactoryFunction"]) + r"\(")
        self.assertIn('CFSTR("paravirtualized:%s")', body)
        self.assertIn("kVTVideoDecoderSpecification_DecoderID", body)
        self.assertIn("VTSelectAndCreateVideoDecoderInstance", body)
        self.assertIn("kVTParameterErr", body)
        self.assertIn("kVTCouldNotFindVideoDecoderErr", body)
        self.assertIn("kVTAllocationFailedErr", body)
        # Ensure balanced braces/parens in the C++ source.
        self.assertEqual(source.count("{"), source.count("}"))
        self.assertEqual(source.count("("), source.count(")"))

    def test_service_map_matches_all_host_ids_and_rejects_unknown(self) -> None:
        hdr = SERVICE_MAP_H.read_text(encoding="utf-8")
        self.assertIn("SPDX-License-Identifier: BSD-2-Clause-Patent", hdr)
        for host in self.inventory:
            decoder_id = host["Entry"]["CMClassImplementationID"]
            self.assertIn(f'"{decoder_id}"', hdr)
            for fc in host["Entry"]["VTCodecType"]:
                self.assertIn(f'fourcc("{fc}")', hdr)
        self.assertIn("default:\n        return nullptr;", hdr)
        self.assertIn("constexpr int kHostDecoderRating = 400;", hdr)
        self.assertIn("constexpr int kServiceDecoderRating = 300;", hdr)

    def test_emit_info_plist_cli_and_plutil_lint(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            out = Path(td) / "Info.plist"
            rc = BUILD["main"](["--emit-info-plist", str(out)])
            self.assertEqual(rc, 0)
            self.assertTrue(out.is_file())
            parsed = plistlib.loads(out.read_bytes())
            self.assertEqual(parsed, self.plist)
            if shutil.which("plutil"):
                subprocess.run(["plutil", "-lint", str(out)], check=True, capture_output=True)

    def test_build_py_exports_factory_and_defaults_16k(self) -> None:
        build_src = (SOURCE / "build.py").read_text(encoding="utf-8")
        compile(build_src, str(SOURCE / "build.py"), "exec")
        self.assertEqual(BUILD["BUNDLE_REL"], "System/Library/Video/Plug-Ins/PianoVideoService.bundle")
        self.assertEqual(BUILD["FACTORY"], "PianoVideoServiceCreateInstance")
        self.assertIn("-exported_symbol", build_src)
        self.assertIn('"16384"', build_src)


if __name__ == "__main__":
    unittest.main()
