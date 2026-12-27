// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unordered_map>
#include <vector>

#include "AudioGpr.h"
#include "AmpBus.h"
#include "MuyuAudio.h"
#include "MuyuAudioAcf.h"
#include "MuyuSpeakerEq.h"
#include "SpeakerDrc.h"
#include "MuyuMicBoard.h"
#include "MuyuAdspGlink.h"
#include "PlaybackAmps.h"
#include "SpeakerMix.h"
#include "output/AudioCapture.h"
#include "output/AudioControl.h"
#include "output/AudioTiming.h"
#include "output/OutputVolume.h"
#include "reach/AudioSequence.h"
#include "reach/PianoAudioReach.h"
#include "reach/PianoGpr.h"
#include "reach/StreamMap.h"

namespace muyupcm {
struct HostMmioBus {
    uint32_t (*rd)(void *ctx, unsigned off) = nullptr;
    void (*wr)(void *ctx, unsigned off, uint32_t val) = nullptr;
    void *ctx = nullptr;
};
struct Mmio {
    HostMmioBus *bus = nullptr;
    uint32_t read(unsigned off) const { return bus ? bus->rd(bus->ctx, off) : 0u; }
    void write(unsigned off, uint32_t val) const {
        if (bus) bus->wr(bus->ctx, off, val);
    }
};
inline uint64_t gHostNowMs = 1000u;
inline uint64_t nowMs() { return gHostNowMs; }
} // namespace muyupcm

inline void IOSleep(unsigned ms) { muyupcm::gHostNowMs += ms; }
inline void IODelay(unsigned us) {
    if (us >= 1000u) muyupcm::gHostNowMs += us / 1000u;
}

#define MUYU_CAPTURE_HOST_TEST 1
#include "capture/SoundWire.cpp"
#include "capture/Wcd9395.cpp"

