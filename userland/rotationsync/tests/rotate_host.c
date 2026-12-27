/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* ASan + UBSan host unit tests for muyu-rotate (MuyuRotateCore.h). */
#include <math.h>
#include <stdint.h>
#include <stdio.h>

#include "MuyuRotateCore.h"

static int g_failures = 0;

#define CHECK(expr)                                                            \
    do {                                                                       \
        if (!(expr)) {                                                         \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);    \
            ++g_failures;                                                      \
        }                                                                      \
    } while (0)

static void test_orient_mapping(void)
{
    /* Native MuyuSensors 4-way orientation map */
    CHECK(muyu_rotate_orient_to_deg(MUYU_ROTATE_ORIENT_TOP, MUYU_ROTATE_MAP_MUYU, 0u) == 0);
    CHECK(muyu_rotate_orient_to_deg(MUYU_ROTATE_ORIENT_RIGHT, MUYU_ROTATE_MAP_MUYU, 0u) == 90);
    CHECK(muyu_rotate_orient_to_deg(MUYU_ROTATE_ORIENT_BOTTOM, MUYU_ROTATE_MAP_MUYU, 0u) == 180);
    CHECK(muyu_rotate_orient_to_deg(MUYU_ROTATE_ORIENT_LEFT, MUYU_ROTATE_MAP_MUYU, 0u) == 270);
    CHECK(muyu_rotate_orient_to_deg(MUYU_ROTATE_ORIENT_NONE, MUYU_ROTATE_MAP_MUYU, 0u) == -1);
    CHECK(muyu_rotate_orient_to_deg(MUYU_ROTATE_ORIENT_FLAT, MUYU_ROTATE_MAP_MUYU, 0u) == -1);
    CHECK(muyu_rotate_orient_to_deg(99u, MUYU_ROTATE_MAP_MUYU, 0u) == -1);

    /* Calibration offsets wrap cleanly mod 360 */
    CHECK(muyu_rotate_orient_to_deg(MUYU_ROTATE_ORIENT_TOP, MUYU_ROTATE_MAP_MUYU, 90u) == 90);
    CHECK(muyu_rotate_orient_to_deg(MUYU_ROTATE_ORIENT_LEFT, MUYU_ROTATE_MAP_MUYU, 90u) == 0);
    CHECK(muyu_rotate_orient_to_deg(MUYU_ROTATE_ORIENT_RIGHT, MUYU_ROTATE_MAP_MUYU, 180u) == 270);
    CHECK(muyu_rotate_orient_to_deg(MUYU_ROTATE_ORIENT_BOTTOM, MUYU_ROTATE_MAP_MUYU, 270u) == 90);
    /* Invalid offset falls back safely to 0 */
    CHECK(muyu_rotate_orient_to_deg(MUYU_ROTATE_ORIENT_RIGHT, MUYU_ROTATE_MAP_MUYU, 45u) == 90);

    /* Uke compatibility map (TongHuaQWQ/macOS-ForUke) */
    CHECK(muyu_rotate_orient_to_deg(3u, MUYU_ROTATE_MAP_UKE, 0u) == 0);
    CHECK(muyu_rotate_orient_to_deg(4u, MUYU_ROTATE_MAP_UKE, 0u) == 180);
    CHECK(muyu_rotate_orient_to_deg(1u, MUYU_ROTATE_MAP_UKE, 0u) == 90);
    CHECK(muyu_rotate_orient_to_deg(2u, MUYU_ROTATE_MAP_UKE, 0u) == 270);
    CHECK(muyu_rotate_orient_to_deg(0u, MUYU_ROTATE_MAP_UKE, 0u) == -1);
    CHECK(muyu_rotate_orient_to_deg(5u, MUYU_ROTATE_MAP_UKE, 0u) == -1);
    CHECK(muyu_rotate_orient_to_deg(6u, MUYU_ROTATE_MAP_UKE, 0u) == -1);
}

