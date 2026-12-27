# muyu-lab Device Agent

Launchd-managed device agent providing JSON-returning lab automation commands
for `xiaomipad7pro-macos`.

## Provenance / References

- `UniXNU-sheng`: `scripts/macos-lab/agent.sh`, `scripts/macos-lab/daemon.sh` (commit `b33607a`)
- `UniXNU`: `local-tools/ocr-frames.swift`, `local-tools/record-build-provenance.py` (commit `733ec93`)
- Existing bench suite: `tools/bench/run.sh`, `tools/bench/run-auto-drag.sh`, `tools/bench/serialization.py`

## Files

- `muyu-lab` — main JSON-returning CLI (`deploy`, `delta`, `health`, `bench`, `soak`, `power`, `ui-smoke`, `daemon`)
- `delta.py` — host-side 4 KB chunk gzipped binary delta generator and verifier (device-side `--delta` apply uses only `/usr/bin/gunzip`, `/usr/bin/perl`, `/usr/bin/shasum`, `/bin/cp`, `/bin/mv`, no Python 3 required)
- `ocr-frames.swift` — Vision OCR helper ported from UniXNU with `--json` output mode
- `verdict.py` — host verdict & boot-mode resolution helper used by `tools/iterate.sh`
- `com.muyu.lab.plist` — `LaunchDaemon` definition storing state under `/private/var/db/muyu-lab`
- `install.sh` — idempotent installer/uninstaller (`--dry-run`, `--prefix`, `--uninstall`)

## Commands

```sh
muyu-lab delta generate base.BIN target.BIN patch.delta.gz [--block-size 4096]
muyu-lab deploy --delta /path/to/patch.delta.gz --expect-sha256 <sha256> [--boot-bin /path/to/BOOT.BIN] [--esp-mount /Volumes/MACOS_ESP] [--dry-run]
muyu-lab deploy --boot-bin /path/to/BOOT.BIN [--config-plist /path/to/config.plist] [--esp-dev /dev/diskXsY] [--dry-run]
muyu-lab health
muyu-lab bench --mode local|remote --tag iter-001 --rounds 3 [--dry-run]
muyu-lab soak --duration 1800 --interval 15 --max-soc-c 80 --workload drag|testufo|safari|resize|idle|custom
muyu-lab power --samples 10 --interval 1
muyu-lab ui-smoke [--image /path/to/screen.png] [--fast]
```

## Thermal Safety

`soak` enforces an immediate abort if SoC temperature reaches or exceeds
`--max-soc-c` (default `80.0` °C), terminating any spawned workload process
before emitting JSON with `"ok": false, "aborted": true`.
