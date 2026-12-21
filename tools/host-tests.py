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
import xml.etree.ElementTree as ET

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
        flags = ["--sanitize"] if sanitize and path == Path("drivers/soc/gpu/include/tests/run.sh") else []
        execute(["bash", str(path), *flags])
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
    if path.name == "test_boot_manager.c":
        toml = Path.home() / "muyu-inputs/git/UniXNU/package/UniXNUPkg/Library/UniXNULib/Toml.c"
        if toml.is_file():
            cmd += [f'-DUNIXNU_TOML_SRC="{toml}"', "-I", str(toml.parent)]
    if path.name == "keystore.cpp":
        cmd += ["-DMUYU_KEYSTORE_HOST_TEST"]
        cmd += execute(["pkg-config", "--cflags", "--libs", "libcrypto"],
                       stdout=subprocess.PIPE, text=True).split()
    if src.name == "darwin":
        if path.name == "memory_handoff_test.c":
            cmd += ["-I", str(src / "muyu"),
                    str(src / "muyu/MuyuMemoryFdt.c"),
                    str(src / "muyu/MuyuMemoryHandoff.c")]
        elif path.name == "muyucore_test.c":
            cmd += ["-DDARWIN_IDENTITY_HOST_TEST", "-I", str(src / "muyu"),
                    str(src / "muyu/MuyuCore.c"),
                    str(src / "DarwinBundle.c")]
        else:
            cmd += ["-DDARWIN_IDENTITY_HOST_TEST", str(src / "DarwinBundle.c")]
    exe = tmp / path.stem
    execute([*cmd, "-o", str(exe)])
    execute([str(exe)])


def report(results, junit):
    # Never include runtime output, absolute paths, compiler arguments or env.
    print("Slowest entries (including compilation):")
    for elapsed, path, _ in sorted(results, reverse=True)[:10]:
        print(f"  {elapsed:.3f}s {path}")
    if junit:
        suite = ET.Element("testsuite", name="host", tests=str(len(results)),
                           failures=str(sum(bool(r[2]) for r in results)),
                           time=f"{sum(r[0] for r in results):.6f}")
        for elapsed, path, reason in results:
            case = ET.SubElement(suite, "testcase", classname="host",
                                 name=str(path), time=f"{elapsed:.6f}")
            if reason:
                ET.SubElement(case, "failure", message=reason)
        junit.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.NamedTemporaryFile(dir=junit.parent, delete=False) as output:
            ET.ElementTree(suite).write(output, encoding="utf-8", xml_declaration=True)
        os.replace(output.name, junit)


def main():
    parser = argparse.ArgumentParser()
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--list", action="store_true")
    group.add_argument("--all", action="store_true")
    group.add_argument("--run", nargs="*", metavar="FILTER")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--sanitize", dest="sanitize", action="store_true", default=True)
    mode.add_argument("--no-sanitize", dest="sanitize", action="store_false")
    parser.add_argument("--junit", type=Path, help="write metadata-only JUnit XML relative to repo root or absolute")
    parser.add_argument("--shard", type=int, default=0, help="zero-based shard index")
    parser.add_argument("--shards", type=int, default=1)
    parser.add_argument("--timeout", type=int, default=300, metavar="SECONDS",
                        help="time limit per entry including compilation (default: %(default)s)")
    args = parser.parse_args()
    if args.timeout <= 0:
        parser.error("--timeout must be positive")
    if not 0 <= args.shard < args.shards:
        parser.error('invalid shard index/count')
    tests = sorted(discover())
    if args.run == []:
        args.run = [""]
    for key in args.run or []:
        if not any(key in str(p) for p in tests):
            parser.error(f"unknown test: {key}")
    if args.run:
        tests = [p for p in tests if any(k in str(p) for k in args.run)]
    tests = tests[args.shard::args.shards]
    if not tests:
        parser.error("no tests found")
    if not args.all and args.run is None:
        print(*tests, sep="\n")
        return 0
    results = []
    with tempfile.TemporaryDirectory() as tmp:
        for p in tests:
            print(f"RUN {p}", flush=True)
            start = time.monotonic()
            reason = None
            try:
                run(p, Path(tmp), args.sanitize, args.timeout)
            except subprocess.TimeoutExpired:
                print(f"{p} timed out after {args.timeout}s", file=sys.stderr)
                reason = "timeout"
            except (subprocess.CalledProcessError, OSError, ValueError) as error:
                print(error, file=sys.stderr)
                reason = "execution failed"
            results.append((time.monotonic() - start, p, reason))
    report(results, args.junit)
    failures = [path for _, path, reason in results if reason]
    print(f"{len(tests)} entries, {len(failures)} failed", *failures, sep="\n")
    return int(bool(failures))


if __name__ == "__main__":
    sys.exit(main())
