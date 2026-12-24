// SPDX-License-Identifier: BSD-2-Clause-Patent
// Clean-room WCD939x USB-SS SBU/AUX switch controller (replaces sheng's FSA4480).
//
// SM8635 (muyu) hardware facts (live-fdt.dts):
//   - I2C device: wcd_usbss: wcd939x_i2c@e on qupv3_se0_i2c (0x00a80000, SPI 0x161)
//   - Supply: vdd-usb-cp = pmxr2230_l7 (1.8 V)
//   - Reset: GPIO 119
//   - SPMI: 0x00 0xb6 0x01 0x03, nvmem sdam@b600 (0x50 bytes)
//
// HARDWARE BRINGUP NOTE:
//   The register address/bitfield definitions below represent the clean-room
//   logical command encoding sent through the abstract Wcd939xIo transport.
//   Before driving live silicon, confirm exact register offsets and polarity
//   bits against live-board readback (read-only I2C probe) or vendor-authorized
//   documentation for the installed WCD939x USB-SS silicon revision.
//
// Zero kernel dependencies; host-testable.
#pragma once

#include "PianoDpBoard.h"
#include <stdint.h>

namespace pianodp {

enum class Wcd939xMode : uint8_t {
    Isolated  = 0, // Sleep / safe high-Z: SBU1/SBU2 disconnected
    UsbOnly   = 1, // USB2/audio safe idle, SBU AUX disconnected
    DpNormal  = 2, // CC1 normal: SBU1 -> AUX_P, SBU2 -> AUX_N
    DpFlipped = 3, // CC2 reverse: SBU1 -> AUX_N, SBU2 -> AUX_P
};

enum class Wcd939xStatus : int {
    Ok           = 0,
    InvalidArg   = -1,
    NotReady     = -2,
    SupplyError  = -3,
    ResetError   = -4,
    I2cError     = -5,
    ReadbackFail = -6,
};

// Clean-room logical register interface for WCD939x USB-SS SBU/AUX mux.
namespace wcd939x_reg {
constexpr uint8_t kChipId         = 0x00u;
constexpr uint8_t kSwitchEnable   = 0x04u;
constexpr uint8_t kSwitchSelect   = 0x05u;
constexpr uint8_t kSwitchMode     = 0x06u;

constexpr uint8_t kEnMaster       = 1u << 7; // Device active
constexpr uint8_t kEnSbuP         = 1u << 6; // Connect SBU1/SBU2 path A
constexpr uint8_t kEnSbuN         = 1u << 5; // Connect SBU1/SBU2 path B
constexpr uint8_t kEnSbuMask      = kEnSbuP | kEnSbuN;
constexpr uint8_t kEnUsb          = 1u << 3; // USB D+/D- pass-through

constexpr uint8_t kSelUsb         = 0x18u;
constexpr uint8_t kSelSbuNormal   = 0x00u;   // CC1: SBU1->AUX_P, SBU2->AUX_N
constexpr uint8_t kSelSbuFlipped  = 0x60u;   // CC2: SBU1->AUX_N, SBU2->AUX_P

constexpr uint8_t kModeIsolated   = 0x00u;
constexpr uint8_t kModeUsb        = 0x01u;
constexpr uint8_t kModeDpAux      = 0x02u;
}  // namespace wcd939x_reg

struct Wcd939xPlan {
    bool    needPreIsolate = false; // break-before-make before changing SBU orientation
    uint8_t preEnable      = 0u;
    uint8_t selectVal      = 0u;
    uint8_t enableVal      = 0u;
    uint8_t modeVal        = 0u;
    bool    needSettleDelay = false;
};

// Abstract board I/O hooks (real kext binds QUPv3 SE0 I2C, TLMM GPIO 119, pmxr2230_l7).
struct Wcd939xIo {
    void *ctx = nullptr;
    int  (*i2cRead)(void *ctx, uint8_t addr, uint8_t reg, uint8_t *out) = nullptr;
    int  (*i2cWrite)(void *ctx, uint8_t addr, uint8_t reg, uint8_t val) = nullptr;
    int  (*setSupply)(void *ctx, bool on, uint32_t uv) = nullptr;
    int  (*setReset)(void *ctx, bool asserted) = nullptr;
    void (*delayUs)(void *ctx, uint32_t us) = nullptr;
};

// Pure break-before-make planner for WCD939x SBU/AUX switch transitions.
inline Wcd939xPlan planWcd939x(Wcd939xMode target, uint8_t curEnable, Wcd939xMode curMode) {
    Wcd939xPlan p;
    const bool curSbuOn = (curEnable & wcd939x_reg::kEnSbuMask) != 0u;
    const bool targetDp = (target == Wcd939xMode::DpNormal || target == Wcd939xMode::DpFlipped);

    // Always isolate SBU first when turning SBU off or changing orientation (break-before-make).
    // When transitioning to Isolated (e.g. cold init with unknown prior silicon state), always
    // clear kEnSbuMask first if curSbuOn is set.
    if (curSbuOn && (target != curMode || target == Wcd939xMode::Isolated)) {
        p.needPreIsolate = true;
        p.preEnable = static_cast<uint8_t>(curEnable & static_cast<uint8_t>(~wcd939x_reg::kEnSbuMask));
    }

    switch (target) {
    case Wcd939xMode::Isolated:
        p.selectVal = 0x00u;
        p.enableVal = 0x00u;
        p.modeVal   = wcd939x_reg::kModeIsolated;
        p.needSettleDelay = curSbuOn;
        break;
    case Wcd939xMode::UsbOnly:
        p.selectVal = wcd939x_reg::kSelUsb;
        p.enableVal = static_cast<uint8_t>(wcd939x_reg::kEnMaster | wcd939x_reg::kEnUsb);
        p.modeVal   = wcd939x_reg::kModeUsb;
        p.needSettleDelay = curSbuOn;
        break;
    case Wcd939xMode::DpNormal:
        p.selectVal = static_cast<uint8_t>(wcd939x_reg::kSelUsb | wcd939x_reg::kSelSbuNormal);
        p.enableVal = static_cast<uint8_t>(wcd939x_reg::kEnMaster | wcd939x_reg::kEnUsb | wcd939x_reg::kEnSbuMask);
        p.modeVal   = wcd939x_reg::kModeDpAux;
        p.needSettleDelay = true;
        break;
    case Wcd939xMode::DpFlipped:
        p.selectVal = static_cast<uint8_t>(wcd939x_reg::kSelUsb | wcd939x_reg::kSelSbuFlipped);
        p.enableVal = static_cast<uint8_t>(wcd939x_reg::kEnMaster | wcd939x_reg::kEnUsb | wcd939x_reg::kEnSbuMask);
        p.modeVal   = wcd939x_reg::kModeDpAux;
        p.needSettleDelay = true;
        break;
    }
    (void)targetDp;
    return p;
}

class Wcd939xAuxSwitch {
public:
    Wcd939xAuxSwitch() = default;

