// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure C++20 charging management policy for Xiaomi Pad 7 Pro (muyu) over QTI BATTMGR.
// Freestanding: no libc, no locks, no I/O.
#pragma once
#include <stdint.h>
#include "protocol/BatteryBattmgr.h"
#include "MuyuPowerValues.h"

namespace muyupower {

constexpr uint32_t kMinChargeLimitPct = 20u;
constexpr uint32_t kMaxChargeLimitPct = 99u;
constexpr uint32_t kLimitHysteresisPct = 5u;
constexpr uint32_t kMinChargeCapMa = 500u;
constexpr uint32_t kMaxChargeCapMa = 12300u;  // live-fdt.dts mi,thermal ceiling
constexpr uint32_t kDefaultMaxChargeUa = 12300000u;
constexpr uint32_t kInputLimitUnrestricted = 0xffffffffu;
constexpr uint64_t kRetryBackoffMs = 4000ULL;
constexpr uint32_t kThermalIndexMaxProbe = 64u;
constexpr uint32_t kXiaomiAdapterSvid = 0x2717u;
constexpr uint8_t kUcsiPartnerDfp = 1u;
constexpr uint64_t kDrSwapSettleMs = 600ULL;
constexpr uint64_t kSvidRefreshDelayMs = 250ULL;
constexpr uint64_t kSvidPollDelayMs = 400ULL;
constexpr uint8_t kSvidPollMaxAttempts = 5u;
constexpr uint64_t kVdmShortStepMs = 50ULL;
constexpr uint64_t kVdmCmdStepMs = 80ULL;
constexpr uint64_t kVdmVerifyStepMs = 100ULL;
constexpr uint64_t kVdmSeedStepMs = 250ULL;
constexpr uint64_t kVdmRandomStepMs = 300ULL;
constexpr uint8_t kMaxXmVdmErrors = 3u;
// live-fdt.dts mi,thermal (mA) for thermal mitigation indices 0..15 on muyu QTI BATTMGR.
constexpr uint32_t kMuyuThermalMa[16] = {
    12300u, 10500u, 9000u, 8000u, 7000u, 6200u, 5500u, 5000u,
    4400u,  3600u,  3000u, 2500u, 2000u, 1500u, 1000u, 500u,
};

enum PolicyLever : uint32_t {
    kLeverNone = 0,
    kLeverChargeLimit = 1,
    kLeverInputLimit = 2,
    kLeverXmAuthentic = 3,
    kLeverXmSlaveAuthentic = 4,
    kLeverXmPdVerified = 5,
    kLeverXmVdm = 6,
};

enum class XmVdmStage : uint8_t {
    Idle = 0,
    WaitDrSwap,
    CheckSvid,
    VerifyProcStart,
    Cmd1,
    Cmd2,
    Cmd3,
    Cmd4Seed,
    Cmd5Random,
    Cmd7RemoveComp,
    Cmd6Verify,
    VerifyProcEnd,
    SetPdVerified,
    Done,
};

struct ChargePolicyConfig {
    bool activeMode = false;       // muyu-power >= 2
    uint32_t chargeLimitPct = 0;   // 0 = disabled, or 20..99
    uint32_t chargeCapMa = 0;      // 0 = disabled, or 500..12300
    bool inputSuspend = false;
    bool xmFastChargeUnlock = false;
};

struct ChargePolicyView {
    bool activeMode = false;
    bool baselineCaptured = false;
    bool thermalIndexMode = false;
    bool holdActive = false;
    bool inputSuspended = false;
    bool modifiedChargeLimit = false;
    bool modifiedInputLimit = false;
    bool xmAuthenticOk = false;
    bool xmSlaveAuthenticOk = false;
    bool xmPdVerifiedOk = false;
    uint8_t xmVdmStage = 0;
    uint32_t chargeLimitPct = 0;
    uint32_t chargeCapMa = 0;
    uint32_t baselineChargeLimitUa = 0;
    uint32_t baselineMaxUa = 0;
    uint32_t appliedChargeLimitUa = 0;
    uint32_t appliedInputLimitUa = kInputLimitUnrestricted;
    uint32_t writesSucceeded = 0;
    uint32_t writesRefused = 0;
};

class MuyuChargePolicy {
  public:
    ChargePolicyConfig cfg = {};
    bool stopping = false;

