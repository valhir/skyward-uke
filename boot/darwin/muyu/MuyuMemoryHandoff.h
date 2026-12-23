// SPDX-License-Identifier: BSD-2-Clause-Patent
// Freestanding SM8635 (muyu) dynamic FDT memory handoff, safe static fallback,
// ADT /chosen updater, and board reserved-region invariant checks.
//
// Pure C11 with no heap allocation, no libc headers, and no EDK II headers.
#ifndef MUYU_MEMORY_HANDOFF_H
#define MUYU_MEMORY_HANDOFF_H

#include "MuyuMemoryFdt.h"

#ifndef MUYU_DYNAMIC_MEMORY_ENABLED
#define MUYU_DYNAMIC_MEMORY_ENABLED 1
#endif

#ifndef MUYU_DYNAMIC_MEMORY_ALLOW_STATIC_FALLBACK
#define MUYU_DYNAMIC_MEMORY_ALLOW_STATIC_FALLBACK 1
#endif

// Expected split of the 4 MiB retained region at 0xA7000000 in boards/muyu/muyu.dts.
#define MUYU_EXPECTED_RAMOOPS_BASE 0xA7000000ULL
#define MUYU_EXPECTED_RAMOOPS_SIZE 0x00100000ULL
#define MUYU_EXPECTED_UEFI_FD_BASE 0xA7100000ULL
#define MUYU_EXPECTED_UEFI_FD_SIZE 0x00300000ULL

#define MUYU_ADT_OUTSIDE_BYTES (MM_MAX_OUTSIDE * 16U)
#define MUYU_ADT_MAX_DEPTH     64U
#define MUYU_SIZE_NONE         (~(mm_size)0)

struct muyu_mem_run {
    mm_u64 base;
    mm_u64 size;
};

enum muyu_mem_fallback_policy {
    MUYU_MEM_FALLBACK_NONE = 0,          // Strict fail-closed: never fall back to static.
    MUYU_MEM_FALLBACK_PRE_INJECTED = 1,  // Default: fall back only on missing or pre-injected FDT.
    MUYU_MEM_FALLBACK_PARSE = 2,         // Also fall back on non-safety parse errors (never OOB/overflow/conflict).
};

enum muyu_mem_decision {
    MUYU_MEM_DECISION_DYNAMIC_OK = 0,
    MUYU_MEM_DECISION_FALLBACK_DISABLED,
    MUYU_MEM_DECISION_FALLBACK_NO_FDT,
    MUYU_MEM_DECISION_FALLBACK_PRE_INJECTED,
    MUYU_MEM_DECISION_FALLBACK_PARSE_FAILED,
    MUYU_MEM_DECISION_FALLBACK_SPAN_MISMATCH,
    MUYU_MEM_DECISION_FAIL_PARSE_CLOSED,
    MUYU_MEM_DECISION_FAIL_BOARD_RSV,
    MUYU_MEM_DECISION_FAIL_FD_PLAN,
    MUYU_MEM_DECISION_FAIL_RAM_MISMATCH,
    MUYU_MEM_DECISION_FAIL_SPAN_MISMATCH,
    MUYU_MEM_DECISION_FAIL_ADT_INVALID,
    MUYU_MEM_DECISION_FAIL_ADT_SPACE,
};

struct muyu_mem_diag {
    enum muyu_mem_decision decision;
    enum mm_status parse_status;
    mm_u32 dynamic_ok;
    mm_u32 rejected_pre_injected;
    mm_u32 parse_failed;
    mm_u32 fallback_static;
    mm_u32 fail_closed;
    mm_u32 ramoops_covered;
    mm_u32 ramoops_appended;
    mm_u32 span_mismatch;
    mm_u64 span_dyn;
    mm_u64 span_static;
    mm_u64 span_adt;
    char reason[96];
};

struct muyu_mem_config {
    int dynamic_enabled;
    enum muyu_mem_fallback_policy fallback_policy;
    int has_fdt;
    const void *fdt;
    mm_size fdt_cap;
    const struct mm_range *board_reserved;
    mm_u32 board_reserved_count;
    mm_u32 parse_flags;
    // Optional UEFI MemoryMapLib base rows for full FD planning (NULL when caller does not own base rows).
    const struct mm_base_region *base_regions;
    mm_u32 base_count;
    mm_u32 max_fd_rows;
    mm_u64 ramoops_start;
    mm_u64 ramoops_end;
    // Optional expected XNU_RAM base; when ram_region_size != 0, dynamic main_base must match.
    mm_u64 ram_region_base;
    mm_u64 ram_region_size;
    // Optional ADT /chosen/darwinboot-memory-size used to arbitrate main_span mismatches (0 if absent).
    mm_u64 adt_window_size;
    // Static build tables used for safe fallback and to exclude firmware-fixed low ranges.
    const struct muyu_mem_run *static_outside;
    mm_u32 static_outside_count;
    const struct muyu_mem_run *static_eligible;
    mm_u32 static_eligible_count;
    mm_u64 static_main_base;
    mm_u64 static_main_span;
    mm_u64 static_main_usable;
};

