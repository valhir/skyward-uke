// SPDX-License-Identifier: BSD-2-Clause-Patent
// Clean-room DisplayPort 1.4 Alt-Mode core for SM8635 (muyu / cliffs).
//
// Includes:
//   - PMIC GLINK AltMode (0x800c PAN) encoder/decoder & UCSI (0x800b) SET_UOR(DFP) builder
//   - AUX channel interface + verbatim aux-cfg0..9 initialization & calibration retry
//   - DPCD parser & sink readiness gating
//   - EDID 1.4 + CEA-861 parser with checksum, DTD, preferred-mode & cap validation
//   - Clean-room QMP DP PHY v6.0.0 ("4nm-v1.1") state-machine interface
//     (NO GPL register tables; parameterized calibration struct for hardware bringup)
//   - CR+EQ link training with bounded retries, TPS4/3/2 selection, rate/lane/map fallback
//   - Overflow-safe Q32.32 MSA / TU / MVID / NVID math (zero float, zero 128-bit div)
//   - DPU 10.0.1 CTL_1/INTF_0 + UBWC 4.0/4.3 SSPP descriptor helper
//   - HPD short-IRQ settle logic, resume guard, and DpController lifecycle manager
//
// Zero kernel dependencies; host-tested under ASan/UBSan.
#pragma once

#include "PianoDpBoard.h"
#include "Wcd939xAuxSwitch.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#if defined(KERNEL) || defined(XNU_KERNEL_PRIVATE)
#include <libkern/libkern.h>
#else
#include <stdio.h>
#endif

namespace pianodp {

// ---- PMIC GLINK AltMode protocol (owner 0x800c PAN) ----
constexpr uint32_t kAltModeMsgReqResp   = 1u;
constexpr uint32_t kAltModeMsgNotify    = 2u;
constexpr uint32_t kAltModeOpLegacyInd  = 0x13u;
constexpr uint32_t kAltModeOpWriteReq   = 0x15u;
constexpr uint32_t kAltModeOpNotifyInd  = 0x16u;
constexpr uint32_t kAltModeCmdPanEn     = 0x10u;
constexpr uint32_t kAltModeCmdPanAck    = 0x11u;
constexpr uint32_t kAltModeReqBytes     = 24u;

constexpr uint16_t kDpSvid              = 0xff01u;
constexpr uint8_t  kMuxNoConn           = 0u;
constexpr uint8_t  kMuxUsb3Only         = 1u;
constexpr uint8_t  kMuxDp4Lane          = 2u;
constexpr uint8_t  kMuxUsb3Dp           = 3u;
constexpr uint8_t  kMuxTunneling        = 4u;

constexpr uint8_t  kOriNormal           = 0u; // CC1
constexpr uint8_t  kOriReverse          = 1u; // CC2
constexpr uint8_t  kOriNone             = 2u;

constexpr uint8_t  kPinHpdOut           = 0u;
constexpr uint8_t  kPinC                = 3u;
constexpr uint8_t  kPinD                = 4u;
constexpr uint8_t  kPinE                = 5u;

constexpr uint8_t  kLaneMapStraight     = 0xe4u;
constexpr uint8_t  kLaneMapReversed     = 0x1bu;

constexpr uint32_t kMaxModes            = 16u;
constexpr uint32_t kIrqPollMs           = 50u;
constexpr uint32_t kIrqSettleMs         = 1500u;
constexpr uint32_t kLinkSettleMs        = 200u;
constexpr uint32_t kResumeGuardMs       = 10000u;

// Standard DPCD addresses.
constexpr uint32_t kDpcdRev             = 0x00000u;
constexpr uint32_t kDpcdLinkBwSet       = 0x00100u;
constexpr uint32_t kDpcdLaneCountSet    = 0x00101u;
constexpr uint32_t kDpcdTrainPatSet     = 0x00102u;
constexpr uint32_t kDpcdTrainLane0Set   = 0x00103u;
constexpr uint32_t kDpcdDownspreadCtrl  = 0x00107u;
constexpr uint32_t kDpcdMainLinkCoding  = 0x00108u;
constexpr uint32_t kDpcdSinkCount       = 0x00200u;
constexpr uint32_t kDpcdLane01Status    = 0x00202u;
constexpr uint32_t kDpcdSetPower        = 0x00600u;

// UCSI GLINK framing (owner 0x800b, command SET_UOR = 0x09, DFP = bit 0).
constexpr uint32_t kUcsiOpWrite         = 0x12u;
constexpr uint32_t kUcsiV1BufferBytes   = 48u;
constexpr uint32_t kUcsiWriteMsgBytes   = 12u + kUcsiV1BufferBytes + 4u; // 64 bytes
constexpr uint64_t kUcsiCmdSetUor       = 0x09ULL;
constexpr uint64_t kUcsiUorDfp          = 1ULL << 23; // Connector role = DFP (bits [25:23] = 1)

// ---- Byte helpers ----
inline uint16_t le16(const uint8_t *p) {
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8));
}

inline uint32_t le32(const uint8_t *p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

inline void putLe32(uint8_t *p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xffu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xffu);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xffu);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xffu);
}

inline void putLe64(uint8_t *p, uint64_t v) {
    putLe32(p, static_cast<uint32_t>(v & 0xffffffffULL));
    putLe32(p + 4u, static_cast<uint32_t>(v >> 32));
}

// ---- AltMode PAN & UCSI SET_UOR(DFP) ----
enum class AltDecodeResult : uint8_t {
    Ignored = 0,
    Ack     = 1,
    Notify  = 2,
};

struct AltModeEvent {
    uint16_t svid        = 0u;
    uint16_t vid         = 0u;
    uint8_t  portIdx     = 0u;
    uint8_t  orientation = kOriNone;
    uint8_t  muxCtrl     = kMuxNoConn;
    uint8_t  pinAssign   = kPinHpdOut;
    uint8_t  hpdState    = 0u;
    uint8_t  hpdIrq      = 0u;
    uint8_t  isLegacy    = 0u;
};

inline uint32_t encodeAltModeWriteReq(uint8_t out[kAltModeReqBytes], uint32_t cmd, uint32_t arg) {
    putLe32(out + 0u,  board::kPmicGlinkAltModeOwner);
    putLe32(out + 4u,  kAltModeMsgReqResp);
    putLe32(out + 8u,  kAltModeOpWriteReq);
    putLe32(out + 12u, cmd);
    putLe32(out + 16u, arg);
    putLe32(out + 20u, 0u);
    return kAltModeReqBytes;
}

inline uint32_t encodePanEnable(uint8_t out[kAltModeReqBytes]) {
    return encodeAltModeWriteReq(out, kAltModeCmdPanEn, 0u);
}

inline uint32_t encodePanAck(uint8_t out[kAltModeReqBytes], uint32_t portIdx) {
    return encodeAltModeWriteReq(out, kAltModeCmdPanAck, portIdx);
}

inline AltDecodeResult decodeAltMode(const uint8_t *data, uint32_t len, AltModeEvent &out) {
    out = {};
    out.orientation = kOriNone;
    if (!data || len < 12u) return AltDecodeResult::Ignored;
    if (le32(data + 0u) != board::kPmicGlinkAltModeOwner) return AltDecodeResult::Ignored;

    const uint32_t opWord = le32(data + 8u);
    const uint32_t op = opWord & 0xffu;
    const uint16_t hdrSvid = static_cast<uint16_t>(opWord >> 16);

    if (op == kAltModeOpWriteReq) return AltDecodeResult::Ack;

    if (op == kAltModeOpNotifyInd) {
        if (len >= 13u) out.portIdx = data[12];
        if (len >= 14u) out.orientation = (data[13] <= 1u) ? data[13] : kOriNone;
        if (len >= 15u) out.muxCtrl = data[14];
        if (len >= 18u) out.vid = le16(data + 16u);
        const uint16_t bodySvid = (len >= 20u) ? le16(data + 18u) : 0u;
        out.svid = hdrSvid ? hdrSvid : bodySvid;
        if (out.svid == kDpSvid && len >= 21u) {
            const uint8_t dpByte = data[20];
            out.pinAssign = dpByte & 0x3fu;
            out.hpdState = (dpByte >> 6) & 1u;
            out.hpdIrq = (dpByte >> 7) & 1u;
        }
        return AltDecodeResult::Notify;
    }

    if (op == kAltModeOpLegacyInd) {
        if (len >= 16u) {
            const uint32_t n = le32(data + 12u);
            out.portIdx = static_cast<uint8_t>(n & 0xffu);
            const uint8_t ori = static_cast<uint8_t>((n >> 8) & 0xffu);
            out.orientation = (ori <= 1u) ? ori : kOriNone;
            out.muxCtrl = static_cast<uint8_t>((n >> 16) & 0xffu);
            out.pinAssign = static_cast<uint8_t>((n >> 24) & 0x3fu);
            out.hpdState = static_cast<uint8_t>((n >> 30) & 1u);
            out.hpdIrq = static_cast<uint8_t>((n >> 31) & 1u);
            out.svid = hdrSvid ? hdrSvid :
                ((out.muxCtrl == kMuxDp4Lane || out.muxCtrl == kMuxUsb3Dp) ? kDpSvid : 0u);
        } else {
            if (len >= 13u) out.portIdx = data[12];
            out.svid = hdrSvid;
        }
        out.isLegacy = 1u;
        return AltDecodeResult::Notify;
    }

    return AltDecodeResult::Ignored;
}

inline bool altModeIsDpActive(const AltModeEvent &ev, bool *outFourLane = nullptr, bool *outReverse = nullptr) {
    const bool active = (ev.svid == kDpSvid) &&
                        (ev.muxCtrl == kMuxDp4Lane || ev.muxCtrl == kMuxUsb3Dp);
    if (outFourLane) {
        if (ev.muxCtrl == kMuxDp4Lane) *outFourLane = true;
        else if (ev.muxCtrl == kMuxUsb3Dp) *outFourLane = false;
        else *outFourLane = (ev.pinAssign == kPinC || ev.pinAssign == kPinE);
    }
    if (outReverse) *outReverse = (ev.orientation == kOriReverse);
    return active;
}

// Encodes a UCSI 1.x write message (owner 0x800b, opcode 0x12) issuing SET_UOR(DFP)
// on connector `connectorNum` (1-based). Ready to pass directly to sm8750_usbc_send().
inline uint32_t encodeUcsiSetUorDfp(uint8_t out[kUcsiWriteMsgBytes], uint8_t connectorNum = 1u) {
    memset(out, 0, kUcsiWriteMsgBytes);
    putLe32(out + 0u, board::kPmicGlinkUcsiOwner);
    putLe32(out + 4u, kAltModeMsgReqResp);
    putLe32(out + 8u, kUcsiOpWrite);
    // UCSI buffer starts at offset 12: VERSION(0), CCI(4), CONTROL(8), MSG_IN(16), MSG_OUT(32).
    const uint64_t ctrl = kUcsiCmdSetUor |
                          (static_cast<uint64_t>(connectorNum & 0x7fu) << 16) |
                          kUcsiUorDfp;
    putLe64(out + 12u + 8u, ctrl);
    return kUcsiWriteMsgBytes;
}

// ---- Timing, EDID, DPCD structures ----
struct DpTiming {
    uint32_t pixelClockKhz = 0u;
    uint16_t hActive       = 0u;
    uint16_t hBlank        = 0u;
    uint16_t hFrontPorch   = 0u;
    uint16_t hSyncWidth    = 0u;
    uint16_t vActive       = 0u;
    uint16_t vBlank        = 0u;
    uint16_t vFrontPorch   = 0u;
    uint16_t vSyncWidth    = 0u;
    uint16_t refreshHz     = 0u;
    uint8_t  hSyncNeg      = 0u;
    uint8_t  vSyncNeg      = 0u;
    uint8_t  preferred     = 0u;
};

struct DpcdCaps {
    uint8_t  rev               = 0u;
    uint8_t  bwCode            = 0u;
    uint32_t maxLinkRateKhz    = 0u; // clamped to min(sink, board::kDpMaxLclkKhz)
    uint32_t sinkLinkRateKhz   = 0u; // unclamped sink max
    uint8_t  maxLanes          = 0u;
    uint8_t  enhancedFrame     = 0u;
    uint8_t  tps3Supported     = 0u;
    uint8_t  tps4Supported     = 0u;
    uint8_t  downspread        = 0u;
    uint8_t  downstreamPresent = 0u;
};

