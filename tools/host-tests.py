# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Discover existing suites and compile standalone host tests."""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
os.chdir(ROOT)


def discover():
    dirs = sorted(p for root in ("boot", "drivers", "firmware", "userland")
                  for p in Path(root).rglob("tests") if p.is_dir())
    runners = [p for d in dirs for p in d.iterdir()
               if p.name in ("run-host-tests.sh", "run_host_tests.py", "run.sh")]
    for p in runners:
        yield p
    for d in dirs:
        if any(p.parent.parent in d.parents for p in runners):
            continue
        for p in sorted(d.iterdir()):
            if p.suffix in (".cpp", ".c", ".py"):
                yield p


def run(path, tmp):
    if path.suffix == ".py":
        subprocess.run([sys.executable, str(path)], check=True)
        return
    if path.suffix == ".sh":
        subprocess.run(["bash", str(path)], check=True)
        return
    src = path.parent.parent
    cmd = ([os.getenv("CC", "clang"), "-std=c11"] if path.suffix == ".c"
           else [os.getenv("CXX", "clang++"), "-std=c++20"])
    cmd += ["-O1", "-pthread", "-I", str(src), "-I", str(ROOT / "drivers/common/include"), str(path)]
    cmd += ["-I", str(tmp)]
    if src.name == "PianoDpu":
        sys.path.insert(0, str(ROOT / "tools/build-support"))
        import dpu_board
        dpu_board.write_header(ROOT, tmp)
    if src.name == "PianoWifi":
        if not (tmp / "MuyuWifiBoard.h").exists():
            subprocess.run([sys.executable, src.parent / "board-header.py",
                            "boards/muyu/board.toml", tmp / "MuyuWifiBoard.h"], check=True)
        cmd += ["-I", str(src.parent / "include")]
        if path.name == "qmi_host.cpp":
            obj = tmp / "WifiQrtr.o"
            subprocess.run([os.getenv("CC", "clang"), "-std=c11", "-c",
                            src / "WifiQrtr.c", "-o", obj], check=True)
            cmd.append(str(obj))
    if path.name == "keystore.cpp":
        cmd += ["-DMUYU_KEYSTORE_HOST_TEST"]
        cmd += subprocess.check_output(["pkg-config", "--cflags", "--libs", "libcrypto"], text=True).split()
    if src.name == "darwin":
        cmd += ["-DDARWIN_IDENTITY_HOST_TEST", str(src / "DarwinBundle.c")]
    exe = tmp / path.stem
    subprocess.run([*cmd, "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)


def main():
    parser = argparse.ArgumentParser()
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--list", action="store_true")
    group.add_argument("--all", action="store_true")
    group.add_argument("--run", nargs="*", metavar="FILTER")
    args = parser.parse_args()
    tests = list(discover())
    if args.run == []:
        args.run = [""]
    for key in args.run or []:
        if not any(key in str(p) for p in tests):
            parser.error(f"unknown test: {key}")
    if args.run:
        tests = [p for p in tests if any(k in str(p) for k in args.run)]
    if not tests:
        parser.error("no tests found")
    if not args.all and args.run is None:
        print(*tests, sep="\n")
        return 0
    failures = []
    with tempfile.TemporaryDirectory() as tmp:
        for p in tests:
            print(f"RUN {p}", flush=True)
            try:
                run(p, Path(tmp))
            except (subprocess.CalledProcessError, OSError) as error:
                print(error, file=sys.stderr)
                failures.append(p)
    print(f"{len(tests)} entries, {len(failures)} failed", *failures, sep="\n")
    return int(bool(failures))


if __name__ == "__main__":
    sys.exit(main())
