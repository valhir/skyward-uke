// SPDX-License-Identifier: BSD-2-Clause-Patent
// Dual-LM DPU 10.x (SM8635 cliffs / muyu) hardware cursor plane helpers, state machine,
// register snapshot/restore/readback verification, and fault grading.
//
// Module decomposition mirrors erhai's DpuCursor.h (capability check, split planning,
// flush-mask calculation, pipe programming/restore), adapted to SM8635 DPU 10.x CTL_LAYER*
// staging. NO SM8750 / DPU 12.0 hardware magic numbers are copied here.
//
// Live SM8635 DPU 10.0.1 (mdss=0xa0010000) hardware readbacks captured via MuyuDevProxy on winZ11:
//   - PE_OVERRIDE (SSPP_SRC_OP_MODE bit 31): VERIFIED (VIG0=0x80000001, DMA0/1=0x80000000)
//     -> kOpModePeOverrideVerified = true, kOpModePeOverrideBit = 1u << 31
//   - QoS LUTs (DMA0/DMA1 danger/safe/creq0/creq1/cdp/qosCtrl/fetchCfg): VERIFIED
//     -> kQosLutVerified = true (DMA0 danger=0x0055aaff, safe=0x0000f000, creq0=0x44556677,
//        creq1=0x00112233, cdp=0x0, qosCtrl=0x1, fetchCfg=0x87; VIG0 danger=0x0000ffff,
//        safe=0x0000ff00, creq0=0x44556666, creq1=0x00112233, fetchCfg=0x000c0087; TOP0 0/0)
//   - SW_PIX_EXT (0x100/0x110/0x120): read as 0/0/0 on active VIG0 (PE_OVERRIDE=1) and idle DMA0/1
//     (PE_OVERRIDE=1); encoded explicitly as 0/0/0 for unscaled 1:1 BGRA8888 cursor, but
//     kSwPixExtVerified remains false until verified on an active DMA cursor fetch.
//   - LM blending mode / const alpha: live LM0 stages 0..3 & LM1 stages 0..1 read
//     BLEND_OP=0x00000400 (opaque replace) and CONST_ALPHA=0x00ff0000 (8-bit FG=0xff, BG=0x00).
//     8-bit CONST_ALPHA layout is verified; kBlendModeVerified remains false until per-pixel
//     premul vs coverage alpha blend bits are verified on a live alpha-blended cursor plane.
#pragma once
#include <stdint.h>
#include "DpuHw.h"
#include "DpuSurvey.h"