namespace {

void testOutputVolume() {
    assert(ERHAI_OUTPUT_VOLUME_FLOOR_DB == -58);
    assert(erhai_output_volume_q15(-5) == 0);
    assert(erhai_output_volume_q15(0) == 0);
    assert(erhai_output_volume_q15(1) == 41);
    assert(erhai_output_volume_q15(20) == 328);
    assert(erhai_output_volume_q15(50) == 2387);
    assert(erhai_output_volume_q15(60) == 4628);
    assert(erhai_output_volume_q15(100) == ERHAI_OUTPUT_VOLUME_Q15_ONE);
    assert(erhai_output_volume_q15(200) == ERHAI_OUTPUT_VOLUME_Q15_ONE);

    int32_t prev = -1;
    for (int i = 0; i <= ERHAI_OUTPUT_VOLUME_STEPS; ++i) {
        const int32_t v = erhai_output_volume_q15(i);
        assert(v > prev);
        prev = v;
    }

    assert(erhai_output_scale_sample(10000, 0) == 0);
    assert(erhai_output_scale_sample(10000, ERHAI_OUTPUT_VOLUME_Q15_ONE) == 10000);
    assert(erhai_output_scale_sample(-10000, ERHAI_OUTPUT_VOLUME_Q15_ONE) == -10000);
}

void testSpeakerMix() {
    using namespace muyuaudio;
    assert(muyu_clamp_atten(0x00) == kMinCoreAudioAtten);
    assert(muyu_clamp_atten(0x17) == kMinCoreAudioAtten);
    assert(muyu_clamp_atten(0x18) == 0x18);
    assert(muyu_clamp_atten(0x40) == 0x40);
    assert(muyu_clamp_atten(0x60) == 0x60);
    assert(kDefaultCoreAudioAtten == 0x18u);
    assert(muyu_clamp_atten(0x180) == 0x180);
    assert(muyu_clamp_atten(0x300) == kMaxCoreAudioAtten);

    const int16_t stereo[4] = {1200, -2400, 30000, -30000};
    int16_t tdm[8] = {};
    muyu_mix_stereo_to_tdm4(tdm, stereo, 2, ERHAI_OUTPUT_VOLUME_Q15_ONE);
    // Landscape verified: slot 0/2 = left (bottom-left, top-left); slot 1/3 = right (top-right, bottom-right)
    assert(tdm[0] == 1200 && tdm[2] == 1200);
    assert(tdm[1] == -2400 && tdm[3] == -2400);
    assert(tdm[4] == 30000 && tdm[6] == 30000);
    assert(tdm[5] == -30000 && tdm[7] == -30000);

    muyu_mix_stereo_to_tdm4(tdm, stereo, 2, ERHAI_OUTPUT_VOLUME_Q15_ONE, true);
    // Swapped L/R: slot 0/2 = right, slot 1/3 = left
    assert(tdm[0] == -2400 && tdm[2] == -2400);
    assert(tdm[1] == 1200 && tdm[3] == 1200);
    assert(tdm[4] == -30000 && tdm[6] == -30000);
    assert(tdm[5] == 30000 && tdm[7] == 30000);

    // 96-frame soft fade-in ramp
    int16_t rampStereo[98 * 2] = {};
    for (unsigned i = 0; i < 98; ++i) {
        rampStereo[2 * i] = 9600;
        rampStereo[2 * i + 1] = -9600;
    }
    int16_t rampTdm[98 * 4] = {};
    muyu_mix_stereo_to_tdm4(rampTdm, rampStereo, 98, ERHAI_OUTPUT_VOLUME_Q15_ONE, false, 0, kSoftRampFrames);
    assert(rampTdm[0] == 0 && rampTdm[1] == 0 && rampTdm[2] == 0 && rampTdm[3] == 0);
    for (unsigned i = 1; i < 96; ++i) {
        assert(rampTdm[4 * i + 0] > rampTdm[4 * (i - 1) + 0]);
        assert(rampTdm[4 * i + 2] > rampTdm[4 * (i - 1) + 2]);
        assert(rampTdm[4 * i + 1] < rampTdm[4 * (i - 1) + 1]);
        assert(rampTdm[4 * i + 3] < rampTdm[4 * (i - 1) + 3]);
    }
    assert(rampTdm[4 * 96 + 0] == 9600 && rampTdm[4 * 96 + 2] == 9600);
    assert(rampTdm[4 * 96 + 1] == -9600 && rampTdm[4 * 96 + 3] == -9600);
    assert(rampTdm[4 * 97 + 0] == 9600 && rampTdm[4 * 97 + 2] == 9600);
    assert(rampTdm[4 * 97 + 1] == -9600 && rampTdm[4 * 97 + 3] == -9600);

    // CoreAudioSessionPolicy deadline and sleep adjustment
    assert(CoreAudioSessionPolicy::nextWorkerDeadline(true, 0, true, false, 500) == 500);
    assert(CoreAudioSessionPolicy::nextWorkerDeadline(true, 0, true, false, 0) == 1);
    assert(CoreAudioSessionPolicy::nextWorkerDeadline(true, 1234, true, false, 500) == 1234);
    assert(CoreAudioSessionPolicy::nextWorkerDeadline(false, 0, true, true, 500) == 500);
    assert(CoreAudioSessionPolicy::nextWorkerDeadline(false, 0, true, false, 500) == 0);
    uint64_t d0 = 0, d1 = 1000;
    CoreAudioSessionPolicy::adjustDeadline(d0, 5000);
    CoreAudioSessionPolicy::adjustDeadline(d1, 5000);
    assert(d0 == 0 && d1 == 6000);

    muyu_mix_stereo_to_tdm4(tdm, stereo, 2, 0);
    for (int16_t s : tdm) assert(s == 0);

    // Channel gain composition (master * channel balance * mute)
    assert(muyu_channel_gain_q15(100, 100, false) == ERHAI_OUTPUT_VOLUME_Q15_ONE);
    assert(muyu_channel_gain_q15(50, 100, false) == 2387);
    assert(muyu_channel_gain_q15(100, 0, false) == 0);
    assert(muyu_channel_gain_q15(100, 100, true) == 0);
    assert(muyu_channel_gain_q15(50, 50, false) == (2387 * 2387) / ERHAI_OUTPUT_VOLUME_Q15_ONE);

    // Smooth gain interpolation: fade-in, mute fade-out, opposing L/R balance ramp, partial period continuity
    int16_t smoothIn[100 * 2] = {};
    for (unsigned i = 0; i < 100; ++i) {
        smoothIn[2 * i] = 9600;
        smoothIn[2 * i + 1] = -9600;
    }
    int16_t smoothOut[100 * 4] = {};
    muyu_mix_stereo_to_tdm4_smooth(smoothOut, smoothIn, 100, 0, ERHAI_OUTPUT_VOLUME_Q15_ONE,
                                   ERHAI_OUTPUT_VOLUME_Q15_ONE, 0, false, kSoftRampFrames);
    // Left ramps 0 -> 1 over 96 frames then holds +9600; Right fades 1 -> 0 then holds 0.
    for (unsigned i = 1; i < kSoftRampFrames; ++i) {
        assert(smoothOut[4 * i + 0] > smoothOut[4 * (i - 1) + 0]);
        assert(smoothOut[4 * i + 2] == smoothOut[4 * i + 0]);
        assert(smoothOut[4 * i + 1] > smoothOut[4 * (i - 1) + 1]);
        assert(smoothOut[4 * i + 3] == smoothOut[4 * i + 1]);
    }
    assert(smoothOut[4 * 96 + 0] == 9600 && smoothOut[4 * 96 + 2] == 9600);
    assert(smoothOut[4 * 96 + 1] == 0 && smoothOut[4 * 96 + 3] == 0);

    // Swapped L/R verification on smooth mixer
    muyu_mix_stereo_to_tdm4_smooth(smoothOut, smoothIn, 100, 0, ERHAI_OUTPUT_VOLUME_Q15_ONE,
                                   ERHAI_OUTPUT_VOLUME_Q15_ONE, 0, true, kSoftRampFrames);
    assert(smoothOut[4 * 96 + 0] == 0 && smoothOut[4 * 96 + 2] == 0);
    assert(smoothOut[4 * 96 + 1] == 9600 && smoothOut[4 * 96 + 3] == 9600);

    // Partial period ramp endpoint continuity
    assert(muyu_ramp_end_gain_q15(1000, 9000, 0, 96) == 1000);
    assert(muyu_ramp_end_gain_q15(1000, 9000, 48, 96) == 5000);
    assert(muyu_ramp_end_gain_q15(1000, 9000, 96, 96) == 9000);
    assert(muyu_ramp_end_gain_q15(1000, 9000, 480, 96) == 9000);
}

void testSlotTest() {
    using namespace muyuaudio;
    int16_t buf[480 * 4] = {};

    // Inaudible stays completely silent even inside tone window.
    assert(muyu_fill_slot_test_period(buf, 20, false) == -1);
    for (int16_t s : buf) assert(s == 0);

    // Warmup, inter-slot gaps, inter-round gap, and tail stay silent.
    const unsigned silentPeriods[] = {0u, 19u, 100u, 139u, 500u, 619u, 1100u, 1109u};
    for (unsigned p : silentPeriods) {
        assert(muyu_fill_slot_test_period(buf, p, true) == -1);
        for (int16_t s : buf) assert(s == 0);
    }

    // Verify smooth fade-in starting at 0 on first sample of first active period.
    assert(muyu_fill_slot_test_period(buf, kSlotTestWarmupPeriods, true) == 0);
    assert(buf[0] == 0 && buf[1] == 0 && buf[2] == 0 && buf[3] == 0);

    // Both rounds play slots 0, 1, 2, 3 in sequence with strict channel isolation.
    const unsigned checkPeriods[8] = {25u, 145u, 265u, 385u, 625u, 745u, 865u, 985u};
    for (unsigned idx = 0; idx < 8u; ++idx) {
        const unsigned expectedSlot = idx % 4u;
        assert(muyu_fill_slot_test_period(buf, checkPeriods[idx], true) == int(expectedSlot));
        int maxActive = 0;
        for (unsigned f = 0; f < 480u; ++f) {
            for (unsigned ch = 0; ch < 4u; ++ch) {
                const int v = buf[4u * f + ch];
                if (ch == expectedSlot) {
                    const int av = v < 0 ? -v : v;
                    if (av > maxActive) maxActive = av;
                } else {
                    assert(v == 0);
                }
            }
        }
        assert(maxActive > 5000 && maxActive <= 6144);
    }
}

void testControlAndTiming() {
    assert(piano_audio_control_decode(0, 1, 0) == 0);
    assert(piano_audio_control_decode(0, 1, 55) == 55);
    assert(piano_audio_control_decode(0, 1, 100) == 100);
    assert(piano_audio_control_decode(0, 1, 101) == -1);
    assert(piano_audio_control_decode(0, 2, 0) == 0);
    assert(piano_audio_control_decode(0, 2, 1) == 1);
    assert(piano_audio_control_decode(0, 2, 2) == -1);
    assert(piano_audio_control_decode(0, 3, 0) == 0);
    assert(piano_audio_control_decode(0, 3, 75) == 75);
    assert(piano_audio_control_decode(0, 4, 100) == 100);
    assert(piano_audio_control_decode(0, 4, 101) == -1);
    assert(piano_audio_control_decode(0, 5, 0) == -1);
    assert(piano_audio_control_decode(1, 3, 50) == -1);
    assert(piano_audio_control_decode(1, 4, 50) == -1);

    constexpr unsigned kRing = 8;
    int16_t ring[kRing * 2] = {};
    const int16_t src[6] = {1, 2, 3, 4, 5, 6};
    piano_audio_copy_to_ring(ring, kRing, 6, src, 3, 2);
    assert(ring[12] == 1 && ring[13] == 2);
    assert(ring[14] == 3 && ring[15] == 4);
    assert(ring[0] == 5 && ring[1] == 6);

    int16_t out[6] = {};
    piano_audio_copy_from_ring(out, ring, kRing, 6, 3, 2);
    assert(memcmp(out, src, sizeof src) == 0);

    piano_audio_zero_ring(ring, kRing, 6, 3, 2);
    for (int16_t v : ring) assert(v == 0);
}

void testSurveyAndLookup() {
    using namespace muyuaudio;
    assert(strcmp(kAmps[0].position, "top-left") == 0 && kAmps[0].address == 0x34);
    assert(strcmp(kAmps[1].position, "bottom-left") == 0 && kAmps[1].address == 0x35);
    assert(strcmp(kAmps[2].position, "top-right") == 0 && kAmps[2].address == 0x36);
    assert(strcmp(kAmps[3].position, "bottom-right") == 0 && kAmps[3].address == 0x37);

    struct FakeBus { uint16_t ids[4]; bool ok[4]; };
    FakeBus fb{{0x2113, 0x2113, 0x2113, 0x2113}, {true, true, true, true}};
    auto reader = [](void *ctx, uint8_t addr, uint8_t reg, uint16_t &val) -> bool {
        if (reg != 0 || addr < 0x34 || addr > 0x37) return false;
        const auto *b = static_cast<const FakeBus *>(ctx);
        const unsigned idx = addr - 0x34;
        if (!b->ok[idx]) return false;
        val = b->ids[idx];
        return true;
    };

    const Survey full = survey(&fb, reader);
    assert(full.responded == 0xf && full.matched == 0xf);

    PlaybackAmps amps{};
    amps.ivFaults = 1u << 2;
    for (unsigned i = 0; i < 4; ++i) {
        assert(amps.safeControl(i, 0) == (i == 2 ? 0x4100u : 0u));
        assert(amps.safeControl(i, 0x4103) == 0x4103u);
    }
    assert(!amps.isolateIv(4) && amps.ivFaults == 4);
    Bank bank{};
    bank.summary[0] = 0xc97dd7adu;
    assert(validCalibration(bank, 0) && !validCalibration(bank, 4));
    bank.monitor[0][179] = 1;
    assert(!validCalibration(bank, 0));
    bank.monitor[0][179] = 0;
    bank.profiles[0].registers[56].value = 1;
    assert(!validCalibration(bank, 0));
    for (unsigned ch = 0; ch < 4; ++ch) {
        bank.profiles[ch].channel = uint8_t(ch);
        bank.profiles[ch].id = 0;
    }
    assert(lookup(bank, full, 0, 0) == &bank.profiles[0]);
    assert(lookup(bank, full, 3, 0) == &bank.profiles[3]);
    assert(lookup(bank, full, 4, 0) == nullptr);
    assert(lookup(bank, full, 0, 6) == nullptr);

    fb.ids[2] = 0x1234;
    const Survey mismatch = survey(&fb, reader);
    assert(mismatch.responded == 0xf && mismatch.matched == 0xb);
    assert(lookup(bank, mismatch, 0, 0) == nullptr);

    fb.ok[1] = false;
    const Survey partial = survey(&fb, reader);
    assert(partial.responded == 0xd && partial.matched == 0x9);
}

void testStreamMap() {
    using namespace pianowifi::iova;
    struct MockMmu {
        std::unordered_map<uint32_t, uint32_t> regs;
        uint32_t read(uint32_t off) const {
            auto it = regs.find(off);
            return it == regs.end() ? 0u : it->second;
        }
    } mmu;

    // 16 groups, 80 banks (first S1 = 16), 2 pages (0x2000), OAS = 1 (36-bit)
    mmu.regs[kIdr0] = kIdr0S1ts | 16u;
    mmu.regs[kIdr1] = (16u << 16) | 80u;
    mmu.regs[kIdr2] = kIdr2Ptfs4k | (1u << 4);

    // Firmware masked entry covering 0x1001 and 0x1081 (mask = 0x80) at slot 2, bypass S2CR
    mmu.regs[smrOffset(2)] = 0x80000000u | (0x0080u << 16) | 0x1001u;
    mmu.regs[s2crOffset(2)] = 2u << 16; // bypass
    // Unrelated valid entry at slot 0
    mmu.regs[smrOffset(0)] = 0x80000000u | 0x0400u;
    mmu.regs[s2crOffset(0)] = (0u << 16) | 78u;
    mmu.regs[(2u + 78u) * 4096u] = kSctlrM;

    muyupcm::Match matches[muyupcm::count]{};
    unsigned nMatches = 0, bank = 0, cb = 0, oas = 0;
    const bool ok = muyupcm::findAudioBank(mmu, matches, nMatches, bank, cb, oas);
    assert(ok);
    assert(oas == 1);
    assert(bank == 77); // 78 is used, 79 skipped by b-- > firstS1 (starts at 78) -> 77
    assert(cb == (2u + 77u) * 4096u);
    assert(nMatches == 2); // slot 2 (0x1001|0x1081) + one free slot for 0x1061
    bool sawMasked = false, saw1061 = false;
    for (unsigned i = 0; i < nMatches; ++i) {
        if (matches[i].slot == 2) sawMasked = true;
        if (matches[i].desired == (0x80000000u | 0x1061u)) saw1061 = true;
    }
    assert(sawMasked && saw1061);
}

uint32_t buildGprReply(uint8_t *out, uint32_t opcode, uint32_t srcPort, uint32_t dstPort, uint32_t token,
                       const uint32_t *words, unsigned nWords) {
    const uint32_t total = 24u + nWords * 4u;
    auto put32 = [&](uint32_t off, uint32_t v) {
        out[off + 0] = uint8_t(v);
        out[off + 1] = uint8_t(v >> 8);
        out[off + 2] = uint8_t(v >> 16);
        out[off + 3] = uint8_t(v >> 24);
    };
    put32(0, (GPR_VERSION & 0xfu) | ((GPR_HEADER_BYTES / 4u) << 4) | (total << 8));
    put32(4, GPR_DOMAIN_APPS | (GPR_DOMAIN_ADSP << 8));
    put32(8, srcPort);
    put32(12, dstPort);
    put32(16, token);
    put32(20, opcode);
    for (unsigned i = 0; i < nWords; ++i) put32(24u + i * 4u, words[i]);
    return total;
}

void testSpeakerSequenceAndPump() {
    struct FakeOwner { int onCount = 0, offCount = 0; } owner;
    ArSpeakerPlan plan{};
    ar_speaker_defaults(&plan);
    plan.buffer_phys = 0x10000000u;
    plan.buffer_bytes = 32u * 1024u;
    plan.owner = &owner;
    plan.amps_on = [](void *p) -> int { static_cast<FakeOwner *>(p)->onCount++; return 0; };
    plan.amps_off = [](void *p) -> int { static_cast<FakeOwner *>(p)->offCount++; return 0; };

    unsigned n = 0;
    const ArStep *steps = ar_speaker_steps(&n);
    assert(steps && n > 5);

    ArSeq seq{};
    ar_seq_init(&seq, steps, n, AR_PORT_APM, AR_PORT_PRM, 0x1200u, &plan);

    uint8_t pkt[512] = {};
    uint8_t reply[128] = {};
    for (unsigned guard = 0; guard < 100 && seq.state != ArSeqUp; ++guard) {
        const uint32_t len = ar_seq_next(&seq, pkt, sizeof pkt);
        if (!len) continue;
        assert(seq.state == ArSeqWaiting);
        uint32_t rlen = 0;
        if (seq.pending_answer == ArPrmDone) {
            const uint32_t w[1] = {0};
            rlen = buildGprReply(reply, AR_OP_PRM_REQUEST_DONE, AR_PRM_IID, seq.pending_port, seq.pending_token, w, 1);
        } else if (seq.pending_answer == ArMapped) {
            const uint32_t w[1] = {0xabcdu};
            rlen = buildGprReply(reply, AR_OP_MEM_MAP_DONE, AR_APM_IID, seq.pending_port, seq.pending_token, w, 1);
        } else {
            const uint32_t w[2] = {seq.pending_opcode, 0};
            rlen = buildGprReply(reply, GPR_OP_BASIC_RESULT, AR_APM_IID, seq.pending_port, seq.pending_token, w, 2);
        }
        assert(ar_seq_receive(&seq, reply, rlen) == ArSeqAdvanced);
    }
    assert(seq.state == ArSeqUp && owner.onCount == 1 && seq.handle == 0xabcdu);

    // Period pump: 8 slots, depth 4, wrap across slots 0..7
    ArPump pump{};
    uint64_t dspAddr = 0;
    assert(ar_dsp_address(plan.buffer_phys, plan.stream_id, &dspAddr) == 0);
    assert(ar_pump_init(&pump, dspAddr, seq.handle, AR_PORT_DATA, 8, 3840, 4, 200) == 0);
    for (unsigned iter = 0; iter < 10; ++iter) {
        const int slot = ar_pump_free_slot(&pump);
        assert(slot == int(iter % 8));
        const uint32_t wlen = ar_pump_write(&pump, pkt, sizeof pkt, 100 + iter * 10);
        assert(wlen > 24);
        const uint64_t at = dspAddr + uint64_t(slot) * 3840u;
        const uint32_t w[4] = {uint32_t(at), uint32_t(at >> 32), seq.handle, 0};
        const uint32_t rlen = buildGprReply(reply, AR_OP_WRITE_DONE, AR_IID_PLAY_SHMEM, AR_PORT_DATA,
                                            pump.token_base + uint32_t(slot), w, 4);
        ArAnswer ans{};
        assert(ar_parse(reply, rlen, &ans) == ArWriteDone);
        assert(ar_pump_done(&pump, &ans) == 1);
    }
    assert(pump.sent == 10 && pump.returned == 10 && pump.errors == 0 && pump.in_flight == 0);

    // Timeout check
    assert(ar_pump_write(&pump, pkt, sizeof pkt, 1000) > 0);
    assert(ar_pump_check(&pump, 1100) == 0);
    assert(ar_pump_check(&pump, 1250) == -1);
    assert(pump.late == 1);

    // Clean stop unwind
    ar_seq_stop(&seq);
    for (unsigned guard = 0; guard < 100 && seq.state != ArSeqDown; ++guard) {
        const uint32_t len = ar_seq_next(&seq, pkt, sizeof pkt);
        if (!len) continue;
        uint32_t rlen = 0;
        if (seq.pending_answer == ArPrmDone) {
            const uint32_t w[1] = {0};
            rlen = buildGprReply(reply, AR_OP_PRM_RELEASE_DONE, AR_PRM_IID, seq.pending_port, seq.pending_token, w, 1);
        } else {
            const uint32_t w[2] = {seq.pending_opcode, 0};
            rlen = buildGprReply(reply, GPR_OP_BASIC_RESULT, AR_APM_IID, seq.pending_port, seq.pending_token, w, 2);
        }
        assert(ar_seq_receive(&seq, reply, rlen) == ArSeqAdvanced);
    }
    assert(seq.state == ArSeqDown && owner.offCount == 1 && seq.undo_errors == 0);

    // Multi-session re-init + mid-startup abort (simulating rapid StopIO/StartIO preemption)
    ar_seq_init(&seq, steps, n, AR_PORT_APM, AR_PORT_PRM, 0x1400u, &plan);
    for (unsigned step = 0; step < 3; ++step) {
        const uint32_t len = ar_seq_next(&seq, pkt, sizeof pkt);
        assert(len > 0 && seq.state == ArSeqWaiting);
        uint32_t rlen = 0;
        if (seq.pending_answer == ArPrmDone) {
            const uint32_t w[1] = {0};
            rlen = buildGprReply(reply, AR_OP_PRM_REQUEST_DONE, AR_PRM_IID, seq.pending_port, seq.pending_token, w, 1);
        } else {
            const uint32_t w[2] = {seq.pending_opcode, 0};
            rlen = buildGprReply(reply, GPR_OP_BASIC_RESULT, AR_APM_IID, seq.pending_port, seq.pending_token, w, 2);
        }
        assert(ar_seq_receive(&seq, reply, rlen) == ArSeqAdvanced);
    }
    ar_seq_abort(&seq, ArSeqErrAbort, 0);
    for (unsigned guard = 0; guard < 100 && seq.state != ArSeqFailed && seq.state != ArSeqDown; ++guard) {
        const uint32_t len = ar_seq_next(&seq, pkt, sizeof pkt);
        if (!len) continue;
        uint32_t rlen = 0;
        if (seq.pending_answer == ArPrmDone) {
            const uint32_t w[1] = {0};
            rlen = buildGprReply(reply, AR_OP_PRM_RELEASE_DONE, AR_PRM_IID, seq.pending_port, seq.pending_token, w, 1);
        } else {
            const uint32_t w[2] = {seq.pending_opcode, 0};
            rlen = buildGprReply(reply, GPR_OP_BASIC_RESULT, AR_APM_IID, seq.pending_port, seq.pending_token, w, 2);
        }
        assert(ar_seq_receive(&seq, reply, rlen) == ArSeqAdvanced);
    }
    assert(seq.state == ArSeqFailed && seq.error == ArSeqErrAbort && seq.undo_errors == 0);
}

struct MockSdwState {
    uint32_t activeBank = 0;
    uint32_t ctrl = 0;
    uint32_t linkStatus = 0;
    uint32_t irqStatus = 0;
    uint32_t mcpCfg = 0;
    uint64_t devId1 = 0;
    uint32_t masterDp[2][4] = {};
    uint8_t slaveRegs[0x4000] = {};
    std::vector<uint32_t> readFifo;

