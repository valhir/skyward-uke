#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-offline verifier for Candidate R3: HyperOS PMK8550 GPIO3 (alt_sleep_clk) vs Boot 84.

Verifies from `android-pmk8550-gpio3-r3-20261214/` + `boot84-dmac3070-compare.json` +
`android-dmac-irq-slp-r2-20261214/h_b900a8.bin` + `os4040/live-fdt.dts`:
  1. `manifest.json` & `SHA256SUMS` integrity (`macos_esp` unchanged at `f5cb9e74...`,
     `wifi_ok == True`, temporary read-only `debugfs` unmounted and cleaned).
  2. HyperOS `pmk8550-pinmux.txt` / `pmk8550-pins.txt` / `pmk8550-pingroups.txt` /
     `debugfs-gpio.txt`: proves Linux `qcom-spmi-gpio` claims `pin 2 (gpio3)` under
     `c42d000.qcom,spmi:qcom,pmk8550@0:pinctrl@b800` as a pinctrl `(HOG)` with
     `function func1 group gpio3` (while `gpio1/2/4/5/6` remain `MUX UNCLAIMED`).
  3. Contrasts against Boot 84 live macOS SPMI observer readout (`0x0ba`, `owner 0`,
     `type 10/12`, `status 80`, `mode 00`, `vin 00`, `pull 04`, `src 00`, `out 01`, `en 80`)
     and `SLP_TMR_VAL = 0/0` vs Android R2 `0x013e24aa` (`~32.83 kHz`), plus `live-fdt.dts`
     `alt_sleep_clk_default` (`function = "func1"`, `output-enable`, `bias-disable`).