namespace pianodpu {
namespace cursor {

// ---------------------------------------------------------------------------------------------------- DPU 10.x constants
constexpr uint32_t kMaxDim = 512u;
constexpr uint32_t kCtlFlushSelfBit = 1u << 17;  // CTL_FLUSH bit for CTL staging/active registers (DpuHw.h)

// Existing PianoDpu/DpuFlip.h linear BGRA8888 cursor format/unpack constants.
// Verify against SM8635 DPU 10.x catalog during hardware bringup.
constexpr uint32_t kFormatBgra = 0x000237ffu;
constexpr uint32_t kUnpackBgra = 0x03020001u;

// --- SM8635 DPU 10.0.1 parameter verification gates (live winZ11 readback, mdss=0xa0010000) ---
constexpr bool kOpModePeOverrideVerified = true;
constexpr uint32_t kOpModePeOverrideBit = 1u << 31;  // 0x80000000u; VIG0=0x80000001, DMA0/1=0x80000000
constexpr uint32_t kOpModePlaceholder = kOpModePeOverrideBit;  // backwards-compatible alias

// SW_PIX_EXT read 0/0/0 on active VIG0 (PE_OVERRIDE=1) and idle DMA0/1 (PE_OVERRIDE=1).
// Keep kSwPixExtVerified=false until tested on an active DMA cursor fetch without underrun 0x14000000.
constexpr bool kSwPixExtVerified = false;
constexpr uint32_t kPixExtOffsets[3] = {0x100u, 0x110u, 0x120u};
constexpr uint32_t kSwPixExtUnscaledZero[3] = {0u, 0u, 0u};

// Live LM0 stages 0..3 & LM1 stages 0..1 read BLEND_OP=0x00000400 (opaque replace) and
// CONST_ALPHA=0x00ff0000 (8-bit FG=0xff at [23:16], BG=0x00 at [7:0]).
// macOS WindowServer Layer 1 cursor IOSurfaces store premultiplied 'BGRA' (see
// NativeGopDisplay/GopCompose.h blendOver()), so SM8635 DPU 10.0.1 with verified 8-bit
// CONST_ALPHA=0x00ff0000 (FG=1.0) defaults to kBlendOpPremulAlpha (0x00000600u):
// FG * 1.0 + BG * (1 - FG_A), avoiding double-multiplied dark halos on anti-aliased edges.
// Keep kBlendModeVerified=false until visually confirmed on live SM8635 HW cursor A/B.
constexpr bool kBlendModeVerified = false;
constexpr uint32_t kBlendOpOpaque = 0x00000400u;
constexpr uint32_t kConstAlpha8BitFgFull = 0x00ff0000u;
// DRM_MODE_BLEND_COVERAGE (straight alpha) bits from dpu_hw_mdss.h (kept for optional A/B):
// FG_ALPHA=FG_PIXEL(2<<0) | BG_ALPHA=FG_PIXEL(2<<8) | BG_INV_ALPHA(1<<10) = 0x00000602u.
constexpr uint32_t kBlendOpStraightAlpha = 0x00000602u;
// DRM_MODE_BLEND_PREMULTI bits from dpu_hw_mdss.h (paired with kConstAlpha8BitFgFull = 0x00ff0000u):
// FG_ALPHA=FG_CONST(0<<0) | BG_ALPHA=FG_PIXEL(2<<8) | BG_INV_ALPHA(1<<10) = 0x00000600u
// (deliberately omitting DPU 12.0 COLOR_OUT3 bit 30 until verified on SM8635 DPU 10.0.1).
constexpr uint32_t kBlendOpPremulAlpha = 0x00000600u;
constexpr uint32_t kBlendOpPlaceholder = kBlendOpPremulAlpha;
constexpr uint32_t kConstAlphaPlaceholder = kConstAlpha8BitFgFull;

constexpr bool kQosLutVerified = true;
// Offsets already present in PianoDpu/DpuFlip.h (danger, safe, creq0, creq1, cdp) and PianoDpu/DpuCold.h.
constexpr uint32_t kQosOffsets[5] = {0x60u, 0x64u, 0x74u, 0x78u, 0x134u};
// Live SM8635 DPU 10.0.1 DMA0/DMA1 QoS LUT and fetch constants (winZ11, mdss=0xa0010000).
constexpr uint32_t kDmaDangerLut = 0x0055aaffu;
constexpr uint32_t kDmaSafeLut = 0x0000f000u;
constexpr uint32_t kDmaCreqLut0 = 0x44556677u;
constexpr uint32_t kDmaCreqLut1 = 0x00112233u;
constexpr uint32_t kDmaCdpCntl = 0x0u;
constexpr uint32_t kDmaQosCtrl = 0x1u;
constexpr uint32_t kDmaFetchConfig = 0x87u;
constexpr uint32_t kDmaQosLut[5] = {kDmaDangerLut, kDmaSafeLut, kDmaCreqLut0, kDmaCreqLut1, kDmaCdpCntl};
// Reference live SM8635 DPU 10.0.1 VIG0 & TOP0 QoS values (winZ11, mdss=0xa0010000).
constexpr uint32_t kVigDangerLut = 0x0000ffffu;
constexpr uint32_t kVigSafeLut = 0x0000ff00u;
constexpr uint32_t kVigCreqLut0 = 0x44556666u;
constexpr uint32_t kVigCreqLut1 = 0x00112233u;
constexpr uint32_t kVigFetchConfig = 0x000c0087u;
constexpr uint32_t kTopDangerVal = 0x0u;
constexpr uint32_t kTopSafeVal = 0x0u;

// ---------------------------------------------------------------------------------------------------- CTL stage helper
// Encode a DMA pipe's rect-0 stage in SM8635 DPU 10.x CTL_LAYER / CTL_LAYER_EXT..EXT4 registers
// (matches DpuSurvey.h ctlPipeStage(), verified from stock msm_drm.ko).
inline void setCtlDmaStage(uint32_t &l0, uint32_t &e1, uint32_t &e2, uint32_t &e4, unsigned dmaId, unsigned stage)
{
  const uint32_t s = stage & 0xfu;
  if (dmaId == 0) {
    l0 = (l0 & ~(7u << 18)) | ((s & 7u) << 18);
    e1 = (e1 & ~0x10000u) | (((s >> 3) & 1u) << 16);
  } else if (dmaId == 1) {
    l0 = (l0 & ~(7u << 21)) | ((s & 7u) << 21);
    e1 = (e1 & ~0x40000u) | (((s >> 3) & 1u) << 18);
  } else if (dmaId == 2) {
    e2 = (e2 & ~0xfu) | s;
  } else if (dmaId == 3) {
    e2 = (e2 & ~0xf0u) | (s << 4);
  } else if (dmaId == 4) {
    e4 = (e4 & ~0xfu) | s;
  }
}

// ---------------------------------------------------------------------------------------------------- snapshots & plan
struct QosValues {
  uint32_t v[5] = {};
};

struct PixExtValues {
  uint32_t v[3][3] = {};
};

struct SavedPipe {
  bool captured = false;
  uint32_t srcSize = 0, srcXy = 0, outSize = 0, outXy = 0;
  uint32_t src0Addr = 0, ystride0 = 0, srcFormat = 0, unpack = 0;
  uint32_t opMode = 0, ubwcStatic = 0, multirect = 0;
  uint32_t fetchConfig = 0, qosCtrl = 0;
  QosValues qos{};
  PixExtValues pixExt{};
};

struct PipeSlot {
  bool available = false;
  unsigned pipe = 0;        // kPipes index (spare non-VIG DMA pipe)
  unsigned lm = 0;          // LM index (left/right)
  unsigned ctlStage = 2;    // CTL_LAYER stage (2..11 -> LM blend stage = ctlStage - 2)
  int32_t panelX0 = 0;
  int32_t panelX1 = 0;
  uint32_t savedOp = 0, savedAlpha = 0;
  SavedPipe savedPipe{};
};

struct Plan {
  bool capable = false;
  PipeSlot pipe[2]{};
  uint32_t savedLayer[2] = {}, savedLayerExt[2] = {}, savedLayerExt2[2] = {}, savedLayerExt4[2] = {};
  uint32_t savedFetchActive = 0;
  uint32_t refFetchConfig = kDmaFetchConfig;  // live SM8635 DMA fetch config 0x87 (updated from primary pipe in flipPath)
  uint32_t refQosCtrl = kDmaQosCtrl;          // live SM8635 DMA QoS control 0x1
};

struct RequestTarget {
  bool active = false;
  uint32_t base = 0, stride = 0;
  int32_t srcX = 0, srcY = 0, srcW = 0, srcH = 0, dstX = 0, dstY = 0;
  bool operator==(const RequestTarget &o) const
  {
    if (!active && !o.active) return true;
    return active == o.active && base == o.base && stride == o.stride &&
           srcX == o.srcX && srcY == o.srcY && srcW == o.srcW && srcH == o.srcH &&
           dstX == o.dstX && dstY == o.dstY;
  }
};

struct SliceTarget {
  bool active = false;
  uint32_t addr = 0, stride = 0;
  uint16_t srcX = 0, srcY = 0, outX = 0, outY = 0, w = 0, h = 0;
  bool operator==(const SliceTarget &o) const
  {
    if (!active && !o.active) return true;
    return active == o.active && addr == o.addr && stride == o.stride &&
           srcX == o.srcX && srcY == o.srcY && outX == o.outX && outY == o.outY && w == o.w && h == o.h;
  }
  uint32_t srcSize() const { return (uint32_t(h) << 16) | w; }
  uint32_t srcXy() const { return (uint32_t(srcY) << 16) | srcX; }
  uint32_t outSize() const { return (uint32_t(h) << 16) | w; }
  uint32_t outXy() const { return (uint32_t(outY) << 16) | outX; }
};

struct Target {
  SliceTarget slice[2]{};
  bool visible() const { return slice[0].active || slice[1].active; }
  bool isSplit() const { return slice[0].active && slice[1].active; }
  bool operator==(const Target &o) const { return slice[0] == o.slice[0] && slice[1] == o.slice[1]; }
};

// ---------------------------------------------------------------------------------------------------- register helpers
template <class Hw>
inline QosValues readQos(Hw &hw, uint64_t pipeBase)
{
  QosValues q{};
  for (unsigned i = 0; i < 5; ++i) q.v[i] = hw.rd(pipeBase + kQosOffsets[i]);
  return q;
}

template <class Hw>
inline PixExtValues readPixExt(Hw &hw, uint64_t pipeBase)
{
  PixExtValues ext{};
  for (unsigned c = 0; c < 3; ++c)
    for (unsigned w = 0; w < 3; ++w)
      ext.v[c][w] = hw.rd(pipeBase + kPixExtOffsets[c] + 4u * w);
  return ext;
}

template <class Hw>
inline void capturePipe(Hw &hw, uint64_t pipeBase, SavedPipe &sp)
{
  sp.srcSize = hw.rd(pipeBase + kSrcSize);
  sp.srcXy = hw.rd(pipeBase + kSrcXy);
  sp.outSize = hw.rd(pipeBase + kOutSize);
  sp.outXy = hw.rd(pipeBase + kOutXy);
  sp.src0Addr = hw.rd(pipeBase + kSrc0Addr);
  sp.ystride0 = hw.rd(pipeBase + kYStride0);
  sp.srcFormat = hw.rd(pipeBase + kSrcFormat);
  sp.unpack = hw.rd(pipeBase + kUnpack);
  sp.opMode = hw.rd(pipeBase + kOpMode);
  sp.ubwcStatic = hw.rd(pipeBase + kUbwcStatic);
  sp.multirect = hw.rd(pipeBase + kMultirect);
  sp.fetchConfig = hw.rd(pipeBase + kFetchConfig);
  sp.qosCtrl = hw.rd(pipeBase + kQosCtrl);
  sp.qos = readQos(hw, pipeBase);
  sp.pixExt = readPixExt(hw, pipeBase);
  sp.captured = true;
}

template <class Hw>
inline void restorePipeRegs(Hw &hw, uint64_t pipeBase, const SavedPipe &sp, bool restoreQos, bool restorePixExt)
{
  if (!sp.captured) return;
  hw.wr(pipeBase + kSrcSize, sp.srcSize);
  hw.wr(pipeBase + kSrcXy, sp.srcXy);
  hw.wr(pipeBase + kOutSize, sp.outSize);
  hw.wr(pipeBase + kOutXy, sp.outXy);
  hw.wr(pipeBase + kSrc0Addr, sp.src0Addr);
  hw.wr(pipeBase + kYStride0, sp.ystride0);
  hw.wr(pipeBase + kSrcFormat, sp.srcFormat);
  hw.wr(pipeBase + kUnpack, sp.unpack);
  hw.wr(pipeBase + kOpMode, sp.opMode);
  hw.wr(pipeBase + kUbwcStatic, sp.ubwcStatic);
  hw.wr(pipeBase + kMultirect, sp.multirect);
  hw.wr(pipeBase + kFetchConfig, sp.fetchConfig);
  hw.wr(pipeBase + kQosCtrl, sp.qosCtrl);
  if (restoreQos) {
    for (unsigned i = 0; i < 5; ++i) hw.wr(pipeBase + kQosOffsets[i], sp.qos.v[i]);
  }
  if (restorePixExt) {
    for (unsigned c = 0; c < 3; ++c)
      for (unsigned w = 0; w < 3; ++w)
        hw.wr(pipeBase + kPixExtOffsets[c] + 4u * w, sp.pixExt.v[c][w]);
  }
}

template <class Hw, class Report>
inline unsigned verifyPipeRegs(Hw &hw, uint64_t pipeBase, const char *name, const SavedPipe &sp,
                               bool checkQos, bool checkPixExt, Report &&report)
{
  if (!sp.captured) return 0;
  unsigned mismatches = 0;
  auto chk = [&](const char *field, uint32_t off, uint32_t expected) {
    const uint32_t actual = hw.rd(pipeBase + off);
    if (actual != expected) {
      ++mismatches;
      report(name, field, off, expected, actual);
    }
  };
  chk("src_size", kSrcSize, sp.srcSize);
  chk("src_xy", kSrcXy, sp.srcXy);
  chk("out_size", kOutSize, sp.outSize);
  chk("out_xy", kOutXy, sp.outXy);
  chk("src0_addr", kSrc0Addr, sp.src0Addr);
  chk("ystride0", kYStride0, sp.ystride0);
  chk("src_format", kSrcFormat, sp.srcFormat);
  chk("unpack", kUnpack, sp.unpack);
  chk("op_mode", kOpMode, sp.opMode);
  chk("ubwc_static", kUbwcStatic, sp.ubwcStatic);
  chk("multirect", kMultirect, sp.multirect);
  chk("fetch_config", kFetchConfig, sp.fetchConfig);
  chk("qos_ctrl", kQosCtrl, sp.qosCtrl);
  if (checkQos) {
    static const char *const kQosNames[5] = {"danger_lut", "safe_lut", "creq0", "creq1", "cdp_cntl"};
    for (unsigned i = 0; i < 5; ++i) chk(kQosNames[i], kQosOffsets[i], sp.qos.v[i]);
  }
  if (checkPixExt) {
    static const char *const kExtNames[3] = {"pixext_c0", "pixext_c1c2", "pixext_c3"};
    for (unsigned c = 0; c < 3; ++c)
      for (unsigned w = 0; w < 3; ++w)
        chk(kExtNames[c], kPixExtOffsets[c] + 4u * w, sp.pixExt.v[c][w]);
  }
  return mismatches;
}

template <class Hw, class Report>
inline unsigned verifyStageRegs(Hw &hw, uint64_t ctlBase, const Plan &p, Report &&report)
{
  if (!p.capable) return 0;
  unsigned mismatches = 0;
  auto chk = [&](const char *block, const char *field, uint64_t addr, uint32_t off, uint32_t expected) {
    const uint32_t actual = hw.rd(addr);
    if (actual != expected) {
      ++mismatches;
      report(block, field, off, expected, actual);
    }
  };
  chk("CTL", "fetch_active", ctlBase + kCtlFetchActive, kCtlFetchActive, p.savedFetchActive);
  for (unsigned i = 0; i < 2; ++i) {
    const PipeSlot &cp = p.pipe[i];
    const unsigned lm = cp.lm;
    const char *name = kPipes[cp.pipe].name;
    chk(name, "ctl_layer", ctlBase + kCtlLayerBase + 4u * lm, kCtlLayerBase + 4u * lm, p.savedLayer[i]);
    chk(name, "ctl_layer_ext", ctlBase + kCtlLayerExtBase + 4u * lm, kCtlLayerExtBase + 4u * lm, p.savedLayerExt[i]);
    chk(name, "ctl_layer_ext2", ctlBase + kCtlLayerExt2Base + 4u * lm, kCtlLayerExt2Base + 4u * lm, p.savedLayerExt2[i]);
    chk(name, "ctl_layer_ext4", ctlBase + kCtlLayerExt4Base + 4u * lm, kCtlLayerExt4Base + 4u * lm, p.savedLayerExt4[i]);
    const uint64_t lmBase = kMdp + kLmBase + kLmStride * lm;
    const uint32_t stOff = lmStage(cp.ctlStage - 2u);
    chk(name, "lm_blend_op", lmBase + stOff + kLmBlendOp, stOff + kLmBlendOp, cp.savedOp);
    chk(name, "lm_const_alpha", lmBase + stOff + kLmConstAlpha, stOff + kLmConstAlpha, cp.savedAlpha);
  }
  return mismatches;
}

// ---------------------------------------------------------------------------------------------------- capability & plan
// Allocate 2 spare non-VIG DMA pipes on dual-LM DPU 10.x paths for split HW cursor.
inline bool capable(const Survey &s, int ctlIdx, unsigned lmMask, uint32_t splashPipes, Plan &out)
{
  out = Plan{};
  if (ctlIdx < 0 || unsigned(ctlIdx) >= kCtlCount) return false;
  const CtlRegs &ctl = s.ctls[ctlIdx];
  unsigned lms[kLmCount] = {}, lmCount = 0;
  for (unsigned l = 0; l < kLmCount; ++l)
    if ((lmMask >> l) & 1u) lms[lmCount++] = l;
  if (lmCount != 2 || ctl.layerActive != 0) return false;

  unsigned lmLeft = lms[0], lmRight = lms[1];
  if ((s.lms[lmLeft].opMode >> 31) != 0 && (s.lms[lmRight].opMode >> 31) == 0) {
    lmLeft = lms[1];
    lmRight = lms[0];
  }
  const LmView lv = viewLm(s.lms[lmLeft]), rv = viewLm(s.lms[lmRight]);
  if (!lv.out.w || !rv.out.w || lv.out.w + rv.out.w != kPanelWidth ||
      lv.out.h != kPanelHeight || rv.out.h != kPanelHeight)
    return false;

  unsigned spare[2] = {}, spareCount = 0;
  for (unsigned i = 0; i < kPipeCount && spareCount < 2; ++i) {
    if (kPipes[i].vig || ((splashPipes >> i) & 1u) || viewPipe(s.pipes[i]).configured) continue;
    bool staged = false;
    for (unsigned l = 0; l < kLmCount; ++l)
      if (ctlPipeStage(ctl, l, i, 0) || ctlPipeStage(ctl, l, i, 1)) staged = true;
    if (!staged) spare[spareCount++] = i;
  }
  if (spareCount != 2) return false;

  const unsigned pairLm[2] = {lmLeft, lmRight};
  for (unsigned idx = 0; idx < 2; ++idx) {
    const unsigned lm = pairLm[idx];
    unsigned maxSt = 0;
    for (unsigned pi = 0; pi < kPipeCount; ++pi)
      for (unsigned rec = 0; rec < 2; ++rec) {
        const unsigned st = ctlPipeStage(ctl, lm, pi, rec);
        if (st > maxSt) maxSt = st;
      }
    const unsigned cStage = maxSt >= 2u ? maxSt + 1u : 2u;
    if (cStage < 2u || cStage - 2u >= kLmStages || cStage > 15u) {
      out = Plan{};
      return false;
    }
    out.savedLayer[idx] = ctl.layer[lm];
    out.savedLayerExt[idx] = ctl.layerExt[lm];
    out.savedLayerExt2[idx] = ctl.layerExt2[lm];
    out.savedLayerExt4[idx] = ctl.layerExt4[lm];
    PipeSlot &cp = out.pipe[idx];
    cp.available = true;
    cp.pipe = spare[idx];
    cp.lm = lm;
    cp.ctlStage = cStage;
    cp.panelX0 = idx == 0 ? 0 : int32_t(lv.out.w);
    cp.panelX1 = idx == 0 ? int32_t(lv.out.w) : int32_t(kPanelWidth);
    cp.savedOp = s.lms[lm].op[cStage - 2u];
    cp.savedAlpha = s.lms[lm].alpha[cStage - 2u];
  }
  out.savedFetchActive = ctl.fetchActive;
  out.capable = true;
  return true;
}

// Pure split geometry planner across the left/right LM boundary.
inline Target plan(const Plan &p, const RequestTarget &ct)
{
  Target out{};
  if (!p.capable || !ct.active || !ct.base || !ct.stride || ct.srcW <= 0 || ct.srcH <= 0 ||
      ct.srcW > int32_t(kMaxDim) || ct.srcH > int32_t(kMaxDim) ||
      ct.srcX < 0 || ct.srcY < 0 || ct.dstX < 0 || ct.dstY < 0 ||
      uint64_t(ct.srcX) + uint64_t(ct.srcW) > UINT16_MAX ||
      uint64_t(ct.srcY) + uint64_t(ct.srcH) > UINT16_MAX ||
      uint64_t(ct.dstX) + uint64_t(ct.srcW) > kPanelWidth ||
      uint64_t(ct.dstY) + uint64_t(ct.srcH) > kPanelHeight)
    return out;
  for (unsigned idx = 0; idx < 2; ++idx) {
    const PipeSlot &cp = p.pipe[idx];
    if (ct.dstX >= cp.panelX1 || (ct.dstX + ct.srcW) <= cp.panelX0) continue;
    const int32_t sx0 = ct.dstX > cp.panelX0 ? ct.dstX : cp.panelX0;
    const int32_t sx1 = (ct.dstX + ct.srcW) < cp.panelX1 ? (ct.dstX + ct.srcW) : cp.panelX1;
    out.slice[idx] = SliceTarget{
        true,
        ct.base,
        ct.stride,
        uint16_t(ct.srcX + (sx0 - ct.dstX)),
        uint16_t(ct.srcY),
        uint16_t(sx0 - cp.panelX0),
        uint16_t(ct.dstY),
        uint16_t(sx1 - sx0),
        uint16_t(ct.srcH),
    };
  }
  return out;
}

inline uint32_t flushMask(const Plan &p, const bool (&wasActive)[2], const Target &next,
                          bool rewriteCtl, bool copyQos, bool forceRestore)
{
  if (!p.capable) return 0u;
  uint32_t mask = 0u;
  bool fetchDirty = false;
  for (unsigned idx = 0; idx < 2; ++idx) {
    const PipeSlot &cp = p.pipe[idx];
    const Pipe &pipe = kPipes[cp.pipe];
    const bool prevOn = wasActive[idx];
    const bool nowOn = next.slice[idx].active;
    bool lmDirty = false;
    bool ctlDirty = false;
    if (forceRestore) {
      mask |= 1u << pipe.flushBit;
      lmDirty = true;
      ctlDirty = true;
      fetchDirty = true;
    } else if (nowOn) {
      mask |= 1u << pipe.flushBit;
      lmDirty = true;
      if (!prevOn || rewriteCtl) {
        ctlDirty = true;
        fetchDirty = true;
      }
      if (copyQos && !pipe.vig && pipe.id < 2 && (!prevOn || rewriteCtl)) mask |= 1u << pipe.flushBit;
    } else if (prevOn || rewriteCtl) {
      mask |= 1u << pipe.flushBit;
      lmDirty = true;
      ctlDirty = true;
      fetchDirty = true;
    }
    if (lmDirty) mask |= 1u << kLmFlushBit[cp.lm];
    if (ctlDirty) mask |= kCtlFlushSelfBit;
  }
  if (fetchDirty || rewriteCtl || forceRestore) mask |= kCtlFlushSelfBit;
  return mask;
}

// Program or restore dual-LM cursor slices, LM blend/alpha, CTL_LAYER*, and CTL_FETCH_ACTIVE.
// Adds every required pipe/LM/CTL bit into `flushMaskOut`.
template <class Hw>
inline void program(Hw &hw, uint64_t ctlBase, const Plan &p,
                    uint32_t (&ctlLayer)[2], uint32_t (&ctlLayerExt)[2],
                    uint32_t (&ctlLayerExt2)[2], uint32_t (&ctlLayerExt4)[2],
                    uint32_t &ctlFetchActive, bool (&sliceActive)[2],
                    const Target &next, bool rewriteCtl, bool copyQos, bool forceRestore,
                    uint32_t &flushMaskOut, uint32_t blendOp = kBlendOpPlaceholder)
{
  if (!p.capable) return;
  bool fetchDirty = false;
  for (unsigned idx = 0; idx < 2; ++idx) {
    const PipeSlot &cp = p.pipe[idx];
    const Pipe &pipe = kPipes[cp.pipe];
    const bool wasActive = sliceActive[idx];
    const SliceTarget &sl = next.slice[idx];
    const bool nowActive = !forceRestore && sl.active;
    const uint64_t lmBase = kMdp + kLmBase + kLmStride * cp.lm;
    const uint32_t stOff = lmStage(cp.ctlStage - 2u);
    const uint64_t pb = kMdp + pipe.base;
    bool lmDirty = false;
    bool ctlDirty = false;

    if (forceRestore) {
      restorePipeRegs(hw, pb, cp.savedPipe, /*restoreQos=*/true, /*restorePixExt=*/true);
      hw.wr(lmBase + stOff + kLmConstAlpha, cp.savedAlpha);
      hw.wr(lmBase + stOff + kLmBlendOp, cp.savedOp);
      ctlLayer[idx] = p.savedLayer[idx];
      ctlLayerExt[idx] = p.savedLayerExt[idx];
      ctlLayerExt2[idx] = p.savedLayerExt2[idx];
      ctlLayerExt4[idx] = p.savedLayerExt4[idx];
      flushMaskOut |= 1u << pipe.flushBit;
      lmDirty = true;
      ctlDirty = true;
      fetchDirty = true;
    } else if (nowActive) {
      if (!pipe.vig && pipe.id < 2 && (!wasActive || rewriteCtl)) {
        if (copyQos) {
          // Propagate live VIG0 DANGER/SAFE/CREQ/CDP QoS LUTs to DMA0/DMA1 cursor pipes.
          // Never clobber DANGER/SAFE/CREQ (indices 0..3) with 0; fall back to verified DMA LUTs.
          const QosValues q = readQos(hw, kMdp + kPipes[0].base);
          for (unsigned j = 0; j < 5; ++j)
            hw.wr(pb + kQosOffsets[j], (q.v[j] || j == 4u) ? q.v[j] : kDmaQosLut[j]);
        } else {
          static_assert(kQosLutVerified, "DMA QoS LUT must be verified against SM8635 DPU 10.0.1");
          for (unsigned j = 0; j < 5; ++j) hw.wr(pb + kQosOffsets[j], kDmaQosLut[j]);
        }
        flushMaskOut |= 1u << pipe.flushBit;
      }
      hw.wr(pb + kSrcSize, sl.srcSize());
      hw.wr(pb + kSrcXy, sl.srcXy());
      hw.wr(pb + kOutSize, sl.outSize());
      hw.wr(pb + kOutXy, sl.outXy());
      hw.wr(pb + kSrc0Addr, sl.addr);
      hw.wr(pb + kYStride0, sl.stride & 0xffffu);
      hw.wr(pb + kSrcFormat, kFormatBgra);
      hw.wr(pb + kUnpack, kUnpackBgra);
      // PE_OVERRIDE=bit 31 verified live on SM8635 DPU 10.0.1.
      // Matching DpuScale.h and ShengDpu9Backend.cpp: under PE_OVERRIDE=1 for unscaled 1:1 BGRA8888,
      // SW_PIX_EXT_*_LR (+0x0) and _TB (+0x4) are 0, and _REQ_PIXELS (+0x8) MUST be sl.srcSize()
      // (height << 16 | width) — writing REQ_PIXELS=0 requests 0x0 pixels and causes underrun 0x14000000.
      static_assert(kOpModePeOverrideVerified && kOpModePeOverrideBit == (1u << 31),
                    "PE_OVERRIDE must match verified SM8635 DPU 10.0.1 bit 31");
      hw.wr(pb + kOpMode, kOpModePeOverrideBit);
      const uint32_t reqSize = sl.srcSize();
      for (unsigned c = 0; c < 3; ++c) {
        hw.wr(pb + kPixExtOffsets[c], kSwPixExtUnscaledZero[c]);
        hw.wr(pb + kPixExtOffsets[c] + 4u, kSwPixExtUnscaledZero[c]);
        hw.wr(pb + kPixExtOffsets[c] + 8u, reqSize);
      }
      hw.wr(pb + kUbwcStatic, 0u);
      hw.wr(pb + kMultirect, 0u);
      hw.wr(pb + kFetchConfig, p.refFetchConfig);
      hw.wr(pb + kQosCtrl, p.refQosCtrl);
      flushMaskOut |= 1u << pipe.flushBit;
      lmDirty = true;
      if (!wasActive || rewriteCtl) {
        hw.wr(lmBase + stOff + kLmConstAlpha, kConstAlphaPlaceholder);
        hw.wr(lmBase + stOff + kLmBlendOp, blendOp);
        setCtlDmaStage(ctlLayer[idx], ctlLayerExt[idx], ctlLayerExt2[idx], ctlLayerExt4[idx], pipe.id, cp.ctlStage);
        ctlDirty = true;
        ctlFetchActive |= 1u << pipe.activeBit;
        fetchDirty = true;
      }
    } else if (wasActive || rewriteCtl) {
      if (wasActive) {
        restorePipeRegs(hw, pb, cp.savedPipe, /*restoreQos=*/!pipe.vig && pipe.id < 2,
                        /*restorePixExt=*/true);
        flushMaskOut |= 1u << pipe.flushBit;
      }
      hw.wr(lmBase + stOff + kLmConstAlpha, cp.savedAlpha);
      hw.wr(lmBase + stOff + kLmBlendOp, cp.savedOp);
      lmDirty = true;
      setCtlDmaStage(ctlLayer[idx], ctlLayerExt[idx], ctlLayerExt2[idx], ctlLayerExt4[idx], pipe.id, 0u);
      ctlDirty = true;
      ctlFetchActive &= ~(1u << pipe.activeBit);
      fetchDirty = true;
    }

    if (lmDirty) flushMaskOut |= 1u << kLmFlushBit[cp.lm];
    if (ctlDirty) {
      hw.wr(ctlBase + kCtlLayerBase + 4u * cp.lm, ctlLayer[idx]);
      hw.wr(ctlBase + kCtlLayerExtBase + 4u * cp.lm, ctlLayerExt[idx]);
      hw.wr(ctlBase + kCtlLayerExt2Base + 4u * cp.lm, ctlLayerExt2[idx]);
      hw.wr(ctlBase + kCtlLayerExt4Base + 4u * cp.lm, ctlLayerExt4[idx]);
      flushMaskOut |= kCtlFlushSelfBit;
    }
    sliceActive[idx] = nowActive;
  }
  if (forceRestore) ctlFetchActive = p.savedFetchActive;
  if (fetchDirty || rewriteCtl || forceRestore) {
    hw.wr(ctlBase + kCtlFetchActive, ctlFetchActive);
    flushMaskOut |= kCtlFlushSelfBit;
  }
}

// --------------------------------------------------------------------------------- UBWC primary warmup gate
// Gate HW cursor staging on UBWC4 primary paths until N consecutive clean,
// non-reuse UBWC4 primary flips have latched (resets on boot-back, non-UBWC,
// missed latch, or UBWC/SMMU fault; preserved across VFP refresh/mode switches and
// clean s2idle park/wake so the cursor never vanishes on an idle desktop).
constexpr uint32_t kDefaultUbwcWarmupFlips = 2u;

struct WarmupGate {
  uint32_t required = kDefaultUbwcWarmupFlips;  // 0 disables gating
  uint32_t cleanUbwcStreak = 0;
  uint64_t deferredFrames = 0;