struct muyu_mem_selection {
    mm_u8 use_dynamic;
    mm_u64 main_base;
    mm_u64 main_span;
    mm_u64 main_usable;
    struct mm_memory_layout layout;
    struct mm_range eligible[MM_MAX_OUTSIDE];
    mm_u32 eligible_count;
    struct muyu_mem_diag diag;
};

struct muyu_adt_scan {
    mm_size ramdisk_off;
    mm_size trust_off;
    mm_size addon_off;
    mm_size policy_off;
    mm_u64 window_size;
    mm_u8 keep_packed;
};

const char *muyu_mem_decision_string(enum muyu_mem_decision decision);

int muyu_mem_is_pre_injected_error(enum mm_status status);
int muyu_mem_is_always_fail_closed_error(enum mm_status status);

// Validates that board_reserved entries are non-empty, page-aligned, non-overlapping,
// and explicitly retain both the 1 MiB ramoops and 3 MiB uefi-fd windows without overlap.
int muyu_mem_validate_board_reserved(
    const struct mm_range *board_reserved,
    mm_u32 count,
    mm_u64 ramoops_base,
    mm_u64 ramoops_size,
    mm_u64 uefi_fd_base,
    mm_u64 uefi_fd_size);

// Subtracts (static_outside \ static_eligible) union board_reserved from layout->outside.
// Fails closed on overflow, misalignment, capacity overrun, or board reservation overlap.
int muyu_mem_compute_dynamic_eligible(
    const struct mm_memory_layout *layout,
    const struct muyu_mem_run *static_outside,
    mm_u32 static_outside_count,
    const struct muyu_mem_run *static_eligible,
    mm_u32 static_eligible_count,
    const struct mm_range *board_reserved,
    mm_u32 board_reserved_count,
    struct mm_range *out,
    mm_u32 out_cap,
    mm_u32 *out_count);

// Selects dynamic FDT memory layout (preferred) or safe fail-closed static fallback.
// Returns 1 when a usable selection (dynamic or permitted fallback) is ready in *out;
// returns 0 when failing closed (out->diag still records decision, parse_status, and counters).
int muyu_mem_select(
    const struct muyu_mem_config *cfg,
    struct mm_fd_plan *fd_plan_out,
    struct muyu_mem_selection *out);

// Replaces (or inserts when missing) a property on ADT /chosen.
// Leaves tree and *tlen completely untouched on failure.
int muyu_adt_set_chosen_property(
    mm_u8 *tree,
    mm_size *tlen,
    mm_size cap,
    const char *key,
    const mm_u8 *val,
    mm_size vlen);

// Updates existing /chosen dynamic memory properties in place/expanded from layout.
// Required properties: darwinboot-dram-banks, darwinboot-memory-size,
// darwinboot-memory-excluded, darwinboot-memory-outside (2048 bytes).
// Optional properties (updated only if present): dram-base, dram-size.
// Pre-checks total capacity and updates shrink/same-size before grow so failure leaves tree untouched.
int muyu_mem_patch_adt_chosen(
    mm_u8 *tree,
    mm_size *tlen,
    mm_size cap,
    const struct mm_memory_layout *layout,
    mm_size *outside_off_out,
    enum muyu_mem_decision *err_out);

// Validates the complete ADT structure and extracts memory-map offsets and window size
// (>= 256 MiB, <= 64 GiB, 4 KiB-aligned) instead of a build-time static MAIN_SPAN constant.
int muyu_mem_rescan_adt(
    const mm_u8 *tree,
    mm_size tree_bytes,
    struct muyu_adt_scan *scan_out);

#define MUYU_EXTRA_RAM_RECORD_BYTES 24U
#define MUYU_EXTRA_RAM_MAX_RUNS     16U

// Emits /chosen/piano-extra-ram as 24-byte LE records {base u64, size u64, bank u32, use u32}
// matching drivers/soc/gpu/include/PianoExtraRam.h kAllowed[] for 12 GB muyu (1,630 MiB total).
// Any run overlapping [xnu_base, xnu_base + xnu_size), board_reserved[], or probed_reserved[] is excluded.
int muyu_mem_emit_extra_ram_checked(
    mm_u8 *tree,
    mm_size *tlen,
    mm_size cap,
    mm_u64 xnu_base,
    mm_u64 xnu_size,
    const struct mm_range *board_reserved,
    mm_u32 board_reserved_count,
    const struct mm_range *probed_reserved,
    mm_u32 probed_reserved_count,
    mm_u32 *emitted_out);

int muyu_mem_emit_extra_ram(
    mm_u8 *tree,
    mm_size *tlen,
    mm_size cap,
    mm_u64 xnu_base,
    mm_u64 xnu_size,
    const struct mm_range *board_reserved,
    mm_u32 board_reserved_count,
    mm_u32 *emitted_out);

#endif