struct EdidInfo {
    uint8_t  valid          = 0u;
    char     mfg[4]         = {};
    uint16_t productId      = 0u;
    uint8_t  widthCm        = 0u;
    uint8_t  heightCm       = 0u;
    char     name[16]       = {};
    uint8_t  audioSupported = 0u;
    uint8_t  audioMaxCh     = 0u;
    uint8_t  audioLpcm48k   = 0u;
    uint8_t  modeCount      = 0u;
    DpTiming modes[kMaxModes]{};
};

struct TuParams {
    uint32_t tuSize         = 0u;
    uint32_t validUpper     = 0u;
    uint32_t delayStart     = 0u;
    uint32_t validBoundary  = 0u;
    uint32_t validBoundary2 = 0u;
    uint32_t mvid           = 0u;
    uint32_t nvid           = 0u;
};

struct MsaParams {
    uint32_t totalHorVer   = 0u;
    uint32_t startHorVer   = 0u;
    uint32_t syncPol       = 0u;
    uint32_t activeHorVer  = 0u;
    uint32_t misc1Misc0    = 0u;
};

struct DpuPlan {
    uint32_t width           = 0u;
    uint32_t height          = 0u;
    uint8_t  dualLm          = 0u;
    uint32_t sliceLeft       = 0u;
    uint32_t sliceRight      = 0u;
    uint32_t hTotalWide      = 0u;
    uint32_t vTotal          = 0u;
    uint32_t hsyncCtl        = 0u;
    uint32_t vsyncPerF0      = 0u;
    uint32_t vsyncPwF0       = 0u;
    uint32_t dispHctl        = 0u;
    uint32_t dispVstartF0    = 0u;
    uint32_t dispVendF0      = 0u;
    uint32_t actVstartF0     = 0u;
    uint32_t actVendF0       = 0u;
    uint32_t polCtl          = 0u;
    uint32_t fetchPipeActive = 0u;
    uint32_t merge3dActive   = 0u;
    uint32_t ctlFlushStart   = 0u;
    uint32_t ctlFlushFlip    = 0u;
};

struct UbwcDesc {
    uint8_t  active      = 0u;
    uint32_t pixelOffset = 0u;
    uint32_t pixelPitch  = 0u;
    uint32_t flagPitch   = 0u;
    uint32_t totalBytes  = 0u;
};

struct SsppFrameRegs {
    uint32_t srcSize        = 0u;
    uint32_t srcImgSize     = 0u;
    uint32_t srcXy          = 0u;
    uint32_t outSize        = 0u;
    uint32_t outXy          = 0u;
    uint32_t src0Addr       = 0u;
    uint32_t src1Addr       = 0u;
    uint32_t src2Addr       = 0u;
    uint32_t src3Addr       = 0u;
    uint32_t ystride0       = 0u;
    uint32_t ystride1       = 0u;
    uint32_t srcFormat      = 0u;
    uint32_t unpackPattern  = 0u;
    uint32_t opMode         = 0u;
    uint32_t constColor     = 0u;
    uint32_t ubwcStaticCtrl = 0u;
    uint32_t fetchConfig    = 0u;
    uint32_t peReqSize      = 0u;
    uint8_t  ubwcActive     = 0u;
};

// ---- Link rate helpers ----
inline uint32_t bwCodeToKhz(uint8_t code) {
    if (code >= 0x1eu) return 810000u;
    if (code >= 0x14u) return 540000u;
    if (code >= 0x0au) return 270000u;
    if (code >= 0x06u) return 162000u;
    return 0u;
}

inline uint8_t khzToBwCode(uint32_t rateKhz) {
    if (rateKhz >= 810000u) return 0x1eu;
    if (rateKhz >= 540000u) return 0x14u;
    if (rateKhz >= 270000u) return 0x0au;
    return 0x06u;
}

inline bool isValidLinkRate(uint32_t rateKhz, uint32_t maxHwKhz = board::kDpMaxLclkKhz) {
    if (rateKhz > maxHwKhz) return false;
    return rateKhz == 162000u || rateKhz == 270000u || rateKhz == 540000u || rateKhz == 810000u;
}

inline uint32_t maxPclkForLink(uint32_t linkRateKhz, uint8_t lanes) {
    // 8b/10b link bandwidth: linkRateKhz is symbol rate (kSym/s = kBytes/s per lane);
    // 24bpp RGB uses 3 bytes/pixel with 5% framing margin (divide by 3.15).
    const uint64_t num = static_cast<uint64_t>(linkRateKhz) * static_cast<uint64_t>(lanes) * 1000ULL;
    return static_cast<uint32_t>(num / 3150ULL);
}

inline uint32_t chooseLinkRate(const DpTiming &m, uint8_t lanes, uint32_t maxRateKhz) {
    const uint32_t cap = (maxRateKhz > board::kDpMaxLclkKhz) ? board::kDpMaxLclkKhz : maxRateKhz;
    static constexpr uint32_t kRates[3] = {162000u, 270000u, 540000u};
    if (!lanes) return cap ? cap : 270000u;
    for (uint32_t r : kRates) {
        if (r > cap) break;
        if (m.pixelClockKhz <= maxPclkForLink(r, lanes)) return r;
    }
    return cap ? cap : 270000u;
}

// ---- DPCD & sink readiness ----
inline bool parseDpcd(const uint8_t dpcd[16], DpcdCaps &out, uint32_t maxHwRateKhz = board::kDpMaxLclkKhz) {
    out = {};
    if (!dpcd) return false;
    const uint32_t sinkRate = bwCodeToKhz(dpcd[1]);
    const uint8_t lanes = dpcd[2] & 0x1fu;
    if (!dpcd[0] || !sinkRate || (lanes != 1u && lanes != 2u && lanes != 4u)) return false;
    out.rev               = dpcd[0];
    out.bwCode            = dpcd[1];
    out.sinkLinkRateKhz   = sinkRate;
    out.maxLinkRateKhz    = (sinkRate > maxHwRateKhz) ? maxHwRateKhz : sinkRate;
    out.maxLanes          = lanes;
    out.enhancedFrame     = (dpcd[2] >> 7) & 1u;
    out.tps3Supported     = (dpcd[2] >> 6) & 1u;
    out.tps4Supported     = (dpcd[3] >> 7) & 1u;
    out.downspread        = dpcd[3] & 1u;
    out.downstreamPresent = dpcd[5] & 1u;
    return true;
}

inline bool sinkReadyForDisplay(uint8_t dpLevel, bool dpcdOk, uint8_t downstreamPresent,
                                uint8_t sinkCount, bool edidValid, uint8_t edidModeCount,
                                bool forceProbe = false) {
    if (!dpcdOk) return false;
    if (forceProbe) return true;
    if (downstreamPresent && sinkCount == 0u) return false;
    if (dpLevel >= 3u) return edidValid && edidModeCount > 0u;
    if (dpLevel == 2u) return (sinkCount > 0u) || (edidValid && edidModeCount > 0u);
    return true;
}

// ---- EDID 1.4 + CEA-861 parser ----
inline bool edidChecksumOk(const uint8_t block[128]) {
    if (!block) return false;
    uint8_t sum = 0u;
    for (unsigned i = 0; i < 128u; ++i) sum = static_cast<uint8_t>(sum + block[i]);
    return sum == 0u;
}

inline void edidAddMode(EdidInfo &info, const DpTiming &m) {
    if (!m.hActive || !m.vActive || !m.pixelClockKhz) return;
    if (m.pixelClockKhz > board::kDpMaxPclkKhz) return;
    if (m.hActive > 4096u || m.vActive > 2160u) return;
    if (!m.hBlank || !m.vBlank) return;
    if (static_cast<uint32_t>(m.hFrontPorch) + static_cast<uint32_t>(m.hSyncWidth) > m.hBlank) return;
    if (static_cast<uint32_t>(m.vFrontPorch) + static_cast<uint32_t>(m.vSyncWidth) > m.vBlank) return;
    if (m.refreshHz < 24u || m.refreshHz > 165u) return;

    for (unsigned i = 0; i < info.modeCount; ++i) {
        if (info.modes[i].hActive == m.hActive &&
            info.modes[i].vActive == m.vActive &&
            info.modes[i].refreshHz == m.refreshHz) {
            if (m.preferred) info.modes[i].preferred = 1u;
            return;
        }
    }
    if (info.modeCount < kMaxModes) {
        info.modes[info.modeCount++] = m;
    }
}

inline void edidParseDtd(EdidInfo &info, const uint8_t d[18], bool preferred) {
    const uint32_t pclk10k = static_cast<uint32_t>(d[0]) | (static_cast<uint32_t>(d[1]) << 8);
    if (!pclk10k) return;
    if (d[17] & 0x80u) return; // skip interlaced

    DpTiming m;
    m.pixelClockKhz = pclk10k * 10u;
    m.hActive       = static_cast<uint16_t>(d[2] | ((d[4] & 0xf0u) << 4));
    m.hBlank        = static_cast<uint16_t>(d[3] | ((d[4] & 0x0fu) << 8));
    m.vActive       = static_cast<uint16_t>(d[5] | ((d[7] & 0xf0u) << 4));
    m.vBlank        = static_cast<uint16_t>(d[6] | ((d[7] & 0x0fu) << 8));
    m.hFrontPorch   = static_cast<uint16_t>(d[8] | ((d[11] & 0xc0u) << 2));
    m.hSyncWidth    = static_cast<uint16_t>(d[9] | ((d[11] & 0x30u) << 4));
    m.vFrontPorch   = static_cast<uint16_t>((d[10] >> 4) | ((d[11] & 0x0cu) << 2));
    m.vSyncWidth    = static_cast<uint16_t>((d[10] & 0x0fu) | ((d[11] & 0x03u) << 4));
    if ((d[17] & 0x18u) == 0x18u) {
        m.hSyncNeg = (d[17] & 0x02u) ? 0u : 1u;
        m.vSyncNeg = (d[17] & 0x04u) ? 0u : 1u;
    }
    const uint64_t hTot = static_cast<uint64_t>(m.hActive) + m.hBlank;
    const uint64_t vTot = static_cast<uint64_t>(m.vActive) + m.vBlank;
    if (!hTot || !vTot) return;
    const uint64_t denom = hTot * vTot;
    const uint64_t hz = (static_cast<uint64_t>(m.pixelClockKhz) * 1000ULL + denom / 2ULL) / denom;
    if (hz > 0xffffu) return;
    m.refreshHz = static_cast<uint16_t>(hz);
    m.preferred = preferred ? 1u : 0u;
    edidAddMode(info, m);
}

inline bool parseEdid(const uint8_t *edid, uint32_t len, EdidInfo &out) {
    out = {};
    if (!edid || len < 128u) return false;
    static constexpr uint8_t kMagic[8] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00};
    if (memcmp(edid, kMagic, sizeof(kMagic)) != 0) return false;
    if (!edidChecksumOk(edid)) return false;

    out.valid = 1u;
    const uint16_t mfg = static_cast<uint16_t>((static_cast<uint16_t>(edid[8]) << 8) | edid[9]);
    for (unsigned i = 0; i < 3u; ++i) {
        const uint8_t ch = static_cast<uint8_t>((mfg >> (10u - 5u * i)) & 0x1fu);
        out.mfg[i] = (ch >= 1u && ch <= 26u) ? static_cast<char>('@' + ch) : '?';
    }
    out.mfg[3] = '\0';
    out.productId = le16(edid + 10u);
    out.widthCm   = edid[21];
    out.heightCm  = edid[22];

    for (unsigned i = 0; i < 4u; ++i) {
        const uint8_t *d = edid + 54u + i * 18u;
        if (d[0] == 0u && d[1] == 0u && d[2] == 0u && d[3] == 0xfcu) {
            unsigned p = 0u;
            for (unsigned j = 5u; j < 18u && p + 1u < sizeof(out.name); ++j) {
                const uint8_t b = d[j];
                if (b == 0x0au || b == 0x0du || b == 0x00u) break;
                out.name[p++] = (b >= 0x20u && b <= 0x7eu) ? static_cast<char>(b) : '?';
            }
            while (p > 0u && out.name[p - 1u] == ' ') --p;
            out.name[p] = '\0';
        } else if (d[0] != 0u || d[1] != 0u) {
            edidParseDtd(out, d, i == 0u);
        }
    }

    for (uint32_t blk = 1u; (blk + 1u) * 128u <= len && blk <= 3u; ++blk) {
        const uint8_t *x = edid + blk * 128u;
        if (!edidChecksumOk(x)) continue;
        if (x[0] == 0x02u && x[2] >= 4u && x[2] <= 127u) {
            if (x[3] & 0x40u) {
                out.audioSupported = 1u;
                if (out.audioMaxCh < 2u) out.audioMaxCh = 2u;
                out.audioLpcm48k = 1u;
            }
            unsigned pos = 4u;
            const unsigned dtdOff = x[2];
            while (pos < dtdOff) {
                const uint8_t hdr = x[pos++];
                const uint8_t tag = (hdr >> 5) & 0x07u;
                const uint8_t blen = hdr & 0x1fu;
                if (pos + blen > dtdOff) break;
                if (tag == 1u) {
                    for (unsigned s = 0u; s + 3u <= blen; s += 3u) {
                        const uint8_t b0 = x[pos + s];
                        const uint8_t b1 = x[pos + s + 1u];
                        const uint8_t fmt = (b0 >> 3) & 0x0fu;
                        const uint8_t ch = static_cast<uint8_t>((b0 & 0x07u) + 1u);
                        if (fmt == 1u) {
                            out.audioSupported = 1u;
                            if (ch > out.audioMaxCh) out.audioMaxCh = ch;
                            if (b1 & 0x04u) out.audioLpcm48k = 1u;
                        }
                    }
                }
                pos += blen;
            }
            for (unsigned off = dtdOff; off + 18u <= 127u; off += 18u) {
                if (x[off] == 0u && x[off + 1u] == 0u) break;
                edidParseDtd(out, x + off, false);
            }
        }
    }

    if (out.modeCount == 0u) {
        DpTiming fhd;
        fhd.pixelClockKhz = 148500u;
        fhd.hActive = 1920u; fhd.hBlank = 280u; fhd.hFrontPorch = 88u; fhd.hSyncWidth = 44u;
        fhd.vActive = 1080u; fhd.vBlank = 45u;  fhd.vFrontPorch = 4u;  fhd.vSyncWidth = 5u;
        fhd.refreshHz = 60u; fhd.preferred = 1u;
        edidAddMode(out, fhd);
    }
    return true;
}

