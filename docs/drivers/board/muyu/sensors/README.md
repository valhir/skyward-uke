# MuyuSensors (ADSP/SLPI Auto-Rotate, ALS & `kern.unixnu_als_diag`)

Opt-in (`muyu-sensors=1`, default `0`) native IOKit driver for the Xiaomi Pad 7 Pro (`muyu`, SM8635 / cliffs) sensor subsystem.

## DTB Ground Truth (`muyu-live-fdt.dtb`)

SM8635 has **no** separate `slpi_pas` remoteproc node; sensors run on the ADSP:

| Item | Value |
|---|---|
| Remoteproc | `adsp_pas: remoteproc-adsp@03000000` (`qcom,cliffs-adsp-pas`, `qcom,remote-pid = 2`, `lpass`) |
| Carveouts | `adspslpi_region@9d400000` (`0x4500000`, 69 MiB), `q6_adsp_dtb_region@a1900000` (`0x80000`, 512 KiB) |
| IPC infra | `cmd_db@81c60000`, `smem@81d00000`, `ipcc@406000` (ADSP client 3, SLPI self-ping client 4) |
| GLINK channels | `IPCRTR` (QRTR, `qcom,no-wake-svc = 0x190`), `fastrpcglink-apps-dsp` (FastRPC) |
| FastRPC CB | `qcom,msm_fastrpc_compute_cb12` (`pd-type = 2`, `adsprpc-smd`, SIDs `0x1005/0x1045`) |

## Diagnostics & Safety

- Default `muyu-sensors=0`: completely inert, zero wakeups, never blocks boot or `s2idle`.
- Read-only telemetry: `sysctl -n kern.unixnu_als_diag` (matches `UniXNU-sheng` `40f37b0` format; zero-poll, non-blocking).
- Fail-closed guard latches fault after repeated transport errors.
