// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026 Leo Zhang.
// Bounded HEVC (Main / Main 10, 8/10-bit up to 4K) admission and Annex-B normalization.
#pragma once
#include <stdint.h>
#include <string.h>
#include "PianoVideoAVC.h"

namespace pianovideo { namespace hevc {

constexpr uint32_t MaxAu = avc::MaxAu, MaxParameter = 1024;

struct Sps {
  uint32_t id = 0, profile = 0, tier = 0, level = 0, bitDepth = 8;
  uint32_t width = 0, height = 0, codedWidth = 0, codedHeight = 0;
  uint32_t cropLeft = 0, cropRight = 0, cropTop = 0, cropBottom = 0;
  uint32_t maxDpb = 0, maxReorder = 0;
};

inline bool parseSps(const uint8_t *p, uint32_t n, Sps &s) {
  if (!p || n < 6 || n > MaxParameter || !avc::ebsp(p, n)) return false;
  const unsigned nalType = (p[0] >> 1) & 0x3f;
  if (nalType != 33) return false;
  avc::Bits b{p + 2, n - 2};
  s = Sps{};
  b.read(4); // sps_video_parameter_set_id
  const unsigned maxSub = b.read(3);
  b.read(1); // sps_temporal_id_nesting_flag
  if (!b.good || maxSub > 7) return false;

  // profile_tier_level(1, maxSub)
  const uint32_t pSpace = b.read(2);
  s.tier = b.read(1);
  s.profile = b.read(5);
  const uint32_t compat = b.read(32);
  b.read(32); b.read(16); // general_constraint_indicator_flags (48 bits)
  s.level = b.read(8);
  if (pSpace != 0 || (s.profile != 1 && s.profile != 2 && !(compat & (3u << 29)))) return false; // Main / Main 10 (8/10-bit 4:2:0)
  bool subProf[8] = {}, subLvl[8] = {};
  for (unsigned i = 0; i < maxSub; ++i) { subProf[i] = b.read(1) != 0; subLvl[i] = b.read(1) != 0; }
  if (maxSub > 0) for (unsigned i = maxSub; i < 8; ++i) b.read(2);
  for (unsigned i = 0; i < maxSub; ++i) {
    if (subProf[i]) { b.read(32); b.read(32); b.read(24); } // 88 bits
    if (subLvl[i]) b.read(8);
  }

  s.id = b.ue();
  if (s.id > 15 || b.ue() != 1) return false; // chroma_format_idc == 1 (4:2:0)
  s.codedWidth = b.ue();
  s.codedHeight = b.ue();
  if (s.codedWidth < 64 || s.codedWidth > 7680 || s.codedHeight < 64 || s.codedHeight > 7680 ||
      uint64_t(s.codedWidth) * uint64_t(s.codedHeight) > 138240ull * 256ull) return false;
  if ((s.codedWidth & 1) || (s.codedHeight & 1)) return false;
  if (b.read(1)) { // conformance_window_flag
    s.cropLeft = b.ue() * 2u;
    s.cropRight = b.ue() * 2u;
    s.cropTop = b.ue() * 2u;
    s.cropBottom = b.ue() * 2u;
  }
  if (s.cropLeft + s.cropRight >= s.codedWidth || s.cropTop + s.cropBottom >= s.codedHeight) return false;
  s.width = s.codedWidth - s.cropLeft - s.cropRight;
  s.height = s.codedHeight - s.cropTop - s.cropBottom;
  if (s.width < 64 || s.width > 7680 || s.height < 64 || s.height > 7680 ||
      uint64_t(s.width) * uint64_t(s.height) > 138240ull * 256ull || (s.width & 1) || (s.height & 1)) return false;
  const uint32_t bitL = b.ue() + 8u, bitC = b.ue() + 8u;
  if ((bitL != 8u && bitL != 10u) || bitC != bitL) return false; // 8-bit or 10-bit 4:2:0
  s.bitDepth = bitL;
  if (!b.good) return false;
  if (b.moreRbspData()) {
    // sps_sub_layer_ordering_info_present_flag + max_dec_pic_buffering / num_reorder_pics (best-effort parse)
    const bool subOrd = b.read(1) != 0;
    uint32_t maxDpbM1 = 0, maxReorder = 0;
    for (unsigned i = subOrd ? 0u : maxSub; i <= maxSub && b.good; ++i) {
      maxDpbM1 = b.ue();
      maxReorder = b.ue();
      (void)b.ue(); // sps_max_latency_increase_plus1
    }
    if (b.good && maxDpbM1 <= 15u && maxReorder <= maxDpbM1) {
      s.maxDpb = maxDpbM1 + 1u;
      s.maxReorder = maxReorder;
    }
  }
  return true;
}

struct Picture {
  uint8_t nalType = 0;
  bool irap = false;
  bool idr = false;
  bool cra = false;
  bool bla = false;
  bool rasl = false;
  bool radl = false;
  bool trail = false;
  bool firstSlice = false;
  bool hasVps = false;
  bool hasSps = false;
  bool hasPps = false;
  bool hasAllParams() const { return hasSps && hasPps; }
};

struct Config {
  static constexpr unsigned kMaxParamNals = 16u;
  static constexpr uint32_t kParamBlobBytes = 2048u;
  uint8_t vps[MaxParameter] = {}, sps[MaxParameter] = {}, pps[MaxParameter] = {};
  uint32_t vpsBytes = 0, spsBytes = 0, ppsBytes = 0;
  uint8_t paramBlob[kParamBlobBytes] = {};
  uint16_t paramOff[kMaxParamNals] = {}, paramLen[kMaxParamNals] = {};
  uint8_t paramType[kMaxParamNals] = {};
  uint32_t paramBlobUsed = 0;
  uint16_t paramCount = 0, vpsCount = 0, spsCount = 0, ppsCount = 0;
  uint8_t lengthSize = 4;
  Sps s;
  uint32_t hfiProfile() const { return (s.profile == 2 || s.bitDepth == 10u) ? 1u : 0u; } // 0=Main, 1=Main10
  uint32_t hfiTier() const { return s.tier ? 1u : 0u; }
  uint32_t hfiLevel() const {
    switch (s.level) {
      case 30: return 0; case 60: return 1; case 63: return 2;
      case 90: return 3; case 93: return 4;
      case 120: return 5; case 123: return 6;
      case 150: return 7; case 153: return 8; case 156: return 9;
      case 180: return 10; case 183: return 11; case 186: return 12;
      default: return 8; // default Level 5.1 fallback when unspecified
    }
  }
  bool valid() const { return spsBytes && ppsBytes; }
  bool same(const Config &v) const {
    if (!valid() || !v.valid() || vpsBytes != v.vpsBytes || spsBytes != v.spsBytes || ppsBytes != v.ppsBytes)
      return false;
    if ((vpsBytes && memcmp(vps, v.vps, vpsBytes)) || memcmp(sps, v.sps, spsBytes) || memcmp(pps, v.pps, ppsBytes))
      return false;
    if (paramCount != v.paramCount || paramBlobUsed != v.paramBlobUsed) return false;
    return !paramBlobUsed || !memcmp(paramBlob, v.paramBlob, paramBlobUsed);
  }
  uint32_t parameterBytes() const {
    if (paramCount > 0u) {
      uint32_t sum = 0;
      for (unsigned i = 0; i < paramCount; ++i) sum += 4u + uint32_t(paramLen[i]);
      return sum;
    }
    return (vpsBytes ? 4u + vpsBytes : 0u) + 4u + spsBytes + 4u + ppsBytes;
  }
};

inline bool config(const uint8_t *p, uint32_t n, Config &c) {
  memset(&c, 0, sizeof c);
  c.lengthSize = 4;
  if (!p || n < 23 || p[0] != 1) return false;
  const uint32_t pSpace = (p[1] >> 6) & 3u, tier = (p[1] >> 5) & 1u, prof = p[1] & 0x1fu, level = p[12];
  const uint32_t compat = (uint32_t(p[2]) << 24) | (uint32_t(p[3]) << 16) | (uint32_t(p[4]) << 8) | p[5];
  if (pSpace != 0 || (prof != 1 && prof != 2 && !(compat & (3u << 29)))) return false;
  const uint32_t chroma = p[16] & 3u, bitL = (p[17] & 7u) + 8u, bitC = (p[18] & 7u) + 8u;
  if (chroma != 1 || (bitL != 8u && bitL != 10u) || bitC != bitL) return false;
  c.lengthSize = uint8_t((p[21] & 3u) + 1u);
  if (c.lengthSize != 2 && c.lengthSize != 4) return false;
  const unsigned arrays = p[22];
  uint32_t at = 23;
  for (unsigned a = 0; a < arrays; ++a) {
    if (n - at < 3) return false;
    const unsigned nalType = p[at] & 0x3fu;
    const unsigned count = (uint32_t(p[at + 1]) << 8) | p[at + 2];
    at += 3;
    for (unsigned i = 0; i < count; ++i) {
      if (n - at < 2) return false;
      const uint32_t len = (uint32_t(p[at]) << 8) | p[at + 1];
      at += 2;
      if (!len || len > n - at) return false;
      if (nalType == 32u || nalType == 33u || nalType == 34u) {
        if (len > MaxParameter || !avc::ebsp(p + at, len)) return false;
        if (c.paramCount >= Config::kMaxParamNals || c.paramBlobUsed + len > Config::kParamBlobBytes) return false;
        const unsigned slot = c.paramCount++;
        c.paramType[slot] = uint8_t(nalType);
        c.paramOff[slot] = uint16_t(c.paramBlobUsed);
        c.paramLen[slot] = uint16_t(len);
        memcpy(c.paramBlob + c.paramBlobUsed, p + at, len);
        c.paramBlobUsed += len;
        if (nalType == 32u) {
          ++c.vpsCount;
          if (!c.vpsBytes) { memcpy(c.vps, p + at, len); c.vpsBytes = len; }
        } else if (nalType == 33u) {
          ++c.spsCount;
          if (!c.spsBytes) { memcpy(c.sps, p + at, len); c.spsBytes = len; }
        } else {
          ++c.ppsCount;
          if (!c.ppsBytes) { memcpy(c.pps, p + at, len); c.ppsBytes = len; }
        }
      }
      at += len;
    }
  }
  if (!c.spsBytes || !c.ppsBytes || !parseSps(c.sps, c.spsBytes, c.s)) return false;
  (void)tier; (void)level;
  if (bitL != c.s.bitDepth) return false;
  return true;
}

inline void classifyNal(unsigned kind, Picture &pic) {
  if (kind <= 31u) {
    if (!pic.nalType) pic.nalType = uint8_t(kind);
    if (kind <= 5u) pic.trail = true;
    else if (kind == 6u || kind == 7u) pic.radl = true;
    else if (kind == 8u || kind == 9u) pic.rasl = true;
    else if (kind >= 16u && kind <= 18u) { pic.irap = true; pic.bla = true; }
    else if (kind == 19u || kind == 20u) { pic.irap = true; pic.idr = true; }
    else if (kind == 21u) { pic.irap = true; pic.cra = true; }
  } else if (kind == 32u) {
    pic.hasVps = true;
  } else if (kind == 33u) {
    pic.hasSps = true;
  } else if (kind == 34u) {
    pic.hasPps = true;
  }
}

inline uint32_t readNalLen(const uint8_t *p, uint8_t lengthSize) {
  return (lengthSize == 2u) ? ((uint32_t(p[0]) << 8) | p[1])
                            : ((uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3]);
}

inline bool accessUnit(const uint8_t *p, uint32_t n, const Config &c, Picture *picture = nullptr) {
  const uint8_t ls = (c.lengthSize == 2u) ? 2u : 4u;
  if (!p || !c.valid() || n < ls + 3u || n > MaxAu - c.parameterBytes()) return false;
  uint32_t at = 0, nalCount = 0;
  bool haveSlice = false;
  Picture pic;
  while (at != n) {
    if (n - at < ls || ++nalCount > 256) return false;
    const uint32_t len = readNalLen(p + at, ls);
    at += ls;
    if (len < 2 || len > n - at) return false;
    const unsigned kind = (p[at] >> 1) & 0x3fu;
    if (kind <= 31u) {
      if (len < 3 || !avc::ebsp(p + at, len)) return false;
      const bool first = (p[at + 2] & 0x80u) != 0;
      if (!haveSlice && !first) return false;
      if (!haveSlice) pic.firstSlice = first;
      haveSlice = true;
      classifyNal(kind, pic);
    } else if (kind <= 63u) {
      // Allow non-VCL SEI/AUD/FD/Dolby Vision RPU/EL (UNSPEC62/63).
      if (kind <= 40u && !avc::ebsp(p + at, len)) return false;
      classifyNal(kind, pic);
    } else {
      return false;
    }
    at += len;
  }
  if (haveSlice && picture) *picture = pic;
  return haveSlice;
}

inline uint32_t normalize(const uint8_t *p, uint32_t n, uint8_t *out, uint32_t cap, const Config &c, bool prepend) {
  Picture pic;
  if (!out || !accessUnit(p, n, c, &pic)) return 0;
  const uint8_t ls = (c.lengthSize == 2u) ? 2u : 4u;
  const bool needPrepend = prepend && !pic.hasAllParams();
  const uint32_t prefix = needPrepend ? c.parameterBytes() : 0;
  // Each input NAL turns ls-byte length into 4-byte Annex-B start code (+2 bytes max if ls==2)
  const uint64_t worstGrowth = prefix + (ls == 2u ? n : 0ull);
  if (n > cap || worstGrowth > cap - n) return 0;
  uint32_t at = 0;
  const uint8_t start[4] = {0, 0, 0, 1};
  auto emit = [&](const uint8_t *src, uint32_t len) -> bool {
    if (4u + len > cap - at || at + 4u + len > MaxAu) return false;
    memcpy(out + at, start, 4); memcpy(out + at + 4, src, len); at += 4 + len;
    return true;
  };
  if (needPrepend) {
    if (c.paramCount > 0u) {
      for (unsigned i = 0; i < c.paramCount; ++i)
        if (!emit(c.paramBlob + c.paramOff[i], c.paramLen[i])) return 0;
    } else {
      if (c.vpsBytes && !emit(c.vps, c.vpsBytes)) return 0;
      if (!emit(c.sps, c.spsBytes)) return 0;
      if (!emit(c.pps, c.ppsBytes)) return 0;
    }
  }
  uint32_t in = 0;
  while (in < n) {
    const uint32_t len = readNalLen(p + in, ls);
    if (!emit(p + in + ls, len)) return 0;
    in += len + ls;
  }
  return at;
}

inline bool normalized(const uint8_t *p, uint32_t n, const Config &c, Picture *picture = nullptr) {
  if (!p || !c.valid() || n < 6 || n > MaxAu) return false;
  uint32_t at = 0, count = 0;
  bool haveSlice = false;
  Picture pic;
  while (at != n) {
    if (n - at < 6 || p[at] || p[at + 1] || p[at + 2] || p[at + 3] != 1 || ++count > 260) return false;
    const uint32_t begin = at + 4;
    uint32_t end = begin;
    while (end + 4 <= n && (p[end] || p[end + 1] || p[end + 2] || p[end + 3] != 1)) ++end;
    if (end + 4 > n) end = n;
    const uint32_t len = end - begin;
    if (len < 2) return false;
    const unsigned kind = (p[begin] >> 1) & 0x3fu;
    if (kind <= 31u) {
      if (len < 3 || !avc::ebsp(p + begin, len)) return false;
      if (!haveSlice) pic.firstSlice = (p[begin + 2] & 0x80u) != 0;
      haveSlice = true;
      classifyNal(kind, pic);
    } else if (kind <= 63u) {
      if (kind <= 40u && !avc::ebsp(p + begin, len)) return false;
      classifyNal(kind, pic);
    } else {
      return false;
    }
    at = end;
  }
  if (haveSlice && picture) *picture = pic;
  return haveSlice;
}

} }
