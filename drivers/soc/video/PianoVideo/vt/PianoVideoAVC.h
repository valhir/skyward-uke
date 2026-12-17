// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026 Leo Zhang.
// Bounded AVC (Baseline/Main/High up to 4K) admission.
#pragma once
#include <stdint.h>
#include <string.h>
namespace pianovideo { namespace avc {
constexpr uint32_t MaxAu = 12u << 20, MaxParameter = 1024;
struct Bits {
  const uint8_t *p; uint32_t n, byte = 0, bit = 0, zeros = 0; bool good = true;
  uint32_t read(unsigned count) {
    if (count > 32) { good = false; return 0; }
    uint32_t v = 0;
    for (unsigned i = 0; i < count; ++i) {
      if (!bit && byte < n && zeros >= 2 && p[byte] == 3) { ++byte; zeros = 0; }
      if (byte >= n) { good = false; return 0; }
      v = (v << 1) | ((p[byte] >> (7 - bit)) & 1);
      if (++bit == 8) { zeros = p[byte] ? 0 : zeros + 1; ++byte; bit = 0; }
    }
    return v;
  }
  uint32_t ue() {
    unsigned k = 0;
    while (good && !read(1)) if (++k > 20) { good = false; return 0; }
    return good ? (1u << k) - 1 + read(k) : 0;
  }
  int32_t se() { uint32_t v = ue(); return (v & 1) ? int32_t((v + 1) / 2) : -int32_t(v / 2); }
  bool moreRbspData() const {
    if (!good || byte >= n) return false;
    // Check if trailing bits remain after current position
    uint32_t b = p[byte];
    uint8_t rest = uint8_t(b << bit);
    if (byte + 1 < n) return true;
    return rest != 0x80u;
  }
  bool end() {
    if (!good || read(1) != 1) return false;
    while (bit) if (read(1)) return false;
    return good && byte == n;
  }
};
inline void skipScalingList(Bits &b, unsigned size) {
  int lastScale = 8, nextScale = 8;
  for (unsigned j = 0; j < size && b.good; ++j) {
    if (nextScale != 0) {
      int delta = b.se();
      nextScale = (lastScale + delta + 256) & 255;
    }
    lastScale = (nextScale == 0) ? lastScale : nextScale;
  }
}
inline bool ebsp(const uint8_t *p, uint32_t n) {
  if (!p || n < 2 || (p[0] & 0x80)) return false;
  unsigned zeros = 0;
  for (uint32_t i = 1; i < n; ++i) {
    if (zeros >= 2) {
      if (p[i] < 3) return false;
      if (p[i] == 3) {
        if (i + 1 == n || p[i + 1] > 3) return false;
        zeros = 0; continue;
      }
    }
    zeros = p[i] ? 0 : zeros + 1;
  }
  return true;
}
struct Sps {
  uint32_t id = 0, profile = 0, level = 0, constraints = 0, refs = 0, pocType = 0, frameBits = 0, pocBits = 0;
  uint32_t width = 0, height = 0, codedWidth = 0, codedHeight = 0;
  uint32_t cropLeft = 0, cropRight = 0, cropTop = 0, cropBottom = 0;
  uint32_t maxReorder = 0, maxDpb = 0;
  bool seqScaling = false;
};
struct Pps { uint32_t id = 0, spsId = 0; bool bottomPoc = false, entropy = false; };
inline bool sps(const uint8_t *p, uint32_t n, Sps &s) {
  if (n > MaxParameter || !ebsp(p, n) || (p[0] & 31) != 7) return false;
  Bits b{p + 1, n - 1}; s = Sps{};
  s.profile = b.read(8); s.constraints = b.read(8); s.level = b.read(8); s.id = b.ue();
  if ((s.profile != 66 && s.profile != 77 && s.profile != 88 && s.profile != 100) ||
      !s.level || s.level > 62 || s.id > 31) return false;
  if (s.profile == 100) {
    if (b.ue() != 1) return false; // 4:2:0 only
    if (b.ue() != 0 || b.ue() != 0) return false; // 8-bit only
    if (b.read(1)) return false; // qpprime_y_zero_transform_bypass
    s.seqScaling = b.read(1) != 0;
    if (s.seqScaling) {
      for (unsigned i = 0; i < 8; ++i)
        if (b.read(1)) skipScalingList(b, i < 6 ? 16 : 64);
    }
  }
  s.frameBits = b.ue() + 4; s.pocType = b.ue();
  if (s.frameBits > 16 || s.pocType > 2) return false;
  if (s.pocType == 0) { s.pocBits = b.ue() + 4; if (s.pocBits > 16) return false; }
  else if (s.pocType == 1) {
    b.read(1); b.se(); b.se();
    const uint32_t cnt = b.ue();
    if (cnt > 255) return false;
    for (uint32_t i = 0; i < cnt; ++i) b.se();
  }
  s.refs = b.ue();
  if (s.refs > 16) return false;
  b.read(1); // gaps_in_frame_num_value_allowed_flag
  const uint32_t mbW = b.ue() + 1, mbH = b.ue() + 1;
  if (!b.read(1)) return false; // frame_mbs_only_flag == 1 (progressive only)
  b.read(1); // direct_8x8_inference_flag
  s.codedWidth = mbW * 16u; s.codedHeight = mbH * 16u;
  if (s.codedWidth < 64 || s.codedWidth > 7680 || s.codedHeight < 64 || s.codedHeight > 7680 ||
      uint64_t(s.codedWidth) * uint64_t(s.codedHeight) > 138240ull * 256ull) return false;
  if (b.read(1)) { // frame_cropping_flag
    s.cropLeft = b.ue() * 2u; s.cropRight = b.ue() * 2u;
    s.cropTop = b.ue() * 2u; s.cropBottom = b.ue() * 2u;
  }
  if (s.cropLeft + s.cropRight >= s.codedWidth || s.cropTop + s.cropBottom >= s.codedHeight) return false;
  s.width = s.codedWidth - s.cropLeft - s.cropRight;
  s.height = s.codedHeight - s.cropTop - s.cropBottom;
  if (s.width < 64 || s.width > 7680 || s.height < 64 || s.height > 7680 ||
      uint64_t(s.width) * uint64_t(s.height) > 138240ull * 256ull || (s.width & 1) || (s.height & 1)) return false;
  s.maxReorder = s.pocType == 2 ? 0 : s.refs; s.maxDpb = s.refs;
  if (b.read(1)) { // VUI
    if (b.read(1) && b.read(8) == 255) { b.read(16); b.read(16); }
    if (b.read(1)) b.read(1);
    if (b.read(1)) { b.read(3); b.read(1); if (b.read(1)) { b.read(8); b.read(8); b.read(8); } }
    if (b.read(1)) { b.ue(); b.ue(); }
    if (b.read(1)) { uint32_t tick = b.read(32), scale = b.read(32); b.read(1); if (!tick || !scale) return false; }
    auto skipHrd = [&]() {
      const uint32_t cpb = b.ue() + 1;
      if (cpb > 32) { b.good = false; return; }
      b.read(4); b.read(4);
      for (uint32_t i = 0; i < cpb && b.good; ++i) { b.ue(); b.ue(); b.read(1); }
      b.read(5); b.read(5); b.read(5); b.read(5);
    };
    const bool nalHrd = b.read(1) != 0; if (nalHrd) skipHrd();
    const bool vclHrd = b.read(1) != 0; if (vclHrd) skipHrd();
    if (nalHrd || vclHrd) b.read(1);
    b.read(1); // pic_struct_present
    if (b.read(1)) {
      b.read(1);
      if (b.ue() > 16 || b.ue() > 16 || b.ue() > 16 || b.ue() > 16) return false;
      s.maxReorder = b.ue(); s.maxDpb = b.ue();
    }
  }
  return b.end() && s.maxReorder <= 16 && s.maxDpb >= s.refs && s.maxDpb <= 16 && s.maxReorder <= s.maxDpb;
}
inline bool pps(const uint8_t *p, uint32_t n, const Sps &s, Pps &v) {
  if (n > MaxParameter || !ebsp(p, n) || (p[0] & 31) != 8) return false;
  Bits b{p + 1, n - 1}; v = Pps{};
  v.id = b.ue(); v.spsId = b.ue(); v.entropy = b.read(1) != 0; v.bottomPoc = b.read(1) != 0;
  if (v.id > 255 || v.spsId != s.id || (s.profile == 66 && v.entropy) || b.ue() != 0) return false;
  if (b.ue() > 15 || b.ue() > 15) return false;
  const bool weighted = b.read(1) != 0; const uint32_t bipred = b.read(2);
  if (bipred > 2 || (s.profile == 66 && (weighted || bipred))) return false;
  const int qp = b.se(), qs = b.se(), chroma = b.se();
  if (qp < -26 || qp > 25 || qs < -26 || qs > 25 || chroma < -12 || chroma > 12) return false;
  b.read(1); b.read(1); if (b.read(1)) return false; // no redundant pic
  if (s.profile >= 100 && b.moreRbspData()) {
    b.read(1); // transform_8x8_mode_flag
    if (b.read(1)) {
      for (unsigned i = 0; i < 8; ++i)
        if (b.read(1)) skipScalingList(b, i < 6 ? 16 : 64);
    }
    b.se(); // second_chroma_qp_index_offset
  }
  return b.end();
}
struct Config {
  static constexpr unsigned kMaxParamNals = 16u;
  static constexpr uint32_t kParamBlobBytes = 2048u;
  uint8_t sps[MaxParameter] = {}, pps[MaxParameter] = {};
  uint32_t spsBytes = 0, ppsBytes = 0;
  uint8_t paramBlob[kParamBlobBytes] = {};
  uint16_t paramOff[kMaxParamNals] = {}, paramLen[kMaxParamNals] = {};
  uint8_t paramType[kMaxParamNals] = {};
  uint32_t paramBlobUsed = 0;
  uint16_t paramCount = 0;
  Sps s; Pps p;
  uint32_t pocType = 0;
  uint32_t hfiProfile() const { return s.profile == 100 ? 4 : s.profile == 77 ? 2 : 0; }
  uint32_t hfiLevel() const {
    if (!s.level) return 15; // default Level 5.1 when unspecified
    switch (s.level) {
      case 10: return 0; case 11: return (s.constraints & 0x10) ? 1 : 2; case 12: return 3; case 13: return 4;
      case 20: return 5; case 21: return 6; case 22: return 7;
      case 30: return 8; case 31: return 9; case 32: return 10;
      case 40: return 11; case 41: return 12; case 42: return 13;
      case 50: return 14; case 51: return 15; case 52: return 16;
      case 60: return 17; case 61: return 18; case 62: return 19;
      default: return UINT32_MAX;
    }
  }
  bool valid() const { return spsBytes && ppsBytes; }
  bool same(const Config &v) const {
    if (!valid() || !v.valid() || spsBytes != v.spsBytes || ppsBytes != v.ppsBytes ||
        memcmp(sps, v.sps, spsBytes) || memcmp(pps, v.pps, ppsBytes)) return false;
    if (paramCount != v.paramCount || paramBlobUsed != v.paramBlobUsed) return false;
    return !paramBlobUsed || !memcmp(paramBlob, v.paramBlob, paramBlobUsed);
  }
  bool hasParam(uint8_t kind, const uint8_t *nal, uint32_t len) const {
    if (kind == 7 && len == spsBytes && !memcmp(nal, sps, len)) return true;
    if (kind == 8 && len == ppsBytes && !memcmp(nal, pps, len)) return true;
    for (unsigned i = 0; i < paramCount; ++i) {
      if (paramType[i] == kind && paramLen[i] == len && !memcmp(nal, paramBlob + paramOff[i], len))
        return true;
    }
    return false;
  }
  uint32_t parameterBytes() const {
    if (paramCount > 0u) {
      uint32_t sum = 0;
      for (unsigned i = 0; i < paramCount; ++i) sum += 4u + uint32_t(paramLen[i]);
      return sum;
    }
    return 8 + spsBytes + ppsBytes;
  }
};
inline bool config(const uint8_t *p, uint32_t n, Config &c) {
  memset(&c, 0, sizeof c);
  if (!p || n < 11 || p[0] != 1 || p[4] != 0xff || (p[5] & 0xe0) != 0xe0) return false;
  const unsigned numSps = p[5] & 0x1f;
  if (!numSps) return false;
  uint32_t at = 6;
  uint32_t ns = 0, spsAt = 0;
  auto pushParam = [&](uint8_t kind, const uint8_t *nal, uint32_t len) {
    if (c.paramCount < Config::kMaxParamNals && c.paramBlobUsed + len <= Config::kParamBlobBytes) {
      const unsigned slot = c.paramCount++;
      c.paramType[slot] = kind;
      c.paramOff[slot] = uint16_t(c.paramBlobUsed);
      c.paramLen[slot] = uint16_t(len);
      memcpy(c.paramBlob + c.paramBlobUsed, nal, len);
      c.paramBlobUsed += len;
    }
  };
  for (unsigned i = 0; i < numSps; ++i) {
    if (n - at < 2) return false;
    const uint32_t len = uint32_t(p[at]) * 256 + p[at + 1]; at += 2;
    if (!len || len > MaxParameter || len > n - at) return false;
    if (i == 0) { ns = len; spsAt = at; }
    pushParam(7u, p + at, len);
    at += len;
  }
  if (n - at < 1) return false;
  const unsigned numPps = p[at++];
  if (!numPps) return false;
  uint32_t np = 0, ppsAt = 0;
  for (unsigned i = 0; i < numPps; ++i) {
    if (n - at < 2) return false;
    const uint32_t len = uint32_t(p[at]) * 256 + p[at + 1]; at += 2;
    if (!len || len > MaxParameter || len > n - at) return false;
    if (i == 0) { np = len; ppsAt = at; }
    pushParam(8u, p + at, len);
    at += len;
  }
  if (at > n || !sps(p + spsAt, ns, c.s) || !pps(p + ppsAt, np, c.s, c.p)) return false;
  if (p[1] != c.s.profile || p[2] != c.s.constraints || p[3] != c.s.level) return false;
  memcpy(c.sps, p + spsAt, ns); memcpy(c.pps, p + ppsAt, np); c.spsBytes = ns; c.ppsBytes = np; c.pocType = c.s.pocType;
  return c.hfiLevel() != UINT32_MAX;
}
struct Picture {
  uint32_t firstMb = 0, type = 0, pps = 0, frame = 0, poc = 0, id = 0;
  int32_t deltaPoc = 0;
  bool idr = false, reference = false;
  bool same(const Picture &p) const { return type == p.type && pps == p.pps && frame == p.frame && poc == p.poc && id == p.id &&
    deltaPoc == p.deltaPoc && idr == p.idr && reference == p.reference; }
};
inline bool slice(const uint8_t *p, uint32_t n, const Config &c, Picture &v) {
  if (!c.valid() || !ebsp(p, n)) return false;
  const unsigned nal = p[0] & 31;
  if (nal != 1 && nal != 5) return false;
  Bits b{p + 1, n - 1}; v = Picture{};
  v.firstMb = b.ue(); const auto kind = b.ue(); v.type = kind % 5; v.pps = b.ue();
  const uint32_t mbTotal = (c.s.codedWidth / 16u) * (c.s.codedHeight / 16u);
  if (v.firstMb >= mbTotal || kind > 9 || v.type > 2 || (c.s.profile == 66 && v.type == 1) || v.pps != c.p.id) return false;
  v.frame = b.read(c.s.frameBits); v.idr = nal == 5; v.reference = (p[0] & 0x60) != 0;
  if (v.idr) { v.id = b.ue(); if (v.id > 65535 || v.type != 2 || !v.reference) return false; }
  if (!c.s.pocType) { v.poc = b.read(c.s.pocBits); if (c.p.bottomPoc) v.deltaPoc = b.se(); }
  return b.good;
}
inline bool accessUnit(const uint8_t *p, uint32_t n, const Config &c, Picture *picture = nullptr) {
  if (!p || !c.valid() || n < 6 || n > MaxAu - c.parameterBytes()) return false;
  uint32_t at = 0, nalCount = 0, previousMb = 0; bool have = false;
  Picture first;
  while (at != n) {
    if (n - at < 4 || ++nalCount > 256) return false;
    const uint32_t len = uint32_t(p[at]) << 24 | uint32_t(p[at+1]) << 16 | uint32_t(p[at+2]) << 8 | p[at+3]; at += 4;
    if (!len || len > n - at || !ebsp(p + at, len)) return false;
    const uint32_t kind = p[at] & 31;
    if (kind == 1 || kind == 5) {
      Picture current;
      if (!slice(p + at, len, c, current)) return false;
      if (!have) { if (current.firstMb) return false; first = current; have = true; }
      else if (!first.same(current) || current.firstMb <= previousMb) return false;
      previousMb = current.firstMb;
    } else if (kind == 7 || kind == 8) {
      if (have || !c.hasParam(uint8_t(kind), p + at, len)) return false;
    } else if (kind == 9) {
      if (have || len < 2) return false;
    } else if (kind == 12) {
      if ((p[at] & 0x60u) != 0u) return false; // Filler Data NAL requires nal_ref_idc == 0
    } else if ((kind != 6 && kind != 10 && kind != 11 && kind != 13 && kind != 14) || (kind == 6 && have)) return false;
    at += len;
  }
  if (have && picture) *picture = first;
  return have;
}
inline uint32_t normalize(const uint8_t *p, uint32_t n, uint8_t *out, uint32_t cap, const Config &c, bool prepend) {
  if (!out || !accessUnit(p, n, c)) return 0;
  const uint32_t prefix = prepend ? c.parameterBytes() : 0;
  if (n > cap || prefix > cap - n || prefix + n > MaxAu) return 0;
  uint32_t at = 0;
  const uint8_t start[4] = {0,0,0,1};
  if (prepend) {
    if (c.paramCount > 0u) {
      for (unsigned i = 0; i < c.paramCount; ++i) {
        memcpy(out + at, start, 4); memcpy(out + at + 4, c.paramBlob + c.paramOff[i], c.paramLen[i]); at += c.paramLen[i] + 4;
      }
    } else {
      memcpy(out, start, 4); memcpy(out + 4, c.sps, c.spsBytes);
      at = c.spsBytes + 4; memcpy(out + at, start, 4); memcpy(out + at + 4, c.pps, c.ppsBytes); at += c.ppsBytes + 4;
    }
  }
  uint32_t in = 0;
  while (in < n) {
    const uint32_t len = uint32_t(p[in]) << 24 | uint32_t(p[in+1]) << 16 | uint32_t(p[in+2]) << 8 | p[in+3];
    memcpy(out + at, start, 4); memcpy(out + at + 4, p + in + 4, len); in += len + 4; at += len + 4;
  }
  return at;
}
inline bool normalized(const uint8_t *p, uint32_t n, const Config &c, Picture *picture = nullptr) {
  if (!p || !c.valid() || n < 6 || n > MaxAu) return false;
  uint32_t at = 0, count = 0, previousMb = 0; bool have = false;
  Picture first;
  while (at != n) {
    if (n - at < 6 || p[at] || p[at+1] || p[at+2] || p[at+3] != 1 || ++count > 260) return false;
    const uint32_t begin = at + 4; uint32_t end = begin;
    while (end + 4 <= n && (p[end] || p[end+1] || p[end+2] || p[end+3] != 1)) ++end;
    if (end + 4 > n) end = n;
    const uint32_t len = end - begin, kind = p[begin] & 31;
    if (!ebsp(p + begin, len)) return false;
    if (kind == 1 || kind == 5) {
      Picture current; if (!slice(p + begin, len, c, current)) return false;
      if (!have) { if (current.firstMb) return false; first = current; have = true; }
      else if (!first.same(current) || current.firstMb <= previousMb) return false;
      previousMb = current.firstMb;
    } else if (kind == 7 || kind == 8) {
      if (have || !c.hasParam(uint8_t(kind), p + begin, len)) return false;
    } else if (kind == 9) {
      if (have || len < 2) return false;
    } else if (kind == 12) {
      if ((p[begin] & 0x60u) != 0u) return false;
    } else if ((kind != 6 && kind != 10 && kind != 11 && kind != 13 && kind != 14) || (kind == 6 && have)) return false;
    at = end;
  }
  if (have && picture) *picture = first;
  return have;
}
} }
