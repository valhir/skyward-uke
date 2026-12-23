/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * Host unit tests for SM8635 s2idle power-down opt-in policy
 * (osfmk/arm64/piano_s2idle_policy.h from local/muyu-sm8635-s2idle-pd.patch).
 *
 * Tests directly against the patched piano_pm_policy.h + piano_s2idle_policy.h
 * headers passed via -I<dir>.
 *
 * Build & run:
 *   cc -std=c11 -Wall -Wextra -Werror -Wpedantic -Wshadow -Wconversion \
 *      -fsanitize=address,undefined -I<patched-arm64-dir> \
 *      tests/kernel/test_piano_s2idle_pd.c -o /tmp/test_piano_s2idle_pd \
 *      && /tmp/test_piano_s2idle_pd
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "piano_s2idle_policy.h"

/* Non-PD reference table (e.g., retention-only platform) to verify prefix logic. */
static const struct piano_pm_state k_ret_states[PIANO_PM_LEVELS] = {
	{ "wfi",      0x00000000u, 0,    0,    0 },
	{ "ret",      0x00000004u, 93,   129,  560 },
	{ "cl5",      0x01000054u, 2150, 1983, 9144 },
	{ "ss3",      0x0200c354u, 2800, 4400, 10150 },
	{ "cx-ret",   0x0200c355u, 2800, 4400, 10150 },
	{ "llcc-off", 0x0200c356u, 2800, 4400, 10150 },
};

/* Mixed table: level 1 retention, levels 2..5 power-down. */
static const struct piano_pm_state k_mixed_states[PIANO_PM_LEVELS] = {
	{ "wfi",      0x00000000u, 0,    0,    0 },
	{ "ret",      0x00000004u, 100,  150,  600 },
	{ "rail-pc",  0x40000004u, 550,  1200, 6700 },
	{ "l3-off",   0x41000044u, 750,  2350, 9144 },
	{ "cx-ret",   0x41001344u, 1561, 2801, 8550 },
	{ "llcc-off", 0x4100b344u, 2800, 4400, 10150 },
};

static void
test_default_off_clamps_sm8635_to_wfi(void)
{
	/* SM8635: pc, rail-pc, l3-off, cx-ret, llcc-off all carry PIANO_PM_POWER_DOWN (bit 30). */
	assert(PIANO_PM_LEVELS == 6);
	for (uint32_t i = 1u; i < PIANO_PM_LEVELS; i++) {
		assert((piano_pm_states_e[i].param & PIANO_PM_POWER_DOWN) != 0u);
		assert((piano_pm_states_p[i].param & PIANO_PM_POWER_DOWN) != 0u);
		assert((piano_pm_states_prime[i].param & PIANO_PM_POWER_DOWN) != 0u);
	}
	assert(piano_pm_states_e[4].param == 0x41001344u);
	assert(piano_pm_states_e[4].entry_us == 1561u && piano_pm_states_e[4].exit_us == 2801u &&
	    piano_pm_states_e[4].residency_us == 8550u);
	assert(piano_pm_states_e[5].param == 0x4100b344u);
	assert(piano_pm_states_e[5].entry_us == 2800u && piano_pm_states_e[5].exit_us == 4400u &&
	    piano_pm_states_e[5].residency_us == 10150u);
	assert(piano_pm_states_prime[1].entry_us == 450u && piano_pm_states_prime[1].exit_us == 1200u &&
	    piano_pm_states_prime[1].residency_us == 6230u);
	assert(piano_pm_states_prime[2].entry_us == 500u && piano_pm_states_prime[2].exit_us == 1350u &&
	    piano_pm_states_prime[2].residency_us == 7480u);

	/* piano-sleep-pd=0 MUST stay clamped at level 0 for every requested state. */
	for (uint32_t req = 0u; req <= 5u; req++) {
		assert(piano_s2idle_resolve_level(req, false, true, true, true,
		    piano_pm_states_e, piano_pm_states_p) == 0u);
		assert(piano_s2idle_resolve_level(req, false, false, true, true,
		    piano_pm_states_e, piano_pm_states_p) == 0u);
	}

	/* Non-PD retention platform still reaches full allowed depth with pd=0. */
	assert(piano_s2idle_resolve_level(3u, false, true, true, true,
	    k_ret_states, k_ret_states) == 3u);
	assert(piano_s2idle_resolve_level(3u, false, false, true, true,
	    k_ret_states, k_ret_states) == 2u);

	/* Mixed platform with pd=0 stops at the shallow non-PD prefix (level 1). */
	assert(piano_s2idle_resolve_level(3u, false, true, true, true,
	    k_mixed_states, k_mixed_states) == 1u);
}

