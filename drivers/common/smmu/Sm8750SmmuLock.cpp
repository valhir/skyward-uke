// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <stdint.h>

extern "C" {
volatile uint32_t sm8750_apps_smmu_owner = 0;
volatile uint32_t sm8750_gcc_vote_owner = 0;
volatile uint32_t piano_wcn_rails_state = 0;
volatile uint32_t piano_wcn_pmu_owner = 0;
volatile uint32_t sm8750_scm_owner = 0;
volatile uint32_t sm8750_mm_votes_owner = 0;
volatile uint32_t sm8750_mm_votes[32] = {};

struct Sm8750SpmiWords {
    volatile uint32_t owner;
    volatile uint32_t depth;
    volatile uint64_t holder;
    volatile uint32_t takes, contended, nested, taken_over;
    volatile uint32_t wait_max_us, hold_max_us, last_waiter, last_holder;
    volatile uint64_t wait_total_us;
};
Sm8750SpmiWords sm8750_spmi_words = {};
}