  void reset() { cleanUbwcStreak = 0; }
  void resetAll()
  {
    cleanUbwcStreak = 0;
    deferredFrames = 0;
  }
  bool ready() const { return required == 0u || cleanUbwcStreak >= required; }
  bool allowForBase(bool ubwcEnabled, bool baseUbwc) const
  {
    if (!ubwcEnabled || !baseUbwc) return true;
    return ready();
  }
  void onCleanFlip(bool baseUbwc, bool cursorOnlyReuse)
  {
    if (!baseUbwc) {
      cleanUbwcStreak = 0;
      return;
    }
    if (!cursorOnlyReuse && cleanUbwcStreak < required) ++cleanUbwcStreak;
  }
  void noteDeferred() { ++deferredFrames; }
};

// ----------------------------------------------------------------------------------------- state machine & fault grading
enum class State : uint8_t { disabled, idle, active, failed };

inline State nextState(bool enabled, bool capable, bool cursorShown, bool failed)
{
  if (failed) return State::failed;
  if (!enabled || !capable) return State::disabled;
  return cursorShown ? State::active : State::idle;
}

inline const char *stateName(State s)
{
  return s == State::disabled ? "disabled"
       : s == State::idle     ? "idle"
       : s == State::active   ? "active"
                              : "failed";
}

enum class FaultKind : uint8_t { none, missedLatch, underrun, ubwcError, smmuFault };
enum class FaultAction : uint8_t { ignore, rejectFrame, revertAndStop };

struct FaultPolicy {
  uint32_t maxConsecutiveMissedLatch = 3;  // cursor-involved frames only; non-cursor stays strict (1)
  uint32_t maxConsecutiveUnderrun = 3;     // cursor-involved frames only; non-cursor stays strict (1)
  uint32_t maxConsecutiveErrors = 3;       // combined cap for alternating errors (0 disables)
  uint32_t maxConsecutiveUbwcError = 3;    // consecutive UBWC_ERR tolerance before permanent B1B revert
};

struct FaultStats {
  uint64_t missedLatchFrames = 0;
  uint64_t nonFatalUnderruns = 0;
  uint64_t nonFatalUbwcErrors = 0;
  uint64_t fatalEscalations = 0;
  uint64_t smmuFaults = 0;
  uint64_t ubwcErrors = 0;
  uint32_t consecutiveMissedLatch = 0;
  uint32_t consecutiveUnderruns = 0;
  uint32_t consecutiveUbwcErrors = 0;
  uint32_t consecutiveErrors = 0;
};

struct FaultTracker {
  FaultPolicy policy{};
  FaultStats stats{};