static void
test_pd_enabled_allows_states_with_llcc_gate(void)
{
	/* pd=1 allows 0, 1 (pc), and 2 (rail-pc) regardless of LLCC reservation. */
	assert(piano_s2idle_resolve_level(0u, true, false, true, true,
	    piano_pm_states_e, piano_pm_states_p) == 0u);
	assert(piano_s2idle_resolve_level(1u, true, false, true, true,
	    piano_pm_states_e, piano_pm_states_p) == 1u);
	assert(piano_s2idle_resolve_level(2u, true, false, true, true,
	    piano_pm_states_e, piano_pm_states_p) == 2u);

	/* Levels 3 (l3-off), 4 (cx-ret), and 5 (llcc-off) are gated on LLCC ISLAND1 reservation. */
	assert(piano_s2idle_resolve_level(3u, true, false, true, true,
	    piano_pm_states_e, piano_pm_states_p) == 2u);
	assert(piano_s2idle_resolve_level(3u, true, true, true, true,
	    piano_pm_states_e, piano_pm_states_p) == 3u);
	assert(piano_s2idle_resolve_level(4u, true, false, true, true,
	    piano_pm_states_e, piano_pm_states_p) == 2u);
	assert(piano_s2idle_resolve_level(4u, true, true, true, true,
	    piano_pm_states_e, piano_pm_states_p) == 4u);
	assert(piano_s2idle_resolve_level(5u, true, false, true, true,
	    piano_pm_states_e, piano_pm_states_p) == 2u);
	assert(piano_s2idle_resolve_level(5u, true, true, true, true,
	    piano_pm_states_e, piano_pm_states_p) == 5u);

	/* Out-of-range request clamps to level 5 (or 2 without LLCC). */
	assert(piano_s2idle_resolve_level(99u, true, true, true, true,
	    piano_pm_states_e, piano_pm_states_p) == 5u);
	assert(piano_s2idle_resolve_level(99u, true, false, true, true,
	    piano_pm_states_e, piano_pm_states_p) == 2u);

	/* Without PSCI CPU_SUSPEND support or resume PA, always clamp to WFI (0). */
	assert(piano_s2idle_resolve_level(3u, true, true, false, true,
	    piano_pm_states_e, piano_pm_states_p) == 0u);
	assert(piano_s2idle_resolve_level(3u, true, true, true, false,
	    piano_pm_states_e, piano_pm_states_p) == 0u);
	assert(piano_s2idle_resolve_level(1u, true, false, false, true,
	    piano_pm_states_e, piano_pm_states_p) == 0u);
	assert(piano_s2idle_resolve_level(1u, true, false, true, false,
	    piano_pm_states_e, piano_pm_states_p) == 0u);
}

static void
test_sleep_max_wake_guard(void)
{
	/* Explicit non-zero piano-sleep-max always wins. */
	assert(piano_s2idle_effective_max_s(12u, true, false, false) == 12u);
	assert(piano_s2idle_effective_max_s(60u, true, true, true) == 60u);
	assert(piano_s2idle_effective_max_s(5u, false, false, false) == 5u);

	/* pd=1 with unset max (0) enforces bounded 15 s anti-brick default. */
	assert(piano_s2idle_effective_max_s(0u, true, false, false) == PIANO_S2IDLE_PD_DEFAULT_MAX_S);
	assert(PIANO_S2IDLE_PD_DEFAULT_MAX_S == 15u);
	assert(piano_s2idle_effective_max_s(0u, true, true, true) == 15u);

	/* pd=0 preserves existing behavior: 30 s on test/reset-after, 0 otherwise. */
	assert(piano_s2idle_effective_max_s(0u, false, false, false) == 0u);
	assert(piano_s2idle_effective_max_s(0u, false, true, false) == 30u);
	assert(piano_s2idle_effective_max_s(0u, false, false, true) == 30u);
}

