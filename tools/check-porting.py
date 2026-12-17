#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
import argparse
from pathlib import Path
import re
import tomllib


def require(ok, field):
    if not ok:
        raise ValueError(field)


def entries(value):
    return isinstance(value, list) and value and all(isinstance(v, str) and v.strip() for v in value)


def validate(data):
    require(type(data.get("schema_version")) is int and data["schema_version"] == 1, "schema_version")
    device = data.get("device")
    require(isinstance(device, dict) and device.get("name") == "muyu"
            and device.get("soc") == "SM8635", "device.name/soc")
    seen = set()
    require(isinstance(data.get("area"), list), "[[area]]")
    for a in data["area"]:
        require(isinstance(a, dict), "invalid area")
        key = a.get("id")
        require(isinstance(key, str) and re.fullmatch(r"[a-z][a-z0-9_-]*", key), f"id {key}")
        require(key not in seen, f"duplicate {key}")
        seen.add(key)
        status = a.get("status")
        require(status in ("unknown", "planned", "implemented", "host-verified", "device-verified",
                           "not-applicable", "upstream-verified"), f"{key} status")
        require(entries(a.get("next_action")), f"{key} next_action")
        for name in ("sources", "findings", "evidence", "paths"):
            if name in a:
                require(entries(a[name]), f"{key} {name}")
        for path in a.get("paths", []):
            require(not Path(path).is_absolute() and ".." not in Path(path).parts, f"{key} paths")
        if status.endswith("-verified") or status == "implemented":
            require(a.get("evidence") or (a.get("sources") and a.get("findings")), f"{key} evidence")
        if "verification_level" in a:
            require(status in a["verification_level"].split(" + "), f"{key} verification_level")
    for key in ("gpu_adreno735", "thermal_safety", "muyu_thermal_governor",
                "battery_charging_sm8635", "video_iris_sm8635"):
        require(key in seen, f"missing {key}")
    return len(seen)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("path", nargs="?", type=Path, default=Path(__file__).resolve().parents[1] / "porting.toml")
    args = parser.parse_args()
    try:
        print(validate(tomllib.loads(args.path.read_text())), "areas checked")
    except (OSError, ValueError) as error:
        parser.error(str(error))
