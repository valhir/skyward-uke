// SPDX-License-Identifier: BSD-2-Clause-Patent
// Read-only SM8635 (cliffs / muyu) TSENS v2 thermal guard policy for MuyuGpu.
// Hardware layout verified directly from live-fdt.dts:
//   tsens0@0x0c228000 (14 sensors): s0=aoss-0, s1..2=cpuss-0..1, s3..10=cpu-1-0..3 (P-A720), s11..13=cpu-2-0-0..2 (Prime-X4)
//   tsens1@0x0c229000 (16 sensors): s0=aoss-1, s1..3=cpu-0-0..2 (E-A520), s4..7=nsp, s8..11=gpuss-0..3, s12..15=video/ddr/cam
// Pure C++20 header (no IOKit dependencies) so host ASan/UBSan tests exercise the exact kernel code.
#pragma once

#include <stdint.h>

namespace muyu_thermal {

static constexpr uint64_t kTsens0Base = 0x0c228000ull;
static constexpr uint64_t kTsens1Base = 0x0c229000ull;
static constexpr uint32_t kTsensMapBytes = 0x1000u;
static constexpr unsigned kTsens0Count = 14u;
static constexpr unsigned kTsens1Count = 16u;
static constexpr uint32_t kTsensStatusBase = 0xa0u;
static constexpr uint32_t kTsensValidBit = 1u << 21;
static constexpr uint32_t kTsensTempMask = 0xfffu;
static constexpr int32_t kMinPlausibleDeci = -200;   // -20.0 C
static constexpr int32_t kMaxPlausibleDeci = 1400;   // 140.0 C

// Hysteresis thresholds in deci-Celsius (well below SM8635 95 C GPU passive / 110 C CPU passive / 115 C critical reset).
static constexpr int32_t kWarmSocEnter = 920;    // 92.0 C
static constexpr int32_t kWarmGpuEnter = 860;    // 86.0 C
static constexpr int32_t kWarmSocExit = 840;     // 84.0 C
static constexpr int32_t kWarmGpuExit = 780;     // 78.0 C

static constexpr int32_t kHotSocEnter = 990;     // 99.0 C
static constexpr int32_t kHotGpuEnter = 920;     // 92.0 C
static constexpr int32_t kHotSocExit = 920;      // 92.0 C
static constexpr int32_t kHotGpuExit = 850;      // 85.0 C

static constexpr int32_t kEmergSocEnter = 1050;  // 105.0 C
static constexpr int32_t kEmergGpuEnter = 970;   // 97.0 C
static constexpr int32_t kEmergSocExit = 980;    // 98.0 C
static constexpr int32_t kEmergGpuExit = 900;    // 90.0 C

static constexpr uint32_t kInvalidStreakLimit = 5u;
static constexpr uint32_t kWarmCpuCapPct = 65u;
static constexpr uint32_t kHotCpuCapPct = 40u;
static constexpr uint32_t kEmergCpuPct = 1u;     // sentinel: LUT index 0 (lowest OPP)
static constexpr uint32_t kWarmGpuCapLevel = 7u; // 835 MHz
static constexpr uint32_t kHotGpuCapLevel = 4u;  // 633 MHz
static constexpr uint32_t kEmergGpuCapLevel = 1u;// 255 MHz

static inline int32_t signExtend12(uint32_t raw) {
    int32_t v = static_cast<int32_t>(raw & kTsensTempMask);
    if (v & 0x800) v -= 4096;
    return v;
}

static inline bool decodeTsensStatus(uint32_t raw, int32_t &deciOut) {
    if (!(raw & kTsensValidBit)) return false;
    const int32_t t = signExtend12(raw);
    if (t < kMinPlausibleDeci || t > kMaxPlausibleDeci) return false;
    deciOut = t;
    return true;
}

// Linux tsens-v2 get_temp_tsens_valid retry: up to 3 reads for VALID bit 21;
// if VALID stayed clear, accept two identical consecutive temperature readings.
template <typename ReadFn>
static inline bool readTsensSensor(ReadFn &&read32, unsigned sensor, int32_t &deciOut) {
    uint32_t reads[3] = {};
    for (unsigned r = 0; r < 3u; ++r) {
        reads[r] = read32(kTsensStatusBase + 4u * sensor);
        if (decodeTsensStatus(reads[r], deciOut)) return true;
    }
    uint32_t matched = 0;
    if ((reads[0] & kTsensTempMask) == (reads[1] & kTsensTempMask)) matched = reads[1];
    else if ((reads[1] & kTsensTempMask) == (reads[2] & kTsensTempMask)) matched = reads[2];
    else return false;
    const int32_t t = signExtend12(matched);
    if (t < kMinPlausibleDeci || t > kMaxPlausibleDeci) return false;
    deciOut = t;
    return true;
}

struct ThermalSample {
    int32_t socMaxDeci = -2049;
    int32_t cpuMaxDeci = -2049;
    int32_t gpuMaxDeci = -2049;
    uint8_t hottestCtrl = 0;
    uint8_t hottestSensor = 0;
    uint16_t validCount = 0;
};

template <typename Read0Fn, typename Read1Fn>
static inline ThermalSample sampleSm8635Tsens(bool has0, Read0Fn &&read0, bool has1, Read1Fn &&read1) {
    ThermalSample s{};
    if (has0) {
        for (unsigned i = 0; i < kTsens0Count; ++i) {
            int32_t t = 0;
            if (!readTsensSensor(read0, i, t)) continue;
            ++s.validCount;
            if (t > s.socMaxDeci) {
                s.socMaxDeci = t;
                s.hottestCtrl = 0;
                s.hottestSensor = static_cast<uint8_t>(i);
            }
            if (i >= 1u && t > s.cpuMaxDeci) s.cpuMaxDeci = t;
        }
    }
    if (has1) {
        for (unsigned i = 0; i < kTsens1Count; ++i) {
            int32_t t = 0;
            if (!readTsensSensor(read1, i, t)) continue;
            ++s.validCount;
            if (t > s.socMaxDeci) {
                s.socMaxDeci = t;
                s.hottestCtrl = 1;
                s.hottestSensor = static_cast<uint8_t>(i);
            }
            if (i >= 1u && i <= 3u && t > s.cpuMaxDeci) s.cpuMaxDeci = t;
            if (i >= 8u && i <= 11u && t > s.gpuMaxDeci) s.gpuMaxDeci = t;
        }
    }
    return s;
}

struct ThermalDecision {
    uint32_t stage = 0;        // 0=nominal, 1=warm, 2=hot, 3=emergency
    uint32_t cpuPct = 0;       // 0=read-only, 1=emergency LUT[0], else clamped pct
    uint32_t gpuCapLevel = 0;  // 0=uncapped, else max GPU OPP index (1..11)
    bool changed = false;
    bool unreadableFallback = false;
};

struct ThermalGuardState {
    uint32_t stage = 0;
    uint32_t invalidStreak = 0;
    bool everValid = false;
    bool unreadableActive = false;
    int32_t peakDeci = -2049;

