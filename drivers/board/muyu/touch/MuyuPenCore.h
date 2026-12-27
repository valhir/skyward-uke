/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Pure-C11 Xiaomi Focus Pen model & Digitizer state machine for muyu (SM8635).
 *
 * Hardware parameters verified live on Android (Z64, ~/muyu-inputs/android-z64/pen/):
 *   - Touch IC: Novatek NT36532 (nvt_pid:0x5981), 240 Hz (~4.1 ms) stylus report rate
 *   - NVTCapacitivePenM80p: ABS_X 0..21359, ABS_Y 0..31999, PRESSURE 0..8191,
 *                           TILT_X/Y -60..60 deg, DISTANCE 0..1, BTN_DIGI, BTN_TOUCH
 *   - NVTCapacitivePenP81c: PRESSURE 0..16383, ABS_BRAKE 0..360
 *   - Live NT36532 enable commands observed in dmesg:
 *       nvt_set_extend_custom_cmd(sub_cmd=0x19, value=1)
 *       nvt_set_extend_custom_cmd(sub_cmd=0x01, value=2)
 *   - BLE side (Xiaomi Focus Pen): standard HID-over-GATT (0x1812) + Battery (0x180F)
 *       Side button scan codes: 0x07004b (PageUp), 0x07004e (PageDown), 0x07006e (F19)
 *   - Wireless charging (pmic_glink:qcom,battery_charger):
 *       PEN_HALL3, PEN_HALL4, REVERSE_PEN_CHG_STATE, PEN_PLACE_ERR, PEN_SOC
 *
 * NOTE: Raw NT36532 SPI stylus packet byte offsets remain
 * 待对照 muyu 实时 FDT/厂商模块核实 until captured under macOS MuyuTouch. */
#ifndef MUYU_PEN_CORE_H
#define MUYU_PEN_CORE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Live-verified axis bounds (NVTCapacitivePenM80p / P81c). */
#define MUYU_PEN_X_MAX              21359u
#define MUYU_PEN_Y_MAX              31999u
#define MUYU_PEN_PRESSURE_M80P_MAX  8191u
#define MUYU_PEN_PRESSURE_P81C_MAX  16383u
#define MUYU_PEN_TILT_MIN_DEG       (-60)
#define MUYU_PEN_TILT_MAX_DEG       60
#define MUYU_PEN_BRAKE_MAX_DEG      360u

/* Live-observed NT36532 extend custom command pairs (dmesg Z64). */
#define MUYU_PEN_NVT_SUBCMD_MODE_A  0x19u
#define MUYU_PEN_NVT_VAL_MODE_A     1u
#define MUYU_PEN_NVT_SUBCMD_MODE_B  0x01u
#define MUYU_PEN_NVT_VAL_MODE_B     2u

/* Live-verified Xiaomi Focus Pen BLE HID consumer/keyboard scan codes (page 0x07). */
#define MUYU_PEN_BLE_SCAN_PAGEUP    0x07004bu
#define MUYU_PEN_BLE_SCAN_PAGEDOWN  0x07004eu
#define MUYU_PEN_BLE_SCAN_F19       0x07006eu

/* Default palm-suppression tail after the pen leaves proximity (ms). */
#define MUYU_PEN_PALM_TAIL_MS       250u

/* Opt-in boot-arg name (default 0 until raw NT36532 SPI stylus frames are verified). */
#define MUYU_PEN_BOOT_ARG           "muyu-pen"

typedef enum {
    MUYU_PEN_MODEL_M80P = 0,
    MUYU_PEN_MODEL_P81C = 1,
} MuyuPenModel;

typedef struct {
    uint32_t raw_x;
    uint32_t raw_y;
    uint32_t raw_pressure;
    int32_t  tilt_x_deg;
    int32_t  tilt_y_deg;
    uint32_t brake_deg;
    uint8_t  in_range;
    uint8_t  tip_down;
    uint8_t  distance;
    MuyuPenModel model;
} MuyuPenRawSample;

typedef struct {
    uint16_t x_norm;        /* 0..32767 normalized Digitizer X */
    uint16_t y_norm;        /* 0..32767 normalized Digitizer Y */
    uint16_t pressure_norm; /* 0..32767 normalized tip pressure */
    int8_t   tilt_x_deg;    /* -60..60 */
    int8_t   tilt_y_deg;    /* -60..60 */
    uint8_t  in_range;      /* 1 = hovering or touching */
    uint8_t  tip_switch;    /* 1 = touching (pressure > 0 or tip_down) */
} MuyuPenHidReport;