    bool baselineCaptured = false;
    bool thermalIndexMode = false;
    uint32_t baselineChargeLimitUa = 0;
    uint32_t baselineMaxUa = kDefaultMaxChargeUa;

    bool holdActive = false;
    bool modifiedChargeLimit = false;
    bool modifiedInputLimit = false;

    bool chargeKnown = false;
    uint32_t appliedChargeLimitUa = 0;
    bool inputKnown = false;
    uint32_t appliedInputLimitUa = kInputLimitUnrestricted;

    bool inFlight = false;
    PolicyLever inFlightLever = kLeverNone;
    uint32_t inFlightValue = 0;

    uint64_t chargeRetryAtMs = 0;
    uint64_t inputRetryAtMs = 0;

    bool xmAuthenticSent = false;
    bool xmSlaveAuthenticSent = false;
    bool xmPdVerifiedSent = false;
    uint64_t xmRetryAtMs = 0;
    XmVdmStage vdmStage = XmVdmStage::Idle;
    uint8_t svidChecks = 0;
    uint8_t xmVdmErrors = 0;
    bool xmVdmAbortAfterCleanup = false;
    bool wantDrSwapToHost = false;
    uint64_t xmNextStepMs = 0;
    bool needRefreshForSvid = false;

    uint32_t writesSucceeded = 0;
    uint32_t writesRefused = 0;

    static bool validLimitPct(uint32_t pct)
    {
        return pct == 0 || (pct >= kMinChargeLimitPct && pct <= kMaxChargeLimitPct);
    }

    static bool validChargeCapMa(uint32_t ma)
    {
        return ma == 0 || (ma >= kMinChargeCapMa && ma <= kMaxChargeCapMa);
    }

    void resetAll()
    {
        const ChargePolicyConfig keep = cfg;
        *this = MuyuChargePolicy{};
        cfg = keep;
    }

    bool takeDrSwapToHost()
    {
        const bool want = wantDrSwapToHost;
        wantDrSwapToHost = false;
        return want;
    }

    bool takeNeedRefresh()
    {
        const bool need = needRefreshForSvid;
        needRefreshForSvid = false;
        return need;
    }

    static uint32_t thermalLevelForMa(uint32_t capMa, uint32_t maxLevel)
    {
        const uint32_t limit = maxLevel < 15u ? maxLevel : 15u;
        for (uint32_t i = 0; i <= limit; ++i) {
            if (kMuyuThermalMa[i] <= capMa) return i;
        }
        return maxLevel;
    }

    void observeBaseline(const PbmState &b, const PowerValues &pv)
    {
        if (!pv.valid || b.cycles_done < 1) return;
        if (!modifiedChargeLimit) {
            if (pagani_bm_has(&b, PbmChargeLimitMax) &&
                b.value[PbmChargeLimitMax] > 0 &&
                static_cast<uint32_t>(b.value[PbmChargeLimitMax]) <= kThermalIndexMaxProbe) {
                thermalIndexMode = true;
                baselineMaxUa = static_cast<uint32_t>(b.value[PbmChargeLimitMax]);
                baselineChargeLimitUa = 0u;
                baselineCaptured = true;
                if (!chargeKnown) {
                    appliedChargeLimitUa =
                        (pagani_bm_has(&b, PbmChargeLimit) && b.value[PbmChargeLimit] >= 0)
                            ? static_cast<uint32_t>(b.value[PbmChargeLimit])
                            : 0u;
                    chargeKnown = true;
                }
            } else {
                thermalIndexMode = false;
                if (pagani_bm_has(&b, PbmChargeLimitMax) &&
                    static_cast<uint32_t>(b.value[PbmChargeLimitMax]) > kThermalIndexMaxProbe) {
                    baselineMaxUa = static_cast<uint32_t>(b.value[PbmChargeLimitMax]);
                } else {
                    baselineMaxUa = kDefaultMaxChargeUa;
                }
                if (pagani_bm_has(&b, PbmChargeLimit) && b.value[PbmChargeLimit] > 0) {
                    baselineChargeLimitUa = static_cast<uint32_t>(b.value[PbmChargeLimit]);
                } else {
                    baselineChargeLimitUa = baselineMaxUa ? baselineMaxUa : kDefaultMaxChargeUa;
                }
                baselineCaptured = true;
            }
            if (!chargeKnown) {
                appliedChargeLimitUa = baselineChargeLimitUa;
                chargeKnown = true;
            }
        }
    }

