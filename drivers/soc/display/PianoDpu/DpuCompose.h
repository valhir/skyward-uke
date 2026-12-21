// SPDX-License-Identifier: BSD-2-Clause-Patent
// Wave 3 Stage c: Multi-layer HW composition & SSPP/LM arbitration invariants (Idea #7).
// Default-OFF modular building block for SM8635 cliffs DPU 10.x (PianoDpu).
//
// SM8635 DPU 10.x topology (DpuHw.h, verified against live-fdt.dts + msm_drm.ko):
//   - 2 ViG + 5 DMA = 7 SSPP pipes (VIG0..1, DMA0..4)
//   - 4 LMs (dual-LM 1600+1600 = 3200x2136 active panel), 11 blend stages/LM (CTL stage 2..12)
//   - Staging lives in CTL_LAYER(lm) / CTL_LAYER_EXT..EXT4(lm), NOT LM FG_SRC_SEL
//
// Historical cursor DMA / UBWC4 root-cause invariants enforced here (see docs/known-issues.md):
//   1. Cross-LM underrun=0x14000000 (intf1=1 intf2=1) with DMA0/DMA1 op=0 & pixext=0/0/0:
//      rejects DMA cursor/overlay staging unless verified SM8635 QoS/PixExt/OpMode/Blend gates pass.
//   2. UBWC error 0x00ff0001 and residual VIG0/VIG1 state (static=0xc0000101, src2=0,
//      op=0x80000000, fetch=0x87 vs active UBWC4 static=0x40000000, op=0x80000001, fetch=0xc0087):
//      mandatory scrubPipeToLinear() + isPipeStateCleanLinear() invariant on UBWC->linear/revert.
//   3. Single atomic CTL_FLUSH covering every modified pipe + LM + CTL self bit (1u << 17).
//   4. CTL_FETCH_ACTIVE equals exact union of staged pipes (no ghost fetches).
//
// Gate contract (default OFF):
//   boot-arg / MuyuConfig: piano-dpu-multilayer=0
//   sysctl (runtime toggle): machdep.piano_dpu_multilayer
#pragma once
#include <stdint.h>
#include "DpuCursor.h"
#include "DpuHw.h"
#include "DpuSurvey.h"