    static uint32_t rd(void *ctx, unsigned off) {
        auto *s = static_cast<MockSdwState *>(ctx);
        if (off == 0x0000u) return 0x02000000u;
        if (off == 0x0100u) return 16u << 10;
        if (off == 0x1048u) return s->mcpCfg;
        if (off == 0x104cu) return s->activeBank;
        if (off == 0x1090u) return 1u << 2; // slave 1 attached
        if (off == 0x0538u) return __builtin_bswap32(uint32_t(s->devId1 >> 16));
        if (off == 0x053cu) return uint32_t(__builtin_bswap16(uint16_t(s->devId1 & 0xffffu)));
        if (off == 0x5000u) return s->irqStatus;
        if (off == 0x5050u) return uint32_t(s->readFifo.size()) << 16;
        if (off == 0x5040u) {
            if (s->readFifo.empty()) return 0u;
            const uint32_t v = s->readFifo.front();
            s->readFifo.erase(s->readFifo.begin());
            return v;
        }
        if (off == 0x5064u) return s->linkStatus;
        if (off >= 0x1124u && off < 0x1500u) {
            const unsigned rel = off - 0x1124u;
            const unsigned port = rel / 0x100u;
            const unsigned inPort = rel % 0x100u;
            const unsigned bank = inPort / 0x40u;
            const unsigned reg = (inPort % 0x40u) / 4u;
            if (port == 1u && bank < 2u && reg == 0u) return s->masterDp[bank][0];
        }
        return 0u;
    }