    bool canWrite(const PbmState &b, const PowerValues &pv) const
    {
        if (!cfg.activeMode) return false;
        if (b.layout == PbmLayoutUnknown || b.layout_assumed != 0) return false;
        if (!pv.valid || !baselineCaptured) return false;
        return true;
    }

    bool vdmSessionActive() const
    {
        return vdmStage >= XmVdmStage::Cmd1 && vdmStage <= XmVdmStage::VerifyProcEnd;
    }

    bool needsRestoreWrite() const
    {
        return cfg.activeMode && stopping && (modifiedChargeLimit || modifiedInputLimit || vdmSessionActive());
    }

    uint64_t nextWakeMs(const PbmState &b, const PowerValues &pv, uint64_t nowMs) const
    {
        if (inFlight || !canWrite(b, pv)) return 0;
        uint64_t d = 0;
        auto pick = [&d](uint64_t t) {
            if (t && (!d || t < d)) d = t;
        };
        if (chargeRetryAtMs > nowMs) pick(chargeRetryAtMs);
        if (inputRetryAtMs > nowMs) pick(inputRetryAtMs);
        if (cfg.xmFastChargeUnlock && b.layout == PbmLayoutQti) {
            if (stopping) {
                if (vdmSessionActive()) {
                    pick(xmRetryAtMs > nowMs ? xmRetryAtMs : (nowMs ? nowMs : 1ULL));
                }
            } else if (xmRetryAtMs > nowMs) {
                pick(xmRetryAtMs);
            } else if (!xmAuthenticSent || !xmSlaveAuthenticSent) {
                pick(nowMs ? nowMs : 1ULL);
            } else if (pv.online && (pv.adapterKind == AdapterKind::UsbPd || pv.adapterKind == AdapterKind::UsbPdPps) &&
                       vdmStage != XmVdmStage::Idle && vdmStage != XmVdmStage::Done) {
                if (xmNextStepMs > nowMs) {
                    pick(xmNextStepMs);
                } else if (xmNextStepMs) {
                    pick(nowMs ? nowMs : 1ULL);
                }
            }
        }
        return d;
    }

    void evaluate(PbmState &b, const PowerValues &pv, uint64_t nowMs)
    {
        evaluate(b, pv, PortHint{}, nowMs);
    }