Refuses `--out` inside the git repository with exit code 2.
"""

from __future__ import annotations

import argparse
import datetime
import hashlib
import json
import pathlib
import re
import struct
import sys
from typing import Any

ROOT = pathlib.Path(__file__).resolve().parent.parent
DEFAULT_DUMP = ROOT.parent / "muyu-private-dump"
WANT_ESP = "f5cb9e74416b4d135eec522af346eb37df640c0205a0099e1024ddb7273ecf6a"

PINMUX_RE = re.compile(r"^pin\s+(\d+)\s+\((gpio\d+)\):\s+(.+)$")


def is_inside_repo(path: pathlib.Path, repo_root: pathlib.Path = ROOT) -> bool:
    """Return True if path resolves inside repo_root (inclusive)."""
    try:
        path.resolve().relative_to(repo_root.resolve())
        return True
    except ValueError:
        return False


def parse_pinmux(text: str) -> dict[str, dict[str, Any]]:
    """Parse Linux debugfs pinmux-pins lines for gpio1..gpio6."""
    out: dict[str, dict[str, Any]] = {}
    for ln in text.splitlines():
        m = PINMUX_RE.match(ln.strip())
        if not m:
            continue
        idx = int(m.group(1))
        name = m.group(2)
        rest = m.group(3)
        out[name] = {
            "pin": idx,
            "raw": rest,
            "hog": "(HOG)" in rest,
            "func1": "function func1 group gpio3" in rest,
            "unclaimed": "(MUX UNCLAIMED)" in rest,
        }
    return out


def verify_all(dump_dir: pathlib.Path) -> dict[str, Any]:
    """Verify Candidate R3 capture integrity and cross-compare against Boot 84 & R2."""
    r3_dir = dump_dir / "android-pmk8550-gpio3-r3-20261214"
    assert r3_dir.is_dir(), f"Missing R3 dump dir: {r3_dir}"

    # 1. Verify SHA256SUMS and manifest
    sums_lines = (r3_dir / "SHA256SUMS").read_text().splitlines()
    verified_files: list[str] = []
    for ln in sums_lines:
        parts = ln.split()
        if len(parts) != 2:
            continue
        want, fname = parts
        fp = r3_dir / fname
        assert fp.exists(), f"Missing R3 file: {fp}"
        got = hashlib.sha256(fp.read_bytes()).hexdigest()
        assert got == want, f"SHA-256 mismatch for {fname}: {got} != {want}"
        verified_files.append(fname)

    manifest = json.loads((r3_dir / "manifest.json").read_text())
    assert manifest["esp_pre_sha256"] == WANT_ESP
    assert manifest["esp_post_sha256"] == WANT_ESP
    assert manifest["esp_unchanged"] is True
    assert manifest["wifi_ok"] is True
    assert manifest["debugfs_cleaned"] is True

    # 2. Verify HyperOS pinmux HOG function func1 on gpio3
    pinmux = parse_pinmux((r3_dir / "pmk8550-pinmux.txt").read_text())
    assert len(pinmux) == 6, pinmux
    assert pinmux["gpio3"]["hog"] is True and pinmux["gpio3"]["func1"] is True, pinmux["gpio3"]
    assert "c42d000.qcom,spmi:qcom,pmk8550@0:pinctrl@b800" in pinmux["gpio3"]["raw"]
    for other in ("gpio1", "gpio2", "gpio4", "gpio5", "gpio6"):
        assert pinmux[other]["unclaimed"] is True, (other, pinmux[other])

    pins_txt = (r3_dir / "pmk8550-pins.txt").read_text()
    assert "registered pins: 6" in pins_txt
    gpio_txt = (r3_dir / "debugfs-gpio.txt").read_text()
    assert "qcom,pmk8550@0:pinctrl@b800" in gpio_txt

    # 3. Verify live-fdt.dts HOG contract
    dts = (dump_dir / "os4040/live-fdt.dts").read_text()
    p_idx = dts.index("pinctrl@b800")
    block = dts[p_idx : p_idx + 500]
    for tok in (
        'compatible = "qcom,pmk8550-gpio";',
        "pinctrl-0 = <0x52c>;",
        'pinctrl-names = "default";',
        "alt_sleep_clk_default",
        'pins = "gpio3";',
        'function = "func1";',
        "output-enable;",
        "bias-disable;",
    ):
        assert tok in block, f"Missing DTS token in pinctrl@b800: {tok}"

    # 4. Cross-compare against Boot 84 SPMI + Android R2 SLP_TMR
    b84 = json.loads((dump_dir / "boot84-dmac3070-compare.json").read_text())
    g3 = b84["log_compare"]["pmk8550_gpios"]["pmk8550_gpio3"]
    assert g3 == {
        "read": True,
        "ppid": "0x0ba",
        "apid": 494,
        "owner": 0,
        "type": "10/12",
        "status": 128,
        "mode": 0,
        "vin": 0,
        "pull": 4,
        "src": 0,
        "out": 1,
        "en": 128,
        "enabled": True,
    }, g3
    b84_slp = b84["log_compare"]["stages"]["after-scan"]["highlights"]["slptmr_u64"]
    assert b84_slp == 0

    r2_slp = struct.unpack("<Q", (dump_dir / "android-dmac-irq-slp-r2-20261214/h_b900a8.bin").read_bytes())[0]
    assert r2_slp == 0x013E24AA, hex(r2_slp)

    return {
        "verified_files_count": len(verified_files),
        "esp_sha256": WANT_ESP,
        "wifi_ok": manifest["wifi_ok"],
        "hyperos_gpio3": pinmux["gpio3"],
        "hyperos_other_unclaimed": all(pinmux[f"gpio{i}"]["unclaimed"] for i in (1, 2, 4, 5, 6)),
        "boot84_gpio3_spmi": g3,
        "boot84_slp_tmr": b84_slp,
        "android_r2_slp_tmr": hex(r2_slp),
    }


def run_selftest() -> None:
    """Verify pinmux parsing + inside-repo --out guard."""
    sample = "\n".join(
        [
            "Pinmux settings per pin",
            "Format: pin (name): mux_owner gpio_owner hog?",
            "pin 0 (gpio1): (MUX UNCLAIMED) (GPIO UNCLAIMED)",
            "pin 2 (gpio3): c42d000.qcom,spmi:qcom,pmk8550@0:pinctrl@b800 (GPIO UNCLAIMED) (HOG) function func1 group gpio3",
        ]
    )
    parsed = parse_pinmux(sample)
    assert parsed["gpio1"]["unclaimed"] is True and parsed["gpio1"]["func1"] is False
    assert parsed["gpio3"]["hog"] is True and parsed["gpio3"]["func1"] is True
    assert is_inside_repo(ROOT / "tools/_refuse_r3.json") is True
    assert is_inside_repo(pathlib.Path("/tmp/_ok_r3.json")) is False


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--selftest", action="store_true", help="Run built-in unit self-tests")
    parser.add_argument("--check", action="store_true", help="Verify R3 dump and compare vs Boot 84 & R2")
    parser.add_argument("--dump", type=pathlib.Path, default=DEFAULT_DUMP, help="Private dump root directory")
    parser.add_argument("--out", type=pathlib.Path, default=None, help="Optional JSON report path (outside repo)")
    args = parser.parse_args()

    if args.out is not None and is_inside_repo(args.out):
        print(f"ERROR: refusing to write --out inside repository: {args.out}", file=sys.stderr)
        return 2

    if not args.selftest and not args.check:
        args.check = True

    summary: dict[str, Any] = {"generated_utc": datetime.datetime.now(datetime.timezone.utc).isoformat()}
    if args.selftest:
        run_selftest()
        summary["selftest"] = "PASS"
        print("SELFTEST PASS: pinmux_parse=ok repo_guard=ok")

    if args.check:
        res = verify_all(args.dump)
        summary["check"] = res
        print(
            f"CHECK PASS: files={res['verified_files_count']} wifi_ok={res['wifi_ok']} "
            f"hyperos_gpio3_func1={res['hyperos_gpio3']['func1']} "
            f"boot84_src={res['boot84_gpio3_spmi']['src']} "
            f"slp=({res['boot84_slp_tmr']} vs {res['android_r2_slp_tmr']})"
        )

    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(summary, indent=2) + "\n")
        print(f"Wrote JSON summary: {args.out}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