    static void wr(void *ctx, unsigned off, uint32_t val) {
        auto *s = static_cast<MockSdwState *>(ctx);
        if (off == 0x0004u) {
            s->ctrl = val;
            if (val == 3u) s->linkStatus = 1u;
            return;
        }
        if (off == 0x1048u) {
            s->mcpCfg = val;
            return;
        }
        if (off == 0x5008u) {
            s->irqStatus &= ~val;
            return;
        }
        if (off == 0x5020u) {
            const unsigned data = (val >> 24) & 0xffu;
            const unsigned target = (val >> 20) & 0xfu;
            const unsigned reg = val & 0xffffu;
            if (target == 15u && (reg == 0x60u || reg == 0x70u)) {
                s->activeBank = (reg == 0x70u) ? 1u : 0u;
                s->irqStatus |= 1u << 10;
            } else if (reg < sizeof(s->slaveRegs)) {
                s->slaveRegs[reg] = uint8_t(data);
            }
            return;
        }
        if (off == 0x5024u) {
            const unsigned id = (val >> 16) & 0xfu;
            const unsigned reg = val & 0xffffu;
            const uint8_t d = (reg < sizeof(s->slaveRegs)) ? s->slaveRegs[reg] : 0u;
            s->readFifo.push_back((id << 8) | d);
            return;
        }
        if (off >= 0x1124u && off < 0x1500u) {
            const unsigned rel = off - 0x1124u;
            const unsigned port = rel / 0x100u;
            const unsigned inPort = rel % 0x100u;
            const unsigned bank = inPort / 0x40u;
            const unsigned reg = (inPort % 0x40u) / 4u;
            if (port == 1u && bank < 2u && reg < 4u) s->masterDp[bank][reg] = val;
        }
    }
};

void testMicBoardAndWcd9395() {
    assert(muyu::micboard::channels == 2u);
    assert(muyu::micboard::tx_master == 0x06d30000u);
    assert(muyu::micboard::rx_master == 0x06ad0000u);
    assert(muyu::micboard::tx_macro == 0x06ae0000u);
    assert(muyu::micboard::rx_macro == 0x06ac0000u);
    assert(muyu::micboard::va_macro == 0x06d44000u);
    assert(muyu::micboard::lpi == 0x06e80000u);
    assert(muyu::micboard::lpi_reset_pin == 12u);
    assert(muyu::micboard::tx_uid == 3u && muyu::micboard::rx_uid == 4u);
    assert(muyu::micboard::manufacturer == 0x0217u && muyu::micboard::part == 0x010eu);
    assert(muyu::micboard::micbias_mv == 2750u && muyu::micboard::adc_gain == 12u);
    assert(muyu::micboard::paths[0].amic == 1u && muyu::micboard::paths[0].adc == 1u &&
           muyu::micboard::paths[0].bias == 1u && muyu::micboard::paths[0].dec == 0u);
    assert(muyu::micboard::paths[1].amic == 5u && muyu::micboard::paths[1].adc == 4u &&
           muyu::micboard::paths[1].bias == 4u && muyu::micboard::paths[1].dec == 1u);
    assert(strcmp(muyu::micboard::supply_names[0], "bobb1") == 0 && muyu::micboard::supply_mv[0] == 0u);
    assert(strcmp(muyu::micboard::supply_names[1], "ldob7") == 0 && muyu::micboard::supply_mv[1] == 1800u);
    assert(muyu::micboard::ldo_ppids[0] == 0x1e4u && muyu::micboard::ldo_ppids[1] == 0x1c7u);

    MockSdwState hw{};
    hw.devId1 = (uint64_t(muyu::micboard::tx_uid) << 40) | (uint64_t(muyu::micboard::manufacturer) << 24) |
                (uint64_t(muyu::micboard::part) << 8) | 0x05u;
    hw.slaveRegs[0x3405] = 0x03u;
    muyupcm::HostMmioBus mmioBus = {MockSdwState::rd, MockSdwState::wr, &hw};
    muyucapture::SoundWire bus{};
    bus.master.bus = &mmioBus;

    assert(bus.start(muyu::micboard::tx_uid));
    assert(bus.slave == 1u && bus.identifier == hw.devId1);

    assert(muyucapture::prepareWcd(bus));
    assert((hw.slaveRegs[0x3001] & 0xc0u) == 0x80u);
    for (unsigned reg : {0x3022u, 0x3023u, 0x3025u, 0x3026u}) {
        assert((hw.slaveRegs[reg] & 0x3fu) == 35u);
    }

    assert(muyucapture::setWcdCapture(bus, true));
    assert(hw.slaveRegs[0x3022] == (0x40u | 35u));
    assert(hw.slaveRegs[0x3023] == 35u);
    assert(hw.slaveRegs[0x3025] == 35u);
    assert(hw.slaveRegs[0x3026] == (0x40u | 35u));
    assert((hw.slaveRegs[0x3127] & 7u) == 1u);         // ADC1 <- AMIC1
    assert(((hw.slaveRegs[0x3128] >> 3) & 7u) == 4u);  // ADC4 <- AMIC5
    assert((hw.slaveRegs[0x300e] & 31u) == 12u);       // ADC1 gain
    assert((hw.slaveRegs[0x3011] & 31u) == 12u);       // ADC4 gain
    assert(hw.slaveRegs[0x3405] == 0u);

    assert(muyucapture::setWcdCapture(bus, true, 18u));
    assert((hw.slaveRegs[0x300e] & 31u) == 18u);
    assert((hw.slaveRegs[0x3011] & 31u) == 18u);

    assert(bus.stream(true));
    const unsigned activeMaskReg = 0x120u + 0x10u * hw.activeBank;
    assert(hw.slaveRegs[activeMaskReg] == 0x09u); // ADC1 | ADC4 on DP1
    assert((hw.masterDp[hw.activeBank][0] >> 24) == 0x09u);

    assert(bus.stream(false));
    assert(hw.slaveRegs[0x120u + 0x10u * hw.activeBank] == 0u);
    assert(muyucapture::setWcdCapture(bus, false));
    assert((hw.slaveRegs[0x3022] & 0xc0u) == 0u);
    assert((hw.slaveRegs[0x3026] & 0xc0u) == 0u);
    assert((hw.slaveRegs[0x3408] & 0x18u) == 0u);

    uint8_t dummy = 0xffu;
    hw.irqStatus |= 1u << 4;
    assert(!bus.read(0x3001u, dummy) && (bus.lastIrq & (1u << 4)));
    hw.irqStatus &= ~(1u << 4);
    hw.readFifo.clear();
    bus.readId = 0u;
    hw.readFifo.push_back((14u << 8) | 0x5au);
    assert(!bus.read(0x3001u, dummy));
    hw.readFifo.clear();
    assert(bus.read(0x3001u, dummy));
}

void runCaptureSeqToEnd(ArSeq &seq, bool stop) {
    uint8_t pkt[GPR_MAX_PACKET]{}, reply[GPR_MAX_PACKET]{};
    const int target = stop ? ArSeqDown : ArSeqUp;
    if (stop) ar_seq_stop(&seq);
    for (unsigned guard = 0; guard < 120 && seq.state != target; ++guard) {
        const uint32_t len = ar_seq_next(&seq, pkt, sizeof pkt);
        if (!len) continue;
        assert(seq.state == ArSeqWaiting);
        uint32_t rlen = 0;
        if (seq.pending_answer == ArPrmDone) {
            const uint32_t w[1] = {0};
            const uint32_t op = seq.pending_undo ? AR_OP_PRM_RELEASE_DONE : AR_OP_PRM_REQUEST_DONE;
            rlen = buildGprReply(reply, op, AR_PRM_IID, seq.pending_port, seq.pending_token, w, 1);
        } else if (seq.pending_answer == ArMapped) {
            const uint32_t w[1] = {0x99887766u};
            rlen = buildGprReply(reply, AR_OP_MEM_MAP_DONE, AR_APM_IID, seq.pending_port, seq.pending_token, w, 1);
        } else {
            const uint32_t w[2] = {seq.pending_opcode, 0};
            rlen = buildGprReply(reply, GPR_OP_BASIC_RESULT, AR_APM_IID, seq.pending_port, seq.pending_token, w, 2);
        }
        assert(ar_seq_receive(&seq, reply, rlen) == ArSeqAdvanced);
    }
    assert(seq.state == target && seq.undo_errors == 0);
}

void testCaptureSequenceAndPump() {
    ArMicPlan plan{};
    ar_mic_defaults(&plan);
    plan.buffer_phys = 0x10008000u;
    plan.buffer_bytes = 32768u;

    unsigned nClocks = 0;
    const ArStep *clockSteps = ar_capture_clock_steps(&nClocks);
    assert(nClocks == 4u);
    ArSeq clocks{};
    ar_seq_init(&clocks, clockSteps, nClocks, AR_PORT_APM, AR_PORT_PRM, 0x20000400u, &plan);
    runCaptureSeqToEnd(clocks, false);

    unsigned nGraph = 0;
    const ArStep *graphSteps = ar_capture_graph_steps(&nGraph);
    assert(nGraph > 0u);
    ArSeq graph{};
    ar_seq_init(&graph, graphSteps, nGraph, AR_PORT_APM, AR_PORT_PRM, 0x20000600u, &plan);
    runCaptureSeqToEnd(graph, false);
    assert(graph.handle == 0x99887766u);

    uint64_t dspAddr = 0;
    assert(ar_dsp_address(plan.buffer_phys, plan.stream_id, &dspAddr) == 0);
    ArPump capPump{};
    const uint32_t capPort = AR_PORT_DATA + 1u;
    assert(ar_pump_init_capture(&capPump, dspAddr, graph.handle, capPort, 16u, 960u, 4u, 500u) == 0);
    capPump.token_base = 0x60000010u;

    uint8_t pkt[GPR_MAX_PACKET]{}, reply[GPR_MAX_PACKET]{};
    for (unsigned i = 0; i < 4u; ++i) {
        const int slot = ar_pump_free_slot(&capPump);
        assert(slot == int(i));
        assert(ar_pump_write(&capPump, pkt, sizeof pkt, 100u + i * 5u) > 24u);
    }
    assert(ar_pump_free_slot(&capPump) == -1);
    for (unsigned i = 0; i < 4u; ++i) {
        const uint64_t at = dspAddr + uint64_t(i) * 960u;
        const uint32_t w[14] = {0u, uint32_t(at), uint32_t(at >> 32), graph.handle, 960u};
        const uint32_t rlen = buildGprReply(reply, AR_OP_READ_DONE, AR_IID_CAP_SHMEM, capPort,
                                            capPump.token_base + i, w, 14);
        ArAnswer ans{};
        assert(ar_parse(reply, rlen, &ans) == ArReadDone);
        assert(ans.data_bytes == 960u);
        assert(ar_pump_done(&capPump, &ans) == 1);
    }
    assert(capPump.returned == 4u && capPump.returned_bytes == 3840u && capPump.errors == 0u && capPump.in_flight == 0u);

    assert(ar_pump_write(&capPump, pkt, sizeof pkt, 1000u) > 0u);
    assert(ar_pump_check(&capPump, 1400u) == 0);
    assert(ar_pump_check(&capPump, 1600u) == -1 && capPump.late == 1u);

    runCaptureSeqToEnd(graph, true);
    runCaptureSeqToEnd(clocks, true);

    assert(piano_audio_input_q15(-1) == -1 && piano_audio_input_q15(101) == -1);
    assert(piano_audio_input_q15(0) == 0 && piano_audio_input_q15(100) == 32767);
    int32_t prev = -1;
    for (int i = 0; i <= 100; ++i) {
        const int32_t q = piano_audio_input_q15(i);
        assert(q > prev);
        prev = q;
    }
    AudioCapturePcm pcmStats{};
    for (int16_t s : {int16_t(0), int16_t(1000), int16_t(-32768), int16_t(32767)}) audio_capture_sample(&pcmStats, s);
    assert(pcmStats.frames == 4u && pcmStats.nonzero == 3u && pcmStats.peak == 32768u && pcmStats.clipped == 2u);
}

void testLimitsAndPreflight() {
    using namespace muyuaudio;
    AudioGpr gpr{};
    gpr.state(true, 1000u);
    assert(gpr.deadline == 16000u && gpr.next == 1100u);

    assert(kMinCoreAudioAtten == 0x18u);
    assert(PlaybackAmps::kMinSafeTempC <= -20 && PlaybackAmps::kMaxSafeTempC >= 105);

    // Bitwise GPIO preflight accepts varied pull/drive bits (even with pulse=false),
    // while still rejecting non-149 eGPIO island bits and invalid muxes.
    // On a flat RAM buffer (without open-drain pull-up hardware on bit 0), passing
    // preflight executes drive/restore (changing pins[1] from 3u to 2u) whereas
    // preflight rejection returns before touching pins[1] (leaving pins[1] == 3u).
    uint32_t pins[2048] = {};
    uint32_t resets[4][4] = {};
    auto initValid = [&](uint32_t sdaCtl, uint32_t sclCtl, uint32_t r149Ctl) {
        memset(pins, 0, sizeof pins);
        memset(resets, 0, sizeof resets);
        pins[0] = sdaCtl;
        pins[1] = 3u;
        pins[1024] = sclCtl;
        pins[1025] = 3u;
        resets[0][0] = 0x1u;
        resets[1][0] = r149Ctl;
        resets[2][0] = 0x1u;
        resets[3][0] = 0x1u;
    };
    auto setupBus = [&](AmpBus &b) {
        b = {};
        b.base = pins;
        for (unsigned i = 0; i < 4; ++i) b.reset[i] = resets[i];
    };

    AmpBus bus{};
    Survey sv{};
    initValid(0x201u, 0x205u, 0x803u);
    setupBus(bus);
    (void)bus.probe(sv, [](void *, unsigned) {}, false, false);
    assert(pins[1] == 2u && pins[1025] == 2u);

    initValid(0x203u, 0x203u, 0x801u);
    setupBus(bus);
    (void)bus.probe(sv, [](void *, unsigned) {}, true, false);
    assert(pins[1] == 2u && bus.resetHigh[0] == 2u && bus.resetHigh[1] == 2u);

    // Reject unrelated mux on I2C lines (mux > 1) and eGPIO ownership on non-149 reset pins.
    initValid(0x209u, 0x203u, 0x801u);
    setupBus(bus);
    assert(!bus.probe(sv, [](void *, unsigned) {}, true, false));
    assert(pins[1] == 3u && bus.resetHigh[0] == 0u);

    initValid(0x203u, 0x203u, 0x801u);
    resets[0][0] = 0x801u;
    setupBus(bus);
    assert(!bus.probe(sv, [](void *, unsigned) {}, true, false));
    assert(pins[1] == 3u && bus.resetHigh[0] == 0u);
}

void testCaptureVrmOffSymmetry() {
    // Verify capture supplies (bobb1, ldob7) encode symmetric enable/disable VRM batches.
    static_assert(sizeof(muyu::micboard::supply_names) / sizeof(*muyu::micboard::supply_names) == 2u,
                  "expected bobb1 and ldob7");
    assert(strcmp(muyu::micboard::supply_names[0], "bobb1") == 0);
    assert(strcmp(muyu::micboard::supply_names[1], "ldob7") == 0);
    assert(muyu::micboard::supply_mv[0] == 0u);
    assert(muyu::micboard::supply_mv[1] == 1800u);
    assert(muyu::micboard::lpi_reset_pin == 12u);

    for (unsigned i = 0; i < 2u; ++i) {
        const uint32_t base = 0x40000u + i * 0x100u;
        muyuadsp::VrmBatch en{}, dis{};
        assert(muyuadsp::vrmEncodeEnable(base, muyu::micboard::supply_mv[i], &en));
        assert(muyuadsp::vrmEncodeDisable(base, &dis));
        assert(en.addrs[en.count - 1u] == base + 4u && en.vals[en.count - 1u] == 1u);
        assert(dis.count == 2u && dis.addrs[0] == base + 4u && dis.vals[0] == 0u);
        assert(dis.addrs[1] == base + 8u && dis.vals[1] == 0u);
    }
}

}  // namespace

