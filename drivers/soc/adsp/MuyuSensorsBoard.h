/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Copyright (c) 2026 xiaomipad7pro-macos contributors. */
/* Board constants for Xiaomi Pad 7 Pro (muyu, SM8635 / cliffs) ADSP sensors PD
 * FastRPC reverse file service.
 *
 * Verified from live Android FDT (muyu-live-fdt-android.dts):
 *   qcom,msm_fastrpc_compute_cb12:
 *     pd-type = <0x02>;
 *     iommus = <0x129 0x1005 0x80 0x129 0x1045 0x20>;
 *     label = "adsprpc-smd";
 *   reserved-memory/cdsp_region@99900000:
 *     reg = <0x00 0x99900000 0x00 0x1400000>; (20 MiB, unused on macOS, in PianoExtraRam::kNever)
 *
 * Context bank ID placed in bits 39:32 of DMA addresses (待对照 muyu 实时 FDT/厂商模块核实;
 * Android DT omits explicit reg on compute_cb12 — default 5 matches stream 0x1005/0x1045
 * and may be overridden via boot-arg muyu-sensors-bank=N).
 */
#ifndef MUYU_SENSORS_BOARD_H
#define MUYU_SENSORS_BOARD_H

#define SL_PARTITION        "macos_esp"
#define SL_PATH             "EFI/DARWIN/muyu-sensors.pack"

#define PS_CONTEXT_BANK     5u
#define PS_STREAM_A         0x1005u
#define PS_STREAM_A_MASK    0x80u
#define PS_STREAM_B         0x1045u
#define PS_STREAM_B_MASK    0x20u

#define PS_SMMU_BASE        0x15000000ULL
#define PS_SMMU_BYTES       0x100000ULL

#define PS_CDSP_BASE        0x99900000ULL
#define PS_CDSP_BYTES       0x01400000ULL
#define PS_ARENA_DEFAULT    0x99900000ULL /* first 8 MiB of unused cdsp_region@99900000 (no-map, in PianoExtraRam::kNever) */

#define MUYU_ADSP_LIBRARY_PATH "/odm/lib/rfsa/adsp;/vendor/lib/rfsa/adsp/;/system/lib/rfsa/adsp;/system/vendor/lib/rfsa/adsp;/dsp"

#endif /* MUYU_SENSORS_BOARD_H */