inline DpTiming default1080p60() {
    DpTiming m;
    m.pixelClockKhz = 148500u;
    m.hActive = 1920u; m.hBlank = 280u; m.hFrontPorch = 88u; m.hSyncWidth = 44u;
    m.vActive = 1080u; m.vBlank = 45u;  m.vFrontPorch = 4u;  m.vSyncWidth = 5u;
    m.refreshHz = 60u; m.preferred = 1u;
    return m;
}

inline bool pickBestMode(const EdidInfo *edid, uint8_t maxLanes, uint32_t maxRateKhz, DpTiming &out) {
    out = {};
    const uint32_t clampedRate = (maxRateKhz > board::kDpMaxLclkKhz) ? board::kDpMaxLclkKhz : maxRateKhz;
    const uint32_t linkCap = maxPclkForLink(clampedRate, maxLanes);
    const uint32_t capKhz = (linkCap > board::kDpMaxPclkKhz) ? board::kDpMaxPclkKhz : linkCap;
    if (edid && edid->valid && edid->modeCount > 0u) {
        for (unsigned i = 0; i < edid->modeCount; ++i) {
            if (edid->modes[i].preferred && edid->modes[i].pixelClockKhz <= capKhz) {
                out = edid->modes[i];
                return true;
            }
        }
        int best = -1;
        uint64_t bestScore = 0u;
        for (unsigned i = 0; i < edid->modeCount; ++i) {
            const DpTiming &m = edid->modes[i];
            if (m.pixelClockKhz > capKhz) continue;
            const uint64_t score = static_cast<uint64_t>(m.hActive) * m.vActive * m.refreshHz;
            if (score > bestScore) {
                bestScore = score;
                best = static_cast<int>(i);
            }
        }
        if (best >= 0) {
            out = edid->modes[best];
            return true;
        }
    }
    out = default1080p60();
    return true;
}