static void
test_psci_error_and_denied_downgrade(void)
{
	const uint8_t none_off[PIANO_PM_LEVELS] = { 0, 0, 0, 0, 0, 0 };
	const uint8_t rail_off[PIANO_PM_LEVELS] = { 0, 0, 1, 0, 0, 0 };
	const uint8_t pc_off[PIANO_PM_LEVELS]   = { 0, 1, 0, 0, 0, 0 };
	const uint8_t all_off[PIANO_PM_LEVELS]  = { 0, 1, 1, 1, 1, 1 };

	/* PSCI_E_DENIED (-3): llcc-off -> cx-ret -> l3-off -> rail-pc -> pc -> wfi. */
	assert(piano_s2idle_pd_fallback_level(5, -3, none_off, true) == 4);
	assert(piano_s2idle_pd_fallback_level(4, -3, none_off, true) == 3);
	assert(piano_s2idle_pd_fallback_level(3, -3, none_off, true) == 2);
	assert(piano_s2idle_pd_fallback_level(2, -3, none_off, true) == 1);
	assert(piano_s2idle_pd_fallback_level(1, -3, none_off, true) == 0);

	/* Disabled levels are skipped cleanly. */
	assert(piano_s2idle_pd_fallback_level(3, -3, rail_off, true) == 1);
	assert(piano_s2idle_pd_fallback_level(3, -3, pc_off, true) == 2);
	assert(piano_s2idle_pd_fallback_level(2, -3, pc_off, true) == 0);
	assert(piano_s2idle_pd_fallback_level(3, -3, all_off, true) == 0);

	/* Non-DENIED errors always abort straight to WFI (0). */
	assert(piano_s2idle_pd_fallback_level(3, -2, none_off, true) == 0);
	assert(piano_s2idle_pd_fallback_level(2, -1, none_off, true) == 0);
	assert(piano_s2idle_pd_fallback_level(3, -7, none_off, true) == 0);

	/* When retry_on_denied is false, always abort to WFI (0). */
	assert(piano_s2idle_pd_fallback_level(3, -3, none_off, false) == 0);
	assert(piano_s2idle_pd_fallback_level(2, -3, none_off, false) == 0);

	/*
	 * pd=0 retention fallback (e.g. SM8750): retry_on_denied is decoupled from
	 * pd_ok so non-PD level >= 2 states still fall back (level >= 3 && !disabled[2]) ? 2 : 1.
	 */
	const bool pd_ok = false;
	const bool ret_retry_3 = pd_ok || ((k_ret_states[3].param & PIANO_PM_POWER_DOWN) == 0u);
	const bool ret_retry_2 = pd_ok || ((k_ret_states[2].param & PIANO_PM_POWER_DOWN) == 0u);
	assert(ret_retry_3 && ret_retry_2);
	assert(piano_s2idle_pd_fallback_level(3, -3, none_off, ret_retry_3) == 2);
	assert(piano_s2idle_pd_fallback_level(3, -3, rail_off, ret_retry_3) == 1);
	assert(piano_s2idle_pd_fallback_level(2, -3, none_off, ret_retry_2) == 1);
	assert(piano_s2idle_pd_fallback_level(2, -3, pc_off, ret_retry_2) == 0);
	assert(piano_s2idle_pd_fallback_level(3, -2, none_off, ret_retry_3) == 0);
}

static void
test_llcc_live_island_interaction(void)
{
	/* Verify SM8635 13-way LLCC ISLAND1 check matches piano_s2idle_policy.h. */
	assert(piano_llcc_ss3_verdict(false, true, 0x1fffu, 0u));
	assert(!piano_llcc_ss3_verdict(false, true, 0x1ffeu, 0u));
	assert(!piano_llcc_ss3_verdict(false, true, 0x1fffu, 1u));
	assert(!piano_llcc_ss3_verdict(false, false, 0x1fffu, 0u));
	assert(piano_llcc_ss3_verdict(true, false, 0u, 0u));
}