    static inline uint32_t cpuPctForStage(uint32_t basePct, uint32_t st) {
        if (!basePct) return 0u;
        if (st >= 3u) return kEmergCpuPct;
        if (st == 2u) return basePct < kHotCpuCapPct ? basePct : kHotCpuCapPct;
        if (st == 1u) return basePct < kWarmCpuCapPct ? basePct : kWarmCpuCapPct;
        return basePct;
    }

    static inline uint32_t gpuCapForStage(uint32_t st) {
        if (st >= 3u) return kEmergGpuCapLevel;
        if (st == 2u) return kHotGpuCapLevel;
        if (st == 1u) return kWarmGpuCapLevel;
        return 0u;
    }

    ThermalDecision update(const ThermalSample &sample, uint32_t basePct) {
        const uint32_t prevStage = stage;
        const bool prevUnreadable = unreadableActive;

        if (sample.validCount == 0u) {
            ++invalidStreak;
            const uint32_t limit = everValid ? kInvalidStreakLimit : 3u;
            if (invalidStreak >= limit) {
                unreadableActive = true;
                if (stage < 1u) stage = 1u;
            }
        } else {
            everValid = true;
            invalidStreak = 0u;
            unreadableActive = false;
            if (sample.socMaxDeci > peakDeci) peakDeci = sample.socMaxDeci;

            const int32_t soc = sample.socMaxDeci;
            const int32_t gpu = sample.gpuMaxDeci;

            // Step up immediately on any hotter threshold breach.
            if (soc >= kEmergSocEnter || gpu >= kEmergGpuEnter) {
                stage = 3u;
            } else if (soc >= kHotSocEnter || gpu >= kHotGpuEnter) {
                if (stage < 2u) stage = 2u;
                else if (stage == 3u && soc <= kEmergSocExit && gpu <= kEmergGpuExit) stage = 2u;
            } else if (soc >= kWarmSocEnter || gpu >= kWarmGpuEnter) {
                if (stage < 1u) stage = 1u;
                else if (stage == 3u && soc <= kEmergSocExit && gpu <= kEmergGpuExit) stage = 2u;
                else if (stage == 2u && soc <= kHotSocExit && gpu <= kHotGpuExit) stage = 1u;
            } else {
                // Below all enter thresholds: step down smoothly respecting hysteresis.
                if (stage == 3u && soc <= kEmergSocExit && gpu <= kEmergGpuExit) stage = 2u;
                if (stage == 2u && soc <= kHotSocExit && gpu <= kHotGpuExit) stage = 1u;
                if (stage == 1u && soc <= kWarmSocExit && gpu <= kWarmGpuExit) stage = 0u;
            }
        }

        ThermalDecision d{};
        d.stage = stage;
        d.cpuPct = cpuPctForStage(basePct, stage);
        d.gpuCapLevel = gpuCapForStage(stage);
        d.changed = (stage != prevStage) || (unreadableActive != prevUnreadable);
        d.unreadableFallback = unreadableActive;
        return d;
    }
};

static inline unsigned targetLutIndex(unsigned count, uint32_t targetPct) {
    if (count < 2u) return 0u;
    if (targetPct == kEmergCpuPct) return 0u;
    unsigned idx = ((count - 1u) * targetPct) / 100u;
    if (idx < 1u) idx = 1u;
    if (idx >= count) idx = count - 1u;
    return idx;
}

} // namespace muyu_thermal