typedef struct {
    uint64_t last_in_range_ms;
    uint8_t  ever_seen;
    uint8_t  active;
} MuyuPenPalmState;

typedef enum {
    MUYU_PEN_CHG_DETACHED  = 0,
    MUYU_PEN_CHG_ATTACHED  = 1,
    MUYU_PEN_CHG_MISALIGNED = 2,
    MUYU_PEN_CHG_CHARGING  = 3,
} MuyuPenChargeStatus;

typedef struct {
    uint8_t  hall3;
    uint8_t  hall4;
    uint8_t  place_err;
    uint8_t  soc_raw;       /* 0..100, or 255 = unknown/unreported */
    uint32_t reverse_state; /* firmware REVERSE_PEN_CHG_STATE */
} MuyuPenChargeSnapshot;

static inline uint16_t muyu_pen_scale_u16(uint32_t val, uint32_t max_val)
{
    if (max_val == 0u) return 0u;
    if (val >= max_val) return 32767u;
    return (uint16_t)(((uint64_t)val * 32767ull + (uint64_t)(max_val / 2u)) / (uint64_t)max_val);
}

static inline int8_t muyu_pen_clamp_tilt(int32_t deg)
{
    if (deg < MUYU_PEN_TILT_MIN_DEG) return (int8_t)MUYU_PEN_TILT_MIN_DEG;
    if (deg > MUYU_PEN_TILT_MAX_DEG) return (int8_t)MUYU_PEN_TILT_MAX_DEG;
    return (int8_t)deg;
}

static inline int muyu_pen_normalize(const MuyuPenRawSample *in, MuyuPenHidReport *out)
{
    if (!in || !out) return -1;
    const uint32_t p_max = (in->model == MUYU_PEN_MODEL_P81C)
                               ? MUYU_PEN_PRESSURE_P81C_MAX
                               : MUYU_PEN_PRESSURE_M80P_MAX;
    const uint8_t active = (in->in_range || in->tip_down) ? 1u : 0u;
    const uint8_t tip = (in->tip_down && in->distance == 0u) ? 1u : 0u;
    out->x_norm = muyu_pen_scale_u16(in->raw_x, MUYU_PEN_X_MAX);
    out->y_norm = muyu_pen_scale_u16(in->raw_y, MUYU_PEN_Y_MAX);
    out->pressure_norm = tip ? muyu_pen_scale_u16(in->raw_pressure, p_max) : 0u;
    out->tilt_x_deg = muyu_pen_clamp_tilt(in->tilt_x_deg);
    out->tilt_y_deg = muyu_pen_clamp_tilt(in->tilt_y_deg);
    out->in_range = active;
    out->tip_switch = tip;
    return 0;
}

static inline void muyu_pen_palm_update(MuyuPenPalmState *st, uint8_t pen_active, uint64_t now_ms)
{
    if (!st) return;
    st->active = pen_active ? 1u : 0u;
    if (pen_active) {
        st->ever_seen = 1u;
        st->last_in_range_ms = now_ms;
    }
}

/* Returns 1 when finger touch contacts should be suppressed to prevent palm jitter. */
static inline int muyu_pen_should_suppress_finger(const MuyuPenPalmState *st,
                                                  uint64_t now_ms, uint32_t tail_ms)
{
    if (!st) return 0;
    if (st->active) return 1;
    if (!st->ever_seen || now_ms < st->last_in_range_ms) return 0;
    return (now_ms - st->last_in_range_ms) < (uint64_t)tail_ms ? 1 : 0;
}

static inline MuyuPenChargeStatus muyu_pen_classify_charge(const MuyuPenChargeSnapshot *s)
{
    if (!s || (!s->hall3 && !s->hall4)) return MUYU_PEN_CHG_DETACHED;
    if (s->place_err) return MUYU_PEN_CHG_MISALIGNED;
    /* Observed live on Android Z64: state 4->2 during active attachment/charging.
     * Exact firmware enum semantics 待对照 muyu 实时 FDT/厂商模块核实. */
    if (s->reverse_state != 0u) return MUYU_PEN_CHG_CHARGING;
    return MUYU_PEN_CHG_ATTACHED;
}

static inline int muyu_pen_soc_valid(uint8_t soc_raw)
{
    return soc_raw <= 100u ? 1 : 0;
}

#ifdef __cplusplus
}
#endif

#endif /* MUYU_PEN_CORE_H */