static void testCaptureClientWantFifoReset() {
    // Mirror MuyuCapture's want/clientWant/tapClients/FIFO state transitions directly.
    struct CapState {
        enum : unsigned { kFifo = 16u };
        bool want = false, clientWant = false;
        uint32_t tapClients = 0, epoch = 0;
        unsigned wr = 0, rd = 0, frames = 0;
        int16_t fifo[kFifo] = {};
        void updateWant() {
            const bool next = clientWant || tapClients > 0u;
            if (want == next) return;
            want = next;
            ++epoch;
            frames = wr = rd = 0;
        }
        void request(bool input) {
            if (clientWant != input) {
                clientWant = input;
                frames = wr = rd = 0;
            }
            updateWant();
        }
        void tapDelta(int d) {
            if (d > 0) ++tapClients;
            else if (d < 0 && tapClients > 0u) --tapClients;
            updateWant();
        }
        void push(int16_t sample) {
            if (!clientWant) return;
            if (frames == kFifo) { rd = (rd + 1u) % kFifo; --frames; }
            fifo[wr] = sample;
            wr = (wr + 1u) % kFifo;
            ++frames;
        }
        unsigned pop(int16_t *out) {
            if (!want || !frames) return 0u;
            *out = fifo[rd];
            rd = (rd + 1u) % kFifo;
            --frames;
            return 1u;
        }
    } cap;

    cap.tapDelta(1);
    assert(cap.want && !cap.clientWant && cap.epoch == 1u);
    cap.request(true);
    assert(cap.want && cap.clientWant && cap.epoch == 1u);
    cap.push(1234);
    cap.push(5678);
    assert(cap.frames == 2u);

    // Stopping clientWant while tapClients keeps want==true must still drop stale FIFO frames.
    cap.request(false);
    assert(cap.want && !cap.clientWant && cap.epoch == 1u && cap.frames == 0u && cap.wr == 0u && cap.rd == 0u);
    int16_t s = 0;
    assert(cap.pop(&s) == 0u);

    // Restarting clientWant delivers only newly captured frames.
    cap.request(true);
    assert(cap.want && cap.clientWant && cap.epoch == 1u && cap.frames == 0u);
    cap.push(4321);
    assert(cap.pop(&s) == 1u && s == 4321);
    cap.tapDelta(-1);
    assert(cap.want && cap.tapClients == 0u);
    cap.request(false);
    assert(!cap.want && cap.epoch == 2u);
}