    void evaluate(PbmState &b, const PowerValues &pv, const PortHint &port, uint64_t nowMs)
    {
        observeBaseline(b, pv);

        if (!stopping) {
            if (cfg.activeMode && validLimitPct(cfg.chargeLimitPct) && cfg.chargeLimitPct > 0 && pv.valid) {
                if (!holdActive && pv.percent >= int64_t(cfg.chargeLimitPct)) {
                    holdActive = true;
                } else if (holdActive && pv.percent <= int64_t(cfg.chargeLimitPct - kLimitHysteresisPct)) {
                    holdActive = false;
                }
            } else {
                holdActive = false;
            }
        } else {
            holdActive = false;
        }

        if (!canWrite(b, pv)) return;
        if (!pv.online) {
            xmPdVerifiedSent = false;
            vdmStage = XmVdmStage::Idle;
            svidChecks = 0;
            xmVdmErrors = 0;
            xmVdmAbortAfterCleanup = false;
            wantDrSwapToHost = false;
            xmNextStepMs = 0;
            needRefreshForSvid = false;
        }
        if (inFlight || b.set_in_flight != 0 || b.queued > 0) return;

        // Lever 0: Xiaomi OEM fast-charge unlock & PD VDM handshake (opcode 0x51 on verified PbmLayoutQti).
        if (evaluateXmFastCharge(b, pv, port, nowMs)) return;

        // Lever 1: Battery charge control limit (BATT_CHG_CTRL_LIM, property 10).
        // On muyu QTI BATTMGR (clmax <= 64), prop 10 is a thermal mitigation index (0..clmax);
        // otherwise it is microamperes.
        if (nowMs >= chargeRetryAtMs) {
            uint32_t wantChargeVal = baselineChargeLimitUa;
            if (!stopping) {
                if (thermalIndexMode) {
                    if (holdActive) {
                        wantChargeVal = baselineMaxUa;
                    } else if (validChargeCapMa(cfg.chargeCapMa) && cfg.chargeCapMa > 0) {
                        wantChargeVal = thermalLevelForMa(cfg.chargeCapMa, baselineMaxUa);
                    }
                } else {
                    if (holdActive) {
                        wantChargeVal = 0u;
                    } else if (validChargeCapMa(cfg.chargeCapMa) && cfg.chargeCapMa > 0) {
                        const uint32_t capUa = cfg.chargeCapMa * 1000u;
                        wantChargeVal = (baselineMaxUa && capUa > baselineMaxUa) ? baselineMaxUa : capUa;
                    }
                }
            }
            const bool liftInheritedThermalCap =
                !stopping && thermalIndexMode && chargeKnown && appliedChargeLimitUa != 0u && wantChargeVal == 0u;
            const bool needChargeWrite =
                stopping ? modifiedChargeLimit
                         : (modifiedChargeLimit || liftInheritedThermalCap || wantChargeVal != baselineChargeLimitUa);
            if (needChargeWrite && (!chargeKnown || appliedChargeLimitUa != wantChargeVal)) {
                if (pagani_bm_set(&b, PBM_OP_BATTERY_SET, PbmPropChargeControlLimit, wantChargeVal, kLeverChargeLimit) == 0) {
                    inFlight = true;
                    inFlightLever = kLeverChargeLimit;
                    inFlightValue = wantChargeVal;
                    return;
                }
            }
        }

        // Lever 2: USB input current limit (USB_INPUT_CURR_LIMIT, property 5).
        if (!pv.online && !cfg.inputSuspend && !modifiedInputLimit) {
            inputKnown = false;
        }
        if (nowMs >= inputRetryAtMs) {
            const bool wantSuspend = !stopping && cfg.inputSuspend;
            const bool liftInheritedInputCap =
                !stopping && !wantSuspend && pv.online && !inputKnown &&
                pagani_bm_has(&b, PbmUsbInputLimit) &&
                static_cast<uint32_t>(b.value[PbmUsbInputLimit]) != kInputLimitUnrestricted;
            const uint32_t wantInputUa = wantSuspend ? 0u : kInputLimitUnrestricted;
            const bool needInputWrite =
                stopping ? modifiedInputLimit : (modifiedInputLimit || wantSuspend || liftInheritedInputCap);
            if (needInputWrite && (!inputKnown || appliedInputLimitUa != wantInputUa)) {
                if (pagani_bm_set(&b, PBM_OP_USB_SET, PbmPropUsbInputLimit, wantInputUa, kLeverInputLimit) == 0) {
                    inFlight = true;
                    inFlightLever = kLeverInputLimit;
                    inFlightValue = wantInputUa;
                    return;
                }
            }
        }
    }

