// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure-integer stereo-linked soft-knee DRC / limiter for Xiaomi Pad 7 Pro (muyu)
// built-in quad AW88261 speakers. Zero floating-point (-mgeneral-regs-only safe)
// and zero heap allocation; operates purely in software before hardware PCM mix
// without touching AW88261 IV feedback protection (reg 0x08 bit 6 stays off).
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace muyuaudio {

struct SpeakerDrc {
    // Q15 fixed-point unity = 32768.
    static constexpr int32_t kUnityQ15     = 32768;
    // Default +6.0 dB makeup gain (10^(6/20) * 32768 ~= 65381) lifts quiet/mid material.
    static constexpr int32_t kDefaultMakeupQ15 = 65381;
    // Compression threshold (~ -12 dBFS post-makeup: 8230 / 32768).
    static constexpr int32_t kThreshold    = 8230;
    // Hard safety limiter ceiling (-0.5 dBFS: 30929 / 32768) prevents clipping.
    static constexpr int32_t kCeiling      = 30929;
    // 3:1 compression above threshold.
    static constexpr int32_t kRatio        = 3;
    // Envelope time constants at 48 kHz: attack = 1/32 (~0.7 ms), release = 1/2048 (~43 ms).
    static constexpr int32_t kAttackShift  = 5;
    static constexpr int32_t kReleaseShift = 11;

    int32_t env = 0;         // Tracked post-makeup stereo peak envelope (>= 0)
    int32_t gainQ15 = kUnityQ15;

    void reset() {
        env = 0;
        gainQ15 = kUnityQ15;
    }

    static int32_t absSample(int32_t s) {
        return s < 0 ? -s : s;
    }

    static int16_t clamp16(int32_t v) {
        if (v > 32767) return 32767;
        if (v < -32768) return -32768;
        return int16_t(v);
    }

    // Computes stereo-linked compression gain (Q15, <= kUnityQ15) for a tracked envelope.
    static int32_t computeCompGainQ15(int32_t peakEnv) {
        if (peakEnv <= kThreshold) return kUnityQ15;
        const int32_t excess = peakEnv - kThreshold;
        int32_t target = kThreshold + (excess / kRatio);
        if (target > kCeiling) target = kCeiling;
        return int32_t((int64_t(target) * kUnityQ15) / peakEnv);
    }

    // Symmetric signed shift-right by 15 (rounds away from negative bias, zero DC offset).
    static int64_t divPow2Sym15(int64_t x) {
        return x < 0 ? -((-x) >> 15) : (x >> 15);
    }

    // Processes interleaved 16-bit stereo PCM in place (n frames = 2*n int16_t samples).
    void processStereoInPlace(int16_t *stereo, size_t frames, bool enabled,
                              int32_t makeupQ15 = kDefaultMakeupQ15) {
        if (!enabled || !stereo || frames == 0u) return;
        const int32_t effMakeup = (makeupQ15 > 0) ? makeupQ15 : kUnityQ15;

        for (size_t i = 0u; i < frames; ++i) {
            const int64_t lPre = divPow2Sym15(int64_t(stereo[2u * i]) * effMakeup);
            const int64_t rPre = divPow2Sym15(int64_t(stereo[2u * i + 1u]) * effMakeup);
            const int64_t lMag = lPre < 0 ? -lPre : lPre;
            const int64_t rMag = rPre < 0 ? -rPre : rPre;
            const int32_t lAbs = lMag > 0x7fffffffLL ? 0x7fffffff : int32_t(lMag);
            const int32_t rAbs = rMag > 0x7fffffffLL ? 0x7fffffff : int32_t(rMag);
            const int32_t peak = (lAbs >= rAbs) ? lAbs : rAbs;

            if (peak > env) {
                const int32_t diff = peak - env;
                const int32_t step = diff >> kAttackShift;
                env += (step > 0) ? step : 1;
            } else if (peak < env) {
                const int32_t diff = env - peak;
                const int32_t step = diff >> kReleaseShift;
                env -= (step > 0) ? step : 1;
            }

            int32_t g = computeCompGainQ15(env);
            // Instant peak look-free safety ceiling clamp against fast transients.
            if (peak > 0) {
                const int64_t projected = (int64_t(peak) * g) >> 15;
                if (projected > kCeiling) {
                    g = int32_t((int64_t(kCeiling) * kUnityQ15) / peak);
                }
            }
            gainQ15 = g;

            const int32_t lOut = int32_t(divPow2Sym15(lPre * g));
            const int32_t rOut = int32_t(divPow2Sym15(rPre * g));
            stereo[2u * i]      = clamp16(lOut);
            stereo[2u * i + 1u] = clamp16(rOut);
        }
    }
};

}  // namespace muyuaudio