inline int findMode(const DpTiming *modes, unsigned count, const DpTiming &want) {
    if (!modes) return -1;
    for (unsigned i = 0; i < count; ++i) {
        if (modes[i].hActive == want.hActive && modes[i].vActive == want.vActive &&
            modes[i].refreshHz == want.refreshHz && modes[i].pixelClockKhz == want.pixelClockKhz) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

// ---- Overflow-safe Q32.32 fixed-point math (zero float, zero __int128) ----
inline uint64_t u64DivQ32(uint64_t num, uint64_t den) {
    if (!den) return 0ULL;
    const uint64_t ipart = num / den;
    uint64_t rem = num % den;
    uint64_t fpart = 0ULL;
    for (unsigned bit = 32u; bit-- > 0u; ) {
        if (rem >= den - rem) {
            rem = rem - (den - rem);
            fpart |= (UINT64_C(1) << bit);
        } else {
            rem <<= 1;
        }
    }
    return (ipart << 32) | fpart;
}

inline int64_t fpFromFrac(int64_t a, int64_t b) {
    if (!b) return 0;
    const bool neg = (a < 0) ^ (b < 0);
    const uint64_t ua = (a < 0) ? static_cast<uint64_t>(-(a + 1)) + 1ULL : static_cast<uint64_t>(a);
    const uint64_t ub = (b < 0) ? static_cast<uint64_t>(-(b + 1)) + 1ULL : static_cast<uint64_t>(b);
    const uint64_t mag = u64DivQ32(ua, ub);
    return neg ? -static_cast<int64_t>(mag) : static_cast<int64_t>(mag);
}

inline int64_t fpMul(int64_t a, int64_t b) {
    const bool neg = (a < 0) ^ (b < 0);
    const uint64_t ua = (a < 0) ? static_cast<uint64_t>(-(a + 1)) + 1ULL : static_cast<uint64_t>(a);
    const uint64_t ub = (b < 0) ? static_cast<uint64_t>(-(b + 1)) + 1ULL : static_cast<uint64_t>(b);
    const uint64_t aHi = ua >> 32, aLo = ua & 0xffffffffULL;
    const uint64_t bHi = ub >> 32, bLo = ub & 0xffffffffULL;
    const uint64_t p0 = aLo * bLo;
    const uint64_t p1 = aLo * bHi;
    const uint64_t p2 = aHi * bLo;
    const uint64_t p3 = aHi * bHi;
    const uint64_t mag = (p3 << 32) + p1 + p2 + (p0 >> 32);
    return neg ? -static_cast<int64_t>(mag) : static_cast<int64_t>(mag);
}

inline int64_t fpDiv(int64_t a, int64_t b) {
    return fpFromFrac(a, b);
}

inline uint32_t fp2u32(int64_t v) {
    return (v <= 0) ? 0u : static_cast<uint32_t>(static_cast<uint64_t>(v) >> 32);
}

inline uint32_t fp2u32Ceil(int64_t v) {
    if (v <= 0) return 0u;
    const uint64_t u = static_cast<uint64_t>(v);
    return static_cast<uint32_t>((u + 0xffffffffULL) >> 32);
}

inline int tuParamCmp(int64_t a, int64_t b) {
    const int64_t d = (a >= b) ? (a - b) : (b - a);
    if (d <= static_cast<int64_t>(0x8000)) return 0;
    return (a > b) ? 1 : 2;
}

// Computes DP 1.4 SST Transfer Unit (tu_size in [32..64]), valid_boundary, valid_boundary2,
// delay_start (<= 1023), and synchronous MVID/NVID (NVID = 0x8000) for 24bpp RGB.
inline bool calcTuAndMvid(const DpTiming &m, uint32_t linkRateKhz, uint8_t lanes, TuParams &out) {
    out = {};
    if (!m.pixelClockKhz || m.pixelClockKhz > board::kDpMaxPclkKhz) return false;
    if (!m.hActive || !m.vActive || !m.hBlank || !m.vBlank) return false;
    if (static_cast<uint32_t>(m.hFrontPorch) + m.hSyncWidth > m.hBlank) return false;
    if (static_cast<uint32_t>(m.vFrontPorch) + m.vSyncWidth > m.vBlank) return false;
    if (!isValidLinkRate(linkRateKhz)) return false;
    if (lanes != 1u && lanes != 2u && lanes != 4u) return false;

    const uint64_t pclkBytes = static_cast<uint64_t>(m.pixelClockKhz) * 3ULL;
    const uint64_t linkBytes = static_cast<uint64_t>(linkRateKhz) * static_cast<uint64_t>(lanes);
    if (pclkBytes >= linkBytes) return false;

    const int64_t fpOne = static_cast<int64_t>(UINT64_C(1) << 32);
    const int64_t lclkFp = fpFromFrac(static_cast<int64_t>(linkRateKhz), 1000);
    const int64_t pclkFp = fpFromFrac(static_cast<int64_t>(m.pixelClockKhz), 1000);
    const int64_t lwidthFp = fpFromFrac(static_cast<int64_t>(m.hActive), 1);
    const int64_t hbpFp = fpFromFrac(static_cast<int64_t>(m.hBlank), 1);
    const int64_t lanesFp = fpFromFrac(static_cast<int64_t>(lanes), 1);
    const int64_t bppBytesFp = fpFromFrac(3, 1);
    const int64_t invBppFp = fpFromFrac(1, 3);
    const int64_t lclkOverPclkFp = fpDiv(lclkFp, pclkFp);

    int64_t ratioFp = fpDiv(fpDiv(fpMul(pclkFp, bppBytesFp), lanesFp), lclkFp);
    const int64_t origRatioFp = ratioFp;
    if (ratioFp <= 0 || ratioFp >= fpOne) return false;

    if ((m.hActive % lanes) != 0u && fp2u32(ratioFp) == 0u) {
        ratioFp = fpMul(ratioFp, fpFromFrac(1001, 1000));
        if (fp2u32(ratioFp) != 0u) ratioFp = fpOne;
    }

    const uint32_t initExtraBuf = fp2u32Ceil(fpMul(fpFromFrac(4, 1), lclkOverPclkFp));
    int64_t errFp = fpFromFrac(1000, 1);
    uint32_t tuSizeDesired = 64u;
    for (uint32_t tuSz = 32u; tuSz <= 64u; ++tuSz) {
        const int64_t t2 = fpMul(ratioFp, fpFromFrac(static_cast<int64_t>(tuSz), 1));
        const uint32_t c = fp2u32Ceil(t2);
        const int64_t nErr = fpFromFrac(static_cast<int64_t>(c), 1) - t2;
        if (nErr < errFp) {
            errFp = nErr;
            tuSizeDesired = tuSz;
        }
    }

    uint32_t validBoundaryLink = fp2u32Ceil(fpMul(ratioFp, fpFromFrac(static_cast<int64_t>(tuSizeDesired), 1)));
    const int64_t lwidthBytesFp = fpMul(lwidthFp, bppBytesFp);
    const int64_t nTusFp = fpDiv(lwidthBytesFp, fpFromFrac(static_cast<int64_t>(validBoundaryLink), 1));
    uint32_t nTus = fp2u32(nTusFp);
    if ((static_cast<uint64_t>(nTusFp) & 0xffffffffULL) > 0xfffff000ULL) ++nTus;
    const uint32_t evenLegacy = ((nTus % lanes) == 0u) ? 1u : 0u;

    const int64_t exBytesFp = fpMul(
        fpFromFrac(static_cast<int64_t>(nTus + 1u), 1),
        fpFromFrac(static_cast<int64_t>(validBoundaryLink), 1) -
            fpMul(origRatioFp, fpFromFrac(static_cast<int64_t>(tuSizeDesired), 1)));
    const uint32_t extraBytes = (fp2u32(exBytesFp) && exBytesFp > 0) ? fp2u32Ceil(exBytesFp) : 0u;
    const int64_t exPclkFp = fpMul(fpFromFrac(static_cast<int64_t>(extraBytes), 1), invBppFp);
    const uint32_t extraPclk = (fp2u32(exBytesFp) && exPclkFp > 0) ? fp2u32Ceil(exPclkFp) : fp2u32(exPclkFp);
    const int64_t exLclkFp = fpMul(fpFromFrac(static_cast<int64_t>(extraPclk), 1), lclkOverPclkFp);
    const uint32_t extraPclkLclk = (exLclkFp > 0) ? fp2u32Ceil(exLclkFp) : 0u;
    uint32_t delayStartLink = extraPclkLclk + (tuSizeDesired - validBoundaryLink) + initExtraBuf;

    const int64_t resultingValidFp = fpFromFrac(static_cast<int64_t>(validBoundaryLink), 1);
    const int64_t ratioByTuFp = fpMul(ratioFp, fpFromFrac(static_cast<int64_t>(tuSizeDesired), 1));
    const int64_t hbpTimeFp = fpDiv(hbpFp - fpFromFrac(4, 1), pclkFp);
    const int64_t dsTimeFp = fpDiv(fpFromFrac(static_cast<int64_t>(delayStartLink), 1), lclkFp);
    uint32_t minHblankViolated = (tuParamCmp(hbpTimeFp, dsTimeFp) == 2) ? 1u : 0u;
    if (tuParamCmp(fpDiv(lwidthFp, pclkFp), dsTimeFp) == 2) minHblankViolated = 1u;

    int64_t diffAbsFp = resultingValidFp - ratioByTuFp;
    if (diffAbsFp < 0) diffAbsFp = -diffAbsFp;
    if (fp2u32(diffAbsFp) == 0u && diffAbsFp <= static_cast<int64_t>(0xffff)) diffAbsFp = 0;

    uint32_t boundaryModEn = 0u;
    uint32_t upperCnt = 0u, lowerCnt = 0u, validLower = 0u, evenBf = 0u;
    const uint32_t nSymbols = fp2u32Ceil(lwidthBytesFp);

    if (diffAbsFp != 0 || minHblankViolated != 0u) {
        for (uint32_t extraPix = 4u; extraPix >= 1u; --extraPix) {
            errFp = fpFromFrac(1000, 1);
            const uint32_t ebm = fp2u32Ceil(fpMul(fpFromFrac(static_cast<int64_t>(extraPix), 1), lclkOverPclkFp));
            uint32_t modLowerErr = 0u;

            for (uint32_t tuSz = 32u; tuSz <= 64u; ++tuSz) {
                const int64_t tuSzFp = fpFromFrac(static_cast<int64_t>(tuSz), 1);
                const int64_t ratioTuFp = fpMul(ratioFp, tuSzFp);
                const int64_t origRatioTuFp = fpMul(origRatioFp, tuSzFp);
                const uint32_t newVb = fp2u32Ceil(ratioTuFp);
                if (newVb <= 1u) continue;

                for (uint32_t u = 1u; u <= 15u; ++u) {
                    for (uint32_t l = 1u; l <= 15u; ++l) {
                        const int64_t avg2Fp = fpFromFrac(
                            static_cast<int64_t>(u * newVb + l * (newVb - 1u)),
                            static_cast<int64_t>(u + l));
                        const int64_t nErrFp = avg2Fp - ratioTuFp;
                        if (nErrFp < 0) continue;

                        const int64_t ntFp = fpDiv(lwidthBytesFp, avg2Fp);
                        uint32_t nt = fp2u32(ntFp);
                        if ((static_cast<uint64_t>(ntFp) & 0xffffffffULL) > 0xfffff000ULL) ++nt;

                        const int64_t remSymFp = fpDiv(
                            fpFromFrac(static_cast<int64_t>(nSymbols), 1) -
                                fpMul(fpFromFrac(static_cast<int64_t>(nt), 1), avg2Fp),
                            lanesFp);
                        const uint32_t ntLane = nt / lanes;
                        const uint32_t paired = ntLane / (u + l);
                        const uint32_t remTus = ntLane - paired * (u + l);
                        const uint32_t remU = (remTus > u) ? u : remTus;
                        const uint32_t remL = (remTus > u) ? (remTus - u) : 0u;
                        const int64_t totValidFp = fpFromFrac(
                            static_cast<int64_t>(paired * (u * newVb + l * (newVb - 1u)) +
                                                 remU * newVb + remL * (newVb - 1u)), 1);

                        int64_t effFp = 0;
                        if (remSymFp != 0) {
                            const int64_t lastPartFp = fpDiv(remSymFp, tuSzFp);
                            const int64_t denomFp = fpFromFrac(static_cast<int64_t>(ntLane), 1) + lastPartFp;
                            if (denomFp > 0) effFp = fpDiv(totValidFp + remSymFp, denomFp);
                        } else if (ntLane > 0u) {
                            effFp = fpDiv(totValidFp, fpFromFrac(static_cast<int64_t>(ntLane), 1));
                        }
                        const int64_t nnErrFp = effFp - ratioTuFp;
                        if (nnErrFp < 0) continue;

                        const uint32_t evenD = ((nt % lanes) == 0u) ? 1u : 0u;
                        const uint32_t ntIncl = fp2u32Ceil(ntFp);
                        const int64_t t1Fp = fpMul(fpFromFrac(static_cast<int64_t>(ntIncl), 1), avg2Fp - origRatioTuFp);
                        const int64_t t2Fp = fpMul(fpFromFrac(static_cast<int64_t>(u * lanes), 1),
                                                   fpFromFrac(static_cast<int64_t>(newVb), 1) - origRatioTuFp);
                        const uint32_t exB = fp2u32Ceil(t1Fp) + fp2u32Ceil(t2Fp);
                        const uint32_t exP = fp2u32Ceil(fpMul(fpFromFrac(static_cast<int64_t>(exB), 1), invBppFp));
                        const uint32_t exL = fp2u32Ceil(fpMul(fpFromFrac(static_cast<int64_t>(exP), 1), lclkOverPclkFp));
                        const uint32_t dsTmp = exL + (tuSz - newVb + 1u) + ebm;
                        const int64_t dsTmpTime = fpDiv(fpFromFrac(static_cast<int64_t>(dsTmp), 1), lclkFp);

                        const bool c1 = (tuParamCmp(nnErrFp, diffAbsFp) == 2);
                        const bool c2 = (tuParamCmp(nnErrFp, errFp) == 2);
                        const bool c3 = (tuParamCmp(hbpTimeFp, dsTmpTime) != 2);

                        if ((evenD == 1u || (evenBf == 0u && evenLegacy == 0u)) &&
                            c2 && (c1 || minHblankViolated == 1u) && c3 && dsTmp <= 1023u) {
                            upperCnt = u;
                            lowerCnt = l;
                            errFp = nnErrFp;
                            boundaryModEn = 1u;
                            tuSizeDesired = tuSz;
                            validBoundaryLink = newVb;
                            validLower = newVb - 1u;
                            evenBf = 1u;
                            delayStartLink = dsTmp;
                        } else if (modLowerErr == 0u && c1) {
                            modLowerErr = 1u;
                        }
                    }
                }
            }
            if (boundaryModEn || modLowerErr == 0u) break;
        }
    }

    if (delayStartLink > 1023u) delayStartLink = 1023u;
    const uint32_t vb2 = boundaryModEn
        ? (1u | (validLower << 1) | (upperCnt << 16) | (lowerCnt << 20))
        : 0u;

    // Overflow-safe synchronous MVID/NVID: NVID = 32768 (0x8000).
    const uint32_t nvid = 0x8000u;
    const uint64_t mvidNum = static_cast<uint64_t>(m.pixelClockKhz) * static_cast<uint64_t>(nvid) +
                             static_cast<uint64_t>(linkRateKhz / 2u);
    const uint64_t mvid64 = mvidNum / static_cast<uint64_t>(linkRateKhz);
    if (mvid64 == 0u || mvid64 > 0x00ffffffu) return false;

    out.tuSize         = tuSizeDesired;
    out.validUpper     = validBoundaryLink;
    out.delayStart     = delayStartLink;
    out.validBoundary  = (delayStartLink << 16) | validBoundaryLink;
    out.validBoundary2 = vb2;
    out.mvid           = static_cast<uint32_t>(mvid64);
    out.nvid           = nvid;
    return true;
}

inline bool calcMsaParams(const DpTiming &m, MsaParams &out) {
    out = {};
    if (!m.hActive || !m.vActive || !m.hBlank || !m.vBlank) return false;
    if (static_cast<uint32_t>(m.hFrontPorch) + m.hSyncWidth > m.hBlank) return false;
    if (static_cast<uint32_t>(m.vFrontPorch) + m.vSyncWidth > m.vBlank) return false;
    const uint32_t hTotal = static_cast<uint32_t>(m.hActive) + m.hBlank;
    const uint32_t vTotal = static_cast<uint32_t>(m.vActive) + m.vBlank;
    if (hTotal > 0xffffu || vTotal > 0xffffu) return false;
    const uint32_t hBackPorch = static_cast<uint32_t>(m.hBlank) - m.hFrontPorch - m.hSyncWidth;
    const uint32_t vBackPorch = static_cast<uint32_t>(m.vBlank) - m.vFrontPorch - m.vSyncWidth;
    const uint32_t hStart = m.hSyncWidth + hBackPorch;
    const uint32_t vStart = m.vSyncWidth + vBackPorch;
    out.totalHorVer  = (vTotal << 16) | hTotal;
    out.startHorVer  = (vStart << 16) | hStart;
    out.syncPol      = (static_cast<uint32_t>(m.vSyncNeg & 1u) << 31) |
                       (static_cast<uint32_t>(m.vSyncWidth) << 16) |
                       (static_cast<uint32_t>(m.hSyncNeg & 1u) << 15) |
                       static_cast<uint32_t>(m.hSyncWidth);
    out.activeHorVer = (static_cast<uint32_t>(m.vActive) << 16) | m.hActive;
    out.misc1Misc0   = 0x01u | (1u << 5); // synchronous clock + 8bpc RGB
    return true;
}

// ---- Clean-room QMP DP PHY v6.0.0 ("4nm-v1.1") state-machine interface ----
// HARDWARE BRINGUP CALIBRATION NOTE:
//   This repository contains NO GPL-2.0 QMP DP PHY analog register tables.
//   The state machine below enforces safe SM8635 sequencing (AUX init with verbatim
//   DT aux-cfg0..9, HBR2 max-lclk clamp, PLL lock gating, clock-safe reset refusal,
//   swing/pre-emphasis clamping). Board-specific analog tuning coefficients must be
//   populated via QmpDpPhyCalParams during hardware bringup from measurements or
//   vendor-authorized documentation.
enum class QmpDpPhyState : uint8_t {
    Off           = 0,
    AuxReady      = 1,
    PllConfigured = 2,
    PllLocked     = 3,
    LanesActive   = 4,
    Fault         = 5,
};

struct QmpDpPhyCalParams {
    uint8_t auxCfg1Index     = 0u;
    uint8_t swingLevelMax    = 3u;
    uint8_t preEmphLevelMax  = 3u;
    uint32_t pllLockTimeoutUs = 20000u;
    bool    calibrated       = false; // true once hardware-bringup tables are bound
};

struct QmpDpPhyOps {
    void *ctx = nullptr;
    int  (*writeAuxCfg)(void *ctx, uint16_t off, uint8_t val) = nullptr;
    int  (*enableAuxBias)(void *ctx, bool fourLane, bool reverse) = nullptr;
    int  (*configurePll)(void *ctx, uint32_t linkRateKhz, uint8_t lanes, bool reverse) = nullptr;
    int  (*waitPllLock)(void *ctx, uint32_t timeoutUs) = nullptr;
    int  (*enableLanes)(void *ctx, uint8_t lanes, bool reverse) = nullptr;
    int  (*setSwingPre)(void *ctx, uint32_t linkRateKhz, uint8_t vLevel, uint8_t pLevel) = nullptr;
    int  (*powerOff)(void *ctx, bool keepAux) = nullptr;
};

class QmpDpPhyDriver {
public:
    QmpDpPhyDriver() = default;

    void bind(const QmpDpPhyOps &ops, const QmpDpPhyCalParams &cal = {}) {
        ops_ = ops;
        cal_ = cal;
    }

    QmpDpPhyState state() const { return state_; }
    uint32_t linkRateKhz() const { return linkRateKhz_; }
    uint8_t  lanes() const { return lanes_; }
    uint8_t  swingLevel() const { return swingLevel_; }
    uint8_t  preEmphLevel() const { return preEmphLevel_; }
    uint8_t  auxCalIndex() const { return cal_.auxCfg1Index; }

    // Initializes AUX using verbatim DT aux-cfg0..9 entries.
    // Refuses to reset PHY PLL while DISPCC link/pixel clocks are active.
    bool initAux(bool fourLane, bool reverse, bool linkOrPixelClkRunning) {
        if (linkOrPixelClkRunning) return false;
        if (!ops_.writeAuxCfg || !ops_.enableAuxBias) {
            state_ = QmpDpPhyState::Fault;
            return false;
        }
        if (ops_.enableAuxBias(ops_.ctx, fourLane, reverse) != 0) {
            state_ = QmpDpPhyState::Fault;
            return false;
        }
        for (size_t i = 0; i < board::kDpAuxCfgCount; ++i) {
            uint8_t val = board::kDpAuxCfg[i].val;
            if (i == 1u) val = board::kDpAuxCfg1Cal[cal_.auxCfg1Index % 3u];
            if (ops_.writeAuxCfg(ops_.ctx, board::kDpAuxCfg[i].off, val) != 0) {
                state_ = QmpDpPhyState::Fault;
                return false;
            }
        }
        state_ = QmpDpPhyState::AuxReady;
        return true;
    }

    bool rotateAuxCal() {
        cal_.auxCfg1Index = static_cast<uint8_t>((cal_.auxCfg1Index + 1u) % 3u);
        if (!ops_.writeAuxCfg) return false;
        return ops_.writeAuxCfg(ops_.ctx, board::kDpAuxCfg[1].off,
                                board::kDpAuxCfg1Cal[cal_.auxCfg1Index]) == 0;
    }

    bool enablePll(uint32_t linkRateKhz, uint8_t lanes, bool reverse) {
        if (state_ != QmpDpPhyState::AuxReady && state_ != QmpDpPhyState::LanesActive &&
            state_ != QmpDpPhyState::PllLocked) {
            return false;
        }
        if (!isValidLinkRate(linkRateKhz, board::kDpMaxLclkKhz)) return false;
        if (lanes != 1u && lanes != 2u && lanes != 4u) return false;
        if (!ops_.configurePll || !ops_.waitPllLock) return false;

        if (ops_.configurePll(ops_.ctx, linkRateKhz, lanes, reverse) != 0) {
            state_ = QmpDpPhyState::Fault;
            return false;
        }
        state_ = QmpDpPhyState::PllConfigured;

        if (ops_.waitPllLock(ops_.ctx, cal_.pllLockTimeoutUs) != 0) {
            state_ = QmpDpPhyState::Fault;
            return false;
        }
        linkRateKhz_ = linkRateKhz;
        lanes_ = lanes;
        state_ = QmpDpPhyState::PllLocked;
        return true;
    }

    bool activateLanes(bool reverse) {
        if (state_ != QmpDpPhyState::PllLocked) return false;
        if (!ops_.enableLanes) return false;
        if (ops_.enableLanes(ops_.ctx, lanes_, reverse) != 0) {
            state_ = QmpDpPhyState::Fault;
            return false;
        }
        state_ = QmpDpPhyState::LanesActive;
        return setSwingPre(0u, 0u);
    }

    bool setSwingPre(uint8_t vLevel, uint8_t pLevel) {
        if (state_ != QmpDpPhyState::LanesActive && state_ != QmpDpPhyState::PllLocked) return false;
        if (vLevel > cal_.swingLevelMax) vLevel = cal_.swingLevelMax;
        if (pLevel > cal_.preEmphLevelMax) pLevel = cal_.preEmphLevelMax;
        if (static_cast<uint32_t>(vLevel) + pLevel > 3u) {
            pLevel = static_cast<uint8_t>(3u - vLevel);
        }
        if (ops_.setSwingPre && ops_.setSwingPre(ops_.ctx, linkRateKhz_, vLevel, pLevel) != 0) {
            return false;
        }
        swingLevel_ = vLevel;
        preEmphLevel_ = pLevel;
        return true;
    }

    void powerOff(bool keepAux) {
        if (ops_.powerOff) (void)ops_.powerOff(ops_.ctx, keepAux);
        linkRateKhz_ = 0u;
        lanes_ = 0u;
        swingLevel_ = 0u;
        preEmphLevel_ = 0u;
        state_ = (keepAux && state_ != QmpDpPhyState::Off && state_ != QmpDpPhyState::Fault)
            ? QmpDpPhyState::AuxReady
            : QmpDpPhyState::Off;
    }

private:
    QmpDpPhyOps      ops_{};
    QmpDpPhyCalParams cal_{};
    QmpDpPhyState    state_        = QmpDpPhyState::Off;
    uint32_t         linkRateKhz_  = 0u;
    uint8_t          lanes_        = 0u;
    uint8_t          swingLevel_   = 0u;
    uint8_t          preEmphLevel_ = 0u;
};

// ---- AUX channel interface ----
enum class AuxStatus : int {
    Ok      = 0,
    Nack    = -1,
    Defer   = -2,
    Timeout = -3,
    BadArg  = -4,
    IoError = -5,
};

struct AuxBus {
    void *ctx = nullptr;
    AuxStatus (*xfer)(void *ctx, bool native, bool isRead, uint32_t addr,
                      uint8_t *buf, uint8_t size, bool noStop) = nullptr;
    void (*delayUs)(void *ctx, uint32_t us) = nullptr;
};

inline bool auxDpcdRead(const AuxBus &bus, QmpDpPhyDriver *phy, uint32_t addr,
                        uint8_t *buf, uint8_t size, uint32_t maxTries = 10u) {
    if (!bus.xfer || !buf || !size || size > 16u) return false;
    for (uint32_t i = 0; i < maxTries; ++i) {
        const AuxStatus st = bus.xfer(bus.ctx, true, true, addr, buf, size, false);
        if (st == AuxStatus::Ok) return true;
        if (st == AuxStatus::BadArg) return false;
        if (st == AuxStatus::Timeout && phy && (i == 3u || i == 6u)) {
            (void)phy->rotateAuxCal();
        }
        if (bus.delayUs) bus.delayUs(bus.ctx, st == AuxStatus::Defer ? 1000u : 2000u);
    }
    return false;
}

inline bool auxDpcdWrite(const AuxBus &bus, QmpDpPhyDriver *phy, uint32_t addr,
                         const uint8_t *buf, uint8_t size, uint32_t maxTries = 10u) {
    if (!bus.xfer || !buf || !size || size > 16u) return false;
    uint8_t tmp[16];
    memcpy(tmp, buf, size);
    for (uint32_t i = 0; i < maxTries; ++i) {
        const AuxStatus st = bus.xfer(bus.ctx, true, false, addr, tmp, size, false);
        if (st == AuxStatus::Ok) return true;
        if (st == AuxStatus::BadArg) return false;
        if (st == AuxStatus::Timeout && phy && (i == 3u || i == 6u)) {
            (void)phy->rotateAuxCal();
        }
        if (bus.delayUs) bus.delayUs(bus.ctx, st == AuxStatus::Defer ? 1000u : 2000u);
    }
    return false;
}

inline bool auxDpcdWriteByte(const AuxBus &bus, QmpDpPhyDriver *phy, uint32_t addr, uint8_t val) {
    return auxDpcdWrite(bus, phy, addr, &val, 1u);
}

inline bool auxI2cWriteByte(const AuxBus &bus, uint8_t i2cAddr, uint8_t val, bool noStop) {
    if (!bus.xfer) return false;
    for (unsigned i = 0; i < 8u; ++i) {
        uint8_t b = val;
        if (bus.xfer(bus.ctx, false, false, i2cAddr, &b, 1u, noStop) == AuxStatus::Ok) return true;
        if (bus.delayUs) bus.delayUs(bus.ctx, 1500u);
    }
    return false;
}

inline bool auxI2cReadChunk(const AuxBus &bus, uint8_t i2cAddr, uint8_t *dst, uint8_t len) {
    if (!bus.xfer || !dst || !len || len > 16u) return false;
    for (unsigned i = 0; i < 10u; ++i) {
        if (bus.xfer(bus.ctx, false, true, i2cAddr, dst, len, false) == AuxStatus::Ok) return true;
        if (bus.delayUs) bus.delayUs(bus.ctx, 1500u);
    }
    return false;
}

inline bool auxReadEdidBlock(const AuxBus &bus, unsigned blk, uint8_t out[128]) {
    if (!out) return false;
    const uint8_t seg = static_cast<uint8_t>(blk / 2u);
    const uint8_t baseOff = static_cast<uint8_t>((blk & 1u) * 128u);
    for (unsigned off = 0; off < 128u; off += 16u) {
        if (seg > 0u) (void)auxI2cWriteByte(bus, 0x30u, seg, true);
        if (!auxI2cWriteByte(bus, 0x50u, static_cast<uint8_t>(baseOff + off), true)) return false;
        if (!auxI2cReadChunk(bus, 0x50u, out + off, 16u)) return false;
    }
    return edidChecksumOk(out);
}

// ---- Link training helpers (CR + EQ + bounded retries + fallback) ----
inline bool checkCr(const uint8_t st[6], uint8_t lanes) {
    if (!st || (lanes != 1u && lanes != 2u && lanes != 4u)) return false;
    for (uint8_t i = 0; i < lanes; ++i) {
        const uint8_t s = static_cast<uint8_t>((st[i / 2u] >> ((i & 1u) * 4u)) & 0x0fu);
        if (!(s & 0x01u)) return false;
    }
    return true;
}

inline bool checkEq(const uint8_t st[6], uint8_t lanes) {
    if (!st || (lanes != 1u && lanes != 2u && lanes != 4u)) return false;
    if (!(st[2] & 0x01u)) return false; // INTERLANE_ALIGN_DONE
    for (uint8_t i = 0; i < lanes; ++i) {
        const uint8_t s = static_cast<uint8_t>((st[i / 2u] >> ((i & 1u) * 4u)) & 0x0fu);
        if ((s & 0x07u) != 0x07u) return false; // CR | EQ | SYMBOL_LOCK
    }
    return true;
}

inline void adjustLevels(const uint8_t st[6], uint8_t lanes, uint8_t &v, uint8_t &p) {
    if (!st || !lanes || lanes > 4u) return;
    uint8_t maxV = 0u, maxP = 0u;
    for (uint8_t i = 0; i < lanes; ++i) {
        const uint8_t req = static_cast<uint8_t>((st[4u + i / 2u] >> ((i & 1u) * 4u)) & 0x0fu);
        const uint8_t rv = req & 0x03u;
        const uint8_t rp = (req >> 2) & 0x03u;
        if (rv > maxV) maxV = rv;
        if (rp > maxP) maxP = rp;
    }
    if (static_cast<uint32_t>(maxV) + maxP > 3u) maxP = static_cast<uint8_t>(3u - maxV);
    v = maxV;
    p = maxP;
}

inline uint8_t encodeLaneTrainingSet(uint8_t v, uint8_t p) {
    uint8_t b = static_cast<uint8_t>((v & 3u) | ((p & 3u) << 3));
    if (v >= 3u) b |= (1u << 2);
    if (p >= 3u) b |= (1u << 5);
    return b;
}

enum class TrainFailReason : uint8_t {
    None        = 0,
    InvalidCaps = 1,
    PhyPllFail  = 2,
    ClkFail     = 3,
    AuxFail     = 4,
    CrFail      = 5,
    EqFail      = 6,
};

struct TrainHooks {
    void *ctx = nullptr;
    bool (*enableLinkClks)(void *ctx) = nullptr;
    void (*disableLinkClks)(void *ctx) = nullptr;
    bool (*setPattern)(void *ctx, unsigned pat, uint8_t laneMap) = nullptr;
};

struct TrainResult {
    bool            trained    = false;
    bool            crOk       = false;
    bool            eqOk       = false;
    uint32_t        rateKhz    = 0u;
    uint8_t         lanes      = 0u;
    uint8_t         vLevel     = 0u;
    uint8_t         pLevel     = 0u;
    uint8_t         laneMap    = kLaneMapStraight;
    uint8_t         tpsUsed    = 0u;
    uint32_t        crAttempts = 0u;
    uint32_t        eqAttempts = 0u;
    uint32_t        configsTried = 0u;
    TrainFailReason failReason = TrainFailReason::None;
};

inline TrainResult trainSingleConfig(const AuxBus &bus, QmpDpPhyDriver &phy, const TrainHooks &hooks,
                                     const DpcdCaps &caps, uint32_t rateKhz, uint8_t lanes,
                                     bool reverse, uint8_t laneMap, uint8_t rdIntervalRaw = 0u) {
    TrainResult res;
    res.rateKhz = rateKhz;
    res.lanes = lanes;
    res.laneMap = laneMap;

    if (!isValidLinkRate(rateKhz) || (lanes != 1u && lanes != 2u && lanes != 4u)) {
        res.failReason = TrainFailReason::InvalidCaps;
        return res;
    }

    // Wake sink to D0 (ignore transient NACK if sink already in D0).
    (void)auxDpcdWriteByte(bus, &phy, kDpcdSetPower, 0x01u);

    if (!phy.enablePll(rateKhz, lanes, reverse)) {
        res.failReason = TrainFailReason::PhyPllFail;
        return res;
    }
    if (hooks.enableLinkClks && !hooks.enableLinkClks(hooks.ctx)) {
        phy.powerOff(true);
        res.failReason = TrainFailReason::ClkFail;
        return res;
    }
    if (!phy.activateLanes(reverse)) {
        if (hooks.disableLinkClks) hooks.disableLinkClks(hooks.ctx);
        phy.powerOff(true);
        res.failReason = TrainFailReason::PhyPllFail;
        return res;
    }

    const uint8_t linkCfg[2] = {
        khzToBwCode(rateKhz),
        static_cast<uint8_t>(lanes | (caps.enhancedFrame ? 0x80u : 0x00u)),
    };
    if (!auxDpcdWrite(bus, &phy, kDpcdLinkBwSet, linkCfg, 2u)) {
        if (hooks.disableLinkClks) hooks.disableLinkClks(hooks.ctx);
        phy.powerOff(true);
        res.failReason = TrainFailReason::AuxFail;
        return res;
    }
    (void)auxDpcdWriteByte(bus, &phy, kDpcdDownspreadCtrl, 0x00u);
    (void)auxDpcdWriteByte(bus, &phy, kDpcdMainLinkCoding, 0x01u); // ANSI 8b/10b

    auto writeLevels = [&](uint8_t v, uint8_t p) {
        (void)phy.setSwingPre(v, p);
        const uint8_t b = encodeLaneTrainingSet(v, p);
        uint8_t buf[4] = {b, b, b, b};
        return auxDpcdWrite(bus, &phy, kDpcdTrainLane0Set, buf, lanes);
    };

    // Phase 1: Clock Recovery (TPS1), bounded to 10 reads and 5 identical level requests.
    uint8_t v = 0u, p = 0u;
    if (hooks.setPattern) (void)hooks.setPattern(hooks.ctx, 1u, laneMap);
    (void)auxDpcdWriteByte(bus, &phy, kDpcdTrainPatSet, 0x21u);
    (void)writeLevels(v, p);

    uint8_t lstat[6] = {};
    uint8_t sameCount = 0u;
    for (unsigned tries = 0; tries < 10u; ++tries) {
        ++res.crAttempts;
        if (bus.delayUs) bus.delayUs(bus.ctx, 1000u);
        if (!auxDpcdRead(bus, &phy, kDpcdLane01Status, lstat, 6u, 3u)) {
            res.failReason = TrainFailReason::AuxFail;
            break;
        }
        if (checkCr(lstat, lanes)) {
            res.crOk = true;
            break;
        }
        const uint8_t prevV = v, prevP = p;
        adjustLevels(lstat, lanes, v, p);
        if (v == prevV && p == prevP) {
            if (++sameCount >= 5u) break;
        } else {
            sameCount = 0u;
        }
        (void)writeLevels(v, p);
    }

    res.vLevel = v;
    res.pLevel = p;
    if (!res.crOk) {
        (void)auxDpcdWriteByte(bus, &phy, kDpcdTrainPatSet, 0x00u);
        if (hooks.setPattern) (void)hooks.setPattern(hooks.ctx, 0u, laneMap);
        if (hooks.disableLinkClks) hooks.disableLinkClks(hooks.ctx);
        phy.powerOff(true);
        if (res.failReason == TrainFailReason::None) res.failReason = TrainFailReason::CrFail;
        return res;
    }

    // Phase 2: Channel Equalization (TPS4 > TPS3 > TPS2), bounded to 6 reads.
    unsigned pat = 2u;
    uint8_t dpcdPat = 0x22u;
    if (caps.tps4Supported) {
        pat = 4u;
        dpcdPat = 0x07u;
    } else if (caps.tps3Supported) {
        pat = 3u;
        dpcdPat = 0x23u;
    }
    res.tpsUsed = static_cast<uint8_t>(pat);
    if (hooks.setPattern) (void)hooks.setPattern(hooks.ctx, pat, laneMap);
    (void)auxDpcdWriteByte(bus, &phy, kDpcdTrainPatSet, dpcdPat);
    (void)writeLevels(v, p);

    // DP 1.4 TRAINING_AUX_RD_INTERVAL: values > 4 are reserved; clamp to 4 (16 ms max).
    const uint32_t rdUnits = (rdIntervalRaw & 0x7fu) > 4u ? 4u : static_cast<uint32_t>(rdIntervalRaw & 0x7fu);
    const uint32_t rdUs = rdUnits ? (rdUnits * 4000u) : 4000u;
    for (unsigned tries = 0; tries < 6u; ++tries) {
        ++res.eqAttempts;
        if (bus.delayUs) bus.delayUs(bus.ctx, rdUs);
        if (!auxDpcdRead(bus, &phy, kDpcdLane01Status, lstat, 6u, 3u)) {
            res.failReason = TrainFailReason::AuxFail;
            break;
        }
        if (!checkCr(lstat, lanes)) {
            res.failReason = TrainFailReason::CrFail;
            break;
        }
        if (checkEq(lstat, lanes)) {
            res.eqOk = true;
            break;
        }
        adjustLevels(lstat, lanes, v, p);
        (void)writeLevels(v, p);
    }

    // Always clear training pattern before returning.
    (void)auxDpcdWriteByte(bus, &phy, kDpcdTrainPatSet, 0x00u);
    if (hooks.setPattern) (void)hooks.setPattern(hooks.ctx, 0u, laneMap);

    res.vLevel = v;
    res.pLevel = p;
    if (!res.eqOk) {
        if (hooks.disableLinkClks) hooks.disableLinkClks(hooks.ctx);
        phy.powerOff(true);
        if (res.failReason == TrainFailReason::None) res.failReason = TrainFailReason::EqFail;
        return res;
    }

    res.trained = true;
    res.failReason = TrainFailReason::None;
    return res;
}

// Full link training with rate fallback (pref -> HBR2 -> HBR -> RBR), lane fallback (4 -> 2 -> 1),
// and one optional reversed lane-map attempt.
inline TrainResult trainLink(const AuxBus &bus, QmpDpPhyDriver &phy, const TrainHooks &hooks,
                             const DpcdCaps &caps, uint32_t prefRateKhz, uint8_t maxPhyLanes,
                             bool reverse, uint8_t primaryLaneMap = kLaneMapStraight,
                             uint8_t rdIntervalRaw = 0u) {
    TrainResult last;
    if (caps.maxLanes == 0u || caps.maxLinkRateKhz == 0u) {
        last.failReason = TrainFailReason::InvalidCaps;
        return last;
    }
    const uint8_t startLanes = (caps.maxLanes < maxPhyLanes) ? caps.maxLanes : maxPhyLanes;
    const uint32_t maxRate = (caps.maxLinkRateKhz > board::kDpMaxLclkKhz)
        ? board::kDpMaxLclkKhz : caps.maxLinkRateKhz;
    const uint32_t startRate = (prefRateKhz && prefRateKhz <= maxRate) ? prefRateKhz : maxRate;

    static constexpr uint32_t kDescRates[3] = {540000u, 270000u, 162000u};
    uint32_t totalTried = 0u;

    auto tryLanesAtRates = [&](uint8_t lanes, uint8_t laneMap) -> bool {
        if (lanes != 1u && lanes != 2u && lanes != 4u) return false;
        ++totalTried;
        last = trainSingleConfig(bus, phy, hooks, caps, startRate, lanes, reverse, laneMap, rdIntervalRaw);
        last.configsTried = totalTried;
        if (last.trained) return true;
        for (uint32_t r : kDescRates) {
            if (r > maxRate || r == startRate) continue;
            ++totalTried;
            last = trainSingleConfig(bus, phy, hooks, caps, r, lanes, reverse, laneMap, rdIntervalRaw);
            last.configsTried = totalTried;
            if (last.trained) return true;
        }
        return false;
    };

    // Primary lane map: walk lanes down from startLanes (4 -> 2 -> 1).
    for (uint8_t ln = startLanes; ln >= 1u; ln = static_cast<uint8_t>(ln / 2u)) {
        if (tryLanesAtRates(ln, primaryLaneMap)) return last;
        if (ln == 1u) break;
    }

    // One fallback attempt with reversed lane mapping at startLanes.
    const uint8_t altMap = (primaryLaneMap == kLaneMapStraight) ? kLaneMapReversed : kLaneMapStraight;
    ++totalTried;
    last = trainSingleConfig(bus, phy, hooks, caps, startRate, startLanes, reverse, altMap, rdIntervalRaw);
    last.configsTried = totalTried;
    return last;
}

// ---- HPD short-IRQ settle logic & resume guard ----
enum class IrqAction : uint8_t {
    Keep = 0,
    Wait = 1,
    Lost = 2,
};

inline IrqAction irqAction(bool readOk, const uint8_t status[8], uint8_t lanes, uint32_t waitedMs) {
    const bool sink = readOk && status && ((status[0] & 0x3fu) != 0u);
    if (sink && checkCr(status + 2, lanes) && checkEq(status + 2, lanes)) return IrqAction::Keep;
    return (waitedMs < (sink ? kLinkSettleMs : kIrqSettleMs)) ? IrqAction::Wait : IrqAction::Lost;
}

inline bool resumeAgain(bool resumed, uint32_t shownMs) {
    return !resumed || shownMs >= kResumeGuardMs;
}

// ---- DPU 10.0.1 CTL_1/INTF_0 + UBWC 4.0/4.3 descriptor helper ----
inline bool planDpuMode(const DpTiming &m, DpuPlan &out) {
    out = {};
    const uint32_t w = m.hActive;
    const uint32_t h = m.vActive;
    if (w < 320u || w > 3840u || (w & 1u) != 0u || h < 240u || h > 2160u) return false;
    if (m.pixelClockKhz == 0u || m.pixelClockKhz > board::kDpMaxPclkKhz) return false;
    if (!m.hBlank || !m.vBlank) return false;
    if (static_cast<uint32_t>(m.hFrontPorch) + m.hSyncWidth > m.hBlank) return false;
    if (static_cast<uint32_t>(m.vFrontPorch) + m.vSyncWidth > m.vBlank) return false;

    const bool dual = (w > 2560u || m.pixelClockKhz > 300000u);
    const uint32_t sliceLeft = dual ? (w / 2u) : w;
    const uint32_t sliceRight = dual ? (w - sliceLeft) : 0u;

    const uint32_t hBpRaw = static_cast<uint32_t>(m.hBlank) - m.hFrontPorch - m.hSyncWidth;
    const uint32_t vBpRaw = static_cast<uint32_t>(m.vBlank) - m.vFrontPorch - m.vSyncWidth;
    const uint32_t hAct = w >> 1; // widebus 2 px/clk
    const uint32_t hBp  = (hBpRaw + m.hFrontPorch) >> 1;
    const uint32_t hSw  = static_cast<uint32_t>(m.hSyncWidth) >> 1;
    const uint32_t hTot = hAct + hBp + hSw;
    const uint32_t vBp  = vBpRaw + m.vFrontPorch;
    const uint32_t vTot = h + vBp + m.vSyncWidth;
    if (!hTot || !vTot) return false;

    const uint32_t hStart = hSw + hBp;
    const uint32_t hEnd   = hStart + hAct - 1u;
    const uint32_t dispVstart = (static_cast<uint32_t>(m.vSyncWidth) + vBp) * hTot + hStart;
    const uint32_t dispVend   = vTot * hTot - 1u;

    out.width           = w;
    out.height          = h;
    out.dualLm          = dual ? 1u : 0u;
    out.sliceLeft       = sliceLeft;
    out.sliceRight      = sliceRight;
    out.hTotalWide      = hTot;
    out.vTotal          = vTot;
    out.hsyncCtl        = (hTot << 16) | hSw;
    out.vsyncPerF0      = vTot * hTot;
    out.vsyncPwF0       = static_cast<uint32_t>(m.vSyncWidth) * hTot;
    out.dispHctl        = (hEnd << 16) | hStart;
    out.dispVstartF0    = dispVstart;
    out.dispVendF0      = dispVend;
    out.actVstartF0     = dispVstart;
    out.actVendF0       = dispVstart + h * hTot - 1u;
    out.polCtl          = ((static_cast<uint32_t>(m.vSyncNeg & 1u)) << 1) | (m.hSyncNeg & 1u);
    out.fetchPipeActive = dual ? (board::kDpuActiveDma3 | board::kDpuActiveDma4) : board::kDpuActiveDma3;
    out.merge3dActive   = dual ? (1u << 2) : 0u;
    out.ctlFlushStart   = board::kDpuFlushDma3 | board::kDpuFlushLm2 |
                          board::kDpuFlushIntf | board::kDpuFlushPeriph | board::kDpuFlushCtl |
                          (dual ? (board::kDpuFlushDma4 | board::kDpuFlushLm3 | board::kDpuFlushMerge3d) : 0u);
    out.ctlFlushFlip    = board::kDpuFlushDma3 | board::kDpuFlushLm2 | board::kDpuFlushCtl |
                          (dual ? (board::kDpuFlushDma4 | board::kDpuFlushLm3) : 0u);
    return true;
}

inline bool ubwcCovers(uint32_t totalBytes, uint32_t pixelOffset,
                       uint32_t pixelPitch, uint32_t flagPitch,
                       uint32_t width, uint32_t height) {
    if (!width || !height) return false;
    if (!totalBytes || totalBytes > (64u << 20)) return false;
    if (pixelOffset < 4096u || pixelOffset >= totalBytes || (pixelOffset & 4095u) != 0u) return false;
    if (!pixelPitch || pixelPitch > 0xffffu || (pixelPitch & 255u) != 0u) return false;
    if (!flagPitch || flagPitch > 0xffffu || (flagPitch & 63u) != 0u) return false;
    if (width > pixelPitch / 4u) return false;
    if (height > (totalBytes - pixelOffset) / pixelPitch) return false;
    if ((static_cast<uint64_t>(width) + 15u) / 16u > flagPitch) return false;
    if ((static_cast<uint64_t>(height) + 3u) / 4u > pixelOffset / flagPitch) return false;
    return true;
}

inline uint32_t ubwcFetchConfig(uint32_t hbb = board::kDpuUbwcDefaultHbb) {
    const uint32_t hbbEnc = (hbb >= 13u && hbb <= 20u) ? (hbb - 13u) : 3u;
    return board::kDpuFetchCfgReset | (hbbEnc << 18);
}

inline bool computeSsppFrame(uint32_t sx, uint32_t outX, uint32_t sw, uint32_t sh,
                             uint32_t fullW, uint32_t fullH, uint32_t iova, uint32_t stride,
                             bool solidBlack, const UbwcDesc *ubwc, uint32_t hbb,
                             uint32_t linearFetchCfg, SsppFrameRegs &out) {
    out = {};
    if (!sw || !sh || !fullW || !fullH) return false;
    if (sx > fullW || sw > fullW - sx || sh > fullH) return false;

    const uint32_t sliceSz = (sh << 16) | sw;
    const uint32_t imgSz   = (fullH << 16) | fullW;
    out.srcSize    = sliceSz;
    out.srcImgSize = imgSz;
    out.srcXy      = sx;
    out.outSize    = sliceSz;
    out.outXy      = outX;
    out.peReqSize  = sliceSz;

    if (!solidBlack && ubwc && ubwc->active) {
        if (!iova || !ubwcCovers(ubwc->totalBytes, ubwc->pixelOffset,
                                 ubwc->pixelPitch, ubwc->flagPitch, fullW, fullH)) {
            return false;
        }
        // Check address overflow: iova + pixelOffset must fit in 32-bit IOVA.
        if (ubwc->pixelOffset > 0xffffffffu - iova) return false;
        out.src0Addr       = iova + ubwc->pixelOffset;
        out.src2Addr       = iova;
        out.ystride0       = ubwc->pixelPitch;
        out.ystride1       = ubwc->flagPitch;
        out.srcFormat      = board::kDpuFmtBgra8888 | board::kDpuFmtUbwcFetch;
        out.unpackPattern  = board::kDpuUnpackUbwcWzyx;
        out.opMode         = board::kDpuOpBwcEn | board::kDpuOpPeOverride;
        out.ubwcStaticCtrl = board::kDpuUbwcStaticRgb40;
        out.fetchConfig    = ubwcFetchConfig(hbb);
        out.ubwcActive     = 1u;
        return true;
    }

    const uint32_t baseFetch = linearFetchCfg ? (linearFetchCfg & ~(7u << 18)) : board::kDpuFetchCfgReset;
    out.src0Addr      = iova;
    out.ystride0      = stride;
    out.srcFormat     = board::kDpuFmtBgra8888;
    out.unpackPattern = board::kDpuUnpackBgra;
    out.opMode        = solidBlack ? (board::kDpuOpPeOverride | board::kDpuOpSolidFill) : board::kDpuOpPeOverride;
    out.fetchConfig   = baseFetch;
    out.ubwcActive    = 0u;
    return true;
}

// ---- Controller lifecycle manager (portable, host-tested via DpFake.h) ----
struct VoteOps {
    void *ctx = nullptr;
    int  (*setMdssGdsc)(void *ctx, bool on) = nullptr;
    int  (*setUsbPhyGdsc)(void *ctx, bool on) = nullptr;
    int  (*setPhySupplies)(void *ctx, bool on) = nullptr; // pmxr2230_l3 / l4
    int  (*setAuxClk)(void *ctx, bool on) = nullptr;
    int  (*setLinkClks)(void *ctx, bool on) = nullptr;
    int  (*setPixelClk)(void *ctx, uint32_t pclkHalfKhz, uint32_t linkRateKhz) = nullptr;
    int  (*sendUcsiSetUorDfp)(void *ctx, const uint8_t msg[kUcsiWriteMsgBytes], uint32_t len) = nullptr;
};

struct ScanoutOps {
    void *ctx = nullptr;
    bool (*start)(void *ctx, const DpTiming &mode, const DpuPlan &plan, bool tpg) = nullptr;
    bool (*flip)(void *ctx, uint32_t iova, uint32_t stride, bool solidBlack, const UbwcDesc *ubwc) = nullptr;
    void (*stop)(void *ctx) = nullptr;
};

using HotplugCallback = void (*)(bool connected, void *ctx);

struct StatusSnapshot {
    uint8_t  enabled          = 0u;
    uint8_t  dpLevel          = 0u;
    uint8_t  stage            = 0u; // 0=off 1=idle 2=altmode 3=mux 4=aux 5=edid 6=trained 7=streaming
    uint8_t  sleeping         = 0u;
    uint8_t  altValid         = 0u;
    uint8_t  dpActive         = 0u;
    uint8_t  fourLane         = 0u;
    uint8_t  reverse          = 0u;
    uint8_t  hpdState         = 0u;
    uint8_t  muxCtrl          = 0u;
    uint16_t svid             = 0u;
    uint8_t  dpcdOk           = 0u;
    DpcdCaps dpcd{};
    uint8_t  sinkCount        = 0u;
    uint32_t edidBytes        = 0u;
    EdidInfo edid{};
    uint8_t  trained          = 0u;
    uint8_t  crOk             = 0u;
    uint8_t  eqOk             = 0u;
    uint32_t linkRateKhz      = 0u;
    uint8_t  linkLanes        = 0u;
    uint8_t  laneMap          = kLaneMapStraight;
    uint8_t  tpgEnabled       = 0u;
    uint8_t  dpuActive        = 0u;
    uint8_t  hotplugReported  = 0u;
    uint8_t  activeModeValid  = 0u;
    DpTiming activeMode{};
    TuParams activeTu{};
    uint32_t hotplugCount     = 0u;
    uint32_t sleepQuiesceCount = 0u;
    uint32_t flips            = 0u;
};

class DpController {
public:
    DpController() = default;

    void configure(uint8_t dpLevel, const Wcd939xIo &auxSwIo, const AuxBus &aux,
                   const QmpDpPhyOps &phyOps, const VoteOps &votes, const ScanoutOps &scanout,
                   const QmpDpPhyCalParams &cal = {}) {
        dpLevel_ = (dpLevel > 3u) ? 3u : dpLevel;
        auxSw_.bind(auxSwIo);
        aux_ = aux;
        phy_.bind(phyOps, cal);
        votes_ = votes;
        scanout_ = scanout;
        snap_ = {};
        snap_.enabled = (dpLevel_ > 0u) ? 1u : 0u;
        snap_.dpLevel = dpLevel_;
        snap_.stage = (dpLevel_ > 0u) ? 1u : 0u;
        snap_.laneMap = laneMap_;
    }

    void setHotplugCb(HotplugCallback cb, void *ctx) {
        hotplugCb_ = cb;
        hotplugCtx_ = ctx;
    }

    const StatusSnapshot &status() const { return snap_; }
    const Wcd939xAuxSwitch &auxSwitch() const { return auxSw_; }
    const QmpDpPhyDriver &phy() const { return phy_; }
    const uint8_t *edidRaw() const { return edidRaw_; }

    // Processes an incoming PMIC GLINK AltMode event (owner 0x800c).
    // Returns false immediately when piano-dp=0 (default opt-in gate).
    bool handleAltModeEvent(const AltModeEvent &ev) {
        if (dpLevel_ == 0u) return false;
        alt_ = ev;
        snap_.altValid = 1u;
        snap_.svid = ev.svid;
        snap_.muxCtrl = ev.muxCtrl;
        snap_.hpdState = ev.hpdState;
        if (snap_.stage < 2u) snap_.stage = 2u;

        if (sleeping_) return true; // Defer hardware bringup until sleepWake()

        bool fourLane = false, reverse = false;
        const bool active = altModeIsDpActive(ev, &fourLane, &reverse);
        snap_.fourLane = fourLane ? 1u : 0u;
        snap_.reverse = reverse ? 1u : 0u;

        // Idempotent fast path: ignore redundant PD contract updates when live.
        if (active && ev.hpdState && !ev.hpdIrq && appliedActive_ &&
            appliedFourLane_ == fourLane && appliedReverse_ == reverse &&
            snap_.trained && (dpLevel_ < 3u || snap_.dpuActive)) {
            return true;
        }

        if (!active || !ev.hpdState) {
            emitHotplug(false);
            teardown(!active && ev.muxCtrl == kMuxUsb3Only, reverse, false);
            return true;
        }

        // Request UCSI SET_UOR(DFP) if hook is bound.
        if (votes_.sendUcsiSetUorDfp) {
            uint8_t ucsiMsg[kUcsiWriteMsgBytes];
            const uint32_t len = encodeUcsiSetUorDfp(ucsiMsg, static_cast<uint8_t>(ev.portIdx + 1u));
            (void)votes_.sendUcsiSetUorDfp(votes_.ctx, ucsiMsg, len);
        }

        return bringUp(fourLane, reverse, false);
    }

    // Handles a short HPD IRQ pulse using DPCD 0x200..0x207.
    IrqAction handleHpdIrq(uint32_t waitedMs) {
        if (dpLevel_ == 0u || sleeping_ || !auxClkOn_) return IrqAction::Wait;
        uint8_t st[8] = {};
        const bool ok = auxDpcdRead(aux_, &phy_, kDpcdSinkCount, st, 8u, 2u);
        const uint8_t lanes = snap_.linkLanes ? snap_.linkLanes : 4u;
        const IrqAction act = irqAction(ok, st, lanes, waitedMs);
        if (act == IrqAction::Lost) {
            emitHotplug(false);
            quiesceLink(true);
            snap_.trained = 0u;
            appliedActive_ = false;
        }
        return act;
    }

    bool flip(uint32_t iova, uint32_t stride, bool solidBlack, const UbwcDesc *ubwc = nullptr) {
        if (dpLevel_ < 3u || sleeping_ || !snap_.dpuActive || !scanout_.flip) return false;
        const bool ok = scanout_.flip(scanout_.ctx, iova, stride, solidBlack, ubwc);
        if (ok) ++snap_.flips;
        return ok;
    }

    // Sleep quiesce: strictly ordered teardown so no MDSS NoC hang or leaked vote occurs.
    //   1. Notify hotplug(false) / stop DPU scanout
    //   2. Disable link/pixel clocks and power off QMP PHY
    //   3. Optionally send DPCD D3 to sink while cable stays attached
    //   4. Disable AUX clock & drop GDSC/PHY votes
    //   5. Isolate WCD939x SBU/AUX switch & drop pmxr2230_l7
    void sleepQuiesce() {
        if (dpLevel_ == 0u) return;
        sleeping_ = true;
        snap_.sleeping = 1u;
        ++snap_.sleepQuiesceCount;

        const bool reverse = (snap_.reverse != 0u);
        const bool sendD3 = (alt_.hpdState != 0u) && auxClkOn_ && (snap_.dpcdOk != 0u);
        emitHotplug(false);
        teardown(false, reverse, sendD3);
        (void)auxSw_.sleepIsolate();
    }

    // Wake resume: re-enable WCD939x safely in Isolated state, then re-run discovery
    // if an AltMode DP event was already latched.
    bool sleepWake() {
        if (dpLevel_ == 0u) return false;
        if (!sleeping_) return true;
        sleeping_ = false;
        snap_.sleeping = 0u;
        if (auxSw_.wakeResume() != Wcd939xStatus::Ok) return false;
        if (snap_.altValid && alt_.hpdState) {
            return handleAltModeEvent(alt_);
        }
        return true;
    }

private:
    bool bringUp(bool fourLane, bool reverse, bool forceProbe) {
        // Quiesce any active stream BEFORE re-initializing AUX/PHY.
        emitHotplug(false);
        quiesceLink(true);

        if (!auxSw_.isProbed() && auxSw_.init() != Wcd939xStatus::Ok) return false;
        if (auxSw_.configureDp(true, reverse) != Wcd939xStatus::Ok) return false;
        snap_.stage = 3u;

        if (votes_.setPhySupplies && !phySuppliesOn_) {
            if (votes_.setPhySupplies(votes_.ctx, true) != 0) return false;
            phySuppliesOn_ = true;
        }
        if (votes_.setUsbPhyGdsc && !usbGdscOn_) {
            if (votes_.setUsbPhyGdsc(votes_.ctx, true) != 0) return false;
            usbGdscOn_ = true;
        }
        if (votes_.setMdssGdsc && !mdssGdscOn_) {
            if (votes_.setMdssGdsc(votes_.ctx, true) != 0) return false;
            mdssGdscOn_ = true;
        }
        if (votes_.setAuxClk && !auxClkOn_) {
            if (votes_.setAuxClk(votes_.ctx, true) != 0) return false;
            auxClkOn_ = true;
        }

        if (!phy_.initAux(fourLane, reverse, linkClkOn_ || pixelClkOn_)) return false;
        snap_.stage = 4u;
        snap_.dpActive = 1u;

        uint8_t dpcdRaw[16] = {};
        snap_.dpcdOk = 0u;
        snap_.dpcd = {};
        if (auxDpcdRead(aux_, &phy_, kDpcdRev, dpcdRaw, 16u)) {
            snap_.dpcdOk = parseDpcd(dpcdRaw, snap_.dpcd) ? 1u : 0u;
            uint8_t sc = 0u;
            if (auxDpcdRead(aux_, &phy_, kDpcdSinkCount, &sc, 1u)) snap_.sinkCount = sc & 0x3fu;
        }

        memset(edidRaw_, 0, sizeof(edidRaw_));
        snap_.edidBytes = 0u;
        snap_.edid = {};
        if (auxReadEdidBlock(aux_, 0u, edidRaw_)) {
            uint32_t total = 128u;
            unsigned ext = edidRaw_[126];
            if (ext > 3u) ext = 3u;
            for (unsigned b = 1u; b <= ext; ++b) {
                if (!auxReadEdidBlock(aux_, b, edidRaw_ + b * 128u)) break;
                total = (b + 1u) * 128u;
            }
            snap_.edidBytes = total;
            if (parseEdid(edidRaw_, total, snap_.edid)) snap_.stage = 5u;
        }

        const bool ready = sinkReadyForDisplay(dpLevel_, snap_.dpcdOk != 0u,
                                               snap_.dpcd.downstreamPresent, snap_.sinkCount,
                                               snap_.edid.valid != 0u, snap_.edid.modeCount,
                                               forceProbe);
        if (!ready) return false;

        if (dpLevel_ < 2u) {
            appliedActive_ = true;
            appliedFourLane_ = fourLane;
            appliedReverse_ = reverse;
            return true;
        }

        const uint8_t maxPhyLanes = fourLane ? 4u : 2u;
        DpTiming mode;
        (void)pickBestMode(&snap_.edid, maxPhyLanes, snap_.dpcd.maxLinkRateKhz, mode);
        const uint32_t prefRate = chooseLinkRate(mode,
            (snap_.dpcd.maxLanes < maxPhyLanes) ? snap_.dpcd.maxLanes : maxPhyLanes,
            snap_.dpcd.maxLinkRateKhz);

        TrainHooks hooks;
        hooks.ctx = this;
        hooks.enableLinkClks = [](void *c) -> bool {
            auto *self = static_cast<DpController *>(c);
            if (self->votes_.setLinkClks && self->votes_.setLinkClks(self->votes_.ctx, true) != 0) return false;
            self->linkClkOn_ = true;
            return true;
        };
        hooks.disableLinkClks = [](void *c) {
            auto *self = static_cast<DpController *>(c);
            if (self->pixelClkOn_ && self->votes_.setPixelClk) {
                (void)self->votes_.setPixelClk(self->votes_.ctx, 0u, 0u);
            }
            self->pixelClkOn_ = false;
            if (self->linkClkOn_ && self->votes_.setLinkClks) {
                (void)self->votes_.setLinkClks(self->votes_.ctx, false);
            }
            self->linkClkOn_ = false;
        };
        hooks.setPattern = [](void *c, unsigned, uint8_t map) -> bool {
            static_cast<DpController *>(c)->laneMap_ = map;
            return true;
        };

        const TrainResult tr = trainLink(aux_, phy_, hooks, snap_.dpcd, prefRate, maxPhyLanes,
                                         reverse, laneMap_, dpcdRaw[14]);
        snap_.trained = tr.trained ? 1u : 0u;
        snap_.crOk = tr.crOk ? 1u : 0u;
        snap_.eqOk = tr.eqOk ? 1u : 0u;
        snap_.linkRateKhz = tr.rateKhz;
        snap_.linkLanes = tr.lanes;
        snap_.laneMap = tr.laneMap;
        if (!tr.trained) return false;
        snap_.stage = 6u;

        if (mode.pixelClockKhz > maxPclkForLink(tr.rateKhz, tr.lanes)) {
            (void)pickBestMode(&snap_.edid, tr.lanes, tr.rateKhz, mode);
        }
        if (votes_.setPixelClk) {
            if (votes_.setPixelClk(votes_.ctx, mode.pixelClockKhz / 2u, tr.rateKhz) != 0) return false;
            pixelClkOn_ = true;
        }
        if (!calcTuAndMvid(mode, tr.rateKhz, tr.lanes, snap_.activeTu)) return false;

        snap_.activeMode = mode;
        snap_.activeModeValid = 1u;
        appliedActive_ = true;
        appliedFourLane_ = fourLane;
        appliedReverse_ = reverse;

        if (dpLevel_ == 2u) {
            snap_.tpgEnabled = 1u;
            snap_.stage = 7u;
            return true;
        }

        // Level 3: start DPU 10.0.1 CTL_1/INTF_0 scanout and notify /arm-io/dispext0 hotplug.
        DpuPlan plan;
        if (!planDpuMode(mode, plan)) return false;
        if (scanout_.start && !scanout_.start(scanout_.ctx, mode, plan, false)) return false;
        snap_.dpuActive = 1u;
        snap_.tpgEnabled = 0u;
        snap_.stage = 7u;
        emitHotplug(true);
        return true;
    }

    void quiesceLink(bool keepAux) {
        if (snap_.dpuActive) {
            if (scanout_.stop) scanout_.stop(scanout_.ctx);
            snap_.dpuActive = 0u;
        }
        if (pixelClkOn_ && votes_.setPixelClk) (void)votes_.setPixelClk(votes_.ctx, 0u, 0u);
        pixelClkOn_ = false;
        if (linkClkOn_ && votes_.setLinkClks) (void)votes_.setLinkClks(votes_.ctx, false);
        linkClkOn_ = false;
        phy_.powerOff(keepAux);
        snap_.tpgEnabled = 0u;
    }

    void teardown(bool usbOnly, bool reverse, bool sendSinkD3) {
        quiesceLink(true);
        if (sendSinkD3 && auxClkOn_ && snap_.dpcdOk) {
            (void)auxDpcdWriteByte(aux_, &phy_, kDpcdSetPower, 0x02u);
        }
        phy_.powerOff(false);
        if (auxClkOn_ && votes_.setAuxClk) (void)votes_.setAuxClk(votes_.ctx, false);
        auxClkOn_ = false;
        if (mdssGdscOn_ && votes_.setMdssGdsc) (void)votes_.setMdssGdsc(votes_.ctx, false);
        mdssGdscOn_ = false;
        if (usbGdscOn_ && votes_.setUsbPhyGdsc) (void)votes_.setUsbPhyGdsc(votes_.ctx, false);
        usbGdscOn_ = false;
        if (phySuppliesOn_ && votes_.setPhySupplies) (void)votes_.setPhySupplies(votes_.ctx, false);
        phySuppliesOn_ = false;

        if (auxSw_.isProbed() && !auxSw_.isSleeping()) {
            (void)auxSw_.setMode(usbOnly ? Wcd939xMode::UsbOnly : Wcd939xMode::Isolated);
        }
        (void)reverse;
        snap_.dpActive = 0u;
        snap_.trained = 0u;
        snap_.crOk = 0u;
        snap_.eqOk = 0u;
        snap_.activeModeValid = 0u;
        snap_.stage = 1u;
        appliedActive_ = false;
    }

    void emitHotplug(bool connected) {
        if (hotplugReported_ == connected) return;
        hotplugReported_ = connected;
        snap_.hotplugReported = connected ? 1u : 0u;
        ++snap_.hotplugCount;
        if (hotplugCb_) hotplugCb_(connected, hotplugCtx_);
    }

    uint8_t          dpLevel_         = 0u;
    bool             sleeping_        = false;
    bool             appliedActive_   = false;
    bool             appliedFourLane_ = false;
    bool             appliedReverse_  = false;
    bool             auxClkOn_        = false;
    bool             linkClkOn_       = false;
    bool             pixelClkOn_      = false;
    bool             mdssGdscOn_      = false;
    bool             usbGdscOn_       = false;
    bool             phySuppliesOn_   = false;
    bool             hotplugReported_ = false;
    uint8_t          laneMap_         = kLaneMapStraight;

    AltModeEvent     alt_{};
    Wcd939xAuxSwitch auxSw_{};
    AuxBus           aux_{};
    QmpDpPhyDriver   phy_{};
    VoteOps          votes_{};
    ScanoutOps       scanout_{};
    HotplugCallback  hotplugCb_       = nullptr;
    void            *hotplugCtx_      = nullptr;
    uint8_t          edidRaw_[512]{};
    StatusSnapshot   snap_{};
};

// ---- Diagnostics formatter ----
inline size_t formatStatus(char *out, size_t cap, const StatusSnapshot &s) {
    if (!out || cap == 0u) return 0u;
    size_t pos = 0u;
    int n = snprintf(out + pos, cap - pos,
                     "piano-dp en=%u(lvl=%u) stage=%u sleep=%u alt=%u active=%u lanes=%u rev=%u hpd=%u mux=%u svid=%#x\n",
                     s.enabled, s.dpLevel, s.stage, s.sleeping, s.altValid, s.dpActive,
                     s.dpActive ? (s.fourLane ? 4u : 2u) : 0u,
                     s.reverse, s.hpdState, s.muxCtrl, s.svid);
    if (n < 0) {
        out[0] = '\0';
        return 0u;
    }
    pos = (static_cast<size_t>(n) < cap - pos) ? pos + static_cast<size_t>(n) : cap - 1u;

    if (pos + 1u < cap) {
        n = snprintf(out + pos, cap - pos,
                     "dpcd ok=%u rev=%#x rate=%u lanes=%u ef=%u tps3=%u tps4=%u sink=%u\n",
                     s.dpcdOk, s.dpcd.rev, s.dpcd.maxLinkRateKhz, s.dpcd.maxLanes,
                     s.dpcd.enhancedFrame, s.dpcd.tps3Supported, s.dpcd.tps4Supported, s.sinkCount);
        if (n > 0) pos = (static_cast<size_t>(n) < cap - pos) ? pos + static_cast<size_t>(n) : cap - 1u;
    }
    if (pos + 1u < cap) {
        n = snprintf(out + pos, cap - pos,
                     "link trained=%u cr=%u eq=%u rate=%u lanes=%u map=%#x tpg=%u dpu=%u hp=%u(%u) flips=%u quiesce=%u\n",
                     s.trained, s.crOk, s.eqOk, s.linkRateKhz, s.linkLanes, s.laneMap,
                     s.tpgEnabled, s.dpuActive, s.hotplugReported, s.hotplugCount,
                     s.flips, s.sleepQuiesceCount);
        if (n > 0) pos = (static_cast<size_t>(n) < cap - pos) ? pos + static_cast<size_t>(n) : cap - 1u;
    }
    if (pos + 1u < cap) {
        n = snprintf(out + pos, cap - pos,
                     "edid ok=%u bytes=%u mfg=%s prod=%#x size=%ux%ucm name=\"%s\" modes=%u\n",
                     s.edid.valid, s.edidBytes, s.edid.mfg[0] ? s.edid.mfg : "-",
                     s.edid.productId, s.edid.widthCm, s.edid.heightCm, s.edid.name, s.edid.modeCount);
        if (n > 0) pos = (static_cast<size_t>(n) < cap - pos) ? pos + static_cast<size_t>(n) : cap - 1u;
    }
    return pos;
}

}  // namespace pianodp
