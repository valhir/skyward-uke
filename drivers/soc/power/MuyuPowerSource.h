// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <IOKit/IOService.h>
#include "MuyuBattmgrClient.h"

namespace muyupower {

struct PublishOptions {
    bool emergencySleep = false;
};

bool publishPowerSource(IOService *owner, const MuyuBatterySnapshot &snap, const PublishOptions &opts);
void invalidatePowerSource();

}  // namespace muyupower