static void test_degree_normalization(void)
{
    CHECK(muyu_rotate_valid_deg(0));
    CHECK(muyu_rotate_valid_deg(90));
    CHECK(muyu_rotate_valid_deg(180));
    CHECK(muyu_rotate_valid_deg(270));
    CHECK(!muyu_rotate_valid_deg(-90));
    CHECK(!muyu_rotate_valid_deg(45));
    CHECK(!muyu_rotate_valid_deg(360));

    CHECK(muyu_rotate_normalize_deg(0.0) == 0u);
    CHECK(muyu_rotate_normalize_deg(89.6) == 90u);
    CHECK(muyu_rotate_normalize_deg(180.2) == 180u);
    CHECK(muyu_rotate_normalize_deg(270.4) == 270u);
    CHECK(muyu_rotate_normalize_deg(360.0) == 0u);
    CHECK(muyu_rotate_normalize_deg(-90.0) == 270u);
    CHECK(muyu_rotate_normalize_deg(45.0) == 0u);
    CHECK(muyu_rotate_normalize_deg((double)NAN) == 0u);
    CHECK(muyu_rotate_normalize_deg((double)INFINITY) == 0u);
    CHECK(muyu_rotate_normalize_deg(-(double)INFINITY) == 0u);
    CHECK(muyu_rotate_normalize_deg(1e12) == 0u);
    CHECK(muyu_rotate_normalize_deg(-1e12) == 0u);
}

static void test_debounce_cooldown_and_lock(void)
{
    MuyuRotateConfig cfg;
    MuyuRotateState st;
    muyu_rotate_config_init(&cfg);
    muyu_rotate_state_init(&st);

    uint32_t target = 999u;
    /* Current 0 deg, sensor reports TOP (0 deg) -> no-op */
    CHECK(!muyu_rotate_step(&st, &cfg, 0u, MUYU_ROTATE_ORIENT_TOP, 0, 1000u, &target));

    /* Rotate to RIGHT (90 deg): first sample arms dwell timer (100 ms) */
    CHECK(!muyu_rotate_step(&st, &cfg, 0u, MUYU_ROTATE_ORIENT_RIGHT, 0, 1000u, &target));
    CHECK(st.pending_deg == 90);
    /* Still inside 100 ms dwell -> wait */
    CHECK(!muyu_rotate_step(&st, &cfg, 0u, MUYU_ROTATE_ORIENT_RIGHT, 0, 1099u, &target));
    /* At 100 ms dwell -> triggers 90 deg */
    CHECK(muyu_rotate_step(&st, &cfg, 0u, MUYU_ROTATE_ORIENT_RIGHT, 0, 1100u, &target));
    CHECK(target == 90u);
    muyu_rotate_commit(&st, 1100u);
    CHECK(st.pending_deg == -1 && st.has_changed == 1u);

    /* Cooldown (600 ms): immediately flipping to BOTTOM (180 deg) must wait until 1700 ms */
    CHECK(!muyu_rotate_step(&st, &cfg, 90u, MUYU_ROTATE_ORIENT_BOTTOM, 0, 1200u, &target));
    CHECK(!muyu_rotate_step(&st, &cfg, 90u, MUYU_ROTATE_ORIENT_BOTTOM, 0, 1350u, &target));
    CHECK(!muyu_rotate_step(&st, &cfg, 90u, MUYU_ROTATE_ORIENT_BOTTOM, 0, 1699u, &target));
    CHECK(muyu_rotate_step(&st, &cfg, 90u, MUYU_ROTATE_ORIENT_BOTTOM, 0, 1700u, &target));
    CHECK(target == 180u);
    muyu_rotate_commit(&st, 1700u);

    /* Flat pose cancels pending candidate */
    CHECK(!muyu_rotate_step(&st, &cfg, 180u, MUYU_ROTATE_ORIENT_LEFT, 0, 3000u, &target));
    CHECK(st.pending_deg == 270);
    CHECK(!muyu_rotate_step(&st, &cfg, 180u, MUYU_ROTATE_ORIENT_FLAT, 0, 3050u, &target));
    CHECK(st.pending_deg == -1);

    /* Lock file suppresses rotation and clears pending state */
    CHECK(!muyu_rotate_step(&st, &cfg, 180u, MUYU_ROTATE_ORIENT_LEFT, 0, 4000u, &target));
    CHECK(st.pending_deg == 270);
    CHECK(!muyu_rotate_step(&st, &cfg, 180u, MUYU_ROTATE_ORIENT_LEFT, 1, 4500u, &target));
    CHECK(st.pending_deg == -1);

    /* Unlock resumes cleanly and completes full 4-way cycle to 270 -> 0 */
    CHECK(!muyu_rotate_step(&st, &cfg, 180u, MUYU_ROTATE_ORIENT_LEFT, 0, 5000u, &target));
    CHECK(muyu_rotate_step(&st, &cfg, 180u, MUYU_ROTATE_ORIENT_LEFT, 0, 5100u, &target));
    CHECK(target == 270u);
    muyu_rotate_commit(&st, 5100u);

    CHECK(!muyu_rotate_step(&st, &cfg, 270u, MUYU_ROTATE_ORIENT_TOP, 0, 6000u, &target));
    CHECK(muyu_rotate_step(&st, &cfg, 270u, MUYU_ROTATE_ORIENT_TOP, 0, 6100u, &target));
    CHECK(target == 0u);
    muyu_rotate_commit(&st, 6100u);

    /* Zero dwell triggers immediately when cooldown elapsed */
    cfg.dwell_ms = 0u;
    CHECK(muyu_rotate_step(&st, &cfg, 0u, MUYU_ROTATE_ORIENT_RIGHT, 0, 7000u, &target));
    CHECK(target == 90u);
}

