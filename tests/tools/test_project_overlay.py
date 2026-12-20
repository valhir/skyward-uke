#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Synthetic offline unit tests for tools/project_overlay.py."""
from __future__ import annotations

import hashlib
import io
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tarfile
import tempfile
import unittest
import uuid

REPO_ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO_ROOT / "tools"))
sys.path.insert(0, str(REPO_ROOT / "image"))

import project_overlay as overlay  # noqa: E402
import trust_gate  # noqa: E402

PAGE_SHIFT = {4096: 12, 16384: 14}
HASH_SIZES = {1: ("sha1", 20), 2: ("sha256", 32), 3: ("sha256", 20), 4: ("sha384", 48)}


def make_code_directory(
    payload: bytes,
    *,
    ident: str = "org.example.synthetic",
    pagesize: int = 4096,
    hash_type: int = 2,
    flags: int = overlay.CS_ADHOC,
    version: int = 0x20400,
    n_special: int = 0,
    override_n_code: int | None = None,
    override_page_shift: int | None = None,
    override_code_limit: int | None = None,
    override_hash_size: int | None = None,
) -> bytes:
    """Build a synthetic CS_CodeDirectory blob for testing."""
    algo, std_hash_size = HASH_SIZES[hash_type]
    hash_size = std_hash_size if override_hash_size is None else override_hash_size
    page_shift = PAGE_SHIFT[pagesize] if override_page_shift is None else override_page_shift
    code_limit = len(payload) if override_code_limit is None else override_code_limit
    ident_bytes = ident.encode("utf-8") + b"\x00"
    ident_off = 44
    special_bytes = b"\x00" * (n_special * std_hash_size)
    hash_off = ident_off + len(ident_bytes) + len(special_bytes)

    page_hashes = []
    for off in range(0, len(payload), pagesize):
        chunk = payload[off : off + pagesize]
        page_hashes.append(hashlib.new(algo, chunk).digest()[:std_hash_size])
    n_code = len(page_hashes) if override_n_code is None else override_n_code
    body = ident_bytes + special_bytes + b"".join(page_hashes)
    total_len = 44 + len(body)
    header = struct.pack(
        ">9I4BI",
        overlay.CSMAGIC_CODEDIRECTORY,
        total_len,
        version,
        flags,
        hash_off,
        ident_off,
        n_special,
        n_code,
        code_limit,
        hash_size,
        hash_type,
        0,  # platform
        page_shift,
        0,  # spare2
    )
    return header + body


def make_superblob(blobs: list[tuple[int, bytes]], *, magic: int = overlay.CSMAGIC_EMBEDDED_SIGNATURE) -> bytes:
    """Wrap blobs in a big-endian CS_SuperBlob."""
    header_len = 12 + 8 * len(blobs)
    cursor = header_len
    index = []
    chunks = []
    for slot_type, blob in blobs:
        index.append(struct.pack(">2I", slot_type, cursor))
        chunks.append(blob)
        cursor += len(blob)
    return struct.pack(">3I", magic, cursor, len(blobs)) + b"".join(index) + b"".join(chunks)