    void onWriteFinished(uint32_t tag, uint32_t value, int32_t result, uint64_t nowMs)
    {
        const bool knownTag = (tag == kLeverChargeLimit || tag == kLeverInputLimit ||
                               tag == kLeverXmAuthentic || tag == kLeverXmSlaveAuthentic ||
                               tag == kLeverXmPdVerified || tag == kLeverXmVdm);
        const PolicyLever lever = knownTag ? static_cast<PolicyLever>(tag) : inFlightLever;
        const uint32_t val = inFlight ? inFlightValue : value;
        inFlight = false;
        inFlightLever = kLeverNone;
        inFlightValue = 0;

        if (result == 0) {
            ++writesSucceeded;
            if (lever == kLeverChargeLimit) {
                appliedChargeLimitUa = val;
                chargeKnown = true;
                modifiedChargeLimit = (val != baselineChargeLimitUa);
                chargeRetryAtMs = 0;
            } else if (lever == kLeverInputLimit) {
                appliedInputLimitUa = val;
                inputKnown = true;
                modifiedInputLimit = (val != kInputLimitUnrestricted);
                inputRetryAtMs = 0;
            } else if (lever == kLeverXmAuthentic) {
                xmAuthenticSent = true;
                xmRetryAtMs = 0;
            } else if (lever == kLeverXmSlaveAuthentic) {
                xmSlaveAuthenticSent = true;
                xmRetryAtMs = 0;
            } else if (lever == kLeverXmVdm) {
                xmRetryAtMs = 0;
                xmVdmErrors = 0;
                switch (vdmStage) {
                    case XmVdmStage::VerifyProcStart:
                        vdmStage = XmVdmStage::Cmd1;
                        xmNextStepMs = nowMs + kVdmShortStepMs;
                        break;
                    case XmVdmStage::Cmd1:
                        vdmStage = XmVdmStage::Cmd2;
                        xmNextStepMs = nowMs + kVdmCmdStepMs;
                        break;
                    case XmVdmStage::Cmd2:
                        vdmStage = XmVdmStage::Cmd3;
                        xmNextStepMs = nowMs + kVdmCmdStepMs;
                        break;
                    case XmVdmStage::Cmd3:
                        vdmStage = XmVdmStage::Cmd4Seed;
                        xmNextStepMs = nowMs + kVdmCmdStepMs;
                        break;
                    case XmVdmStage::Cmd4Seed:
                        vdmStage = XmVdmStage::Cmd5Random;
                        xmNextStepMs = nowMs + kVdmSeedStepMs;
                        break;
                    case XmVdmStage::Cmd5Random:
                        vdmStage = XmVdmStage::Cmd7RemoveComp;
                        xmNextStepMs = nowMs + kVdmRandomStepMs;
                        break;
                    case XmVdmStage::Cmd7RemoveComp:
                        vdmStage = XmVdmStage::Cmd6Verify;
                        xmNextStepMs = nowMs + kVdmCmdStepMs;
                        break;
                    case XmVdmStage::Cmd6Verify:
                        vdmStage = XmVdmStage::VerifyProcEnd;
                        xmNextStepMs = nowMs + kVdmVerifyStepMs;
                        break;
                    case XmVdmStage::VerifyProcEnd:
                        if (xmVdmAbortAfterCleanup) {
                            xmVdmAbortAfterCleanup = false;
                            vdmStage = XmVdmStage::Done;
                            xmNextStepMs = 0;
                        } else {
                            vdmStage = XmVdmStage::SetPdVerified;
                            xmNextStepMs = nowMs + kVdmShortStepMs;
                        }
                        break;
                    default: break;
                }
            } else if (lever == kLeverXmPdVerified) {
                xmPdVerifiedSent = true;
                vdmStage = XmVdmStage::Done;
                xmVdmErrors = 0;
                xmVdmAbortAfterCleanup = false;
                xmRetryAtMs = 0;
                xmNextStepMs = 0;
            }
        } else {
            ++writesRefused;
            if (lever == kLeverChargeLimit) {
                chargeRetryAtMs = nowMs + kRetryBackoffMs;
            } else if (lever == kLeverInputLimit) {
                inputRetryAtMs = nowMs + kRetryBackoffMs;
            } else if (lever == kLeverXmAuthentic || lever == kLeverXmSlaveAuthentic) {
                xmNextStepMs = 0;
                xmRetryAtMs = nowMs + kRetryBackoffMs;
            } else if (lever == kLeverXmPdVerified || lever == kLeverXmVdm) {
                xmNextStepMs = 0;
                if (++xmVdmErrors >= kMaxXmVdmErrors) {
                    xmVdmErrors = 0;
                    xmRetryAtMs = 0;
                    if (vdmStage >= XmVdmStage::Cmd1 && vdmStage <= XmVdmStage::Cmd6Verify) {
                        xmVdmAbortAfterCleanup = true;
                        vdmStage = XmVdmStage::VerifyProcEnd;
                    } else {
                        xmVdmAbortAfterCleanup = false;
                        vdmStage = XmVdmStage::Done;
                    }
                } else {
                    xmRetryAtMs = nowMs + kRetryBackoffMs;
                }
            }
        }
    }