    void bind(const Wcd939xIo &io) { io_ = io; }

    bool isProbed() const { return probed_; }
    bool isSleeping() const { return sleeping_; }
    bool isSupplyOn() const { return supplyOn_; }
    uint8_t chipId() const { return chipId_; }
    uint8_t curEnable() const { return curEnable_; }
    Wcd939xMode mode() const { return mode_; }
    uint32_t switchCount() const { return switchCount_; }
    uint32_t errorCount() const { return errorCount_; }

    // Powers pmxr2230_l7 (1.8 V), pulses GPIO 119 reset cleanly, probes ID @ 0x0e,
    // and leaves the switch in safe Isolated state until AltMode connects.
    Wcd939xStatus init() {
        if (!io_.i2cRead || !io_.i2cWrite) return Wcd939xStatus::InvalidArg;
        if (io_.setSupply && !supplyOn_) {
            if (io_.setSupply(io_.ctx, true, board::kWcdUsbssSupplyUv) != 0) {
                ++errorCount_;
                return Wcd939xStatus::SupplyError;
            }
            supplyOn_ = true;
        }
        if (io_.setReset) {
            if (io_.setReset(io_.ctx, true) != 0) {
                ++errorCount_;
                return Wcd939xStatus::ResetError;
            }
            delay(500u);
            if (io_.setReset(io_.ctx, false) != 0) {
                ++errorCount_;
                return Wcd939xStatus::ResetError;
            }
            delay(1000u);
        }

        uint8_t id = 0u;
        if (io_.i2cRead(io_.ctx, board::kWcdUsbssI2cAddr, wcd939x_reg::kChipId, &id) != 0) {
            ++errorCount_;
            probed_ = false;
            return Wcd939xStatus::I2cError;
        }
        chipId_ = id;
        probed_ = true;
        sleeping_ = false;

        uint8_t en = 0u;
        if (io_.i2cRead(io_.ctx, board::kWcdUsbssI2cAddr, wcd939x_reg::kSwitchEnable, &en) == 0) {
            curEnable_ = en;
        } else {
            curEnable_ = 0u;
        }
        return setMode(Wcd939xMode::Isolated);
    }

