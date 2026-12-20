#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Bit-for-bit cross-check between boot/darwin/muyu/MuyuMemoryFdt.{h,c} and
tools/muyu_memory_dynamic.py using purely synthetic fixtures from
tests/boot/muyu_memory_oracle.py.

Compiles the C prototype and test driver into a temporary directory with ASan/UBSan
and verifies freestanding compilation without leaving build artifacts in the repo.
"""
from __future__ import annotations

import json
import os
from pathlib import Path
import runpy
import struct
import subprocess
import tempfile
import unittest

REPO = Path(__file__).resolve().parents[2]
C_SRC = REPO / "boot/darwin/muyu/MuyuMemoryFdt.c"
TEST_C_SRC = REPO / "tests/boot/test_muyu_memory_fdt.c"
BOARD_DTS = REPO / "boards/muyu/muyu.dts"

DYN = runpy.run_path(str(REPO / "tools/muyu_memory_dynamic.py"))
ORACLE = runpy.run_path(str(REPO / "tests/boot/muyu_memory_oracle.py"))

MemoryLayoutError = DYN["MemoryLayoutError"]
build_fdt = ORACLE["build_fdt"]
u32 = ORACLE["u32"]
reg_pairs = ORACLE["reg_pairs"]
make_synthetic_8g_fdt = ORACLE["make_synthetic_8g_fdt"]
make_synthetic_12g_fdt = ORACLE["make_synthetic_12g_fdt"]
make_base_fdt_for_negative = ORACLE["make_base_fdt_for_negative"]
SYN_BOARD_RESERVED = ORACLE["SYN_BOARD_RESERVED"]
SYN_RAMOOPS = ORACLE["SYN_RAMOOPS"]


def fmt_board_reserved(rows: list[list[int]] | tuple) -> str:
    return ",".join(f"{hex(a)}:{hex(b)}" for a, b in rows)


def fmt_base_regions(regions: list[dict]) -> str:
    return ",".join(
        f"{r['name']}:{hex(r['start'])}:{hex(r['end'])}:{r['kind']}:{1 if r.get('uncached') else 0}"
        for r in regions
    )


def build_fdt_raw(
    root_node,
    *,
    struct_bytes_override: bytes | None = None,
    strings_bytes_override: bytes | None = None,
    mem_reserves=(),
    version: int = 17,
    last_comp_version: int = 16,
    off_struct_align_pad: int = 0,
    off_rsv_align_pad: int = 0,
    totalsize_override: int | None = None,
    extra_tail: bytes = b"",
) -> bytes:
    """Flexible FDT builder for malformed/boundary test cases."""
    base = bytearray(
        build_fdt(root_node, mem_reserves=mem_reserves, version=version, last_comp_version=last_comp_version)
    )
    if struct_bytes_override is None and strings_bytes_override is None and not off_struct_align_pad and not off_rsv_align_pad:
        if extra_tail:
            base.extend(extra_tail)
            struct.pack_into(">I", base, 4, len(base))
        if totalsize_override is not None:
            struct.pack_into(">I", base, 4, totalsize_override)
        return bytes(base)

    magic, _totalsize, off_struct, off_strings, off_rsv, ver, lcv, boot_cpu, size_strings, size_struct = (
        struct.unpack_from(">10I", base, 0)
    )
    rsv_bytes = bytes(base[off_rsv:off_struct])
    st_bytes = struct_bytes_override if struct_bytes_override is not None else bytes(base[off_struct : off_struct + size_struct])
    str_bytes = (
        strings_bytes_override
        if strings_bytes_override is not None
        else bytes(base[off_strings : off_strings + size_strings])
    )
    new_off_rsv = 40 + off_rsv_align_pad
    new_off_struct = new_off_rsv + len(rsv_bytes) + off_struct_align_pad
    new_off_strings = new_off_struct + len(st_bytes)
    out = bytearray(new_off_rsv)
    out.extend(rsv_bytes)
    out.extend(bytes(off_struct_align_pad))
    out.extend(st_bytes)
    out.extend(str_bytes)
    out.extend(extra_tail)
    total = totalsize_override if totalsize_override is not None else len(out)
    struct.pack_into(
        ">10I",
        out,
        0,
        magic,
        total,
        new_off_struct,
        new_off_strings,
        new_off_rsv,
        ver,
        lcv,
        boot_cpu,
        len(str_bytes),
        len(st_bytes),
    )
    return bytes(out)


class MuyuMemoryFdtCrossCheckTest(unittest.TestCase):
    _tmpdir: tempfile.TemporaryDirectory[str]
    _bin: Path

    @classmethod
    def setUpClass(cls) -> None:
        cls._tmpdir = tempfile.TemporaryDirectory(prefix="muyu-fdt-test-")
        out_dir = Path(cls._tmpdir.name)
        cls._bin = out_dir / "test_muyu_memory_fdt"
        cc = os.environ.get("CC", "cc")

        # 1. Verify strict freestanding compilation (zero libc, zero warnings).
        obj = out_dir / "MuyuMemoryFdt.o"
        free_cmd = [
            cc,
            "-std=c11",
            "-ffreestanding",
            "-nostdlib",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-Wpedantic",
            "-Wconversion",
            "-Wshadow",
            "-c",
            str(C_SRC),
            "-o",
            str(obj),
        ]
        subprocess.run(free_cmd, check=True, capture_output=True, text=True)

        # 2. Compile host test harness with ASan + UBSan.
        san_cmd = [
            cc,
            "-std=c11",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-fsanitize=address,undefined",
            "-fno-omit-frame-pointer",
            str(C_SRC),
            str(TEST_C_SRC),
            "-o",
            str(cls._bin),
        ]
        subprocess.run(san_cmd, check=True, capture_output=True, text=True)

    @classmethod
    def tearDownClass(cls) -> None:
        cls._tmpdir.cleanup()

    def _run_c_parse(
        self,
        blob: bytes,
        *,
        board_reserved=(),
        sku_top_reserve: str | None = None,
        reject_overlap: bool = False,
        reject_unknown: bool = False,
        reject_unaligned: bool = False,
        unaligned_fdt: bool = False,
    ) -> tuple[int, dict]:
        fdt_file = Path(self._tmpdir.name) / "case.dtb"
        fdt_file.write_bytes(blob)
        cmd = [str(self._bin), "--parse", str(fdt_file)]
        if board_reserved:
            cmd.extend(["--board-reserved", fmt_board_reserved(board_reserved)])
        if sku_top_reserve is not None:
            cmd.extend(["--sku-top-reserve", sku_top_reserve])
        if reject_overlap:
            cmd.append("--reject-overlap")
        if reject_unknown:
            cmd.append("--reject-unknown")
        if reject_unaligned:
            cmd.append("--reject-unaligned")
        if unaligned_fdt:
            cmd.append("--unaligned-fdt")
        res = subprocess.run(cmd, capture_output=True, text=True, check=False)
        self.assertEqual(res.stderr, "", f"unexpected stderr: {res.stderr}")
        self.assertIn(res.returncode, (0, 1), f"unexpected rc={res.returncode} stdout={res.stdout}")
        return res.returncode, json.loads(res.stdout)

    def _run_c_fd_plan(
        self,
        blob: bytes,
        base_regions: list[dict],
        ramoops_range: list[int] | tuple[int, int],
        *,
        board_reserved=(),
        max_rows: int | None = None,
    ) -> tuple[int, dict]:
        fdt_file = Path(self._tmpdir.name) / "fdcase.dtb"
        fdt_file.write_bytes(blob)
        cmd = [
            str(self._bin),
            "--fd-plan",
            str(fdt_file),
            "--base-regions",
            fmt_base_regions(base_regions),
            "--ramoops",
            f"{hex(ramoops_range[0])}:{hex(ramoops_range[1])}",
        ]
        if board_reserved:
            cmd.extend(["--board-reserved", fmt_board_reserved(board_reserved)])
        if max_rows is not None:
            cmd.extend(["--max-rows", str(max_rows)])
        res = subprocess.run(cmd, capture_output=True, text=True, check=False)
        self.assertEqual(res.stderr, "", f"unexpected stderr: {res.stderr}")
        self.assertIn(res.returncode, (0, 1), f"unexpected rc={res.returncode} stdout={res.stdout}")
        return res.returncode, json.loads(res.stdout)

    def _assert_parse_parity(
        self,
        blob: bytes,
        *,
        board_reserved=(),
        sku_top_reserve: str | None = None,
        reject_overlap: bool = False,
        reject_unknown: bool = False,
        reject_unaligned: bool = False,
        unaligned_fdt: bool = False,
    ) -> tuple[dict, dict]:
        py_mode = sku_top_reserve if sku_top_reserve is not None else "auto"
        _, py_layout, py_parsed = DYN["extract_from_fdt"](
            blob,
            board_dts=None,
            board_reserved=board_reserved,
            sku_top_reserve=py_mode,
            reject_reserved_overlap=reject_overlap,
            reject_unknown_reserved=reject_unknown,
            reject_unaligned_reserved=reject_unaligned,
        )
        py_summary = DYN["summarize_layout"](py_layout, py_parsed)
        rc, c_out = self._run_c_parse(
            blob,
            board_reserved=board_reserved,
            sku_top_reserve=sku_top_reserve,
            reject_overlap=reject_overlap,
            reject_unknown=reject_unknown,
            reject_unaligned=reject_unaligned,
            unaligned_fdt=unaligned_fdt,
        )
        self.assertEqual(rc, 0, f"C rejected valid FDT: {c_out}")
        self.assertTrue(c_out["ok"])
        for field in (
            "banks",
            "granted",
            "reserved",
            "main",
            "excluded",
            "outside",
            "dram_base",
            "dram_size",
            "main_base",
            "main_span",
            "main_usable",
        ):
            self.assertEqual(c_out[field], py_layout[field], f"mismatch in field {field}")
        for field in (
            "fdt_totalsize",
            "fdt_version",
            "memreserve_count",
            "reserved_static_counts",
            "reserved_dynamic_count",
            "reserved_disabled_count",
            "reserved_unknown_count",
            "reserved_overlap_count",
            "zero_len_entries",
        ):
            self.assertEqual(c_out["info"][field], py_summary[field], f"mismatch in info.{field}")
        self.assertEqual(c_out["info"]["fdt_last_comp_version"], py_parsed["header"]["last_comp_version"])
        self.assertEqual(c_out["info"]["sku_top_reserved_count"], len(py_layout["sku_top_reserved"]))
        return py_layout, c_out

    def _assert_rejected_by_both(
        self,
        blob: bytes,
        *,
        board_reserved=(),
        sku_top_reserve: str | None = None,
        reject_overlap: bool = False,
        reject_unknown: bool = False,
        reject_unaligned: bool = False,
    ) -> dict:
        py_mode = sku_top_reserve if sku_top_reserve is not None else "auto"
        with self.assertRaises(MemoryLayoutError):
            DYN["extract_from_fdt"](
                blob,
                board_dts=None,
                board_reserved=board_reserved,
                sku_top_reserve=py_mode,
                reject_reserved_overlap=reject_overlap,
                reject_unknown_reserved=reject_unknown,
                reject_unaligned_reserved=reject_unaligned,
            )
        rc, c_out = self._run_c_parse(
            blob,
            board_reserved=board_reserved,
            sku_top_reserve=sku_top_reserve,
            reject_overlap=reject_overlap,
            reject_unknown=reject_unknown,
            reject_unaligned=reject_unaligned,
        )
        self.assertEqual(rc, 1, f"C unexpectedly accepted invalid FDT: {c_out}")
        self.assertFalse(c_out["ok"])
        return c_out

    def test_c_self_test(self) -> None:
        res = subprocess.run([str(self._bin), "--self-test"], capture_output=True, text=True, check=True)
        self.assertTrue(json.loads(res.stdout)["ok"])

    def test_synthetic_8g_and_unaligned_buffer_parity(self) -> None:
        blob = make_synthetic_8g_fdt()
        self._assert_parse_parity(
            blob,
            board_reserved=SYN_BOARD_RESERVED,
            reject_overlap=True,
            reject_unknown=True,
            unaligned_fdt=True,
        )

    def test_synthetic_12g_and_cross_sku_hole_shift_parity(self) -> None:
        py8, c8 = self._assert_parse_parity(make_synthetic_8g_fdt(), board_reserved=SYN_BOARD_RESERVED)
        py12, c12 = self._assert_parse_parity(make_synthetic_12g_fdt(), board_reserved=SYN_BOARD_RESERVED)
        self.assertEqual(len(c8["banks"]), 2)
        self.assertEqual(len(c12["banks"]), 3)
        self.assertEqual(c8["dram_size"], 8 * (1 << 30))
        self.assertEqual(c12["dram_size"], 12 * (1 << 30))
        hole_12g = [[0x8B7E00000, 0x8B8000000]]
        self.assertEqual(DYN["subtract"](hole_12g, c8["main"]), [])
        self.assertEqual(DYN["subtract"](hole_12g, c12["main"]), hole_12g)
        self.assertEqual(py8["main"], c8["main"])
        self.assertEqual(py12["main"], c12["main"])

    def test_12g_top_1mib_policy_parity(self) -> None:
        top_guard = [0xAFFF00000, 0xB00000000]
        raw12_blob = make_synthetic_12g_fdt(include_top_guard=False)
        guarded12_blob = make_synthetic_12g_fdt(include_top_guard=True)
        fdt8_blob = make_synthetic_8g_fdt()

        # Default (flags=0 -> auto) on 12 GB without top_guard reserves 0xafff00000..0xb00000000.
        _, c12_auto = self._assert_parse_parity(raw12_blob, board_reserved=SYN_BOARD_RESERVED)
        self.assertEqual(c12_auto["info"]["sku_top_reserved_count"], 1)
        self.assertEqual(c12_auto["main_base"] + c12_auto["main_span"], 0xAFFF00000)
        self.assertEqual(c12_auto["main_span"], 0x27FF00000)
        self.assertIn(top_guard, c12_auto["reserved"])
        self.assertEqual(DYN["subtract"](c12_auto["main"], [top_guard]), c12_auto["main"])

        # Explicit '12g' matches 'auto'; FDT already containing top_guard is idempotent.
        _, c12_forced = self._assert_parse_parity(
            raw12_blob, board_reserved=SYN_BOARD_RESERVED, sku_top_reserve="12g"
        )
        self.assertEqual(c12_forced["main"], c12_auto["main"])
        self.assertEqual(c12_forced["reserved"], c12_auto["reserved"])
        _, c12_idemp = self._assert_parse_parity(
            guarded12_blob, board_reserved=SYN_BOARD_RESERVED, sku_top_reserve="auto"
        )
        self.assertEqual(c12_idemp["reserved"].count(top_guard), 1)
        self.assertEqual(c12_idemp["main"], c12_auto["main"])
        self.assertEqual(c12_idemp["info"]["sku_top_reserved_count"], 1)

        # Split and partial top guards in FDT still yield exact single [0xafff00000, 0xb00000000).
        for label, resv_extra in (
            (
                "split_top_guard",
                [
                    ("tg0@afff00000", [("reg", reg_pairs((0xAFFF00000, 0x80000))), ("no-map", b"")], []),
                    ("tg1@afff80000", [("reg", reg_pairs((0xAFFF80000, 0x80000))), ("no-map", b"")], []),
                ],
            ),
            (
                "partial_top_guard",
                [("tg@afff00000", [("reg", reg_pairs((0xAFFF00000, 0x80000))), ("no-map", b"")], [])],
            ),
        ):
            with self.subTest(case=label):
                blob = make_base_fdt_for_negative(
                    ddr_props=[
                        ("region0", reg_pairs((0x80000000, 0x80000000))),
                        ("region1", reg_pairs((0x880000000, 0x100000000))),
                        ("region2", reg_pairs((0x980000000, 0x180000000))),
                    ],
                    mem_nodes=[
                        (
                            "memory",
                            [
                                ("device_type", b"memory\0"),
                                ("reg", reg_pairs((0x80000000, 0x80000000), (0x880000000, 0x280000000))),
                            ],
                            [],
                        )
                    ],
                    resv_children=resv_extra,
                )
                _, c_res = self._assert_parse_parity(blob, sku_top_reserve="auto")
                self.assertEqual(c_res["reserved"], [top_guard])
                self.assertEqual(c_res["main_base"] + c_res["main_span"], 0xAFFF00000)

        # Explicit 'none' exposes the raw FDT view ending at 0xb00000000.
        _, c12_none = self._assert_parse_parity(
            raw12_blob, board_reserved=SYN_BOARD_RESERVED, sku_top_reserve="none"
        )
        self.assertEqual(c12_none["info"]["sku_top_reserved_count"], 0)
        self.assertEqual(c12_none["main_base"] + c12_none["main_span"], 0xB00000000)
        self.assertNotIn(top_guard, c12_none["reserved"])

        # 8 GB never adds top_guard under 'auto', and fails closed under '12g'.
        _, c8_auto = self._assert_parse_parity(fdt8_blob, board_reserved=SYN_BOARD_RESERVED)
        self.assertEqual(c8_auto["info"]["sku_top_reserved_count"], 0)
        self.assertEqual(c8_auto["main_base"] + c8_auto["main_span"], 0xA00000000)
        self.assertNotIn(top_guard, c8_auto["reserved"])
        c8_bad = self._assert_rejected_by_both(
            fdt8_blob, board_reserved=SYN_BOARD_RESERVED, sku_top_reserve="12g"
        )
        self.assertEqual(c8_bad["status"], "sku top reserve 12g geometry mismatch")

        # Non-SM8635 12 GiB geometry (ending at 0xc00000000) never adds top_guard under 'auto', fails closed under '12g'.
        other12 = make_base_fdt_for_negative(
            ddr_props=[
                ("region0", reg_pairs((0x80000000, 0x80000000))),
                ("region1", reg_pairs((0x980000000, 0x280000000))),
            ],
            mem_nodes=[
                (
                    "memory",
                    [("device_type", b"memory\0"), ("reg", reg_pairs((0x80000000, 0x80000000), (0x980000000, 0x280000000)))],
                    [],
                )
            ],
        )
        _, c_other12 = self._assert_parse_parity(other12)
        self.assertEqual(c_other12["info"]["sku_top_reserved_count"], 0)
        c_other_bad = self._assert_rejected_by_both(other12, sku_top_reserve="12g")
        self.assertEqual(c_other_bad["status"], "sku top reserve 12g geometry mismatch")

        # 12 GiB geometry whose top bank starts above 0xafff00000 also does not match SM8635 12G rule.
        split_tail12 = make_base_fdt_for_negative(
            ddr_props=[
                ("region0", reg_pairs((0x80000000, 0x80000000))),
                ("region1", reg_pairs((0x880000000, 0x27FF80000))),
                ("region2", reg_pairs((0xAFFF80000, 0x80000))),
            ],
            mem_nodes=[
                (
                    "memory",
                    [("device_type", b"memory\0"), ("reg", reg_pairs((0x80000000, 0x80000000), (0x880000000, 0x280000000)))],
                    [],
                )
            ],
        )
        _, c_tail12 = self._assert_parse_parity(split_tail12)
        self.assertEqual(c_tail12["info"]["sku_top_reserved_count"], 0)
        c_tail_bad = self._assert_rejected_by_both(split_tail12, sku_top_reserve="12g")
        self.assertEqual(c_tail_bad["status"], "sku top reserve 12g geometry mismatch")

    def test_board_dts_regions_passed_dynamically_exclude_all(self) -> None:
        _, board_regions = DYN["load_board_reserved"](BOARD_DTS)
        stripped = make_base_fdt_for_negative(resv_children=())
        _, c_out = self._assert_parse_parity(stripped, board_reserved=board_regions)
        usable = c_out["outside"] + c_out["main"]
        for r in board_regions:
            self.assertEqual(DYN["subtract"](usable, [r]), DYN["merge"](usable))

    def test_reusable_nomap_overlap_unknown_unaligned_policies(self) -> None:
        # no-map + reusable coexist -> always rejected.
        both_blob = make_base_fdt_for_negative(
            resv_children=[("bad@900000000", [("reg", reg_pairs((0x900000000, 0x100000))), ("no-map", b""), ("reusable", b"")], [])]
        )
        self._assert_rejected_by_both(both_blob)

        # reusable and no-map individually are both conservatively retained.
        split_blob = make_base_fdt_for_negative(
            resv_children=[
                ("nm@900000000", [("reg", reg_pairs((0x900000000, 0x100000))), ("no-map", b"")], []),
                ("ru@901000000", [("reg", reg_pairs((0x901000000, 0x200000))), ("reusable", b"")], []),
            ]
        )
        _, c_split = self._assert_parse_parity(split_blob)
        self.assertEqual(c_split["excluded"], [[0x900000000, 0x900100000], [0x901000000, 0x901200000]])

        # Unknown reserved node: tracked by default, rejected in strict mode.
        unk_blob = make_base_fdt_for_negative(
            resv_children=[("mystery_node", [("compatible", b"vendor,mystery\0")], [])]
        )
        self._assert_parse_parity(unk_blob)
        self._assert_rejected_by_both(unk_blob, reject_unknown=True)

        # Overlapping static reserved nodes: union-merged by default, rejected in strict mode.
        ov_blob = make_base_fdt_for_negative(
            resv_children=[
                ("r1@900000000", [("reg", reg_pairs((0x900000000, 0x200000))), ("no-map", b"")], []),
                ("r2@900100000", [("reg", reg_pairs((0x900100000, 0x200000))), ("reusable", b"")], []),
            ]
        )
        self._assert_parse_parity(ov_blob)
        self._assert_rejected_by_both(ov_blob, reject_overlap=True)

        # Unaligned reservation: rounded outward by default, rejected in strict mode.
        unaligned_rsv = make_base_fdt_for_negative(
            resv_children=[("half@81600000", [("reg", reg_pairs((0x81600000, 0x800))), ("no-map", b"")], [])]
        )
        self._assert_parse_parity(unaligned_rsv)
        self._assert_rejected_by_both(unaligned_rsv, reject_unaligned=True)
        # Also unaligned board_reserved rejected in strict mode.
        self._assert_rejected_by_both(
            make_base_fdt_for_negative(),
            board_reserved=[[0x81600000, 0x81600800]],
            reject_unaligned=True,
        )

    def test_fd_map_dedup_splitboot_and_conflicts_parity(self) -> None:
        blob = make_synthetic_8g_fdt()
        _, layout, _ = DYN["extract_from_fdt"](blob, board_dts=None, board_reserved=SYN_BOARD_RESERVED)

        base_with_fd_reserved = [
            {"name": "FD_Reserved", "start": 0xA7000000, "end": 0xA7100000, "kind": "Fixed", "uncached": True},
            {"name": "Kernel", "start": 0xA8000000, "end": 0xC0000000, "kind": "SplitBoot", "uncached": False},
            {"name": "DXE_Heap", "start": 0xC0000000, "end": 0xD3A00000, "kind": "DXE_Heap", "uncached": False},
            {"name": "LowHold", "start": 0x81600000, "end": 0x82000000, "kind": "Fixed", "uncached": True},
        ]
        for label, regions, ramoops in (
            ("dedup_with_fd_reserved", base_with_fd_reserved, SYN_RAMOOPS),
            ("append_without_fd_reserved", base_with_fd_reserved[1:], SYN_RAMOOPS),
        ):
            with self.subTest(case=label):
                py_rows, py_elig = DYN["plan_fd_map"](layout, regions, ramoops)
                rc, c_out = self._run_c_fd_plan(
                    blob, regions, ramoops, board_reserved=SYN_BOARD_RESERVED
                )
                self.assertEqual(rc, 0, f"C rejected valid fd_plan: {c_out}")
                self.assertEqual(c_out["rows"], py_rows)
                self.assertEqual(c_out["outside_eligible"], py_elig)
                if label == "dedup_with_fd_reserved":
                    self.assertEqual([r for r in c_out["rows"] if r["name"] == "Ramoops"], [])
                else:
                    self.assertEqual(len([r for r in c_out["rows"] if r["name"] == "Ramoops"]), 1)
                # Fixed low-RAM overlap must be removed from outside_eligible.
                self.assertEqual(DYN["subtract"](c_out["outside_eligible"], [[0x81600000, 0x82000000]]), c_out["outside_eligible"])

        # SplitBoot partially overlapping outside splits into Held + Boot.
        _, l12, _ = DYN["extract_from_fdt"](
            make_synthetic_12g_fdt(), board_dts=None, board_reserved=SYN_BOARD_RESERVED
        )
        split_regions = [
            {"name": "FD_Reserved", "start": 0xA7000000, "end": 0xA7100000, "kind": "Fixed", "uncached": True},
            {"name": "BootWin", "start": 0xA7F00000, "end": 0xA8200000, "kind": "SplitBoot", "uncached": False},
            {"name": "DXE_Heap", "start": 0xC0000000, "end": 0xD3A00000, "kind": "DXE_Heap", "uncached": False},
        ]
        py_rows, py_elig = DYN["plan_fd_map"](l12, split_regions, SYN_RAMOOPS)
        rc, c_out = self._run_c_fd_plan(
            make_synthetic_12g_fdt(), split_regions, SYN_RAMOOPS, board_reserved=SYN_BOARD_RESERVED
        )
        self.assertEqual(rc, 0)
        self.assertEqual(c_out["rows"], py_rows)
        self.assertEqual(c_out["outside_eligible"], py_elig)

        # Conflict / fail-closed FD plan negative cases.
        fd_negatives = [
            (
                "cached_fd_reserved",
                [
                    {"name": "FD_Reserved", "start": 0xA7000000, "end": 0xA7100000, "kind": "Fixed", "uncached": False},
                    *base_with_fd_reserved[1:],
                ],
                SYN_RAMOOPS,
                None,
            ),
            (
                "partial_fd_reserved",
                [
                    {"name": "FD_Reserved", "start": 0xA7000000, "end": 0xA7080000, "kind": "Fixed", "uncached": True},
                    *base_with_fd_reserved[1:],
                ],
                SYN_RAMOOPS,
                None,
            ),
            (
                "usable_overlaps_ramoops",
                [
                    {"name": "Clash", "start": 0xA7000000, "end": 0xA7100000, "kind": "Usable", "uncached": False},
                    *base_with_fd_reserved[1:],
                ],
                SYN_RAMOOPS,
                None,
            ),
            (
                "missing_dxe_heap_overlap",
                base_with_fd_reserved[:2],
                SYN_RAMOOPS,
                None,
            ),
            (
                "max_rows_exceeded",
                base_with_fd_reserved,
                SYN_RAMOOPS,
                3,
            ),
            (
                "overlapping_ddr_base_rows",
                [
                    *base_with_fd_reserved,
                    {"name": "DupFixed", "start": 0xA7080000, "end": 0xA7200000, "kind": "Fixed", "uncached": True},
                ],
                SYN_RAMOOPS,
                None,
            ),
        ]
        for label, regions, ramoops, max_rows in fd_negatives:
            with self.subTest(case=label):
                kwargs = {"max_rows": max_rows} if max_rows is not None else {}
                with self.assertRaises(MemoryLayoutError):
                    DYN["plan_fd_map"](layout, regions, ramoops, **kwargs)
                rc, c_out = self._run_c_fd_plan(
                    blob, regions, ramoops, board_reserved=SYN_BOARD_RESERVED, max_rows=max_rows
                )
                self.assertEqual(rc, 1, f"C unexpectedly accepted {label}: {c_out}")
                self.assertFalse(c_out["ok"])

    def test_boundaries_version_adjacent_banks_and_depth(self) -> None:
        # FDT v16 accepted.
        v16 = build_fdt_raw(
            (
                "",
                [("#address-cells", u32(2)), ("#size-cells", u32(2))],
                [
                    ("ddr-regions", [("region0", reg_pairs((0x880000000, 0x100000000)))], []),
                    ("memory", [("device_type", b"memory\0"), ("reg", reg_pairs((0x880000000, 0x100000000)))], []),
                    ("reserved-memory", [("#address-cells", u32(2)), ("#size-cells", u32(2))], []),
                ],
            ),
            version=16,
            last_comp_version=16,
        )
        self._assert_parse_parity(v16)

        # Adjacent banks merged during HLOS containment check.
        adj = make_base_fdt_for_negative(
            ddr_props=[
                ("region0", reg_pairs((0x880000000, 0x80000000))),
                ("region1", reg_pairs((0x900000000, 0x80000000))),
            ],
            mem_nodes=[
                ("memory", [("device_type", b"memory\0"), ("reg", reg_pairs((0x880000000, 0x100000000)))], [])
            ],
        )
        self._assert_parse_parity(adj)

        # Duplicate region0 property in /ddr-regions obeys overwrite semantics.
        dup_ddr = make_base_fdt_for_negative(
            ddr_props=[
                ("region0", reg_pairs((0x880000000, 0x40000000))),
                ("region0", reg_pairs((0x880000000, 0x80000000))),
            ],
            mem_nodes=[
                ("memory", [("device_type", b"memory\0"), ("reg", reg_pairs((0x880000000, 0x80000000)))], [])
            ],
        )
        self._assert_parse_parity(dup_ddr)

        # Deep ignored subtree: 20 levels valid; 253 nested under root (= total depth 255) valid; 254 (= 256) rejected.
        deep20 = ("leaf", [("p", u32(1))], [])
        for i in range(20):
            deep20 = (f"lvl-{i}", [("n", u32(i))], [deep20])
        self._assert_parse_parity(make_base_fdt_for_negative(extra_children=[deep20]))

        # Exact capacity boundaries: 16 banks, 128 outside runs, 64 main runs all accepted.
        banks16 = [(f"region{i}", reg_pairs((0x880000000 + i * 0x10000000, 0x10000000))) for i in range(16)]
        self._assert_parse_parity(
            make_base_fdt_for_negative(
                ddr_props=banks16,
                mem_nodes=[
                    ("memory", [("device_type", b"memory\0"), ("reg", reg_pairs((0x880000000, 0x10000000)))], [])
                ],
            )
        )
        low128 = [(0x80000000 + i * 0x2000, 0x1000) for i in range(128)]
        self._assert_parse_parity(
            make_base_fdt_for_negative(
                mem_nodes=[
                    ("memory", [("device_type", b"memory\0"), ("reg", reg_pairs(*low128, (0x880000000, 0x100000000)))], [])
                ]
            )
        )
        high64 = [(0x880000000 + i * 0x200000, 0x100000) for i in range(64)]
        self._assert_parse_parity(
            make_base_fdt_for_negative(
                mem_nodes=[
                    ("memory", [("device_type", b"memory\0"), ("reg", reg_pairs((0x80000000, 0x80000000), *high64))], [])
                ]
            )
        )

        # Raw free interval straddling 4 GiB that shrinks to empty is accepted.
        tiny_straddle = make_base_fdt_for_negative(
            ddr_props=[
                ("region0", reg_pairs((0x80000000, 0x80000000))),
                ("region1", reg_pairs((0x100000000, 0x100000000))),
            ],
            mem_nodes=[
                (
                    "memory",
                    [
                        ("device_type", b"memory\0"),
                        ("reg", reg_pairs((0xFFFFF800, 0x1000), (0x100200000, 0x10000000))),
                    ],
                    [],
                )
            ],
        )
        self._assert_parse_parity(tiny_straddle)

        # Max walk depth boundary: 255 nested under root (depth 256 total) accepted; 256 nested rejected.
        for extra_levels, should_pass in ((255, True), (256, False)):
            node_hdr = bytearray()
            for _ in range(extra_levels):
                node_hdr.extend(struct.pack(">I", 1) + b"a\0\0\0")
            for _ in range(extra_levels):
                node_hdr.extend(struct.pack(">I", 2))
            deep_struct = (
                struct.pack(">I", 1)
                + b"\0\0\0\0"
                + struct.pack(">III", 3, 4, 0)
                + u32(2)
                + struct.pack(">III", 3, 4, 15)
                + u32(2)
                + struct.pack(">I", 1)
                + b"ddr-regions\0"
                + struct.pack(">III", 3, 16, 27)
                + reg_pairs((0x880000000, 0x10000000))
                + struct.pack(">I", 2)
                + struct.pack(">I", 1)
                + b"memory\0\0"
                + struct.pack(">III", 3, 7, 35)
                + b"memory\0\0"
                + struct.pack(">III", 3, 16, 47)
                + reg_pairs((0x880000000, 0x10000000))
                + struct.pack(">I", 2)
                + struct.pack(">I", 1)
                + b"reserved-memory\0"
                + struct.pack(">III", 3, 4, 0)
                + u32(2)
                + struct.pack(">III", 3, 4, 15)
                + u32(2)
                + struct.pack(">I", 2)
                + bytes(node_hdr)
                + struct.pack(">I", 2)
                + struct.pack(">I", 9)
            )
            strings = b"#address-cells\0#size-cells\0region0\0device_type\0reg\0"
            # Verify offsets match string positions above.
            assert strings[0:15] == b"#address-cells\0"
            assert strings[15:27] == b"#size-cells\0"
            assert strings[27:35] == b"region0\0"
            assert strings[35:47] == b"device_type\0"
            assert strings[47:51] == b"reg\0"
            deep_blob = build_fdt_raw(
                ("", [], []),
                struct_bytes_override=deep_struct,
                strings_bytes_override=strings,
            )
            if should_pass:
                self._assert_parse_parity(deep_blob)
            else:
                self._assert_rejected_by_both(deep_blob)

    def test_negative_and_adversarial_cases_cross_checked(self) -> None:
        cases: dict[str, bytes] = {
            "bad_magic": build_fdt(("", [], []), magic=0xDEADBEEF),
            "truncated_header": b"\xd0\x0d\xfe\xed" + b"\x00" * 16,
            "missing_end_token": build_fdt(
                ("", [("#address-cells", u32(2)), ("#size-cells", u32(2))], []),
                include_end_token=False,
            ),
            "unterminated_rsvmap": build_fdt(
                ("", [("#address-cells", u32(2)), ("#size-cells", u32(2))], []),
                mem_reserves=((0x81000000, 0x1000),),
                terminate_rsvmap=False,
            ),
            "missing_ddr_regions": make_base_fdt_for_negative(include_ddr=False),
            "empty_ddr_regions": make_base_fdt_for_negative(ddr_props=[]),
            "zero_only_ddr_bank": make_base_fdt_for_negative(ddr_props=[("region0", reg_pairs((0, 0)))]),
            "short_ddr_prop": make_base_fdt_for_negative(ddr_props=[("region0", b"\x00" * 8)]),
            "missing_reserved_memory": make_base_fdt_for_negative(include_resv=False),
            "missing_memory_node": make_base_fdt_for_negative(mem_nodes=[]),
            "zero_only_memory_node": make_base_fdt_for_negative(
                mem_nodes=[("memory", [("device_type", b"memory\0"), ("reg", reg_pairs((0, 0)))], [])]
            ),
            "enabled_memory_missing_reg": make_base_fdt_for_negative(
                mem_nodes=[("memory", [("device_type", b"memory\0")], [])]
            ),
            "empty_status_memory": make_base_fdt_for_negative(
                mem_nodes=[
                    ("memory", [("device_type", b"memory\0"), ("status", b"\0"), ("reg", reg_pairs((0x880000000, 0x10000000)))], [])
                ]
            ),
            "wrong_root_addr_cells": make_base_fdt_for_negative(root_cells=(1, 2)),
            "wrong_resv_size_cells": make_base_fdt_for_negative(resv_cells=(2, 1)),
            "overlapping_banks": make_base_fdt_for_negative(
                ddr_props=[
                    ("region0", reg_pairs((0x80000000, 0x90000000))),
                    ("region1", reg_pairs((0x100000000, 0x100000000))),
                ]
            ),
            "hlos_outside_banks": make_base_fdt_for_negative(
                ddr_props=[("region0", reg_pairs((0x80000000, 0x80000000)))],
                mem_nodes=[("memory", [("device_type", b"memory\0"), ("reg", reg_pairs((0x880000000, 0x100000000)))], [])],
            ),
            "misaligned_memory_reg": make_base_fdt_for_negative(
                mem_nodes=[("memory", [("device_type", b"memory\0"), ("reg", b"\x00" * 12)], [])]
            ),
            "misaligned_resv_reg": make_base_fdt_for_negative(
                resv_children=[("badreg@900000000", [("reg", b"\x00" * 12)], [])]
            ),
            "u64_overflow_bank": make_base_fdt_for_negative(
                ddr_props=[("region0", reg_pairs((0xFFFFFFFFFFFFF000, 0x2000)))]
            ),
            "u64_overflow_memreserve": make_base_fdt_for_negative(
                mem_reserves=((0xFFFFFFFFFFFFF000, 0x1000),)
            ),
            "u64_overflow_resv_round": make_base_fdt_for_negative(
                resv_children=[("top@fffffffffffff000", [("reg", reg_pairs((0xFFFFFFFFFFFFF000, 0xFFF)))], [])]
            ),
            "straddles_4gib": make_base_fdt_for_negative(
                ddr_props=[("region0", reg_pairs((0x80000000, 0x180000000)))],
                mem_nodes=[("memory", [("device_type", b"memory\0"), ("reg", reg_pairs((0x80000000, 0x180000000)))], [])],
            ),
            "no_high_ddr": make_base_fdt_for_negative(
                ddr_props=[("region0", reg_pairs((0x80000000, 0x80000000)))],
                mem_nodes=[("memory", [("device_type", b"memory\0"), ("reg", reg_pairs((0x80000000, 0x80000000)))], [])],
            ),
            "unaligned_main_base": make_base_fdt_for_negative(
                ddr_props=[
                    ("region0", reg_pairs((0x80000000, 0x80000000))),
                    ("region1", reg_pairs((0x880001000, 0x100000000))),
                ],
                mem_nodes=[
                    (
                        "memory",
                        [
                            ("device_type", b"memory\0"),
                            ("reg", reg_pairs((0x80000000, 0x80000000), (0x880001000, 0x100000000))),
                        ],
                        [],
                    )
                ],
            ),
            "too_many_banks": make_base_fdt_for_negative(
                ddr_props=[(f"region{i}", reg_pairs((0x880000000 + i * 0x10000000, 0x10000000))) for i in range(17)],
                mem_nodes=[
                    ("memory", [("device_type", b"memory\0"), ("reg", reg_pairs((0x880000000, 0x10000000)))], [])
                ],
            ),
            "too_many_outside_runs": make_base_fdt_for_negative(
                mem_nodes=[
                    (
                        "memory",
                        [
                            ("device_type", b"memory\0"),
                            (
                                "reg",
                                reg_pairs(
                                    *[(0x80000000 + i * 0x2000, 0x1000) for i in range(129)],
                                    (0x880000000, 0x100000000),
                                ),
                            ),
                        ],
                        [],
                    )
                ]
            ),
            "too_many_main_runs": make_base_fdt_for_negative(
                mem_nodes=[
                    (
                        "memory",
                        [
                            ("device_type", b"memory\0"),
                            (
                                "reg",
                                reg_pairs(
                                    (0x80000000, 0x80000000),
                                    *[(0x880000000 + i * 0x200000, 0x100000) for i in range(65)],
                                ),
                            ),
                        ],
                        [],
                    )
                ]
            ),
            "zero_len_memreserve_nonzero_base": make_base_fdt_for_negative(mem_reserves=((0x81000000, 0),)),
            "bad_version_v15": build_fdt(("", [("#address-cells", u32(2)), ("#size-cells", u32(2))], []), version=15),
            "bad_last_comp_v18": build_fdt(
                ("", [("#address-cells", u32(2)), ("#size-cells", u32(2))], []), last_comp_version=18
            ),
            "non_empty_root_name": build_fdt(("root", [("#address-cells", u32(2)), ("#size-cells", u32(2))], [])),
            "unbalanced_end_node": build_fdt_raw(
                ("", [], []),
                struct_bytes_override=struct.pack(">II", 2, 9),
                strings_bytes_override=b"",
            ),
            "unclosed_node_at_end": build_fdt_raw(
                ("", [], []),
                struct_bytes_override=struct.pack(">I", 1) + b"\0\0\0\0" + struct.pack(">I", 9),
                strings_bytes_override=b"",
            ),
            "unknown_token": build_fdt_raw(
                ("", [], []),
                struct_bytes_override=struct.pack(">I", 0xCAFEBABE),
                strings_bytes_override=b"",
            ),
            "non_ascii_string": build_fdt_raw(
                ("", [], []),
                struct_bytes_override=struct.pack(">I", 1) + b"\0\0\0\0" + struct.pack(">III", 3, 0, 0) + struct.pack(">II", 2, 9),
                strings_bytes_override=b"\xff\0",
            ),
            "prop_nameoff_oob": build_fdt_raw(
                ("", [], []),
                struct_bytes_override=struct.pack(">I", 1) + b"\0\0\0\0" + struct.pack(">III", 3, 0, 8) + struct.pack(">II", 2, 9),
                strings_bytes_override=b"a\0",
            ),
            "prop_val_oob": build_fdt_raw(
                ("", [], []),
                struct_bytes_override=struct.pack(">I", 1) + b"\0\0\0\0" + struct.pack(">III", 3, 64, 0) + struct.pack(">II", 2, 9),
                strings_bytes_override=b"a\0",
            ),
            "misaligned_rsvmap_off": build_fdt_raw(
                ("", [("#address-cells", u32(2)), ("#size-cells", u32(2))], []),
                off_rsv_align_pad=4,
            ),
        }

        good = bytearray(make_synthetic_8g_fdt())
        struct.pack_into(">I", good, 8, struct.unpack_from(">I", good, 8)[0] + 1)
        cases["misaligned_struct_off"] = bytes(good)

        huge = bytearray(make_synthetic_8g_fdt())
        struct.pack_into(">I", huge, 4, DYN["MAX_FDT_SIZE"] + 4)
        cases["oversized_fdt"] = bytes(huge)

        trunc_total = bytearray(make_synthetic_8g_fdt())
        struct.pack_into(">I", trunc_total, 4, len(trunc_total) + 4)
        cases["totalsize_exceeds_buf"] = bytes(trunc_total)

        for name, blob in cases.items():
            with self.subTest(case=name):
                self._assert_rejected_by_both(blob)

        # Board-fixed reservation leaked case (if a synthetic caller passes an unaligned edge
        # or if FDT is valid — note physical_layout subtracts board_reserved so leak is impossible
        # in normal parse; check malformed board_reserved start >= end rejected by both).
        with self.assertRaises(MemoryLayoutError):
            DYN["extract_from_fdt"](
                make_base_fdt_for_negative(), board_dts=None, board_reserved=[[0x900000000, 0x900000000]]
            )
        rc, c_bad_rsv = self._run_c_parse(
            make_base_fdt_for_negative(), board_reserved=[[0x900000000, 0x900000000]]
        )
        self.assertEqual(rc, 1)
        self.assertFalse(c_bad_rsv["ok"])

        # Exact 16 MiB totalsize FDT accepted (with zero-padded tail).
        base_ok = make_synthetic_8g_fdt()
        padded_16m = base_ok + bytes(DYN["MAX_FDT_SIZE"] - len(base_ok))
        padded_16m = bytearray(padded_16m)
        struct.pack_into(">I", padded_16m, 4, DYN["MAX_FDT_SIZE"])
        self._assert_parse_parity(bytes(padded_16m), board_reserved=SYN_BOARD_RESERVED)


if __name__ == "__main__":
    unittest.main()