    ChargePolicyView view() const
    {
        ChargePolicyView v;
        v.activeMode = cfg.activeMode;
        v.baselineCaptured = baselineCaptured;
        v.thermalIndexMode = thermalIndexMode;
        v.holdActive = holdActive;
        v.inputSuspended = inputKnown && appliedInputLimitUa == 0u;
        v.modifiedChargeLimit = modifiedChargeLimit;
        v.modifiedInputLimit = modifiedInputLimit;
        v.xmAuthenticOk = xmAuthenticSent;
        v.xmSlaveAuthenticOk = xmSlaveAuthenticSent;
        v.xmPdVerifiedOk = xmPdVerifiedSent;
        v.xmVdmStage = static_cast<uint8_t>(vdmStage);
        v.chargeLimitPct = cfg.chargeLimitPct;
        v.chargeCapMa = cfg.chargeCapMa;
        v.baselineChargeLimitUa = baselineChargeLimitUa;
        v.baselineMaxUa = baselineMaxUa;
        v.appliedChargeLimitUa = appliedChargeLimitUa;
        v.appliedInputLimitUa = appliedInputLimitUa;
        v.writesSucceeded = writesSucceeded;
        v.writesRefused = writesRefused;
        return v;
    }

  private:
    static void makeVdmWords(bool isRandom, uint64_t nowMs, uint32_t out[4])
    {
        const uint32_t lo = static_cast<uint32_t>(nowMs);
        if (isRandom) {
            out[0] = 0x2468ace0u ^ static_cast<uint32_t>(nowMs >> 1);
            out[1] = 0x13579bdfu ^ lo;
            out[2] = 0xfedcba98u;
            out[3] = 0x76543210u;
        } else {
            out[0] = 0x11223344u ^ lo;
            out[1] = 0x55667788u;
            out[2] = 0x99aabbccu;
            out[3] = 0xddeeff01u;
        }
    }

