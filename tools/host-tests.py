# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Discover existing suites and compile standalone host tests."""
import argparse
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import time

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


def run(path, tmp, sanitize, timeout):
    deadline = time.monotonic() + timeout

    def execute(cmd, **kwargs):
        # A suite can spawn compilers and test binaries. Stop the entire group
        # on timeout so no descendants keep running after the next entry starts.
        with subprocess.Popen(cmd, start_new_session=True, **kwargs) as proc:
            try:
                stdout, _ = proc.communicate(timeout=deadline - time.monotonic())
            except (subprocess.TimeoutExpired, KeyboardInterrupt):
                try:
                    os.killpg(proc.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
                raise
            if proc.returncode:
                raise subprocess.CalledProcessError(proc.returncode, cmd)
            return stdout

    if path.suffix == ".py":
        execute([sys.executable, str(path)])
        return
    if path.suffix == ".sh":
        execute(["bash", str(path)])
        return
    src = path.parent.parent
    cmd = ([os.getenv("CC", "clang"), "-std=c11"] if path.suffix == ".c"
           else [os.getenv("CXX", "clang++"), "-std=c++20"])
    flags = (["-fsanitize=address,undefined", "-fno-omit-frame-pointer",
              "-fno-sanitize-recover=all", "-g"] if sanitize else [])
    cmd += flags
    cmd += ["-O1", "-pthread", "-I", str(src), "-I", str(ROOT / "drivers/common/include"), str(path)]
    cmd += ["-I", str(tmp)]
    if src.name == "PianoDpu":
        sys.path.insert(0, str(ROOT / "tools/build-support"))
        import dpu_board
        dpu_board.write_header(ROOT, tmp)
    if src.name == "PianoWifi":
        if not (tmp / "MuyuWifiBoard.h").exists():
            execute([sys.executable, src.parent / "board-header.py",
                     "boards/muyu/board.toml", tmp / "MuyuWifiBoard.h"])
        cmd += ["-I", str(src.parent / "include")]
        if path.name == "qmi_host.cpp":
            obj = tmp / "WifiQrtr.o"
            execute([os.getenv("CC", "clang"), "-std=c11", *flags, "-c",
                     src / "WifiQrtr.c", "-o", obj])
            cmd.append(str(obj))
    if path.name == "keystore.cpp":
        cmd += ["-DMUYU_KEYSTORE_HOST_TEST"]
        cmd += execute(["pkg-config", "--cflags", "--libs", "libcrypto"],
                       stdout=subprocess.PIPE, text=True).split()
    if src.name == "darwin":
        cmd += ["-DDARWIN_IDENTITY_HOST_TEST", str(src / "DarwinBundle.c")]
    exe = tmp / path.stem
    execute([*cmd, "-o", str(exe)])
    execute([str(exe)])


def main():
    parser = argparse.ArgumentParser()
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--list", action="store_true")
    group.add_argument("--all", action="store_true")
    group.add_argument("--run", nargs="*", metavar="FILTER")
    parser.add_argument("--no-sanitize", action="store_true",
                        help="disable ASan and UBSan for standalone C/C++ tests only")
    parser.add_argument("--timeout", type=int, default=300, metavar="SECONDS",
                        help="time limit per entry including compilation (default: %(default)s)")
    args = parser.parse_args()
    if args.timeout <= 0:
        parser.error("--timeout must be positive")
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
                run(p, Path(tmp), not args.no_sanitize, args.timeout)
            except subprocess.TimeoutExpired:
                print(f"{p} timed out after {args.timeout}s", file=sys.stderr)
                failures.append(p)
            except (subprocess.CalledProcessError, OSError) as error:
                print(error, file=sys.stderr)
                failures.append(p)
    print(f"{len(tests)} entries, {len(failures)} failed", *failures, sep="\n")
    return int(bool(failures))


if __name__ == "__main__":
    sys.exit(main())
