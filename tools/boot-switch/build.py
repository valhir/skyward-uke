#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build boot-switch from boards/<board>/board.toml (--host for local host/Linux, default for container cross-build)."""
import hashlib
import json
import os
from pathlib import Path
import runpy
import shutil
import struct
import subprocess
import sys
import tomllib

ROOT = Path(__file__).resolve().parent
REPO = ROOT.parents[1]


def board_defines(board_path: Path) -> list[str]:
    cfg = tomllib.loads(board_path.read_text(encoding="utf-8"))
    hook = runpy.run_path(str(REPO / "tools/boot-hook.py"))
    stage0 = hook["load_board_config"](board_path)
    layout_py = REPO / "tools/installer/layout.py"
    esp = cfg.get("boot", {}).get("menu", {}).get("esp_label") or (
        runpy.run_path(str(layout_py))["ESP_NAME"] if layout_py.is_file() else "macos_esp"
    )
    return [
        f"-DBOOT_SWITCH_SDAM_OFFSET={stage0['sdam_offset']:#x}U",
        f"-DBOOT_SWITCH_SDAM_STAGE_OFFSET={stage0['sdam_stage_offset']:#x}U",
        f"-DBOOT_SWITCH_SDAM_OF_SUFFIX={json.dumps(stage0['sdam_of_suffix'])}",
        f"-DBOOT_SWITCH_SDAM_HEADER_OFFSET={stage0['sdam_header_offset']:#x}U",
        f"-DBOOT_SWITCH_SDAM_HEADER_VALUE={stage0['sdam_header_value']:#x}U",
        f"-DBOOT_SWITCH_DEFAULT_ESP={json.dumps(esp)}",
    ]


def _detect_sdk() -> str:
    sdk = os.environ.get("MACOS_SDK") or os.environ.get("SDK")
    if sdk:
        return sdk
    if sys.platform == "darwin" and shutil.which("xcrun"):
        return subprocess.check_output(["xcrun", "--show-sdk-path"], text=True).strip()
    raise SystemExit("set MACOS_SDK or SDK environment variable")


def _detect_tool(env_name: str, container_default: str, darwin_name: str) -> str:
    val = os.environ.get(env_name)
    if val:
        return val
    if Path(container_default).is_file():
        return container_default
    if sys.platform == "darwin" and shutil.which("xcrun"):
        return subprocess.check_output(["xcrun", "--find", darwin_name], text=True).strip()
    return shutil.which(darwin_name) or container_default


def _extract_cdhash_and_pagesize(binary: Path) -> tuple[str, int]:
    """Parse LC_CODE_SIGNATURE CodeDirectory (SHA-256) to get (cdhash_hex, page_size_log2)."""
    data = binary.read_bytes()
    if len(data) < 32:
        raise SystemExit(f"{binary}: truncated Mach-O header ({len(data)} bytes)")
    magic = struct.unpack_from("<I", data, 0)[0]
    if magic != 0xFEEDFACF:
        raise SystemExit(f"{binary}: not a 64-bit little-endian Mach-O (magic={magic:#x})")
    ncmds = struct.unpack_from("<I", data, 16)[0]
    off = 32
    cs_off = cs_size = 0
    for _ in range(ncmds):
        if off + 8 > len(data):
            raise SystemExit(f"{binary}: truncated Mach-O load command at offset {off}")
        cmd, cmdsize = struct.unpack_from("<II", data, off)
        if cmdsize < 8 or off + cmdsize > len(data):
            raise SystemExit(f"{binary}: invalid Mach-O load command size {cmdsize} at offset {off}")
        if cmd == 0x1D:  # LC_CODE_SIGNATURE
            if cmdsize < 16 or off + 16 > len(data):
                raise SystemExit(f"{binary}: truncated LC_CODE_SIGNATURE command at offset {off}")
            cs_off, cs_size = struct.unpack_from("<II", data, off + 8)
            break
        off += cmdsize
    if not cs_off or not cs_size:
        raise SystemExit(f"{binary}: missing LC_CODE_SIGNATURE")
    cs_end = cs_off + cs_size
    if cs_size < 12 or cs_end > len(data):
        raise SystemExit(f"{binary}: invalid LC_CODE_SIGNATURE range (off={cs_off}, size={cs_size})")
    sb_magic, _sb_len, count = struct.unpack_from(">III", data, cs_off)
    if sb_magic != 0xFADE0CC0:
        raise SystemExit(f"{binary}: invalid SuperBlob magic {sb_magic:#x}")
    if cs_off + 12 + count * 8 > cs_end:
        raise SystemExit(f"{binary}: truncated SuperBlob slot index (count={count})")
    candidates = []
    for i in range(count):
        _slot_type, slot_off = struct.unpack_from(">II", data, cs_off + 12 + i * 8)
        cd_pos = cs_off + slot_off
        if cd_pos < cs_off or cd_pos + 8 > cs_end:
            raise SystemExit(f"{binary}: invalid CodeDirectory slot offset {slot_off}")
        cd_magic, cd_len = struct.unpack_from(">II", data, cd_pos)
        if cd_magic != 0xFADE0C02:
            continue
        if cd_len < 40 or cd_pos + cd_len > cs_end:
            raise SystemExit(f"{binary}: invalid CodeDirectory length {cd_len} at offset {cd_pos}")
        hash_type = data[cd_pos + 37]
        page_size_log2 = data[cd_pos + 39]
        cd_bytes = data[cd_pos:cd_pos + cd_len]
        if hash_type == 2:  # CS_HASHTYPE_SHA256
            digest = hashlib.sha256(cd_bytes).digest()[:20].hex()
            candidates.append((2, digest, page_size_log2))
        elif hash_type == 1:  # CS_HASHTYPE_SHA1
            digest = hashlib.sha1(cd_bytes).hexdigest()
            candidates.append((1, digest, page_size_log2))
    if not candidates:
        raise SystemExit(f"{binary}: no CodeDirectory found in LC_CODE_SIGNATURE")
    _rank, cdhash_hex, page_size_log2 = max(candidates, key=lambda c: c[0])
    return cdhash_hex, page_size_log2


