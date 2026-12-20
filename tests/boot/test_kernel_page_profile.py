#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure host tests for page_profile path isolation in tools/build-support/kernel.py."""
from __future__ import annotations

import ast
from pathlib import Path
import unittest

REPO = Path(__file__).resolve().parents[2]
KERNEL_PY = REPO / "tools/build-support/kernel.py"


def load_helpers():
    source = KERNEL_PY.read_text(encoding="utf-8")
    tree = ast.parse(source, filename=str(KERNEL_PY))
    wanted = [
        node
        for node in tree.body
        if isinstance(node, ast.FunctionDef) and node.name in ("profile_paths", "platform_kexts_root")
    ]
    mod = ast.Module(body=wanted, type_ignores=[])
    work = Path("/work")
    ns = {"WORK": work, "X": work / "out/x12377"}
    exec(compile(mod, str(KERNEL_PY), "exec"), ns)
    return source, tree, ns["profile_paths"], ns["platform_kexts_root"]


class KernelPageProfileIsolationTest(unittest.TestCase):
    def setUp(self) -> None:
        self.source, self.tree, self.profile_paths, self.platform_kexts_root = load_helpers()

    def test_4k_preserves_legacy_paths(self) -> None:
        p = self.profile_paths("4k")
        self.assertEqual(p["suffix"], "")
        self.assertEqual(p["hdrs_name"], "hdrs")
        self.assertEqual(p["hdrs_obj"], Path("/work/out/x12377/build/xnu/hdrs-obj"))
        self.assertEqual(p["hdrs_dst"], Path("/work/out/x12377/build/xnu/hdrs-dst"))
        self.assertEqual(p["fakeroot"], Path("/work/out/x12377/fakeroot"))
        self.assertEqual(p["fakeroot_logs"], Path("/work/out/x12377/build/fakeroot-logs"))
        self.assertEqual(p["output"], Path("/work/out/k27"))
        self.assertEqual(p["native_name"], "native")
        self.assertEqual(p["obj_name"], "native-obj")
        self.assertEqual(p["obj"], Path("/work/out/x12377/build/xnu/native-obj"))
        self.assertEqual(p["platform"], Path("/work/out/x12377/un/build/platform-12377-arm64e"))
        self.assertEqual(p["native_kexts"], Path("/work/out/x12377/native-kexts"))
        self.assertEqual(self.platform_kexts_root("native-obj"), Path("/work/out/x12377/native-kexts"))

    def test_mixed16k_uses_isolated_16k_paths(self) -> None:
        p4 = self.profile_paths("4k")
        p16 = self.profile_paths("mixed16k")
        self.assertEqual(p16["suffix"], "-16k")
        self.assertEqual(p16["hdrs_name"], "hdrs-16k")
        self.assertEqual(p16["hdrs_obj"], Path("/work/out/x12377/build/xnu/hdrs-16k-obj"))
        self.assertEqual(p16["hdrs_dst"], Path("/work/out/x12377/build/xnu/hdrs-16k-dst"))
        self.assertEqual(p16["fakeroot"], Path("/work/out/x12377/fakeroot-16k"))
        self.assertEqual(p16["fakeroot_logs"], Path("/work/out/x12377/build/fakeroot-logs-16k"))
        self.assertEqual(p16["output"], Path("/work/out/k27-16k"))
        self.assertEqual(p16["native_name"], "native-16k")
        self.assertEqual(p16["obj_name"], "native-16k-obj")
        self.assertEqual(p16["obj"], Path("/work/out/x12377/build/xnu/native-16k-obj"))
        self.assertEqual(p16["platform"], Path("/work/out/x12377/un/build/platform-12377-arm64e-16k"))
        self.assertEqual(p16["native_kexts"], Path("/work/out/x12377/native-kexts-16k"))
        self.assertEqual(self.platform_kexts_root("native-16k-obj"), Path("/work/out/x12377/native-kexts-16k"))

        for key in (
            "hdrs_name",
            "hdrs_obj",
            "hdrs_dst",
            "fakeroot",
            "fakeroot_logs",
            "output",
            "native_name",
            "obj_name",
            "obj",
            "platform",
            "platform_rel",
            "native_kexts",
            "native_kexts_rel",
        ):
            self.assertNotEqual(p4[key], p16[key], f"path key {key!r} is not isolated between 4k and mixed16k")

    def test_unknown_profile_rejected(self) -> None:
        with self.assertRaises(ValueError):
            self.profile_paths("64k")

    def test_no_hardcoded_shared_paths_in_kernel_functions(self) -> None:
        funcs = {
            node.name: ast.get_source_segment(self.source, node) or ""
            for node in self.tree.body
            if isinstance(node, ast.FunctionDef)
        }
        hdrs_src = funcs["refresh_fakeroot_headers"]
        for literal in ("build/xnu/hdrs-obj", "build/xnu/hdrs-dst", "build/fakeroot-logs", "XNU_OBJ='hdrs'"):
            self.assertNotIn(literal, hdrs_src)
        build_src = funcs["build_kernel"]
        for literal in ("WORK / 'out/k27'", "build/xnu/native-obj", "XNU_OBJ='native'", "'--obj native-obj'"):
            self.assertNotIn(literal, build_src)
        self.assertIn("output.mkdir(parents=True, exist_ok=True)", build_src)
        self.assertIn("platform_kexts_root(obj_name)", funcs["compile_platform_object"])


if __name__ == "__main__":
    unittest.main()