static void test_parsers_and_clamps(void)
{
    uint32_t v = 0u;
    CHECK(muyu_rotate_parse_u32("100", &v) && v == 100u);
    CHECK(!muyu_rotate_parse_u32("-1", &v));
    CHECK(!muyu_rotate_parse_u32("12abc", &v));
    CHECK(!muyu_rotate_parse_u32("", &v));

    CHECK(muyu_rotate_parse_deg("0", &v) && v == 0u);
    CHECK(muyu_rotate_parse_deg("90", &v) && v == 90u);
    CHECK(muyu_rotate_parse_deg("180", &v) && v == 180u);
    CHECK(muyu_rotate_parse_deg("270", &v) && v == 270u);
    CHECK(!muyu_rotate_parse_deg("45", &v));
    CHECK(!muyu_rotate_parse_deg("360", &v));

    MuyuRotateOrientMap m = MUYU_ROTATE_MAP_MUYU;
    CHECK(muyu_rotate_parse_map("muyu", &m) && m == MUYU_ROTATE_MAP_MUYU);
    CHECK(muyu_rotate_parse_map("uke", &m) && m == MUYU_ROTATE_MAP_UKE);
    CHECK(!muyu_rotate_parse_map("invalid", &m));

    CHECK(MUYU_ROTATE_DEFAULT_POLL_MS == 250u);
    CHECK(muyu_rotate_clamp_poll_ms(1u) == MUYU_ROTATE_MIN_POLL_MS);
    CHECK(muyu_rotate_clamp_poll_ms(99999u) == MUYU_ROTATE_MAX_POLL_MS);
    CHECK(muyu_rotate_clamp_dwell_ms(99999u) == MUYU_ROTATE_MAX_DWELL_MS);
    CHECK(muyu_rotate_clamp_cooldown_ms(99999u) == MUYU_ROTATE_MAX_COOLDOWN_MS);
    CHECK(muyu_rotate_effective_poll_ms(250u, 0, 1) == 250u);
    CHECK(muyu_rotate_effective_poll_ms(250u, 1, 1) == MUYU_ROTATE_SLEEP_POLL_MS);
    CHECK(muyu_rotate_effective_poll_ms(250u, 0, 0) == MUYU_ROTATE_NO_SENSOR_POLL_MS);
}

static void test_lock_combine(void)
{
    CHECK(strcmp(MUYU_ROTATE_PREFS_DOMAIN, "org.muyu.rotate") == 0);
    CHECK(strcmp(MUYU_ROTATE_PREFS_LOCK_KEY, "Locked") == 0);
    CHECK(strcmp(MUYU_ROTATE_PREFS_NOTIFY, "org.muyu.rotate.prefs") == 0);
    CHECK(muyu_rotate_is_locked(0, 0) == 0);
    CHECK(muyu_rotate_is_locked(1, 0) == 1);
    CHECK(muyu_rotate_is_locked(0, 1) == 1);
    CHECK(muyu_rotate_is_locked(1, 1) == 1);
}

int main(void)
{
    test_orient_mapping();
    test_degree_normalization();
    test_debounce_cooldown_and_lock();
    test_parsers_and_clamps();
    test_lock_combine();
    if (g_failures == 0) {
        printf("PASS: muyu-rotate host tests (all checks passed)\n");
        return 0;
    }
    fprintf(stderr, "FAIL: %d check(s) failed\n", g_failures);
    return 1;
}