    // Convenience helper for AltMode DP orientation switching.
    Wcd939xStatus configureDp(bool dpActive, bool flipped) {
        if (!dpActive) return setMode(Wcd939xMode::UsbOnly);
        return setMode(flipped ? Wcd939xMode::DpFlipped : Wcd939xMode::DpNormal);
    }

    Wcd939xStatus setMode(Wcd939xMode target) {
        if (!probed_ || !io_.i2cWrite) return Wcd939xStatus::NotReady;
        if (sleeping_ && target != Wcd939xMode::Isolated) return Wcd939xStatus::NotReady;

        const Wcd939xPlan plan = planWcd939x(target, curEnable_, mode_);

        if (plan.needPreIsolate) {
            if (io_.i2cWrite(io_.ctx, board::kWcdUsbssI2cAddr,
                             wcd939x_reg::kSwitchEnable, plan.preEnable) != 0) {
                ++errorCount_;
                failClosed();
                return Wcd939xStatus::I2cError;
            }
            curEnable_ = plan.preEnable;
            delay(40u);
        }

        if (io_.i2cWrite(io_.ctx, board::kWcdUsbssI2cAddr,
                         wcd939x_reg::kSwitchSelect, plan.selectVal) != 0 ||
            io_.i2cWrite(io_.ctx, board::kWcdUsbssI2cAddr,
                         wcd939x_reg::kSwitchMode, plan.modeVal) != 0 ||
            io_.i2cWrite(io_.ctx, board::kWcdUsbssI2cAddr,
                         wcd939x_reg::kSwitchEnable, plan.enableVal) != 0) {
            ++errorCount_;
            failClosed();
            return Wcd939xStatus::I2cError;
        }

        if (plan.needSettleDelay) delay(20u);

        curEnable_ = plan.enableVal;
        mode_ = target;
        ++switchCount_;
        return Wcd939xStatus::Ok;
    }

    // Sleep quiesce: break SBU/AUX immediately, isolate pins, assert reset, drop 1.8 V vote.
    Wcd939xStatus sleepIsolate() {
        Wcd939xStatus rc = Wcd939xStatus::Ok;
        if (probed_ && io_.i2cWrite) {
            rc = setMode(Wcd939xMode::Isolated);
        } else {
            mode_ = Wcd939xMode::Isolated;
            curEnable_ = 0u;
        }
        sleeping_ = true;
        if (io_.setReset) {
            if (io_.setReset(io_.ctx, true) != 0 && rc == Wcd939xStatus::Ok) {
                ++errorCount_;
                rc = Wcd939xStatus::ResetError;
            }
        }
        if (io_.setSupply && supplyOn_) {
            if (io_.setSupply(io_.ctx, false, 0u) != 0 && rc == Wcd939xStatus::Ok) {
                ++errorCount_;
                rc = Wcd939xStatus::SupplyError;
            } else {
                supplyOn_ = false;
            }
        }
        probed_ = false;
        return rc;
    }

    // System wake: re-power supply, release reset, re-probe chip ID, remain Isolated until AltMode.
    Wcd939xStatus wakeResume() {
        sleeping_ = false;
        return init();
    }

private:
    void delay(uint32_t us) const {
        if (io_.delayUs && us) io_.delayUs(io_.ctx, us);
    }

    void failClosed() {
        // Best-effort safe isolation without recursing.
        if (io_.i2cWrite) {
            (void)io_.i2cWrite(io_.ctx, board::kWcdUsbssI2cAddr, wcd939x_reg::kSwitchEnable, 0u);
            (void)io_.i2cWrite(io_.ctx, board::kWcdUsbssI2cAddr, wcd939x_reg::kSwitchMode,
                               wcd939x_reg::kModeIsolated);
        }
        curEnable_ = 0u;
        mode_ = Wcd939xMode::Isolated;
    }

    Wcd939xIo   io_{};
    bool        probed_      = false;
    bool        sleeping_    = false;
    bool        supplyOn_    = false;
    uint8_t     chipId_      = 0u;
    uint8_t     curEnable_   = 0u;
    Wcd939xMode mode_        = Wcd939xMode::Isolated;
    uint32_t    switchCount_ = 0u;
    uint32_t    errorCount_  = 0u;
};

}  // namespace pianodp
