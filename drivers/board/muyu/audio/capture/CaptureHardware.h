// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

namespace muyucapture {

// Invoked after capture PRM clocks are held; owner is the owning IOService.
int captureHardwareOn(void *owner);
int captureHardwareOff(void *owner);
void setCaptureHardwareGain(int adcGain, int decGain);

} // namespace muyucapture
