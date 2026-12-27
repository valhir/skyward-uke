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
/* sm8750_spmi_words is defined and exported by XNU (osfmk/arm64/machine_routines.c). */
}