def make_thin_macho64(
    *,
    cpu: int = overlay.CPU_TYPE_ARM64,
    subtype: int = 0x80000002,
    filetype: int = 8,  # MH_BUNDLE
    signed: bool = True,
    pagesize: int = 4096,
    hash_type: int = 2,
    body_bytes: bytes = b"\x00" * 64,
    ident: str = "org.example.synthetic",
    cd_kwargs: dict | None = None,
    superblob_override: bytes | None = None,
) -> bytes:
    """Build a synthetic 64-bit little-endian Mach-O with optional LC_CODE_SIGNATURE."""
    ncmds = 1 if (signed or superblob_override is not None) else 0
    sizeofcmds = 16 if ncmds else 0
    header = struct.pack("<8I", overlay.MH_MAGIC_64, cpu, subtype, filetype, ncmds, sizeofcmds, 0, 0)
    if not ncmds:
        return header + body_bytes

    payload = header + struct.pack("<4I", overlay.LC_CODE_SIGNATURE, 16, 0, 0) + body_bytes
    sig_off = len(payload)
    # Rebuild header + load command with final sig_off and sig_size.
    if superblob_override is not None:
        sb = superblob_override
    else:
        placeholder_payload = header + struct.pack("<4I", overlay.LC_CODE_SIGNATURE, 16, sig_off, 0) + body_bytes
        cd_kw = dict(cd_kwargs or {})
        cd = make_code_directory(placeholder_payload, ident=ident, pagesize=pagesize, hash_type=hash_type, **cd_kw)
        sb = make_superblob([(0, cd)])
    # CodeDirectory hashes bytes up to sig_off; if sig_size sits inside the command, re-sign with exact sig_size.
    if superblob_override is None:
        final_prefix = header + struct.pack("<4I", overlay.LC_CODE_SIGNATURE, 16, sig_off, len(sb)) + body_bytes
        cd_kw = dict(cd_kwargs or {})
        cd = make_code_directory(final_prefix, ident=ident, pagesize=pagesize, hash_type=hash_type, **cd_kw)
        sb = make_superblob([(0, cd)])
    else:
        final_prefix = header + struct.pack("<4I", overlay.LC_CODE_SIGNATURE, 16, sig_off, len(sb)) + body_bytes
    return final_prefix + sb


def make_fat_macho(slices: list[tuple[int, int, bytes]], *, magic: int = overlay.FAT_MAGIC) -> bytes:
    """Wrap thin Mach-O slices in a 32-bit big-endian fat header."""
    offset = 8 + 20 * len(slices)
    arches = []
    blobs = []
    for cpu, subtype, data in slices:
        # Align each slice to 8 bytes for neatness.
        pad = (-offset) % 8
        if pad:
            blobs.append(b"\x00" * pad)
            offset += pad
        arches.append(struct.pack(">5I", cpu, subtype, offset, len(data), 3))
        blobs.append(data)
        offset += len(data)
    return struct.pack(">2I", magic, len(slices)) + b"".join(arches) + b"".join(blobs)


def make_v2_trustcache(entries: list[tuple[str, int]], *, ns: str = "synthetic-base:") -> bytes:
    """Build a single-module v2 trustcache binary matching image/trust_gate.py."""
    ordered = sorted(set(entries))
    raw = b"".join(bytes.fromhex(h) + bytes([t, 0, 0, 0]) for h, t in ordered)
    ident = uuid.uuid5(uuid.NAMESPACE_URL, ns + hashlib.sha256(raw).hexdigest())
    mod = struct.pack("<I16sI", 2, ident.bytes, len(ordered)) + raw
    return struct.pack("<2I", 1, 8) + mod


def write_synthetic_bundle(
    root: Path,
    *,
    pagesize: int = 4096,
    include_marker: bool = True,
    marker_as_symlink: bool = False,
    binary_bytes: bytes | None = None,
    extra_entries: list[dict] | None = None,
    mounts: list[str] | None = None,
    required_markers: list[str] | None = None,
    extra_path: str | None = None,
) -> dict:
    """Populate a temporary directory with a synthetic NativeAdrenoMetalV2 overlay."""
    bin_dir = root / "bin"
    bin_dir.mkdir(parents=True, exist_ok=True)
    if binary_bytes is None:
        binary_bytes = make_thin_macho64(pagesize=pagesize, body_bytes=b"NM2SYNTH" + b"\x11" * 128)
    bin_path = bin_dir / "NativeAdrenoMetalV2"
    bin_path.write_bytes(binary_bytes)
    os.chmod(bin_path, 0o755)

    plist_path = bin_dir / "Info.plist"
    plist_path.write_bytes(b"<plist></plist>\n")
    os.chmod(plist_path, 0o644)

    marker_path = bin_dir / "NativeAdrenoMetalV2.publish"
    marker_path.write_bytes(b"")
    os.chmod(marker_path, 0o644)

    entries = [
        {
            "path": extra_path
            or "Library/GPUBundles/NativeAdrenoMetalV2.bundle/Contents/MacOS/NativeAdrenoMetalV2",
            "source": "bin/NativeAdrenoMetalV2",
            "mode": "0755",
        },
        {
            "path": "Library/GPUBundles/NativeAdrenoMetalV2.bundle/Contents/Info.plist",
            "source": "bin/Info.plist",
            "mode": "0644",
        },
    ]
    if include_marker:
        if marker_as_symlink:
            entries.append(
                {
                    "path": "Library/GPUBundles/NativeAdrenoMetalV2.publish",
                    "symlink": "NativeAdrenoMetalV2.bundle",
                    "mode": "0755",
                }
            )
        else:
            entries.append(
                {
                    "path": "Library/GPUBundles/NativeAdrenoMetalV2.publish",
                    "source": "bin/NativeAdrenoMetalV2.publish",
                    "mode": "0644",
                }
            )
    if extra_entries:
        entries.extend(extra_entries)

    return {
        "schema_version": 1,
        "build_id": "synthetic-test-01",
        "pagesize": pagesize,
        "mounts": ["Library/GPUBundles"] if mounts is None else mounts,
        "required_markers": (
            ["Library/GPUBundles/NativeAdrenoMetalV2.publish"]
            if required_markers is None
            else required_markers
        ),
        "entries": entries,
    }