namespace pianodpu {
namespace compose {

constexpr unsigned kMaxLayers = 4u;
constexpr unsigned kMaxMixers = 2u;  // dual-LM bonded CSOT O81 panel (LM0 + LM1)
constexpr unsigned kMaxAssign = 12u;
constexpr uint32_t kMaxSsppLineWidth = 5120u;
constexpr uint32_t kMinCtlStage = 2u;
constexpr uint32_t kMaxCtlStage = kMinCtlStage + kLmStages - 1u;  // 12 (11 blend stages: 2..12)
constexpr uint32_t kOpModeBwcEn = 1u << 0;
constexpr uint32_t kFetchConfigReset = 0x87u;
constexpr uint32_t kUbwcErrorClear = 1u << 31;

enum class LayerKind : uint8_t { primary = 0, overlay = 1, video = 2, cursor = 3 };
enum MrMode : uint8_t { kSolo = 0, kParallel = 1, kTimeMx = 2 };

struct Config {
  bool multiLayerEnabled = false;        // piano-dpu-multilayer (default 0 OFF)
  bool smartDmaEnabled = false;          // optional SmartDMA multi-rect folding (default 0 OFF)
  bool allowUnverifiedDmaCursor = false; // must stay false until DpuCursor.h gates verified
  bool allowCrossLmCursor = false;       // extra safety gate for x=1600 straddling cursor
};

struct Rect {
  uint32_t sx = 0, sy = 0, sw = 0, sh = 0;
  uint32_t dx = 0, dy = 0, dw = 0, dh = 0;
  constexpr bool scaled() const { return sw != dw || sh != dh; }
};

struct LayerInput {
  bool active = false;
  LayerKind kind = LayerKind::primary;
  bool ubwc4 = false;
  bool yuv = false;
  bool mrEligible = false;  // linear, unscaled, non-YUV, non-UBWC single-plane RGB
  Rect geom{};
};

struct Assign {
  uint8_t pipe = 0;        // kPipes index [0..kPipeCount-1]
  uint8_t rect = 0;        // 0 or 1 (multirect)
  uint8_t layer = 0;       // index into LayerInput[]
  uint8_t lm = 0;          // mixer slice [0..mixers-1]
  uint8_t ctlStage = 0;    // [2..12]
  uint8_t mrMode = kSolo;
  uint16_t sx = 0, sy = 0, sw = 0, sh = 0;
  uint16_t outX0 = 0, outX1 = 0, outY0 = 0, outY1 = 0;
  bool ubwc4 = false;
  bool yuv = false;
  LayerKind kind = LayerKind::primary;
};

struct Plan {
  Assign items[kMaxAssign] = {};
  uint8_t count = 0;
  uint8_t mixers = 0;
  uint32_t pipeMask = 0;       // bit (pipeIdx)
  uint32_t fetchActive = 0;    // CTL_FETCH_ACTIVE bitmask
  uint32_t lmMask = 0;         // bit (lmIdx)
  uint32_t mrPipeMask = 0;     // bit (pipeIdx)
  uint8_t mrMode[kPipeCount] = {};
  bool usesDmaCursor = false;
  bool cursorStraddlesLm = false;
  bool usesMultiRect = false;
};

// Arbitration violation bitmask reported by validateArbitration().
enum Violation : uint32_t {
  kVioNone                    = 0u,
  kVioDuplicatePipeRect       = 1u << 0,
  kVioFetchActiveMismatch     = 1u << 1,
  kVioStageOutOfRange         = 1u << 2,
  kVioStageOrder              = 1u << 3,
  kVioCursorNotTopmost        = 1u << 4,
  kVioSplitMissingSlice       = 1u << 5,
  kVioSplitFlushIncomplete    = 1u << 6,
  kVioUnverifiedDmaCursorRegs = 1u << 7,
  kVioResidualUbwcState       = 1u << 8,
  kVioMultiRectIneligible     = 1u << 9,
  kVioPipeOverflow            = 1u << 10,
};

inline bool dmaCursorRegsVerified()
{
  return cursor::kOpModePeOverrideVerified && cursor::kSwPixExtVerified &&
         cursor::kBlendModeVerified && cursor::kQosLutVerified;
}

inline bool canShareMr(const Assign &a, const Assign &b, MrMode &outMode)
{
  if (a.lm != b.lm || a.ubwc4 || b.ubwc4 || a.yuv || b.yuv) return false;
  if (a.sw != (a.outX1 - a.outX0) || a.sh != (a.outY1 - a.outY0)) return false;
  if (b.sw != (b.outX1 - b.outX0) || b.sh != (b.outY1 - b.outY0)) return false;
  // TIME_MX: vertically disjoint with >= 2-line guard band.
  if (uint32_t(a.outY1) + 2u <= b.outY0 || uint32_t(b.outY1) + 2u <= a.outY0) {
    outMode = kTimeMx;
    return true;
  }
  // PARALLEL: horizontally disjoint within SSPP max line width.
  const uint32_t wa = a.outX1 - a.outX0, wb = b.outX1 - b.outX0;
  if ((a.outX1 <= b.outX0 || b.outX1 <= a.outX0) && wa + wb <= kMaxSsppLineWidth) {
    outMode = kParallel;
    return true;
  }
  return false;
}

// Allocate SM8635 DPU 10.x SSPP pipes across dual-LM (or single-LM) panel topology.
// Under default-OFF multiLayerEnabled=false, only a single content layer (no overlay/cursor) is accepted.
inline bool allocate(const Config &cfg, uint32_t panelW, uint32_t panelH, unsigned mixers,
                     const LayerInput (&layers)[kMaxLayers], Plan &out, Violation *reason = nullptr)
{
  out = {};
  if (reason) *reason = kVioNone;
  if (!panelW || !panelH || mixers < 1u || mixers > kMaxMixers || (panelW % mixers) != 0u) {
    if (reason) *reason = kVioPipeOverflow;
    return false;
  }
  const uint32_t sliceW = panelW / mixers;
  if (sliceW > kMaxSsppLineWidth) {
    if (reason) *reason = kVioPipeOverflow;
    return false;
  }

  unsigned activeCount = 0;
  unsigned contentCount = 0;
  bool hasCursor = false;
  for (unsigned l = 0; l < kMaxLayers; ++l) {
    if (!layers[l].active) continue;
    const Rect &g = layers[l].geom;
    if (!g.sw || !g.sh || !g.dw || !g.dh ||
        g.dx >= panelW || g.dw > panelW - g.dx ||
        g.dy >= panelH || g.dh > panelH - g.dy) {
      if (reason) *reason = kVioSplitMissingSlice;
      return false;
    }
    ++activeCount;
    if (layers[l].kind == LayerKind::cursor) hasCursor = true;
    else ++contentCount;
  }
  if (!activeCount) return true;
  if (!cfg.multiLayerEnabled && (contentCount > 1u || hasCursor)) {
    if (reason) *reason = kVioPipeOverflow;
    return false;
  }
  if (hasCursor && !dmaCursorRegsVerified() && !cfg.allowUnverifiedDmaCursor) {
    if (reason) *reason = kVioUnverifiedDmaCursorRegs;
    return false;
  }

  // Order layers bottom-to-top: primary/video underlay, overlays, cursor strictly topmost.
  unsigned order[kMaxLayers] = {};
  unsigned nOrd = 0;
  for (unsigned pass = 0; pass < 3u; ++pass) {
    for (unsigned l = 0; l < kMaxLayers; ++l) {
      if (!layers[l].active) continue;
      const LayerKind k = layers[l].kind;
      const bool match = (pass == 0u && (k == LayerKind::primary || k == LayerKind::video)) ||
                         (pass == 1u && k == LayerKind::overlay) ||
                         (pass == 2u && k == LayerKind::cursor);
      if (match) order[nOrd++] = l;
    }
  }

  struct Req {
    uint8_t layer, lm, ctlStage;
    bool needVig, mrOk;
    uint16_t sx, sy, sw, sh;
    uint16_t ox0, ox1, oy0, oy1;
    bool ubwc4, yuv;
    LayerKind kind;
    int8_t pipe;
    uint8_t rect;
  };
  Req reqs[kMaxAssign] = {};
  unsigned nReq = 0;
  for (unsigned oi = 0; oi < nOrd; ++oi) {
    const unsigned l = order[oi];
    const LayerInput &in = layers[l];
    const Rect &g = in.geom;
    const unsigned stage = kMinCtlStage + oi;
    if (stage > kMaxCtlStage) {
      if (reason) *reason = kVioStageOutOfRange;
      return false;
    }
    const bool needVig = in.yuv || g.scaled();
    const bool mrOk = cfg.smartDmaEnabled && in.mrEligible && !needVig && !in.ubwc4 && in.kind != LayerKind::cursor;
    const unsigned s0 = g.dx / sliceW;
    const unsigned s1 = (g.dx + g.dw - 1u) / sliceW;
    if (in.kind == LayerKind::cursor && s0 != s1 && !cfg.allowCrossLmCursor) {
      if (reason) *reason = kVioUnverifiedDmaCursorRegs;
      return false;
    }
    if (in.kind == LayerKind::cursor && s0 != s1) out.cursorStraddlesLm = true;
    for (unsigned s = s0; s <= s1; ++s) {
      if (nReq >= kMaxAssign) {
        if (reason) *reason = kVioPipeOverflow;
        return false;
      }
      const uint32_t lx0 = s * sliceW, lx1 = lx0 + sliceW;
      const uint32_t ox0 = g.dx > lx0 ? g.dx : lx0;
      const uint32_t ox1 = (g.dx + g.dw) < lx1 ? (g.dx + g.dw) : lx1;
      const uint32_t dstSpan = ox1 - ox0;
      // For unscaled layers, map exact slice offset; for scaled layers, slice source proportionally.
      const uint32_t sliceSx = g.scaled() ? g.sx + uint32_t((uint64_t(ox0 - g.dx) * g.sw) / g.dw)
                                          : g.sx + (ox0 - g.dx);
      const uint32_t sliceSw = g.scaled() ? (g.sx + uint32_t((uint64_t(ox1 - g.dx) * g.sw) / g.dw) - sliceSx)
                                          : dstSpan;
      reqs[nReq++] = {uint8_t(l), uint8_t(s), uint8_t(stage), needVig, mrOk,
                      uint16_t(sliceSx), uint16_t(g.sy), uint16_t(sliceSw), uint16_t(g.sh),
                      uint16_t(ox0 - lx0), uint16_t(ox1 - lx0), uint16_t(g.dy), uint16_t(g.dy + g.dh),
                      in.ubwc4, in.yuv, in.kind, -1, 0u};
    }
  }

  uint32_t usedPipes = 0;
  // Pass 1: ViG-only requirements (YUV or scaled layers).
  for (unsigned r = 0; r < nReq; ++r) {
    if (!reqs[r].needVig) continue;
    int pick = -1;
    // Prefer ViG[lm] first.
    for (unsigned p = 0; p < kPipeCount; ++p)
      if (kPipes[p].vig && kPipes[p].id == reqs[r].lm && !(usedPipes & (1u << p))) { pick = int(p); break; }
    if (pick < 0) {
      for (unsigned p = 0; p < kPipeCount; ++p)
        if (kPipes[p].vig && !(usedPipes & (1u << p))) { pick = int(p); break; }
    }
    if (pick < 0) {
      if (reason) *reason = kVioPipeOverflow;
      return false;
    }
    reqs[r].pipe = int8_t(pick);
    usedPipes |= (1u << pick);
  }

  // Pass 2: assign cursor strictly to spare non-ViG DMA pipes (matches DpuCursor.h invariant).
  for (unsigned r = 0; r < nReq; ++r) {
    if (reqs[r].pipe >= 0 || reqs[r].kind != LayerKind::cursor) continue;
    int pick = -1;
    for (unsigned p = 0; p < kPipeCount; ++p)
      if (!kPipes[p].vig && !(usedPipes & (1u << p))) { pick = int(p); break; }
    if (pick < 0) {
      if (reason) *reason = kVioPipeOverflow;
      return false;
    }
    reqs[r].pipe = int8_t(pick);
    usedPipes |= (1u << pick);
    out.usesDmaCursor = true;
  }

  // Pass 3: remaining unscaled RGB content layers (prefer local ViG[lm], then DMA).
  for (unsigned r = 0; r < nReq; ++r) {
    if (reqs[r].pipe >= 0) continue;
    int pick = -1;
    for (unsigned p = 0; p < kPipeCount; ++p)
      if (kPipes[p].vig && kPipes[p].id == reqs[r].lm && !(usedPipes & (1u << p))) { pick = int(p); break; }
    if (pick < 0) {
      for (unsigned p = 0; p < kPipeCount; ++p)
        if (!kPipes[p].vig && !(usedPipes & (1u << p))) { pick = int(p); break; }
    }
    if (pick < 0) {
      for (unsigned p = 0; p < kPipeCount; ++p)
        if (!(usedPipes & (1u << p))) { pick = int(p); break; }
    }
    if (pick >= 0) {
      reqs[r].pipe = int8_t(pick);
      usedPipes |= (1u << pick);
    }
  }

  // Pass 4: optional SmartDMA multi-rect folding into REC1 of eligible DMA/ViG pipes.
  for (unsigned r = 0; r < nReq; ++r) {
    if (reqs[r].pipe >= 0) continue;
    if (!reqs[r].mrOk) {
      if (reason) *reason = cfg.smartDmaEnabled ? kVioMultiRectIneligible : kVioPipeOverflow;
      return false;
    }
    Assign cand{};
    cand.lm = reqs[r].lm; cand.sw = reqs[r].sw; cand.sh = reqs[r].sh;
    cand.outX0 = reqs[r].ox0; cand.outX1 = reqs[r].ox1;
    cand.outY0 = reqs[r].oy0; cand.outY1 = reqs[r].oy1;
    cand.ubwc4 = reqs[r].ubwc4; cand.yuv = reqs[r].yuv;
    bool placed = false;
    for (unsigned h = 0; h < nReq && !placed; ++h) {
      if (reqs[h].pipe < 0 || reqs[h].rect != 0u || !reqs[h].mrOk) continue;
      const unsigned p = unsigned(reqs[h].pipe);
      if (out.mrPipeMask & (1u << p)) continue;
      Assign host{};
      host.lm = reqs[h].lm; host.sw = reqs[h].sw; host.sh = reqs[h].sh;
      host.outX0 = reqs[h].ox0; host.outX1 = reqs[h].ox1;
      host.outY0 = reqs[h].oy0; host.outY1 = reqs[h].oy1;
      host.ubwc4 = reqs[h].ubwc4; host.yuv = reqs[h].yuv;
      MrMode mode = kSolo;
      if (canShareMr(host, cand, mode)) {
        reqs[r].pipe = int8_t(p);
        reqs[r].rect = 1u;
        out.mrPipeMask |= (1u << p);
        out.mrMode[p] = mode;
        out.usesMultiRect = true;
        placed = true;
      }
    }
    if (!placed) {
      if (reason) *reason = kVioPipeOverflow;
      return false;
    }
  }

  out.mixers = uint8_t(mixers);
  out.count = uint8_t(nReq);
  out.pipeMask = usedPipes;
  for (unsigned r = 0; r < nReq; ++r) {
    const unsigned p = unsigned(reqs[r].pipe);
    out.fetchActive |= 1u << kPipes[p].activeBit;
    out.lmMask |= 1u << reqs[r].lm;
    out.items[r] = {uint8_t(p), reqs[r].rect, reqs[r].layer, reqs[r].lm, reqs[r].ctlStage,
                    (out.mrPipeMask & (1u << p)) ? out.mrMode[p] : uint8_t(kSolo),
                    reqs[r].sx, reqs[r].sy, reqs[r].sw, reqs[r].sh,
                    reqs[r].ox0, reqs[r].ox1, reqs[r].oy0, reqs[r].oy1,
                    reqs[r].ubwc4, reqs[r].yuv, reqs[r].kind};
  }
  return true;
}

// Encode a pipe's rect-0/rect-1 stage into DPU 10.x CTL_LAYER* registers (inverse of DpuSurvey.h ctlPipeStage()).
inline void encodeCtlPipeStage(CtlRegs &c, unsigned lm, unsigned pipeIdx, unsigned rect, unsigned stage)
{
  if (lm >= kLmCount || pipeIdx >= kPipeCount || rect > 1u || stage > 15u) return;
  const Pipe &p = kPipes[pipeIdx];
  const uint32_t s = stage & 0xfu;
  if (p.vig) {
    if (rect == 0u) {
      if (p.id == 0u) {
        c.layer[lm] = (c.layer[lm] & ~(7u << 0)) | (s & 7u);
        c.layerExt[lm] = (c.layerExt[lm] & ~0x1u) | ((s >> 3) & 1u);
      } else if (p.id == 1u) {
        c.layer[lm] = (c.layer[lm] & ~(7u << 3)) | ((s & 7u) << 3);
        c.layerExt[lm] = (c.layerExt[lm] & ~0x4u) | (((s >> 3) & 1u) << 2);
      }
    } else if (p.id <= 3u) {
      const unsigned sh = 4u * p.id;
      c.layerExt3[lm] = (c.layerExt3[lm] & ~(0xfu << sh)) | (s << sh);
    }
  } else {
    if (rect == 0u) {
      if (p.id == 0u) {
        c.layer[lm] = (c.layer[lm] & ~(7u << 18)) | ((s & 7u) << 18);
        c.layerExt[lm] = (c.layerExt[lm] & ~0x10000u) | (((s >> 3) & 1u) << 16);
      } else if (p.id == 1u) {
        c.layer[lm] = (c.layer[lm] & ~(7u << 21)) | ((s & 7u) << 21);
        c.layerExt[lm] = (c.layerExt[lm] & ~0x40000u) | (((s >> 3) & 1u) << 18);
      } else if (p.id == 2u) {
        c.layerExt2[lm] = (c.layerExt2[lm] & ~0xfu) | s;
      } else if (p.id == 3u) {
        c.layerExt2[lm] = (c.layerExt2[lm] & ~0xf0u) | (s << 4);
      } else if (p.id == 4u) {
        c.layerExt4[lm] = (c.layerExt4[lm] & ~0xfu) | s;
      }
    } else {
      if (p.id == 0u) c.layerExt2[lm] = (c.layerExt2[lm] & ~0xf00u) | (s << 8);
      else if (p.id == 1u) c.layerExt2[lm] = (c.layerExt2[lm] & ~0xf000u) | (s << 12);
      else if (p.id == 2u) c.layerExt2[lm] = (c.layerExt2[lm] & ~0xf0000u) | (s << 16);
      else if (p.id == 3u) c.layerExt2[lm] = (c.layerExt2[lm] & ~0xf00000u) | (s << 20);
      else if (p.id == 4u) c.layerExt4[lm] = (c.layerExt4[lm] & ~0xf00u) | (s << 8);
    }
  }
}

inline uint32_t computeFlushMask(const Plan &plan)
{
  uint32_t mask = 0u;
  if (!plan.count) return mask;
  for (unsigned i = 0; i < plan.count; ++i) {
    mask |= 1u << kPipes[plan.items[i].pipe].flushBit;
    mask |= 1u << kLmFlushBit[plan.items[i].lm];
  }
  mask |= cursor::kCtlFlushSelfBit;
  return mask;
}

inline CtlRegs buildCtlStaging(const Plan &plan)
{
  CtlRegs c{};
  for (unsigned i = 0; i < plan.count; ++i) {
    const Assign &a = plan.items[i];
    encodeCtlPipeStage(c, a.lm, a.pipe, a.rect, a.ctlStage);
  }
  c.fetchActive = plan.fetchActive;
  return c;
}

// Check all SSPP/LM arbitration invariants on a staged plan + CTL registers + flush mask.
inline uint32_t validateArbitration(const Plan &plan, const CtlRegs &ctl, uint32_t flushMask,
                                    bool dmaCursorVerified = dmaCursorRegsVerified())
{
  uint32_t vio = kVioNone;
  bool seen[kPipeCount][2] = {};
  uint32_t expectedFetch = 0;
  uint32_t maxNonCursorStage[kMaxMixers] = {};
  uint32_t minCursorStage[kMaxMixers] = {0xffu, 0xffu};
  uint32_t layerLmMask[kMaxLayers] = {};
  uint32_t expectedFlush = plan.count ? cursor::kCtlFlushSelfBit : 0u;

  for (unsigned i = 0; i < plan.count; ++i) {
    const Assign &a = plan.items[i];
    if (a.pipe >= kPipeCount || a.rect > 1u || a.lm >= kMaxMixers) {
      vio |= kVioPipeOverflow;
      continue;
    }
    if (seen[a.pipe][a.rect]) vio |= kVioDuplicatePipeRect;
    seen[a.pipe][a.rect] = true;
    if (a.ctlStage < kMinCtlStage || a.ctlStage > kMaxCtlStage) vio |= kVioStageOutOfRange;
    if (ctlPipeStage(ctl, a.lm, a.pipe, a.rect) != a.ctlStage) vio |= kVioFetchActiveMismatch;
    if (a.rect == 1u && (a.ubwc4 || a.yuv)) vio |= kVioMultiRectIneligible;
    if (a.kind == LayerKind::cursor && !kPipes[a.pipe].vig && !dmaCursorVerified)
      vio |= kVioUnverifiedDmaCursorRegs;

    if (a.kind == LayerKind::cursor) {
      if (a.ctlStage < minCursorStage[a.lm]) minCursorStage[a.lm] = a.ctlStage;
    } else {
      if (a.ctlStage > maxNonCursorStage[a.lm]) maxNonCursorStage[a.lm] = a.ctlStage;
    }
    if (a.layer < kMaxLayers) layerLmMask[a.layer] |= (1u << a.lm);
    expectedFetch |= 1u << kPipes[a.pipe].activeBit;
    expectedFlush |= 1u << kPipes[a.pipe].flushBit;
    expectedFlush |= 1u << kLmFlushBit[a.lm];
  }

  for (unsigned lm = 0; lm < kMaxMixers; ++lm) {
    if (minCursorStage[lm] != 0xffu && minCursorStage[lm] <= maxNonCursorStage[lm])
      vio |= kVioCursorNotTopmost;
  }
  if (ctl.fetchActive != expectedFetch || plan.fetchActive != expectedFetch)
    vio |= kVioFetchActiveMismatch;
  if ((flushMask & expectedFlush) != expectedFlush)
    vio |= kVioSplitFlushIncomplete;
  return vio;
}

// Residual UBWC4 scrub contract (addresses VIG0/VIG1 static=0xc0000101 vs 0x40000000 mismatch).
struct CleanPipeBaseline {
  uint32_t fetchConfig = kFetchConfigReset;
  uint32_t ubwcStatic = 0u;
  uint32_t src2Addr = 0u;
  uint32_t ystride1 = 0u;
  uint32_t srcXy = 0u;
  uint32_t unpack = cursor::kUnpackBgra;
  uint32_t opMode = 0u;  // bit 0 (BWC_EN) cleared
};

template <class Hw>
inline void scrubPipeToLinear(Hw &hw, uint64_t pipeBase, const CleanPipeBaseline &base = {})
{
  hw.wr(pipeBase + kUbwcStatic, base.ubwcStatic);
  hw.wr(pipeBase + kSrc2Addr, base.src2Addr);
  hw.wr(pipeBase + kYStride1, base.ystride1);
  hw.wr(pipeBase + kSrcXy, base.srcXy);
  hw.wr(pipeBase + kFetchConfig, base.fetchConfig);
  hw.wr(pipeBase + kUnpack, base.unpack);
  hw.wr(pipeBase + kOpMode, base.opMode & ~kOpModeBwcEn);
  hw.wr(pipeBase + kUbwcError, kUbwcErrorClear);
}

// Returns true iff no UBWC4-active or mismatched residual bits remain on the pipe.
inline bool isPipeStateCleanLinear(uint32_t ubwcStatic, uint32_t src2Addr, uint32_t opMode, uint32_t fetchConfig)
{
  if (opMode & kOpModeBwcEn) return false;
  if (src2Addr != 0u) return false;
  // Active UBWC4 frames set HBB bits [20:18] in FETCH_CONFIG and 0x40000000 in UBWC_STATIC.
  if (ubwcStatic == 0x40000000u) return false;
  if (((fetchConfig >> 18) & 0x7u) != 0u) return false;
  return true;
}

}  // namespace compose
}  // namespace pianodpu