    bool evaluateXmFastCharge(PbmState &b, const PowerValues &pv, const PortHint &port, uint64_t nowMs)
    {
        if (cfg.xmFastChargeUnlock && stopping && b.layout == PbmLayoutQti && vdmSessionActive() && nowMs >= xmRetryAtMs) {
            xmVdmAbortAfterCleanup = true;
            vdmStage = XmVdmStage::VerifyProcEnd;
            if (pagani_bm_set(&b, PBM_OP_XM_SET, PbmPropXmVerifyProcess, 0u, kLeverXmVdm) == 0) {
                inFlight = true;
                inFlightLever = kLeverXmVdm;
                inFlightValue = 0u;
                return true;
            }
            return false;
        }
        if (!cfg.xmFastChargeUnlock || stopping || b.layout != PbmLayoutQti || nowMs < xmRetryAtMs) {
            return false;
        }
        if (!xmAuthenticSent) {
            if (pagani_bm_set(&b, PBM_OP_XM_SET, PbmPropXmAuthentic, 1u, kLeverXmAuthentic) == 0) {
                inFlight = true;
                inFlightLever = kLeverXmAuthentic;
                inFlightValue = 1u;
                return true;
            }
            return false;
        }
        if (!xmSlaveAuthenticSent) {
            if (pagani_bm_set(&b, PBM_OP_XM_SET, PbmPropXmSlaveAuthentic, 1u, kLeverXmSlaveAuthentic) == 0) {
                inFlight = true;
                inFlightLever = kLeverXmSlaveAuthentic;
                inFlightValue = 1u;
                return true;
            }
            return false;
        }
        const bool pdAttached =
            pv.online && (pv.adapterKind == AdapterKind::UsbPd || pv.adapterKind == AdapterKind::UsbPdPps);
        if (!pdAttached || vdmStage == XmVdmStage::Done || nowMs < xmNextStepMs) {
            return false;
        }

        if (vdmStage == XmVdmStage::Idle) {
            if (pagani_bm_has(&b, PbmXmPdo2) && b.value[PbmXmPdo2] == 0) {
                // Keep Idle while pdo2 == 0: avoids DR_SWAP on 5V-only hosts, while still starting VDM if PD updates.
                return false;
            }
            if (port.known && port.connected && port.sink && port.pd && port.partnerType == kUcsiPartnerDfp) {
                wantDrSwapToHost = true;
                vdmStage = XmVdmStage::WaitDrSwap;
                xmNextStepMs = nowMs + kDrSwapSettleMs;
                return false;
            }
            vdmStage = XmVdmStage::CheckSvid;
            svidChecks = 0;
        } else if (vdmStage == XmVdmStage::WaitDrSwap) {
            wantDrSwapToHost = false;
            vdmStage = XmVdmStage::CheckSvid;
            svidChecks = 0;
            needRefreshForSvid = true;
            xmNextStepMs = nowMs + kSvidRefreshDelayMs;
            return false;
        }

        if (vdmStage == XmVdmStage::CheckSvid) {
            const uint32_t svid = pagani_bm_has(&b, PbmXmAdapterSvid)
                                      ? (static_cast<uint32_t>(b.value[PbmXmAdapterSvid]) & 0xffffu)
                                      : 0u;
            if (svid == kXiaomiAdapterSvid) {
                vdmStage = XmVdmStage::VerifyProcStart;
            } else if (svidChecks < kSvidPollMaxAttempts) {
                ++svidChecks;
                needRefreshForSvid = true;
                xmNextStepMs = nowMs + kSvidPollDelayMs;
                return false;
            } else {
                vdmStage = XmVdmStage::SetPdVerified;
            }
        }

        if (vdmStage == XmVdmStage::Cmd4Seed || vdmStage == XmVdmStage::Cmd5Random) {
            uint32_t words[4] = {};
            const bool isRandom = (vdmStage == XmVdmStage::Cmd5Random);
            makeVdmWords(isRandom, nowMs, words);
            const uint32_t prop = isRandom ? PbmPropXmVdmRandom : PbmPropXmVdmSeed;
            if (pagani_bm_set_vdm(&b, prop, words, kLeverXmVdm) == 0) {
                inFlight = true;
                inFlightLever = kLeverXmVdm;
                inFlightValue = 0u;
                return true;
            }
            return false;
        }

        uint32_t xmProp = 0;
        uint32_t xmVal = 0;
        PolicyLever xmLever = kLeverXmVdm;
        switch (vdmStage) {
            case XmVdmStage::VerifyProcStart: xmProp = PbmPropXmVerifyProcess; xmVal = 1u; break;
            case XmVdmStage::Cmd1:            xmProp = PbmPropXmVdmCmd1; xmVal = 0u; break;
            case XmVdmStage::Cmd2:            xmProp = PbmPropXmVdmCmd2; xmVal = 0u; break;
            case XmVdmStage::Cmd3:            xmProp = PbmPropXmVdmCmd3; xmVal = 0u; break;
            case XmVdmStage::Cmd7RemoveComp:  xmProp = PbmPropXmVdmRemoveComp; xmVal = 1u; break;
            case XmVdmStage::Cmd6Verify:      xmProp = PbmPropXmVdmVerify; xmVal = 1u; break;
            case XmVdmStage::VerifyProcEnd:   xmProp = PbmPropXmVerifyProcess; xmVal = 0u; break;
            case XmVdmStage::SetPdVerified:
                xmProp = PbmPropXmPdVerified;
                xmVal = 1u;
                xmLever = kLeverXmPdVerified;
                break;
            default: xmLever = kLeverNone; break;
        }
        if (xmLever != kLeverNone && pagani_bm_set(&b, PBM_OP_XM_SET, xmProp, xmVal, xmLever) == 0) {
            inFlight = true;
            inFlightLever = xmLever;
            inFlightValue = xmVal;
            return true;
        }
        return false;
    }
};

}  // namespace muyupower
