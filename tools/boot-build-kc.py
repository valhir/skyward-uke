#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Package a fileset KC and Xiaomi Pad 7 Pro (muyu) ADT for a temporary v2 RAM boot."""
import argparse
import json
import os
from pathlib import Path
import runpy
import shutil
import struct
import subprocess
import sys
import tempfile
import tomllib
from types import SimpleNamespace

ROOT = Path(__file__).resolve().parents[1]
BOARD = ROOT / "boards/muyu"
ADT = ROOT / "boot/adt"
BASE_ARGS = "-v pstore-console=0xa7000000 pstore-console-size=0x100000 vm_compression_limit=655360"
PLACEHOLDER_ECID = "0000000000000001"


def abl_dtb(path, work, splash_region):
    if not splash_region:
        return path.read_bytes()
    gop = tomllib.loads((BOARD / "gop.toml").read_text())["arm-io"]["gop-display"]["u64"]
    hook = runpy.run_path(str(ROOT / "tools/boot-hook.py"))
    return hook["ensure_splash_dtb"](path.read_bytes(), gop["framebuffer-base"], gop["framebuffer-size"])


def stage_adt_sources(work):
    """Patch temporary copies of the imported generator modules (boot/adt/unixnu)."""
    target = work / "UniXNU"
    modules = target / "scripts/unixnu"
    modules.mkdir(parents=True)
    for name in ("__init__.py", "config.py", "devicetree.py", "profiles.py", "util.py"):
        shutil.copyfile(ADT / "unixnu" / name, modules / name)
    for patch in ("unixnu-chosen-children.patch", "adt-memory-banks.patch"):
        subprocess.run(["patch", "--batch", "--fuzz=0", "-p1", "-i", ROOT / "boot/patches" / patch],
                       cwd=target, check=True)


USERLAND_BOOT_PREFIXES = (
    "-v",
    "sheng-smp",
    "rootauth",
    "union-hide-lower",
    "offline-apfs-load",
    "native-ufs-root",
    "data-",
    "piano-rotate",
    "sm8750-bt",
    "ca-",
)

# Verified PE_parse_boot_argn() / kern.piano_bootargs consumers that are not
# needed before PE_boot_args_extend() runs right after SecureDTInit().
TAIL_ONLY_BOOT_PREFIXES = (
    "piano-dpu-",
    "piano-wifi-",
    "sheng-gpu-",
    "native-gop-display-",
    "piano-reset-after=",
)

COMMAND_LINE_HEAD_CAP = 896


def split_boot_args(text):
    raw = text.encode("ascii")
    if any(b < 0x20 or b > 0x7E for b in raw):
        raise ValueError("boot-args must be printable ASCII")
    tokens = text.split()
    if not tokens:
        raise ValueError("boot-args must not be empty")
    if any(t.startswith("piano-boot-args=") for t in tokens):
        raise ValueError("piano-boot-args is reserved for the generated ADT tail")
    raw = " ".join(tokens).encode("ascii")
    if len(raw) < COMMAND_LINE_HEAD_CAP:
        return raw, None
    if len(raw) >= 4096:
        raise ValueError(f"boot-args ({len(raw)} bytes) exceeds merged 4095-byte kernel buffer")
    priority = [t for t in tokens if t.startswith(USERLAND_BOOT_PREFIXES)]
    tail_only = [t for t in tokens if not t.startswith(USERLAND_BOOT_PREFIXES) and t.startswith(TAIL_ONLY_BOOT_PREFIXES)]
    rest = [t for t in tokens if not t.startswith(USERLAND_BOOT_PREFIXES) and not t.startswith(TAIL_ONLY_BOOT_PREFIXES)]
    ordered = priority + rest
    head_tokens, tail_tokens = [], []
    deferred_keys = set()
    head_len = 0
    for tok in ordered:
        added = len(tok) if not head_tokens else 1 + len(tok)
        key = tok.partition('=')[0]
        if key not in deferred_keys and head_len + added < COMMAND_LINE_HEAD_CAP:
            head_tokens.append(tok)
            head_len += added
        else:
            if tok.startswith(USERLAND_BOOT_PREFIXES):
                raise ValueError("userland-visible boot-args exceed CommandLine head budget")
            deferred_keys.add(key)
            tail_tokens.append(tok)
    for tok in tail_only:
        deferred_keys.add(tok.partition('=')[0])
        tail_tokens.append(tok)
    head = " ".join(head_tokens).encode("ascii")
    tail = " ".join(tail_tokens)
    if not head or not tail or len(head) >= COMMAND_LINE_HEAD_CAP or len(head) + 1 + len(tail.encode("ascii")) >= 4096:
        raise ValueError("split boot-args exceeds DarwinBoot or merged kernel limits")
    return head, tail


