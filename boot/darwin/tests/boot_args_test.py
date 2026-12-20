#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host unit tests for 12 GB memory budget defaults and boot-arg assembly."""
from pathlib import Path
import runpy
import struct
import sys
import tomllib
import unittest

ROOT = Path(__file__).resolve().parents[3]


class BootArgsBudgetTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.build_mod = runpy.run_path(str(ROOT / "tools/build"))
        cls.kc_mod = runpy.run_path(str(ROOT / "tools/boot-build-kc.py"))
        sys.path.insert(0, str(ROOT / "boot/adt"))
        from unixnu.devicetree import typed_properties
        cls.typed_properties = staticmethod(typed_properties)

    def test_vm_compression_limit_matches_2_5_gib_4k_baseline(self):
        limit = self.build_mod["VM_COMPRESSION_LIMIT_4K"]
        self.assertEqual(limit, 655360)
        self.assertEqual(limit * 4096, 5 * 512 * 1024 * 1024)  # 2.5 GiB at 4 KiB pages
        kc_tokens = self.kc_mod["BASE_ARGS"].split()
        self.assertIn(f"vm_compression_limit={limit}", kc_tokens)

    def test_seeded_and_unseeded_defaults(self):
        build_boot_args = self.build_mod["build_boot_args"]
        unseeded = build_boot_args(0xA7000000, 0x100000, reset_after=60, seeded=False).split()
        self.assertIn("vm_compression_limit=655360", unseeded)
        self.assertIn("piano-reset-after=60", unseeded)
        self.assertNotIn("piano-wifi-iova=1", unseeded)

        seeded = build_boot_args(0xA7000000, 0x100000, reset_after=600, persistent=False, seeded=True).split()
        for expected in (
            "vm_compression_limit=655360",
            "vm_compressor=2",
            "data-persist=0",
            "data-volatile-mib=3072",
            "data-volatile-reserve-mib=512",
            "piano-reset-after=600",
            "piano-dpu=2",
            "piano-dpu-flip=4",
            "piano-dpu-ubwc=2",
            "piano-dpu-cursor=0",
            "piano-wifi-iova=1",
        ):
            self.assertIn(expected, seeded)

        persistent = build_boot_args(0xA7000000, 0x100000, reset_after=0, persistent=True, seeded=True).split()
        self.assertIn("data-persist=2", persistent)
        self.assertIn("data-store-flatten=1", persistent)
        self.assertFalse(any(t.startswith("piano-reset-after=") for t in persistent))

    def test_explicit_boot_arg_overrides_defaults(self):
        build_boot_args = self.build_mod["build_boot_args"]
        args = build_boot_args(
            0xA7000000,
            0x100000,
            reset_after=600,
            seeded=True,
            boot_args=[
                "vm_compression_limit=524288",
                "piano-dpu-flip=1",
                "piano-wifi-iova=0",
                "piano-reset-after=1200",
                "muyu-cpufreq=80",
            ],
        )
        tokens = args.split()
        self.assertEqual([t for t in tokens if t.startswith("vm_compression_limit=")], ["vm_compression_limit=524288"])
        self.assertEqual([t for t in tokens if t.startswith("piano-dpu-flip=")], ["piano-dpu-flip=1"])
        self.assertEqual([t for t in tokens if t.startswith("piano-wifi-iova=")], ["piano-wifi-iova=0"])
        self.assertEqual([t for t in tokens if t.startswith("piano-reset-after=")], ["piano-reset-after=1200"])
        self.assertIn("muyu-cpufreq=80", tokens)

    def test_split_boot_args_keeps_priority_tokens_in_head(self):
        build_boot_args = self.build_mod["build_boot_args"]
        split_boot_args = self.kc_mod["split_boot_args"]
        long_args = build_boot_args(
            0xA7000000,
            0x100000,
            reset_after=1200,
            seeded=True,
            boot_args=[f"extra-diag-{i}=1" for i in range(60)],
        )
        head, tail = split_boot_args(long_args)
        self.assertLess(len(head), self.kc_mod["COMMAND_LINE_HEAD_CAP"])
        self.assertIsNotNone(tail)
        head_tokens = head.decode("ascii").split()
        for required in ("-v", "sheng-smp=1", "native-ufs-root=1", "data-persist=0"):
            self.assertIn(required, head_tokens)

    def test_board_adt_defaults_cap_maxvnodes(self):
        board = tomllib.loads((ROOT / "boards/muyu/board.toml").read_text())
        defaults = board["adt"]["defaults"]
        self.assertEqual(defaults["u32"]["kern.maxvnodes"], 32768)
        props = dict(self.typed_properties(defaults))
        self.assertEqual(props["kern.maxvnodes"], struct.pack("<I", 32768))


if __name__ == "__main__":
    unittest.main()