static void testSpeakerEq() {
    using namespace muyuaudio;
    static_assert(kSpeakerEqStages == 7u, "expected 7-band EQ");
    assert(kSpeakerEqPreGainQ15 == 25566LL);
    assert(kSpeakerEqSoftClipKnee == 28672LL);
    assert(kSpeakerEqSoftClipHeadroom == 4095LL);

    // Coefficient magnitude bound guarantees zero signed int64 overflow with kSpeakerEqStateLimit.
    for (unsigned s = 0; s < kSpeakerEqStages; ++s) {
        const auto &c = kSpeakerEqStagesTable[s];
        const int64_t vals[5] = {c.b0, c.b1, c.b2, c.ma1, c.ma2};
        for (int64_t v : vals) {
            assert(v > -(1LL << 28) && v < (1LL << 28));
        }
    }

    // Soft-clipper: linear up to knee, asymptotic & odd-symmetric above knee, bounded to [-32767, 32767].
    assert(speakerEqSoftClip(0) == 0);
    assert(speakerEqSoftClip(28672) == 28672);
    assert(speakerEqSoftClip(-28672) == -28672);
    assert(speakerEqSoftClip(100000) > 28672 && speakerEqSoftClip(100000) <= 32767);
    assert(speakerEqSoftClip(-100000) < -28672 && speakerEqSoftClip(-100000) >= -32767);
    assert(speakerEqSoftClip(100000) == -speakerEqSoftClip(-100000));

    // Default bypass (enabled = false) is bit-exact pass-through and preserves state.
    SpeakerEq eq;
    int16_t bypassBuf[8] = {0, 1234, -5678, 32767, -32768, 42, -42, 1};
    int16_t origBuf[8];
    memcpy(origBuf, bypassBuf, sizeof(origBuf));
    eq.processStereoInPlace(bypassBuf, 4u, false);
    assert(memcmp(bypassBuf, origBuf, sizeof(origBuf)) == 0);
    for (unsigned ch = 0; ch < 2u; ++ch) {
        for (unsigned s = 0; s < kSpeakerEqStages; ++s) {
            assert(eq.z1[ch][s] == 0 && eq.z2[ch][s] == 0);
        }
    }

    // Impulse response on L channel: non-zero peak, R strictly isolated at 0, decays to exact 0.
    constexpr unsigned kImpulseFrames = 48000u;
    std::vector<int16_t> imp(kImpulseFrames * 2u, 0);
    imp[0] = 30000;
    eq.processStereoInPlace(imp.data(), kImpulseFrames, true);
    int16_t maxAbsL = 0;
    for (unsigned i = 0; i < kImpulseFrames; ++i) {
        const int16_t l = imp[2u * i + 0u];
        const int16_t r = imp[2u * i + 1u];
        assert(r == 0);
        assert(l >= -32767 && l <= 32767);
        const int16_t al = static_cast<int16_t>(l < 0 ? -l : l);
        if (al > maxAbsL) maxAbsL = al;
    }
    assert(maxAbsL > 5000);
    // Tail must be strictly silent (stability + anti-denormal flush).
    for (unsigned i = kImpulseFrames - 256u; i < kImpulseFrames; ++i) {
        assert(imp[2u * i] == 0);
    }
    for (unsigned s = 0; s < kSpeakerEqStages; ++s) {
        assert(eq.z1[0][s] == 0 && eq.z2[0][s] == 0);
    }

    // Extreme full-scale alternating square wave: strictly bounded, zero UB overflow.
    eq.reset();
    std::vector<int16_t> sq(4096u * 2u);
    for (unsigned i = 0; i < 4096u; ++i) {
        sq[2u * i + 0u] = (i & 1u) ? -32768 : 32767;
        sq[2u * i + 1u] = (i & 1u) ? 32767 : -32768;
    }
    eq.processStereoInPlace(sq.data(), 4096u, true);
    for (int16_t v : sq) {
        assert(v >= -32767 && v <= 32767);
    }

    // Saturation guard inside single-stage biquad step with huge adversarial input.
    int64_t z1 = kSpeakerEqStateLimit;
    int64_t z2 = -kSpeakerEqStateLimit;
    const int64_t y = speakerEqBiquadStep(kSpeakerEqStagesTable[0], INT64_MAX / 4, z1, z2);
    assert(y >= -kSpeakerEqStateLimit && y <= kSpeakerEqStateLimit);
    assert(z1 >= -kSpeakerEqStateLimit && z1 <= kSpeakerEqStateLimit);
    assert(z2 >= -kSpeakerEqStateLimit && z2 <= kSpeakerEqStateLimit);

    // reset() guarantees deterministic repeatability.
    eq.reset();
    int16_t a[4] = {12000, -12000, 0, 0};
    int16_t b[4] = {12000, -12000, 0, 0};
    eq.processStereoInPlace(a, 2u, true);
    eq.reset();
    eq.processStereoInPlace(b, 2u, true);
    assert(memcmp(a, b, sizeof(a)) == 0);
}

