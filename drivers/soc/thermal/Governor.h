// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "MuyuThermalGuard.h"
#include "SchedGovernor.h"

namespace muyu_thermal {

enum class Profile { Unknown, AC, Performance, Battery, Low, Park };
struct Power {
    bool valid = false, ac = false, low = false, high = false;
    int32_t percent = -1, battery = kTempInvalidDeci, pmic = kTempInvalidDeci;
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
    return p.high ? Profile::Performance : Profile::Battery;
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

// Battery and unknown telemetry stay responsive (matching AC) instead of silently
// slashing P/X4 to 70%/60% on unplug. When muyu-thermal-performance=1 or
// kern.muyu_power_mode=2 is enabled, profile()/applyPowerMode() selects Performance
// (100/100/100 and 84/89/94 C smooth burst window) on both AC and battery;
// when coolInputBoost is true (stage == 0 && band == 0, not Park/Low), AC/Battery/Unknown
// do not clip interactive input-boost headroom below 100% (thermal/user overrides still win).
inline CpuEpssTargets limitTargets(CpuEpssTargets requested, Profile mode, bool coolInputBoost = false) {
    CpuEpssTargets limits{{100, 85, 80}}; // battery and unavailable telemetry
    switch (mode) {
        case Profile::Park: limits = {{25, 20, 15}}; break;
        case Profile::Low: limits = {{48, 48, 40}}; break;
        case Profile::AC: limits = {{100, 85, 80}}; break;
        case Profile::Performance: limits = {{100, 100, 100}}; break;
        default: break;
    }
    if (coolInputBoost && (mode == Profile::AC || mode == Profile::Battery || mode == Profile::Unknown)) {
        limits = {{100, 100, 100}};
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
    bool sustained = false, fast = false, bandFast = false;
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
        fast = stage || missingHot || s.socMaxDeci >= (fast ? 970 : 1000) ||
               s.gpuMaxDeci >= (fast ? 820 : 850);
        bandFast = (band >= 1u);
        return rising;
    }
    unsigned intervalMs(bool dark) const { return fast ? 15u : bandFast ? 100u : dark ? 1000u : 500u; }
};

// Count episodes, not polling ticks. DOMAIN_STATE alone cannot identify the limiter.
// lowLiveSamples counts non-transient live < 80% request samples independent of busy%;
// transientLowSamples counts samples observed mid-transition or torn across concurrent writes.
struct ClampMonitor {
    uint32_t requested = 0, live = 0, episodes = 0, lowLiveSamples = 0, transientLowSamples = 0;
    bool pending = false, clamped = false;
    uint64_t firstLow = 0, last = 0;
    void observe(uint64_t now, uint32_t req, uint32_t actual, bool busy, bool transient = false) {
        if (transient) {
            if (req > 0 && actual > 0 && actual * 100u < req * 80u) ++transientLowSamples;
            requested = req;
            live = actual;
            last = now;
            pending = clamped = false;
            return;
        }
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

// Read EPSS PERF_STATE before DOMAIN_STATE so a concurrent gov=1 switch does not tear
// the pair into (old low live, new high request). When live < 80% of request, re-sample
// once after a short settle delay and flag concurrent transitions or just-issued commits
// as transient rather than polluting lowLiveSamples or ClampMonitor episodes.
template <typename ReadFn, typename DelayFn>
inline bool sampleEpssDomainSnapshot(ReadFn &&readWord, unsigned coreCount, unsigned maxLut,
                                     uint32_t &requestedMhz, uint32_t &liveMhz, bool &transient,
                                     DelayFn &&delayUs, uint32_t settleDelayUs = 150u,
                                     bool recentlyCommitted = false) {
    static constexpr unsigned kEnableWord = 0x000u / 4u;
    static constexpr unsigned kDomStateWord = 0x020u / 4u;
    static constexpr unsigned kLutWord = 0x100u / 4u;
    static constexpr unsigned kPerfWord = 0x320u / 4u;
    requestedMhz = 0;
    liveMhz = 0;
    transient = false;
    if (!(readWord(kEnableWord) & 1u)) return false;

    auto readOnce = [&](uint32_t &reqOut, uint32_t &liveOut) {
        unsigned count = 0, last = 0;
        for (; count < maxLut; ++count) {
            const unsigned value = readWord(kLutWord + count) & 0xffu;
            if (!value || value == last) break;
            last = value;
        }
        unsigned idx = 0;
        for (unsigned i = 0; i < coreCount && i < 4u; ++i) {
            const unsigned vote = readWord(kPerfWord + i) & 0xffu;
            if (vote < count && vote > idx) idx = vote;
        }
        reqOut = count ? (((readWord(kLutWord + idx) & 0xffu) * 192u + 5u) / 10u) : 0u;
        liveOut = ((readWord(kDomStateWord) & 0xffu) * 192u + 5u) / 10u;
    };

    readOnce(requestedMhz, liveMhz);
    if (requestedMhz > 0u && liveMhz > 0u && liveMhz * 100u < requestedMhz * 80u) {
        if (settleDelayUs > 0u) delayUs(settleDelayUs);
        uint32_t req2 = 0, live2 = 0;
        readOnce(req2, live2);
        if (req2 != requestedMhz || (recentlyCommitted && live2 * 100u < req2 * 80u)) {
            transient = true;
        }
        requestedMhz = req2;
        liveMhz = live2;
    }
    return true;
}

inline int formatDeciOrNA(int32_t deci, bool valid, char *buf, size_t n) {
    if (!buf || !n) return 0;
    if (!valid) {
        static constexpr char kNa[] = "n/a";
        size_t i = 0;
        for (; i + 1u < n && kNa[i]; ++i) buf[i] = kNa[i];
        buf[i] = '\0';
        return int(i);
    }
    char rev[16];
    size_t r = 0;
    const bool neg = deci < 0;
    uint64_t mag = neg ? uint64_t(-(int64_t(deci))) : uint64_t(deci);
    if (mag == 0u) {
        rev[r++] = '0';
    } else {
        while (mag > 0u) {
            rev[r++] = char('0' + (mag % 10u));
            mag /= 10u;
        }
    }
    size_t pos = 0;
    if (neg && pos + 1u < n) buf[pos++] = '-';
    while (r > 0u && pos + 1u < n) buf[pos++] = rev[--r];
    buf[pos] = '\0';
    return int(pos);
}
} // namespace muyu_thermal
