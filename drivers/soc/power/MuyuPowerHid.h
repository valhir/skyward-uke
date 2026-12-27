// SPDX-License-Identifier: BSD-2-Clause-Patent
// AppleARMPMUPowerSensor-compatible IOHIDEventService definitions for MuyuPower.
#pragma once

#include <MuyuHidSensor.h>
#include <stdint.h>

MUYU_HID_SENSOR_SERVICE(MuyuPowerHidService)

namespace muyupower {

inline constexpr const char *kHidTempKey = "PackTemperatureCentiC";
inline constexpr const char *kHidCurrentKey = "NetChargeCurrentUA";
inline constexpr const char *kHidVoltageKey = "PackVoltageUV";

// Convert raw battmgr current (uA) into macOS net charge current (+ charging, - discharging).
inline constexpr int32_t netChargeCurrentUa(int32_t rawCurrentUa, bool chargePositive)
{
    if (chargePositive) return rawCurrentUa;
    return rawCurrentUa == INT32_MIN ? INT32_MAX : -rawCurrentUa;
}

// Current and voltage are battery pack readings; macOS power-rail sensors on page 0xff08
// have no reading on SM8635 battmgr (待对照 muyu 实时 FDT/厂商模块核实).
inline constexpr muyu_hid::Sensor kBatteryHidSensors[] = {
    {"gas gauge battery", kHidTempKey, muyu_hid::kTemperature, 100},
    {"Battery Current", kHidCurrentKey, muyu_hid::kCurrent, 1000000},
    {"Battery Voltage", kHidVoltageKey, muyu_hid::kVoltage, 1000000},
};

}  // namespace muyupower