static void testAcfMultiProfileSelector() {
    using namespace muyuaudio;
    Survey full{};
    full.responded = 0xfu;
    full.matched = 0xfu;
    Survey partial{};
    partial.responded = 0x7u;
    partial.matched = 0x7u;

    Bank bank{};
    const uint8_t pids[3] = {0u, 6u, 10u};
    for (unsigned ch = 0u; ch < 4u; ++ch) {
        for (unsigned k = 0u; k < 3u; ++k) {
            const unsigned slot = ch * 3u + k;
            bank.profiles[slot].channel = static_cast<uint8_t>(ch);
            bank.profiles[slot].id = pids[k];
            bank.profiles[slot].registers[0] = {0x0001u, static_cast<uint16_t>(0x100u + slot)};
        }
    }

    // All 12 valid slots 0..11 resolve directly without fallback.
    for (unsigned slot = 0u; slot < kAcfSlotCount; ++slot) {
        assert(clampAcfSlot(slot) == slot);
        const AcfSlotSelection sel = selectAcfProfileSlot(bank, full, slot);
        assert(sel.valid && !sel.usedFallback);
        assert(sel.profile == &bank.profiles[slot]);
        assert(sel.slot == slot);
        assert(sel.channel == slot / 3u);
        assert(sel.profileId == pids[slot % 3u]);
    }

    // Out-of-bounds slots safely fall back to slot 0.
    for (unsigned badSlot : {12u, 13u, 99u, 0xffffffffu}) {
        assert(clampAcfSlot(badSlot) == 0u);
        const AcfSlotSelection sel = selectAcfProfileSlot(bank, full, badSlot);
        assert(sel.valid && sel.usedFallback);
        assert(sel.profile == &bank.profiles[0] && sel.slot == 0u);
    }

    // Invalid entry (unknown profile ID) triggers fallback; invalid fallback fails closed.
    bank.profiles[5].id = 99u;
    const AcfSlotSelection badEntry = selectAcfProfileSlot(bank, full, 5u, 0u);
    assert(badEntry.valid && badEntry.usedFallback && badEntry.profile == &bank.profiles[0]);
    const AcfSlotSelection badBoth = selectAcfProfileSlot(bank, full, 5u, 5u);
    assert(!badBoth.valid && badBoth.profile == nullptr);

    // Incomplete chip survey always fails closed.
    const AcfSlotSelection noSurvey = selectAcfProfileSlot(bank, partial, 0u);
    assert(!noSurvey.valid && noSurvey.profile == nullptr);

    // Channel + profileId lookup and fallback to profile 0.
    const AcfSlotSelection ch1p6 = selectAcfChannelProfile(bank, full, 1u, 6u);
    assert(ch1p6.valid && !ch1p6.usedFallback && ch1p6.channel == 1u && ch1p6.profileId == 6u);
    const AcfSlotSelection ch1p10 = selectAcfChannelProfile(bank, full, 1u, 10u);
    assert(ch1p10.valid && ch1p10.usedFallback && ch1p10.channel == 1u && ch1p10.profileId == 0u);
    const AcfSlotSelection badCh = selectAcfChannelProfile(bank, full, 4u, 0u);
    assert(!badCh.valid && badCh.profile == nullptr);
}

