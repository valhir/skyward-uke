// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests (ASan+UBSan) for Xiaomi Focus Pen pure-C11 model (MuyuPenCore.h).
#include <cassert>
#include <cstdint>
#include <cstdio>

#include "MuyuPenCore.h"

int main() {
  // 1. Live-verified M80p stroke sample normalization
  MuyuPenRawSample s{};
  s.model = MUYU_PEN_MODEL_M80P;
  s.raw_x = 0x2559u;
  s.raw_y = 0x57acu;
  s.raw_pressure = 3031u;
  s.tilt_x_deg = -51;
  s.tilt_y_deg = 56;
  s.in_range = 1u;
  s.tip_down = 1u;
  s.distance = 0u;
  MuyuPenHidReport r{};
  assert(muyu_pen_normalize(&s, &r) == 0);
  assert(r.in_range == 1u && r.tip_switch == 1u);
  assert(r.x_norm > 14000u && r.x_norm < 15500u);
  assert(r.y_norm > 22000u && r.y_norm < 24000u);
  assert(r.pressure_norm > 12000u && r.pressure_norm < 12300u);
  assert(r.tilt_x_deg == -51 && r.tilt_y_deg == 56);

  // 2. Hover zeroes pressure & tip_switch; out-of-range tilt clamps to +/-60
  s.tip_down = 0u;
  s.distance = 1u;
  s.tilt_x_deg = -75;
  s.tilt_y_deg = 80;
  assert(muyu_pen_normalize(&s, &r) == 0);
  assert(r.in_range == 1u && r.tip_switch == 0u && r.pressure_norm == 0u);
  assert(r.tilt_x_deg == -60 && r.tilt_y_deg == 60);

  // 3. P81c full-scale pressure & coordinate clamping
  s.model = MUYU_PEN_MODEL_P81C;
  s.raw_x = 99999u;
  s.raw_y = 99999u;
  s.raw_pressure = MUYU_PEN_PRESSURE_P81C_MAX;
  s.tip_down = 1u;
  s.distance = 0u;
  assert(muyu_pen_normalize(&s, &r) == 0);
  assert(r.x_norm == 32767u && r.y_norm == 32767u && r.pressure_norm == 32767u);

  // 4. Palm suppression tail during and after pen proximity
  MuyuPenPalmState ps{};
  assert(!muyu_pen_should_suppress_finger(&ps, 1000u, MUYU_PEN_PALM_TAIL_MS));
  muyu_pen_palm_update(&ps, 1u, 1000u);
  assert(muyu_pen_should_suppress_finger(&ps, 1000u, MUYU_PEN_PALM_TAIL_MS));
  muyu_pen_palm_update(&ps, 0u, 1050u);
  assert(muyu_pen_should_suppress_finger(&ps, 1100u, MUYU_PEN_PALM_TAIL_MS));
  assert(!muyu_pen_should_suppress_finger(&ps, 1300u, MUYU_PEN_PALM_TAIL_MS));

  // 5. Wireless reverse-charging classification (live Z64 observations)
  MuyuPenChargeSnapshot cs{};
  assert(muyu_pen_classify_charge(&cs) == MUYU_PEN_CHG_DETACHED);
  cs.hall4 = 1u;
  cs.reverse_state = 4u;
  cs.soc_raw = 255u;
  assert(muyu_pen_classify_charge(&cs) == MUYU_PEN_CHG_CHARGING);
  assert(!muyu_pen_soc_valid(cs.soc_raw));
  cs.place_err = 1u;
  assert(muyu_pen_classify_charge(&cs) == MUYU_PEN_CHG_MISALIGNED);
  cs.place_err = 0u;
  cs.reverse_state = 0u;
  cs.soc_raw = 88u;
  assert(muyu_pen_classify_charge(&cs) == MUYU_PEN_CHG_ATTACHED);
  assert(muyu_pen_soc_valid(cs.soc_raw));

  // 6. BLE HID button scan codes sanity
  assert(MUYU_PEN_BLE_SCAN_PAGEUP == 0x07004bu);
  assert(MUYU_PEN_BLE_SCAN_PAGEDOWN == 0x07004eu);
  assert(MUYU_PEN_BLE_SCAN_F19 == 0x07006eu);

  std::printf("pen_core_host: ALL CHECKS PASSED\n");
  return 0;
}