def main() -> int:
    if len(sys.argv) >= 3 and sys.argv[1] == "--host":
        out_bin = Path(sys.argv[2]).resolve()
        board = Path(sys.argv[3]).resolve() if len(sys.argv) >= 4 else (REPO / "boards/muyu/board.toml")
        extra = sys.argv[4:]
        out_bin.parent.mkdir(parents=True, exist_ok=True)
        cc = os.environ.get("CC", "cc")
        subprocess.run([cc, "-std=c11", "-D_GNU_SOURCE", "-O2", "-Wall", "-Wextra", "-Werror",
                        *board_defines(board), *extra, ROOT / "boot-switch.c", "-o", out_bin], check=True)
        return 0

    if len(sys.argv) < 2 or len(sys.argv) > 3:
        sys.exit("usage: build.py [--host OUT_BIN [BOARD_TOML] [CFLAGS...]] | OUTPUT_DIR [BOARD_TOML]")
    out = Path(sys.argv[1]).resolve()
    board = Path(sys.argv[2]).resolve() if len(sys.argv) == 3 else (REPO / "boards/muyu/board.toml")
    defs = board_defines(board)
    out.mkdir(parents=True, exist_ok=True)

    sdk = _detect_sdk()
    cc = _detect_tool("CC", "/usr/lib/llvm-21/bin/clang", "clang")
    ld = os.environ.get("LD") or (
        "/opt/apple-toolchain/bin/aarch64-apple-darwin-ld"
        if Path("/opt/apple-toolchain/bin/aarch64-apple-darwin-ld").is_file()
        else _detect_tool("LD", "/usr/lib/llvm-21/bin/ld64.lld", "ld")
    )
    signer = os.environ.get("SIGNER") or (
        "/usr/local/bin/rcodesign"
        if Path("/usr/local/bin/rcodesign").is_file()
        else (shutil.which("codesign") or "/usr/local/bin/rcodesign")
    )

    macos_obj = out / "boot-switch-macos.o"
    macos_bin = out / "boot-switch-macos"
    install_bin = out / "install/usr/local/bin/boot-switch"
    install_bin.parent.mkdir(parents=True, exist_ok=True)

    subprocess.run([cc, "-target", "arm64e-apple-macos14.0", "-isysroot", sdk, "-std=c11", "-D_DARWIN_C_SOURCE",
                    "-O2", "-Wall", "-Wextra", "-Werror", *defs, "-c", ROOT / "boot-switch.c", "-o", macos_obj], check=True)
    subprocess.run([ld, "-arch", "arm64e", "-platform_version", "macos", "14.0", "26.1", "-syslibroot", sdk,
                    "-o", macos_bin, macos_obj, "-framework", "IOKit", "-framework", "CoreFoundation", "-lSystem"], check=True)
    if Path(signer).name == "codesign":
        subprocess.run([signer, "--force", "--sign", "-", "--pagesize", "16384",
                        "--identifier", "org.muyu.boot-switch", str(macos_bin)], check=True)
        subprocess.run([signer, "--verify", "--strict", str(macos_bin)], check=True)
    else:
        subprocess.run([signer, "sign", "--config-file", "/dev/null", "--binary-identifier", "org.muyu.boot-switch", macos_bin], check=True)
    shutil.copyfile(macos_bin, install_bin)
    install_bin.chmod(0o755)

    if Path("/usr/aarch64-linux-gnu/include/bits/wordsize.h").is_file():
        subprocess.run([cc, "--target=aarch64-linux-gnu", "--gcc-toolchain=/usr", "-std=c11", "-D_GNU_SOURCE",
                        "-O2", "-Wall", "-Wextra", "-Werror", *defs, ROOT / "boot-switch.c",
                        "-o", out / "boot-switch-linux"], check=True)

    trust_py = REPO / "userland/camera/trust.py"
    if trust_py.is_file():
        trust = runpy.run_path(str(trust_py))
        cdhash_hex = trust["cdhash"](macos_bin).hex()
        _, page_size_log2 = _extract_cdhash_and_pagesize(macos_bin)
    else:
        cdhash_hex, page_size_log2 = _extract_cdhash_and_pagesize(macos_bin)
    if page_size_log2 != 14:
        raise SystemExit(f"{macos_bin}: expected pageSizeLog2=14 (16 KiB), got {page_size_log2}")
    (out / "cdhash.txt").write_text(cdhash_hex + "\n", encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