def write_identity_with_tail(src, dst, tail, persistent=False):
    text = src.read_text()
    if persistent:
        section = "[payload.adt]\n"
        if section not in text:
            raise ValueError(f"missing {section.strip()} section in {src}")
        text = text.replace(section, section + "persistent_data = true\n", 1)
    values = runpy.run_path(str(ROOT / 'tools/project_identity.py'))['firmware']()
    if tail:
        if 'piano-boot-args' in tomllib.loads(text)['adt']['chosen']['string']:
            raise ValueError('duplicate piano-boot-args in board identity')
        values['piano-boot-args'] = tail
    needle = "[adt.chosen.string]\n"
    if needle not in text:
        raise ValueError(f"missing {needle.strip()} section in {src}")
    injected = ''.join(f'{key} = {json.dumps(value)}\n' for key, value in values.items())
    out = text.replace(needle, needle + injected, 1)
    dst.write_text(out)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("kc", "fd", "dtb", "output", "adt-tools"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--board-config", type=Path, default=BOARD / "board.toml")
    parser.add_argument("--root-volume-uuid")
    parser.add_argument("--systemos-uuid")
    parser.add_argument("--abl-splash-region", action="store_true",
                        help="Ensure /reserved-memory/splash_region exists in the ABL DTB")
    parser.add_argument("--esp-bundle", type=Path,
                        help="write the payload separately for EFI/DARWIN/BOOT.BIN and package only shim + FD")
    parser.add_argument("--boot-args")
    parser.add_argument("--data-seed", type=Path)
    parser.add_argument("--trust-cache", type=Path)
    parser.add_argument("--memory-map", type=Path, required=True)
    parser.add_argument("--unique-chip-id", default=PLACEHOLDER_ECID, metavar="HEX")
    args = parser.parse_args()

    config_path = args.board_config.resolve()
    board = tomllib.loads(config_path.read_text())
    board_memory = runpy.run_path(str(ROOT / "tools/fw-prepare-diagnostic.py"))["board_memory"]
    memory = runpy.run_path(str(ROOT / "tools/muyu-memory.py"))
    layout = memory['load'](args.memory_map)
    _, _, dts = board_memory(board, layout)
    if args.root_volume_uuid is None:
        args.root_volume_uuid = board["payload"]["adt"]["root_match_volume_uuid"]
    if args.systemos_uuid is None:
        args.systemos_uuid = board["adt"]["chosen"]["string"]["owner-systemos-uuid"]
    if args.boot_args is None:
        if args.data_seed and args.trust_cache:
            args.boot_args = (BASE_ARGS + " sheng-smp=1 piano-reset-after=300 piano-fbdump=1 droidvm-timebase-hz=24000000 native-ufs-root=1"
                              " offline-apfs-load=1 data-persist=0 rootauth=0 union-hide-lower=1")
        else:
            args.boot_args = BASE_ARGS + " sheng-smp=1 piano-reset-after=60"

    tools = runpy.run_path(str(ROOT / "tools/boot-build-diagnostics.py"))
    config = tomllib.loads((ROOT / "pins/firmware.lock.toml").read_text())["muyu"]
    output = args.output.resolve()
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        work = Path(tmp)
        device = work / "board"
        for sub in ("tooling/adt", "dts", "configs"):
            (device / sub).mkdir(parents=True)
        generator = device / "tooling/adt/make-piano-adt.py"
        shutil.copyfile(args.adt_tools / generator.name, generator)
        try:
            command, boot_args_tail = split_boot_args(args.boot_args)
        except ValueError as err:
            parser.error(str(err))
        identity_path = work / "board-identity.toml"
        persistent = next((a != "data-persist=0" for a in reversed(args.boot_args.split())
                           if a.startswith("data-persist=")), False)
        write_identity_with_tail(config_path, identity_path, boot_args_tail, persistent)
        (device / "board.toml").symlink_to(identity_path)
        (device / "dts/piano.dts").write_text(dts)
        (device / "configs/k27-gop-display.toml").symlink_to(BOARD / "gop.toml")
        stage_adt_sources(work)
        common = work / "UniXNU-sm8750-common"
        common.mkdir()
        (common / "dts").symlink_to(ADT / "dts")
        tree = work / "muyu.adt"
        subprocess.run([sys.executable, generator, tree, "--identity", identity_path,
                        "--root-volume-uuid", args.root_volume_uuid, "--systemos-uuid", args.systemos_uuid,
                        "--unique-chip-id", args.unique_chip_id, "--no-bt-address",
                        *(["--data"] if args.data_seed else []), *(["--trust"] if args.trust_cache else [])],
                       check=True, env=dict(os.environ, UNIXNU_RESEARCH=str(work), PYTHONDONTWRITEBYTECODE="1"))
        tree.write_bytes(memory['update_adt'](tree.read_bytes(), layout))
        fields = [path.read_bytes() if path else b"" for path in (args.kc, tree, args.data_seed, args.trust_cache)]
        bundle = struct.pack("<4I1024s", *map(len, fields), command) + b"".join(fields)
        fd = args.fd.read_bytes()
        dtb = abl_dtb(args.dtb, work, args.abl_splash_region)
        watchdog = SimpleNamespace(ramoops_base=config["ramoops_base"], bark=30000, bite=32000,
                                   sequence="none")
        embedded = b"" if args.esp_bundle else bundle
        prefix = tools["shim"](work, len(fd), config, watchdog, main=ROOT / "boot/darwin/shim.c",
                               appended_bytes=len(embedded))
        kernel_size = len(prefix) + len(fd) + len(embedded)
        total = 4096 + (kernel_size + 4095 & ~4095) + (len(dtb) + 4095 & ~4095)
        if total > 240 * 1024 * 1024:
            parser.error(f"{total} bytes exceeds 240 MiB (shim {len(prefix)}, FD {len(fd)}, KC/ADT/seed/trust {list(map(len, fields))}, DTB {len(dtb)})")
        candidate = work / "boot.img"
        tools["write_v2"](candidate, prefix, fd + embedded, dtb)
        if args.esp_bundle:
            dest_bundle = args.esp_bundle.resolve()
            dest_bundle.parent.mkdir(parents=True, exist_ok=True)
            tmp_bundle = work / "BOOT.BIN"
            tmp_bundle.write_bytes(bundle)
            tmp_bundle.replace(dest_bundle)
            print(f"{dest_bundle}: {len(bundle)} bytes (KC={len(fields[0])}, ADT={len(fields[1])}, seed={len(fields[2])}, trust={len(fields[3])})")
        candidate.replace(output)
        print(f"{output}: {total} bytes (embedded={len(embedded)}, DTB={len(dtb)})")


if __name__ == "__main__":
    main()