class ProjectOverlayTests(unittest.TestCase):
    def test_valid_thin_and_fat_macho_covered_passes_build_and_verify(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            thin = make_thin_macho64(pagesize=4096, body_bytes=b"THIN" + b"\xaa" * 200, ident="org.example.thin")
            arm64 = make_thin_macho64(
                cpu=overlay.CPU_TYPE_ARM64,
                pagesize=4096,
                hash_type=4,  # SHA-384 preferred by XNU
                body_bytes=b"ARM64" + b"\xbb" * 100,
                ident="org.example.fat",
            )
            x86_unsigned = make_thin_macho64(
                cpu=overlay.CPU_TYPE_X86_64,
                subtype=3,
                signed=False,
                body_bytes=b"X86" + b"\xcc" * 40,
            )
            fat = make_fat_macho([(overlay.CPU_TYPE_X86_64, 3, x86_unsigned), (overlay.CPU_TYPE_ARM64, 0x80000002, arm64)])
            fat_path = root / "bin/helper-fat"
            fat_path.parent.mkdir(parents=True, exist_ok=True)
            fat_path.write_bytes(fat)

            shader = make_thin_macho64(
                cpu=overlay.CPU_TYPE_APPLE_GPU,
                subtype=0,
                filetype=overlay.MH_GPU_EXECUTE,
                signed=False,
                body_bytes=b"GPU" * 20,
            )
            shader_path = root / "bin/shader.air"
            shader_path.write_bytes(shader)

            # Long nested path (>100 chars) exercises USTAR prefix splitting deterministically.
            long_rel = (
                "Library/GPUBundles/NativeAdrenoMetalV2.bundle/Contents/Resources/"
                "synthetic-nested-directory-for-ustar-prefix-test/data.txt"
            )
            (root / "bin/data.txt").write_bytes(b"hello overlay\n")

            manifest = write_synthetic_bundle(
                root,
                pagesize=4096,
                binary_bytes=thin,
                extra_entries=[
                    {"path": "Library/GPUBundles/bin/helper-fat", "source": "bin/helper-fat", "mode": "0755"},
                    {"path": "Library/GPUBundles/bin/shader.air", "source": "bin/shader.air", "mode": "0644"},
                    {"path": "Library/GPUBundles/current", "symlink": "NativeAdrenoMetalV2.bundle", "mode": "0755"},
                    {"path": long_rel, "source": "bin/data.txt", "mode": "0644"},
                ],
            )
            base_tc = make_v2_trustcache([("11" * 20, 2)])
            result = overlay.build_overlay(manifest, base_dir=root, pagesize=4096, base_trustcache_blob=base_tc)

            # Generated v2 trustcache must parse identically under image/trust_gate.py.
            tc_hashes = trust_gate.trusted(result.trustcache_bytes)
            self.assertIn(("11" * 20, 2), tc_hashes)
            excluded = [s for s in result.slices if s.excluded_reason is not None]
            self.assertEqual(len(excluded), 2)
            for s in result.slices:
                if s.excluded_reason is None:
                    self.assertIn((s.cdhash, s.hash_type), tc_hashes)

            archive_path = root / "out/project.tar"
            manifest_path = root / "out/overlay-manifest.json"
            tc_path = root / "out/project.trustcache"
            archive_path.parent.mkdir()
            archive_path.write_bytes(result.archive_bytes)
            manifest_path.write_bytes(result.manifest_bytes)
            tc_path.write_bytes(result.trustcache_bytes)

            report = overlay.verify_overlay_archive(
                archive_path, manifest_path, trustcache_path=tc_path, pagesize=4096
            )
            self.assertEqual(report["status"], "PASS")
            self.assertEqual(report["macho_slices"], 4)
            self.assertEqual(report["pagesize"], 4096)

    def test_missing_macho_in_trustcache_rejected_on_build_and_verify(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            manifest = write_synthetic_bundle(root, pagesize=4096)
            stale_tc = make_v2_trustcache([("aa" * 20, 2)])

            with self.assertRaisesRegex(overlay.OverlayError, "missing from trustcache"):
                overlay.build_overlay(manifest, base_dir=root, pagesize=4096, trustcache_blob=stale_tc)

            # Build validly, then verify with a trustcache missing the slice.
            built = overlay.build_overlay(manifest, base_dir=root, pagesize=4096)
            archive_path = root / "project.tar"
            manifest_path = root / "manifest.json"
            bad_tc_path = root / "bad.trustcache"
            archive_path.write_bytes(built.archive_bytes)
            manifest_path.write_bytes(built.manifest_bytes)
            bad_tc_path.write_bytes(stale_tc)
            with self.assertRaisesRegex(overlay.OverlayError, "trustcache_sha256 mismatch"):
                overlay.verify_overlay_archive(archive_path, manifest_path, trustcache_path=bad_tc_path)

            # Even if manifest trustcache_sha256 is re-signed to point at stale_tc, coverage gate rejects.
            tampered = dict(built.manifest)
            tampered["trustcache_sha256"] = hashlib.sha256(stale_tc).hexdigest()
            body = {k: v for k, v in tampered.items() if k != "manifest_sha256"}
            tampered["manifest_sha256"] = hashlib.sha256(overlay._canonical_json(body)).hexdigest()
            manifest_path.write_bytes(overlay._canonical_json(tampered))
            with self.assertRaisesRegex(overlay.OverlayError, "missing from trustcache"):
                overlay.verify_overlay_archive(archive_path, manifest_path, trustcache_path=bad_tc_path)

    def test_missing_publish_marker_and_symlink_marker_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            missing_manifest = write_synthetic_bundle(root, include_marker=False)
            with self.assertRaisesRegex(overlay.OverlayError, "missing required marker"):
                overlay.build_overlay(missing_manifest, base_dir=root, pagesize=4096)

            symlink_manifest = write_synthetic_bundle(root, include_marker=True, marker_as_symlink=True)
            with self.assertRaisesRegex(overlay.OverlayError, "missing required marker regular file"):
                overlay.build_overlay(symlink_manifest, base_dir=root, pagesize=4096)

    def test_pagesize_mismatch_and_invalid_pagesize_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            bin_4k = make_thin_macho64(pagesize=4096, body_bytes=b"P4K" * 30)
            manifest_16k = write_synthetic_bundle(root, pagesize=16384, binary_bytes=bin_4k)
            with self.assertRaisesRegex(overlay.OverlayError, "page size mismatch"):
                overlay.build_overlay(manifest_16k, base_dir=root, pagesize=16384)

            bin_16k = make_thin_macho64(pagesize=16384, body_bytes=b"P16K" * 30)
            manifest_4k = write_synthetic_bundle(root, pagesize=4096, binary_bytes=bin_16k)
            with self.assertRaisesRegex(overlay.OverlayError, "page size mismatch"):
                overlay.build_overlay(manifest_4k, base_dir=root, pagesize=4096)

            # Matching 16 KiB signing passes cleanly.
            manifest_16k_ok = write_synthetic_bundle(root, pagesize=16384, binary_bytes=bin_16k)
            ok = overlay.build_overlay(manifest_16k_ok, base_dir=root, pagesize=16384)
            self.assertEqual(ok.manifest["pagesize"], 16384)
            self.assertEqual(ok.manifest["page_shift"], 14)

            # CLI vs manifest pagesize disagreement fails closed.
            with self.assertRaisesRegex(overlay.OverlayError, "pagesize mismatch"):
                overlay.build_overlay(manifest_16k_ok, base_dir=root, pagesize=4096)

            # Invalid page size rejected.
            with self.assertRaisesRegex(overlay.OverlayError, "unsupported pagesize"):
                overlay.validate_pagesize(8192)

    def test_path_traversal_and_invalid_paths_rejected(self):
        bad_paths = (
            "../evil",
            "Library/../GPUBundles/x",
            "Library/GPUBundles/../../etc/passwd",
            "/Library/GPUBundles/x",
            "Library/GPUBundles/",
            "Library//GPUBundles/x",
            "Library/./GPUBundles/x",
            "Library\\GPUBundles\\x",
            "Library/GPUBundles/x\n",
        )
        for bad in bad_paths:
            with self.subTest(bad=bad):
                with self.assertRaises(overlay.OverlayError):
                    overlay.normalize_rel_path(bad)

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            manifest = write_synthetic_bundle(root, mounts=["Library/GPUBundles", "Library/../opt/muyu"])
            with self.assertRaises(overlay.OverlayError):
                overlay.build_overlay(manifest, base_dir=root, pagesize=4096)

            manifest_sym = write_synthetic_bundle(
                root,
                extra_entries=[
                    {"path": "Library/GPUBundles/escape", "symlink": "../../../etc/passwd", "mode": "0755"}
                ],
            )
            with self.assertRaisesRegex(overlay.OverlayError, "escapes volume root"):
                overlay.build_overlay(manifest_sym, base_dir=root, pagesize=4096)

    def test_duplicate_targets_and_prefix_collision_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            manifest_dup = write_synthetic_bundle(
                root,
                extra_entries=[
                    {
                        "path": "Library/GPUBundles/NativeAdrenoMetalV2.publish",
                        "source": "bin/NativeAdrenoMetalV2.publish",
                        "mode": "0644",
                    }
                ],
            )
            with self.assertRaisesRegex(overlay.OverlayError, "duplicate overlay target"):
                overlay.build_overlay(manifest_dup, base_dir=root, pagesize=4096)

            manifest_col = write_synthetic_bundle(
                root,
                extra_entries=[
                    {
                        "path": "Library/GPUBundles/NativeAdrenoMetalV2.bundle",
                        "source": "bin/Info.plist",
                        "mode": "0644",
                    }
                ],
            )
            with self.assertRaisesRegex(overlay.OverlayError, "collides with directory prefix"):
                overlay.build_overlay(manifest_col, base_dir=root, pagesize=4096)

    def test_shared_dir_nested_mount_and_outside_mount_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            m_shared = write_synthetic_bundle(root, mounts=["Library/GPUBundles", "usr/local/bin"])
            with self.assertRaisesRegex(overlay.OverlayError, "shared directory"):
                overlay.build_overlay(m_shared, base_dir=root, pagesize=4096)

            m_nested = write_synthetic_bundle(
                root, mounts=["Library/GPUBundles", "Library/GPUBundles/NativeAdrenoMetalV2.bundle"]
            )
            with self.assertRaisesRegex(overlay.OverlayError, "contains another"):
                overlay.build_overlay(m_nested, base_dir=root, pagesize=4096)

            m_outside = write_synthetic_bundle(
                root,
                extra_entries=[{"path": "opt/muyu/tool", "source": "bin/Info.plist", "mode": "0755"}],
            )
            with self.assertRaisesRegex(overlay.OverlayError, "outside declared project mounts"):
                overlay.build_overlay(m_outside, base_dir=root, pagesize=4096)

    def test_unsigned_and_malformed_macho_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            unsigned = make_thin_macho64(signed=False, body_bytes=b"UNSIGNED" * 8)
            manifest = write_synthetic_bundle(root, binary_bytes=unsigned)
            with self.assertRaisesRegex(overlay.OverlayError, "unsigned signable Mach-O"):
                overlay.build_overlay(manifest, base_dir=root, pagesize=4096)

            bad_sb = make_thin_macho64(superblob_override=b"\xde\xad\xbe\xef" + b"\x00" * 32)
            with self.assertRaisesRegex(overlay.OverlayError, "SuperBlob magic"):
                overlay.parse_macho_bytes(bad_sb, path="x", expected_pagesize=4096)

            bad_slots_oob = make_thin_macho64(cd_kwargs={"override_n_code": 9})
            with self.assertRaisesRegex(overlay.OverlayError, "hash slots out of bounds"):
                overlay.parse_macho_bytes(bad_slots_oob, path="x", expected_pagesize=4096)

            bad_slots_mismatch = make_thin_macho64(cd_kwargs={"override_n_code": 0})
            with self.assertRaisesRegex(overlay.OverlayError, "nCodeSlots"):
                overlay.parse_macho_bytes(bad_slots_mismatch, path="x", expected_pagesize=4096)

            bad_hash_sz = make_thin_macho64(cd_kwargs={"override_hash_size": 16})
            with self.assertRaisesRegex(overlay.OverlayError, "hashSize"):
                overlay.parse_macho_bytes(bad_hash_sz, path="x", expected_pagesize=4096)

            bad_limit = make_thin_macho64(cd_kwargs={"override_code_limit": 999999})
            with self.assertRaisesRegex(overlay.OverlayError, "codeLimit"):
                overlay.parse_macho_bytes(bad_limit, path="x", expected_pagesize=4096)

            bad_fat = struct.pack(">2I5I", overlay.FAT_MAGIC, 1, overlay.CPU_TYPE_ARM64, 0, 28, 99999, 0)
            with self.assertRaisesRegex(overlay.OverlayError, "out of bounds"):
                overlay.parse_macho_bytes(bad_fat, path="fat", expected_pagesize=4096)

    def test_deterministic_archive_and_manifest_digests(self):
        with tempfile.TemporaryDirectory() as tmp1, tempfile.TemporaryDirectory() as tmp2:
            r1, r2 = Path(tmp1), Path(tmp2)
            binary = make_thin_macho64(pagesize=4096, body_bytes=b"DETERMINISM" * 20)
            m1 = write_synthetic_bundle(r1, binary_bytes=binary)
            m2 = write_synthetic_bundle(r2, binary_bytes=binary)
            # Perturb mtimes and entry ordering.
            os.utime(r1 / "bin/NativeAdrenoMetalV2", (1_600_000_000, 1_600_000_000))
            os.utime(r2 / "bin/NativeAdrenoMetalV2", (1_750_000_000, 1_750_000_000))
            m2["entries"] = list(reversed(m2["entries"]))

            res1 = overlay.build_overlay(m1, base_dir=r1, pagesize=4096)
            res2 = overlay.build_overlay(m2, base_dir=r2, pagesize=4096)
            self.assertEqual(res1.archive_sha256, res2.archive_sha256)
            self.assertEqual(res1.manifest_sha256, res2.manifest_sha256)
            self.assertEqual(res1.trustcache_sha256, res2.trustcache_sha256)
            self.assertEqual(res1.archive_bytes, res2.archive_bytes)
            self.assertEqual(res1.manifest_bytes, res2.manifest_bytes)
            self.assertEqual(res1.trustcache_bytes, res2.trustcache_bytes)

    def test_verify_detects_extra_archive_entry_and_tampered_manifest(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            manifest = write_synthetic_bundle(root, pagesize=4096)
            res = overlay.build_overlay(manifest, base_dir=root, pagesize=4096)
            archive_path = root / "project.tar"
            manifest_path = root / "manifest.json"
            manifest_path.write_bytes(res.manifest_bytes)

            # Append an unlisted file and rewrite manifest archive_sha256 to isolate unlisted check.
            buf = io.BytesIO()
            with tarfile.open(fileobj=io.BytesIO(res.archive_bytes), mode="r:") as src, tarfile.open(
                fileobj=buf, mode="w", format=tarfile.USTAR_FORMAT
            ) as dst:
                for member in src.getmembers():
                    f = src.extractfile(member)
                    dst.addfile(member, f if f is not None else None)
                extra = tarfile.TarInfo("Library/GPUBundles/sneaky.txt")
                extra.mode = 0o644
                extra.size = 4
                dst.addfile(extra, io.BytesIO(b"oops"))
            tampered_tar = buf.getvalue()
            archive_path.write_bytes(tampered_tar)

            tampered_manifest = dict(res.manifest)
            tampered_manifest["archive_sha256"] = hashlib.sha256(tampered_tar).hexdigest()
            body = {k: v for k, v in tampered_manifest.items() if k != "manifest_sha256"}
            tampered_manifest["manifest_sha256"] = hashlib.sha256(overlay._canonical_json(body)).hexdigest()
            manifest_path.write_bytes(overlay._canonical_json(tampered_manifest))

            with self.assertRaisesRegex(overlay.OverlayError, "unlisted member"):
                overlay.verify_overlay_archive(archive_path, manifest_path)

            # Tampered manifest digest without updating manifest_sha256 fails closed.
            bad_m = dict(res.manifest)
            bad_m["build_id"] = "tampered"
            manifest_path.write_bytes(overlay._canonical_json(bad_m))
            archive_path.write_bytes(res.archive_bytes)
            with self.assertRaisesRegex(overlay.OverlayError, "manifest_sha256 mismatch"):
                overlay.verify_overlay_archive(archive_path, manifest_path)

    def test_signer_hook_and_cli_dry_run_and_apfs_stub(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            unsigned = make_thin_macho64(signed=False, body_bytes=b"SIGNME" * 16)
            signed_16k = make_thin_macho64(pagesize=16384, body_bytes=b"SIGNED16K" * 16)
            manifest = write_synthetic_bundle(root, pagesize=16384, binary_bytes=unsigned)
            calls = []

            def fake_signer(target_path: str, data: bytes, pagesize: int) -> bytes:
                calls.append((target_path, len(data), pagesize))
                return signed_16k

            res = overlay.build_overlay(manifest, base_dir=root, pagesize=16384, signer=fake_signer)
            self.assertEqual(len(calls), 1)
            self.assertEqual(calls[0][2], 16384)
            self.assertEqual(res.slices[0].page_size, 16384)

            # CLI dry-run with signed binary writes nothing and emits valid JSON summary.
            (root / "bin/NativeAdrenoMetalV2").write_bytes(signed_16k)
            manifest_path = root / "manifest.json"
            manifest_path.write_text(json.dumps(manifest), encoding="utf-8")
            proc = subprocess.run(
                [
                    sys.executable,
                    "-B",
                    str(REPO_ROOT / "tools/project_overlay.py"),
                    "--manifest",
                    str(manifest_path),
                    "--pagesize",
                    "16384",
                    "--dry-run",
                ],
                capture_output=True,
                text=True,
            )
            self.assertEqual(proc.returncode, 0, proc.stderr)
            summary = json.loads(proc.stdout)
            self.assertEqual(summary["status"], "DRY-RUN")
            self.assertEqual(summary["pagesize"], 16384)
            self.assertEqual(summary["archive_sha256"], res.archive_sha256)

            # Requesting --backend apfs fails closed with clear prerequisite message.
            apfs_proc = subprocess.run(
                [
                    sys.executable,
                    "-B",
                    str(REPO_ROOT / "tools/project_overlay.py"),
                    "--manifest",
                    str(manifest_path),
                    "--pagesize",
                    "16384",
                    "--backend",
                    "apfs",
                    "--dry-run",
                ],
                capture_output=True,
                text=True,
            )
            self.assertEqual(apfs_proc.returncode, 1)
            self.assertIn("stage_project", apfs_proc.stderr)

            # Probe tools returns all expected keys without mutating state.
            probe = subprocess.run(
                [sys.executable, "-B", str(REPO_ROOT / "tools/project_overlay.py"), "--probe-tools"],
                capture_output=True,
                text=True,
            )
            self.assertEqual(probe.returncode, 0, probe.stderr)
            tools_map = json.loads(probe.stdout)
            self.assertIn("hdiutil", tools_map)
            self.assertIn("codesign", tools_map)


if __name__ == "__main__":
    unittest.main()