static void
test_stack_clean_bounds_clamping(void)
{
	uint64_t lo = 1u, hi = 1u;
	const uint64_t base = 0xfffffe0000100000ULL;
	const uint64_t top = base + 0x4000ULL;

	/* Normal mid-stack pointer cleans [sp - 256, sp + 4096). */
	assert(piano_s2idle_stack_clean_range(base + 0x2000ULL, base, top, &lo, &hi));
	assert(lo == base + 0x2000ULL - PIANO_S2IDLE_STACK_CLEAN_BELOW);
	assert(hi == base + 0x2000ULL + PIANO_S2IDLE_STACK_CLEAN_ABOVE);

	/* Near stack bottom clamps lo to kstack_base. */
	assert(piano_s2idle_stack_clean_range(base + 0x80ULL, base, top, &lo, &hi));
	assert(lo == base);
	assert(hi == base + 0x80ULL + PIANO_S2IDLE_STACK_CLEAN_ABOVE);

	/* Near stack top clamps hi to kstack_top. */
	assert(piano_s2idle_stack_clean_range(top - 0x40ULL, base, top, &lo, &hi));
	assert(lo == top - 0x40ULL - PIANO_S2IDLE_STACK_CLEAN_BELOW);
	assert(hi == top);

	/* Low address near 0 never underflows uint64_t. */
	assert(piano_s2idle_stack_clean_range(0x80ULL, 0x10ULL, 0x2000ULL, &lo, &hi));
	assert(lo == 0x10ULL);
	assert(hi == 0x80ULL + PIANO_S2IDLE_STACK_CLEAN_ABOVE);

	/* High address near UINT64_MAX never overflows uint64_t. */
	assert(piano_s2idle_stack_clean_range(UINT64_MAX - 0x40ULL, UINT64_MAX - 0x2000ULL, UINT64_MAX, &lo, &hi));
	assert(lo == UINT64_MAX - 0x40ULL - PIANO_S2IDLE_STACK_CLEAN_BELOW);
	assert(hi == UINT64_MAX);

	/* Out-of-range SP, zero/inverted bounds, or NULL outputs fail closed. */
	assert(!piano_s2idle_stack_clean_range(base - 8ULL, base, top, &lo, &hi));
	assert(lo == 0u && hi == 0u);
	assert(!piano_s2idle_stack_clean_range(top, base, top, &lo, &hi));
	assert(!piano_s2idle_stack_clean_range(base + 0x100ULL, 0u, top, &lo, &hi));
	assert(!piano_s2idle_stack_clean_range(base + 0x100ULL, top, base, &lo, &hi));
	assert(!piano_s2idle_stack_clean_range(base + 0x100ULL, base, base, &lo, &hi));
	assert(!piano_s2idle_stack_clean_range(base + 0x100ULL, base, top, NULL, &hi));
	assert(!piano_s2idle_stack_clean_range(base + 0x100ULL, base, top, &lo, NULL));
}

static void
test_pd_probe_guards_and_verdicts(void)
{
	/* Probe parameters match the single-step 100 ms per-CPU pc (0x40000003) spec. */
	assert(PIANO_S2IDLE_PD_PROBE_MS == 100u);
	assert(PIANO_S2IDLE_PD_PROBE_PC_PARAM == 0x40000003u);
	assert(PIANO_S2IDLE_PD_PROBE_PC_PARAM == piano_pm_states_e[1].param);

	/* Mandatory safety gate: wdt=1 and 0 < max_s <= 15. */
	assert(piano_s2idle_pd_probe_allowed(true, true, true, 15u, 1u) == PIANO_PROBE_OK);
	assert(piano_s2idle_pd_probe_allowed(true, true, true, 1u, 1u) == PIANO_PROBE_OK);
	assert(piano_s2idle_pd_probe_allowed(false, true, true, 15u, 1u) == PIANO_PROBE_ERR_OFF);
	assert(piano_s2idle_pd_probe_allowed(true, false, true, 15u, 1u) == PIANO_PROBE_ERR_PSCI);
	assert(piano_s2idle_pd_probe_allowed(true, true, false, 15u, 1u) == PIANO_PROBE_ERR_RESUME);
	assert(piano_s2idle_pd_probe_allowed(true, true, true, 15u, 0u) == PIANO_PROBE_ERR_WDT);
	assert(piano_s2idle_pd_probe_allowed(true, true, true, 0u, 1u) == PIANO_PROBE_ERR_MAX);
	assert(piano_s2idle_pd_probe_allowed(true, true, true, 16u, 1u) == PIANO_PROBE_ERR_MAX);

	/* Probe verdict classification checks PSCI err, TPIDR_EL1, and SP identity. */
	int64_t err = 99;
	const char *v = piano_s2idle_pd_probe_verdict(1, 0, 0xaaaULL, 0xaaaULL, 0xbbbULL, 0xbbbULL, &err);
	assert(v[0] == 'r' && v[2] == 's' && err == 0); /* "resumed" */

	v = piano_s2idle_pd_probe_verdict(0, 0, 0xaaaULL, 0xaaaULL, 0xbbbULL, 0xbbbULL, &err);
	assert(v[0] == 'r' && v[2] == 't' && err == 0); /* "returned" */

	v = piano_s2idle_pd_probe_verdict(0, -3, 0xaaaULL, 0xaaaULL, 0xbbbULL, 0xbbbULL, &err);
	assert(v[0] == 'p' && err == -3); /* "psci_err" */

	v = piano_s2idle_pd_probe_verdict(1, 0, 0xaaaULL, 0xcccULL, 0xbbbULL, 0xbbbULL, &err);
	assert(v[0] == 't' && err == PIANO_PROBE_ERR_TPIDR); /* "tpidr_mismatch" */

	v = piano_s2idle_pd_probe_verdict(1, 0, 0xaaaULL, 0xaaaULL, 0xbbbULL, 0xdddULL, &err);
	assert(v[0] == 's' && err == PIANO_PROBE_ERR_SP); /* "sp_mismatch" */
}

