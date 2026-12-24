// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include "AmpBus.h"
#include "MuyuAudioAcf.h"
#if __has_include(<MuyuAudioBank.h>)
#include <MuyuAudioBank.h>
#endif

namespace muyuaudio {

// AW88261 quad-amp I2C control for Core Audio playback and diagnostics.
// Preserves the stock four-slot ACF while suppressing DSP IV feedback.
struct PlaybackAmps {
    static constexpr int kMinSafeTempC = -20;
    static constexpr int kMaxSafeTempC = 105;

    AmpBus bus;
    Survey ids;
    unsigned failedChannel, failedRegister;
    uint16_t status[4], temp[4];
    bool configured, audible;
    unsigned ivFaults;

    unsigned safeControl(unsigned i, unsigned bits) const {
        return (ivFaults & (1u << i)) ? bits | 0x4100u : bits;
    }

    // TODO: runtime IV validity/IRQ source 待对照 muyu 实时 FDT/厂商模块核实.
    // Latch before I/O. A failed mute requires full shutdown by the caller.
    bool isolateIv(unsigned i) {
        if (i >= 4 || !bus.acquired) return false;
        ivFaults |= 1u << i;
        return control(i, configured ? 0x4100 : 0x4103);
    }

    bool read(unsigned i, uint8_t reg, uint16_t &v) {
        uint8_t bytes[2];
        if (bus.master.writeRead(kAmps[i].address, &reg, 1, bytes, 2) != pianoaudio::I2c::ok) {
            failedChannel = i;
            failedRegister = reg;
            return false;
        }
        v = (uint16_t(bytes[0]) << 8) | bytes[1];
        return true;
    }

    bool write(unsigned i, uint8_t reg, uint16_t v) {
        uint8_t bytes[] = {reg, uint8_t(v >> 8), uint8_t(v)};
        if (bus.master.write(kAmps[i].address, bytes, 3) == pianoaudio::I2c::ok) return true;
        failedChannel = i;
        failedRegister = reg;
        return false;
    }

    static int signed10(uint16_t v) { return int(v & 511) - int(v & 512); }

    bool control(unsigned i, unsigned bits) {
        uint16_t v;
        bits = safeControl(i, bits);
        return read(i, 4, v) && write(i, 4, (v & ~0x4103u) | bits) &&
               read(i, 4, v) && (v & 0x4103u) == bits;
    }

    bool preset(void (*delay)(void *, unsigned), uint16_t atten = 0x100, unsigned acfSlot = 0u) {
#if __has_include(<MuyuAudioBank.h>)
        if (ids.matched != 15 || configured) return false;
        for (unsigned i = 0; i < 4; ++i)
            if (!validCalibration(kStockBank, i)) return false;
        ivFaults = 0;
        const uint16_t clampedAtten = atten & 0x3ffu;
        const unsigned safeSlot = clampAcfSlot(acfSlot);
        const unsigned requestedProfileId = (safeSlot < kAcfSlotCount) ? kStockBank.profiles[safeSlot].id : 0u;
        for (unsigned i = 0; i < 4; ++i) {
            const AcfSlotSelection sel = selectAcfChannelProfile(kStockBank, ids, i, requestedProfileId);
            const auto *p = sel.valid ? sel.profile : nullptr;
            if (!p || !write(i, 0, 0x55aa)) return false;
            delay(nullptr, 2000);
            for (auto r : p->registers) {
                if (r.address == 0x50) continue;  // per-device calibration below
                if (r.address == 4) r.value |= 0x4103;
                if (r.address == 5) r.value = (r.value & 0xfc00u) | clampedAtten;
                if (r.address == 8) r.value &= ~0x40;
                if (!write(i, r.address, r.value)) return false;
            }
            uint16_t a, b, c, d, v;
            if (!read(i, 0x78, a) || !read(i, 0x7c, b) || !read(i, 0x79, c) || !read(i, 0x7d, d)) return false;
            const unsigned cal = 8192 * (1000 + signed10(a & b)) / (1000 + signed10(c & d));
            if (!write(i, 0x50, cal) || !read(i, 0x50, v) || v != cal || !control(i, 0x4103) ||
                !read(i, 5, v) || (v & 1023u) != clampedAtten) return false;
            if (!read(i, 8, v) || (v & 0x40)) {
                isolateIv(i);
                failedChannel = i;
                failedRegister = 8;
                // An unconfirmed IV disable still aborts the entire preset.
                return false;
            }
        }
        configured = true;
#else
        (void)delay;
        (void)atten;
        (void)acfSlot;
#endif
        return configured;
    }

    bool healthy() {
        for (unsigned i = 0; i < 4; ++i) {
            failedChannel = i;
            if (!read(i, 1, status[i]) || (status[i] & 0x483b) != 0x11 ||
                !read(i, 0x22, temp[i]) || signed10(temp[i]) > kMaxSafeTempC ||
                signed10(temp[i]) < kMinSafeTempC) {
                return false;
            }
        }
        return true;
    }

    bool waitHealthy(void (*delay)(void *, unsigned), unsigned maxTries, unsigned stepUs) {
        for (unsigned attempt = 0; attempt < maxTries; ++attempt) {
            if (healthy()) return true;
            if ((status[failedChannel] & 0x480au) != 0 ||
                signed10(temp[failedChannel]) > kMaxSafeTempC ||
                signed10(temp[failedChannel]) < kMinSafeTempC) {
                return false;
            }
            if (attempt + 1 < maxTries) delay(nullptr, stepUs);
        }
        return false;
    }

    bool setAtten(uint16_t atten) {
        if (!configured) return false;
        const uint16_t clamped = atten & 0x3ffu;
        for (unsigned i = 0; i < 4; ++i) {
            uint16_t v = 0;
            if (!read(i, 5, v) || !write(i, 5, (v & 0xfc00u) | clamped) ||
                !read(i, 5, v) || (v & 1023u) != clamped) {
                return false;
            }
        }
        return true;
    }

    bool powerMuted(void (*delay)(void *, unsigned)) {
        if (!configured) return false;
        for (unsigned i = 0; i < 4; ++i) if (!control(i, 0x4102)) return false;
        delay(nullptr, 2000);
        if (!waitHealthy(delay, 10, 2000)) return false;
        for (unsigned i = 0; i < 4; ++i) if (!control(i, 0x4100)) return false;
        delay(nullptr, 2000);
        return waitHealthy(delay, 5, 2000);
    }

    bool unmute() {
        if (!configured || ivFaults == 15 || !healthy()) return false;
        for (unsigned i = 0; i < 4; ++i) if (!control(i, 0)) return false;
        audible = true;
        return true;
    }

    bool muteOnly() {
        if (!configured) return false;
        for (unsigned i = 0; i < 4; ++i) if (!control(i, 0x4100)) return false;
        audible = false;
        return true;
    }

    void shutdown() {
        if (!bus.acquired) return;
        if (configured) for (unsigned i = 0; i < 4; ++i) control(i, 0x4103);
        for (unsigned i = 2; i < 6; ++i) bus.store(bus.pin(i) + 1, 0);
        audible = configured = false;
        bus.restore(6);
    }
};

}  // namespace muyuaudio
