#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host unit tests for tools/deploy-nmv2-usb.py."""
from __future__ import annotations

import hashlib
import importlib.util
import io
from pathlib import Path
import struct
import sys
import tarfile
import tempfile
import unittest
from unittest import mock

REPO_ROOT = Path(__file__).resolve().parents[2]
TOOL_PATH = REPO_ROOT / "tools" / "deploy-nmv2-usb.py"
SPEC = importlib.util.spec_from_file_location("deploy_nmv2_usb", TOOL_PATH)
assert SPEC and SPEC.loader
MOD = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = MOD
SPEC.loader.exec_module(MOD)


def _make_nmpack(path: Path, rev: str) -> str:
    rev_b = rev.encode("ascii")
    payload = rev_b + b"ir3"
    hdr = bytearray(128)
    struct.pack_into("<I", hdr, 0, MOD.NMAC_MAGIC)
    struct.pack_into("<I", hdr, 16, len(payload))
    struct.pack_into("<I", hdr, 20, len(rev_b))
    key = hashlib.sha256(rev_b).digest()
    hdr[64:96] = key
    blob = bytes(hdr) + payload
    table_end = 16 + 48
    out = MOD.PACK_MAGIC + struct.pack("<II", 1, 0) + key + struct.pack("<QQ", table_end, len(blob)) + blob
    path.write_bytes(out)
    return hashlib.sha256(out).hexdigest()


class DeployNmv2UsbTests(unittest.TestCase):
    def test_self_test_passes(self) -> None:
        self.assertEqual(MOD.run_self_test(), 0)

    def test_verify_host_codesign_rejects_wrong_pagesize(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            bundle = Path(td) / MOD.BUNDLE_NAME
            (bundle / "Contents/MacOS").mkdir(parents=True)
            (bundle / "Contents/MacOS/NativeAdrenoMetalV2").write_bytes(b"bin")

            fake_4k = mock.Mock(returncode=0, stdout="", stderr="Page size=4096\nCDHash=deadbeef\n")
            with mock.patch.object(MOD.subprocess, "run", return_value=fake_4k):
                with self.assertRaises(ValueError):
                    MOD.verify_host_codesign(bundle, pagesize=16384)

            fake_16k = mock.Mock(returncode=0, stdout="", stderr="Page size=16384\nCDHash=cafebabe\n")
            with mock.patch.object(MOD.subprocess, "run", return_value=fake_16k):
                self.assertEqual(MOD.verify_host_codesign(bundle, pagesize=16384), "cafebabe")

    def test_remote_script_is_clt_free_and_atomic(self) -> None:
        sha = "a" * 64
        old = "b" * 64
        np_sha = "c" * 64
        script = MOD.build_remote_install_script(
            stage_parent="/tmp",
            stage_name="nmv2-stage-1",
            install_dir="/System/Library/Extensions",
            backup_path="/private/var/tmp/NativeAdrenoMetalV2.backup",
            host_sha=sha,
            old_sha=old,
            nmpack_sha=np_sha,
        )
        MOD.assert_remote_script_clean(script)
        self.assertIn("shasum -a 256", script)
        self.assertIn("atomic_swap_failed_rolled_back", script)
        self.assertIn('BACKUP_PATH=', script)
        self.assertNotIn("python3", script)
        self.assertNotIn("strings", script)
        self.assertNotIn("codesign", script)

    def test_dry_run_with_mocked_codesign_and_nmpack(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            bundle = root / MOD.BUNDLE_NAME
            (bundle / "Contents/MacOS").mkdir(parents=True)
            (bundle / "Contents/Info.plist").write_text("<plist/>", encoding="utf-8")
            data = b"arm64e-nmv2-z31"
            (bundle / "Contents/MacOS/NativeAdrenoMetalV2").write_bytes(data)
            sha = hashlib.sha256(data).hexdigest()
            old = "0" * 64
            nmpack = root / "clean.nmpack"
            np_sha = _make_nmpack(nmpack, "air-to-nir-v124-z31-ns2-tc0")

            tar_bytes = MOD.build_bundle_tar_bytes(bundle, "st1", nmpack_path=nmpack)
            with tarfile.open(fileobj=io.BytesIO(tar_bytes), mode="r:") as tf:
                info_bin = tf.getmember(f"st1/{MOD.BUNDLE_NAME}/Contents/MacOS/NativeAdrenoMetalV2")
                self.assertEqual(info_bin.mode, 0o755)
                info_np = tf.getmember(f"st1/{MOD.BUNDLE_NAME}/Contents/Resources/air-cache.nmpack")
                self.assertEqual(info_np.mode, 0o644)

            fake_16k = mock.Mock(returncode=0, stdout="", stderr="Page size=16384\nCDHash=12345678\n")
            with mock.patch.object(MOD.subprocess, "run", return_value=fake_16k):
                info = MOD.verify_local_inputs(
                    bundle,
                    expected_sha=sha,
                    old_sha=old,
                    nmpack_path=nmpack,
                    pagesize=16384,
                    require_nmpack_revision="-v124-z31",
                )
            self.assertEqual(info["nmpack_sha"], np_sha)
            self.assertEqual(info["cdhash"], "12345678")


if __name__ == "__main__":
    unittest.main()