void testSpeakerDrc() {
    using namespace muyuaudio;
    SpeakerDrc drc{};

    // 1. Bypass is bit-for-bit identity.
    int16_t bypass[4] = {1234, -5678, 32767, -32768};
    int16_t orig[4] = {1234, -5678, 32767, -32768};
    drc.processStereoInPlace(bypass, 2u, false);
    for (size_t i = 0u; i < 4u; ++i) assert(bypass[i] == orig[i]);

    // 2. Silence stays exact zero.
    int16_t zero[16] = {};
    drc.processStereoInPlace(zero, 8u, true);
    for (int16_t s : zero) assert(s == 0);

    // 3. Quiet signal (-24 dBFS, ~2000) gets +6 dB makeup boost (~3990).
    drc.reset();
    int16_t quiet[64];
    for (size_t i = 0u; i < 32u; ++i) {
        quiet[2u * i] = 2000;
        quiet[2u * i + 1u] = -2000;
    }
    drc.processStereoInPlace(quiet, 32u, true);
    assert(quiet[62] > 3800 && quiet[62] < 4100);
    assert(quiet[63] == -quiet[62]);

    // 4. Full-scale transient (INT16_MIN/MAX) never exceeds ceiling (-0.5 dBFS).
    drc.reset();
    int16_t loud[512];
    for (size_t i = 0u; i < 256u; ++i) {
        loud[2u * i] = (i & 1u) ? -32768 : 32767;
        loud[2u * i + 1u] = 1000;
    }
    drc.processStereoInPlace(loud, 256u, true);
    for (size_t i = 0u; i < 256u; ++i) {
        assert(loud[2u * i] <= SpeakerDrc::kCeiling && loud[2u * i] >= -SpeakerDrc::kCeiling);
        assert(loud[2u * i + 1u] <= SpeakerDrc::kCeiling && loud[2u * i + 1u] >= -SpeakerDrc::kCeiling);
    }
    // Stereo linking: quiet right channel is attenuated along with loud left channel.
    assert(SpeakerDrc::absSample(loud[511]) < 1500);
}

int main() {
    testOutputVolume();
    testSpeakerMix();
    testLimitsAndPreflight();
    testSlotTest();
    testControlAndTiming();
    testSurveyAndLookup();
    testStreamMap();
    testSpeakerSequenceAndPump();
    testMicBoardAndWcd9395();
    testCaptureSequenceAndPump();
    testCaptureVrmOffSymmetry();
    testCaptureClientWantFifoReset();
    testSpeakerEq();
    testSpeakerDrc();
    testAcfMultiProfileSelector();
    printf("muyu audio_host: all tests passed\n");
    return 0;
}
