// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "MuyuThermalGuard.h"
#include "SchedGovernor.h"

namespace muyu_thermal {

enum class Profile { Unknown, AC, Performance, Battery, Low, Park };
struct Power {
    bool valid = false, ac = false, low = false, high = false;
    int32_t percent = -1, battery = -2049, pmic = -2049;
    int64_t loadMw = 0, batteryMw = 0;
};

static constexpr uint64_t kBootWarmupMs = 35000ull;

// During early boot warmup, ignore implicit display-dark reports so a transient
// panel dark state cannot bypass warmup, clamp CPUs to idle, or force BusTier::Idle.
// Explicit manual blanking always parks immediately.
inline bool effectiveDark(bool displayDark, bool manualBlanked, uint64_t elapsedMs,
                          uint64_t warmupMs = kBootWarmupMs) {
    return manualBlanked || (displayDark && elapsedMs >= warmupMs);
}

inline bool isBootWarmup(bool dark, uint64_t elapsedMs, uint64_t warmupMs = kBootWarmupMs) {
    return !dark && elapsedMs < warmupMs;
}

inline Profile profile(const Power &p, bool dark, bool wasLow) {
    if (dark) return Profile::Park;
    if (p.low) return Profile::Low;
    if (!p.valid) return Profile::Unknown;
    if (p.ac) return p.high ? Profile::Performance : Profile::AC;
    if (p.percent >= 0 && p.percent <= (wasLow ? 18 : 15)) return Profile::Low;
    return Profile::Battery;
}

inline const char *profileName(Profile mode) {
    switch (mode) {
        case Profile::Park: return "park";
        case Profile::Low: return "low";
        case Profile::Battery: return "battery";
        case Profile::Performance: return "performance";
        case Profile::AC: return "ac";
        default: return "unknown";
    }
}

inline bool isValidCpuCapPct(int value) {
    return value == 0 || (value >= 15 && value <= 100);
}

inline uint32_t resolveCpuCapOverride(int ovr, uint32_t fallback) {
    return (ovr >= 15 && ovr <= 100) ? uint32_t(ovr) : fallback;
}

inline uint32_t gov1EffPrimePct(int capPrimeOvr, uint32_t runPrimePct, uint32_t effBasePct) {
    if (capPrimeOvr >= 15 && capPrimeOvr <= 100) return uint32_t(capPrimeOvr);
    return (runPrimePct > 0u) ? runPrimePct : effBasePct;
}

inline uint32_t applyLegacyEffCapOverride(uint32_t desiredDom0, uint32_t basePct, int capEffOvr,
                                          uint32_t idlePct, bool interactive,
                                          bool missingHot, const CpuEpssTargets &thermalDomainCaps) {
    if (missingHot || !basePct || capEffOvr < 15 || capEffOvr > 100) return desiredDom0;
    if (thermalDomainCaps.pct[0] == kEmergCpuPct ||
        thermalDomainCaps.pct[1] == kEmergCpuPct ||
        thermalDomainCaps.pct[2] == kEmergCpuPct) {
        return desiredDom0;
    }
    const uint32_t ovr = uint32_t(capEffOvr);
    uint32_t p0 = desiredDom0;
    if (idlePct == 0u || interactive) {
        p0 = ovr;
    } else if (ovr < p0) {
        p0 = ovr;
    }
    if (thermalDomainCaps.pct[0] != 0u && thermalDomainCaps.pct[0] < p0)
        p0 = thermalDomainCaps.pct[0];
    return p0;
}

enum class PowerMode : int { Auto = 0, Low = 1, High = 2 };

inline bool isValidPowerMode(int value) {
    return value >= static_cast<int>(PowerMode::Auto) &&
           value <= static_cast<int>(PowerMode::High);
}

inline Profile applyPowerMode(Profile baseMode, int powerMode) {
    if (baseMode == Profile::Park) return Profile::Park;
    if (powerMode == static_cast<int>(PowerMode::Low)) return Profile::Low;
    if (powerMode == static_cast<int>(PowerMode::High)) return Profile::Performance;
    return baseMode;
}

inline uint32_t applyPowerModeGpuCap(uint32_t thermalGpuCap, int powerMode) {
    if (powerMode == static_cast<int>(PowerMode::Low)) {
        if (thermalGpuCap == 0u || thermalGpuCap > kWarmGpuCapLevel)
            return kWarmGpuCapLevel;
    }
    return thermalGpuCap;
}

inline CpuEpssTargets limitTargets(CpuEpssTargets requested, Profile mode) {
    CpuEpssTargets limits{{100, 70, 60}}; // battery and unavailable telemetry
    switch (mode) {
        case Profile::Park: limits = {{25, 20, 15}}; break;
        case Profile::Low: limits = {{48, 48, 40}}; break;
        case Profile::AC: limits = {{100, 85, 80}}; break;
        case Profile::Performance: limits = {{100, 100, 100}}; break;
        default: break;
    }
    for (unsigned d = 0; d < 3; ++d)
        if (requested.pct[d] > limits.pct[d]) requested.pct[d] = limits.pct[d];
    return requested;
}

// Runtime is reported in Mach ticks. The idle counter may have another frequency.
// Convert to a percentage of the same wall window, rounding down conservatively.
inline uint32_t adjustedBusy(uint64_t counter, uint64_t idle, uint64_t mach, uint64_t runtime) {
    if (idle >= counter) return 0;
    const uint64_t gross = (counter - idle) * 10000ull / counter;
    const uint64_t self = !mach ? 0 : runtime >= mach ? 10000 : runtime * 10000ull / mach;
    return gross > self ? static_cast<uint32_t>((gross - self) / 100) : 0;
}

struct Protection {
    uint64_t since[kChannelCount] = {};
    uint64_t last = 0, active = 0, missingHot = 0;
    bool sustained = false, fast = false;
    // Gaps, unverified values and changes of sensor cannot qualify for shutdown.
    bool update(uint64_t now, const ThermalSample &s, unsigned stage, unsigned band) {
        if (now < last || now - last > 250) active = 0;
        last = now;
        missingHot = (missingHot & ~s.verifiedMask) | s.criticalMask;
        bool qualified = false;
        for (unsigned n = 0; n < kChannelCount; ++n) {
            const uint64_t bit = 1ull << n;
            if (!(s.criticalMask & bit)) continue;
            if (!(active & bit)) since[n] = now;
            if (now - since[n] >= 1000) qualified = true;
        }
        active = s.criticalMask;
        const bool rising = qualified && !sustained;
        sustained = qualified;
        fast = stage || band || missingHot || s.socMaxDeci >= (fast ? 970 : 1000) ||
               s.gpuMaxDeci >= (fast ? 820 : 850);
        return rising;
    }
    unsigned intervalMs(bool dark) const { return fast ? 15u : dark ? 1000u : 500u; }
};

// Count episodes, not polling ticks. DOMAIN_STATE alone cannot identify the limiter.
// lowLiveSamples also counts raw live < 80% request samples independent of busy%.
struct ClampMonitor {
    uint32_t requested = 0, live = 0, episodes = 0, lowLiveSamples = 0;
    bool pending = false, clamped = false;
    uint64_t firstLow = 0, last = 0;
    void observe(uint64_t now, uint32_t req, uint32_t actual, bool busy) {
        if (req > 0 && actual > 0 && actual * 100u < req * 80u) ++lowLiveSamples;
        if (req != requested || now < last || now - last > 1500) pending = clamped = false;
        requested = req;
        live = actual;
        last = now;
        if (!req || !actual || !busy || actual * 100u >= req * 85u) {
            pending = clamped = false;
        } else if (actual * 100u < req * 80u) {
            if (!pending) firstLow = now;
            pending = true;
            if (!clamped && now - firstLow >= 100) {
                ++episodes;
                clamped = true;
            }
        } else if (!clamped) pending = false;
    }
};
} // namespace muyu_thermal