static bool
island_false(void *ctx)
{
	(void)ctx;
	return false;
}

static void
test_pick_domain_deep_states(void)
{
	const uint64_t res[PIANO_PM_LEVELS] = { 0, 6230, 7480, 9144, 8550, 10150 };
	const uint8_t disabled[PIANO_PM_LEVELS] = { 0, 0, 0, 0, 0, 0 };
	uint32_t param = 0;
	struct piano_pm_pick p = {
		.table = piano_pm_states_prime,
		.residency = res,
		.disabled = disabled,
		.max = 5,
		.now = 0,
		.until = 20000,
		.latency_us = UINT32_MAX,
		.idle = 0xffu,
		.cluster_mask = 0x80u,
		.all_mask = 0xffu,
		.cluster_until = 20000,
		.all_until = 20000,
		.ss3_ok = true,
	};
	assert(piano_pm_pick_domain(&p, &param) == 5 && param == 0x4100b344u);
	p.all_until = 9500;
	assert(piano_pm_pick_domain(&p, &param) == 4 && param == 0x41001344u);
	p.all_until = 9000;
	assert(piano_pm_pick_domain(&p, &param) == 2 && param == 0x40000004u);
	p.all_until = 20000;
	p.latency_us = 3000;
	assert(piano_pm_pick_domain(&p, &param) == 4 && param == 0x41001344u);
	p.latency_us = UINT32_MAX;
	assert(piano_pm_pick_domain_island(&p, &param, island_false, NULL) == 2 && param == 0x40000004u);
}

static void
test_cpuidle_clamp_level_guardrails(void)
{
	assert(PIANO_PM_DEFAULT_MAX_LEVEL == 3);

	/* Daily level 0..3 stays within 0..3; out-of-range values fail safe to l3-off (3), never cx-ret/llcc-off. */
	assert(piano_cpuidle_clamp_level(0u, true, false) == 0u);
	assert(piano_cpuidle_clamp_level(1u, false, false) == 1u);
	assert(piano_cpuidle_clamp_level(2u, false, false) == 2u);
	assert(piano_cpuidle_clamp_level(3u, true, false) == 3u);
	assert(piano_cpuidle_clamp_level(6u, true, false) == 3u);
	assert(piano_cpuidle_clamp_level(99u, true, true) == 3u);
	assert(piano_cpuidle_clamp_level(UINT32_MAX, true, false) == 3u);

	/* Explicit 4/5 are honored only when explicitly requested and LLCC gate allows (or live check is armed). */
	assert(piano_cpuidle_clamp_level(4u, true, false) == 4u);
	assert(piano_cpuidle_clamp_level(5u, true, false) == 5u);
	assert(piano_cpuidle_clamp_level(4u, false, true) == 4u);
	assert(piano_cpuidle_clamp_level(5u, false, true) == 5u);

	/* Without live LLCC check and without boot reservation, domain states >= 3 clamp down to rail-pc (2). */
	assert(piano_cpuidle_clamp_level(3u, false, false) == 2u);
	assert(piano_cpuidle_clamp_level(4u, false, false) == 2u);
	assert(piano_cpuidle_clamp_level(5u, false, false) == 2u);
	assert(piano_cpuidle_clamp_level(99u, false, false) == 2u);
}

int
main(void)
{
	test_default_off_clamps_sm8635_to_wfi();
	test_pd_enabled_allows_states_with_llcc_gate();
	test_sleep_max_wake_guard();
	test_psci_error_and_denied_downgrade();
	test_llcc_live_island_interaction();
	test_stack_clean_bounds_clamping();
	test_pd_probe_guards_and_verdicts();
	test_pick_domain_deep_states();
	test_cpuidle_clamp_level_guardrails();
	printf("test_piano_s2idle_pd: ALL PASSED\n");
	return 0;
}