  void resetConsecutive()
  {
    stats.consecutiveMissedLatch = 0;
    stats.consecutiveUnderruns = 0;
    stats.consecutiveUbwcErrors = 0;
    stats.consecutiveErrors = 0;
  }

  void resetAll() { stats = FaultStats{}; }

  FaultAction record(FaultKind kind, bool cursorInvolved)
  {
    switch (kind) {
      case FaultKind::none:
        return FaultAction::ignore;
      case FaultKind::smmuFault:
        ++stats.smmuFaults;
        ++stats.fatalEscalations;
        return FaultAction::revertAndStop;
      case FaultKind::ubwcError: {
        ++stats.ubwcErrors;
        ++stats.consecutiveUbwcErrors;
        ++stats.consecutiveErrors;
        const bool escalate = policy.maxConsecutiveUbwcError <= 1 ||
                              stats.consecutiveUbwcErrors >= policy.maxConsecutiveUbwcError ||
                              (policy.maxConsecutiveErrors && stats.consecutiveErrors >= policy.maxConsecutiveErrors);
        if (escalate) {
          ++stats.fatalEscalations;
          return FaultAction::revertAndStop;
        }
        ++stats.nonFatalUbwcErrors;
        return FaultAction::rejectFrame;
      }
      case FaultKind::missedLatch: {
        ++stats.missedLatchFrames;
        ++stats.consecutiveMissedLatch;
        ++stats.consecutiveErrors;
        const bool escalate = !cursorInvolved ||
                              policy.maxConsecutiveMissedLatch <= 1 ||
                              stats.consecutiveMissedLatch >= policy.maxConsecutiveMissedLatch ||
                              (policy.maxConsecutiveErrors && stats.consecutiveErrors >= policy.maxConsecutiveErrors);
        if (escalate) {
          ++stats.fatalEscalations;
          return FaultAction::revertAndStop;
        }
        return FaultAction::rejectFrame;
      }
      case FaultKind::underrun: {
        ++stats.nonFatalUnderruns;
        ++stats.consecutiveUnderruns;
        ++stats.consecutiveErrors;
        const bool escalate = !cursorInvolved ||
                              policy.maxConsecutiveUnderrun <= 1 ||
                              stats.consecutiveUnderruns >= policy.maxConsecutiveUnderrun ||
                              (policy.maxConsecutiveErrors && stats.consecutiveErrors >= policy.maxConsecutiveErrors);
        if (escalate) {
          ++stats.fatalEscalations;
          return FaultAction::revertAndStop;
        }
        return FaultAction::rejectFrame;
      }
    }
    return FaultAction::revertAndStop;
  }
};

}  // namespace cursor
}  // namespace pianodpu
