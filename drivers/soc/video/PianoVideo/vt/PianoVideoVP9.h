// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026 Leo Zhang.
// Bounded VP9 (Profile 0 8-bit & Profile 2 10-bit up to 4K) admission and superframe validation.
#pragma once
#include <stdint.h>
#include <string.h>

namespace pianovideo { namespace vp9 {

constexpr uint32_t MaxAu = 6u << 20;

struct Picture {
  bool keyframe = false;
};

struct Config {
  uint32_t width = 0, height = 0, profile = 0, level = 0, bitDepth = 8;
  bool valid() const { return width >= 64 && height >= 64 && (profile == 0 || profile == 2); }
  bool same(const Config &v) const {
    return valid() && v.valid() && width == v.width && height == v.height &&
           profile == v.profile && level == v.level && bitDepth == v.bitDepth;
  }
  uint32_t hfiProfile() const { return profile; } // 0 = Profile 0 (8-bit), 2 = Profile 2 (10-bit)
  uint32_t hfiLevel() const {
    switch (level) {
      case 10: return 0; case 11: return 1; case 20: return 2; case 21: return 3;
      case 30: return 4; case 31: return 5; case 40: return 6; case 41: return 7;
      case 50: return 8; case 51: return 9; case 52: return 10;
      case 60: return 11; case 61: return 12; case 62: return 13;
      default: return 8; // default Level 5.0 when vpcC leaves level=0
    }
  }
};

// Parses MP4 vpcC FullBox (version 1, 4-byte header + 8-byte body) or raw 8-byte VPCodecConfiguration.
inline bool config(const uint8_t *p, uint32_t n, uint32_t w, uint32_t h, Config &c) {
  memset(&c, 0, sizeof c);
  if (!p || w < 64 || w > 4096 || h < 64 || h > 4096 || uint64_t(w) * uint64_t(h) > 4096ull * 2176ull || (w & 1) || (h & 1)) return false;
  uint32_t off = 0;
  if (n >= 12 && p[0] == 1 && !p[1] && !p[2] && !p[3]) off = 4;
  else if (n < 8 || p[0] > 3) return false;
  if (n - off < 8) return false;
  const uint8_t *q = p + off;
  c.profile = q[0];
  c.level = q[1];
  c.bitDepth = (q[2] >> 4) & 0x0fu;
  const uint32_t chroma = (q[2] >> 1) & 0x07u;
  // Support Profile 0 (8-bit 4:2:0) and Profile 2 (10-bit 4:2:0).
  if (!((c.profile == 0 && c.bitDepth == 8) || (c.profile == 2 && c.bitDepth == 10))) return false;
  if (chroma > 1) return false; // 4:2:0 subsampling (0 = vertical, 1 = collocated)
  c.width = w;
  c.height = h;
  return true;
}

inline bool frameHeader(const uint8_t *p, uint32_t n, uint32_t expectProfile, bool &isKey) {
  if (!p || n < 2) return false;
  const uint8_t b0 = p[0];
  if ((b0 >> 6) != 2u) return false; // frame_marker == 2
  const uint32_t prof = ((b0 >> 4) & 1u) << 1 | ((b0 >> 5) & 1u);
  if (prof != expectProfile) return false;
  unsigned bitIdx = 4; // MSB-first bits remaining in p[0] / p[1]
  if (prof == 3u) bitIdx = 5;
  auto bitAt = [&](unsigned idx) -> unsigned { return (p[idx >> 3] >> (7u - (idx & 7u))) & 1u; };
  const bool showExisting = bitAt(bitIdx++) != 0;
  if (showExisting) { isKey = false; return true; }
  const bool inter = bitAt(bitIdx) != 0;
  isKey = !inter;
  return true;
}

inline bool accessUnit(const uint8_t *p, uint32_t n, const Config &c, Picture *picture = nullptr) {
  if (!p || !c.valid() || n < 2 || n > MaxAu) return false;
  bool anyKey = false;
  const uint8_t marker = p[n - 1];
  if ((marker & 0xe0u) == 0xc0u) {
    const unsigned frames = (marker & 7u) + 1u;
    const unsigned lenBytes = ((marker >> 3) & 3u) + 1u;
    const uint32_t indexBytes = 2u + frames * lenBytes;
    if (frames <= 8 && indexBytes <= n && p[n - indexBytes] == marker) {
      uint32_t at = 0;
      const uint32_t dataEnd = n - indexBytes;
      for (unsigned i = 0; i < frames; ++i) {
        uint32_t sz = 0;
        const uint8_t *szPtr = p + dataEnd + 1u + i * lenBytes;
        for (unsigned k = 0; k < lenBytes; ++k) sz |= uint32_t(szPtr[k]) << (k * 8u);
        if (!sz || sz > dataEnd - at) return false;
        bool kframe = false;
        if (!frameHeader(p + at, sz, c.profile, kframe)) return false;
        if (kframe) anyKey = true;
        at += sz;
      }
      if (at == dataEnd) {
        if (picture) *picture = Picture{anyKey};
        return true;
      }
    }
  }
  if (!frameHeader(p, n, c.profile, anyKey)) return false;
  if (picture) *picture = Picture{anyKey};
  return true;
}

inline uint32_t normalize(const uint8_t *p, uint32_t n, uint8_t *out, uint32_t cap, const Config &c, bool) {
  if (!out || n > cap || !accessUnit(p, n, c)) return 0;
  memcpy(out, p, n);
  return n;
}

inline bool normalized(const uint8_t *p, uint32_t n, const Config &c, Picture *picture = nullptr) {
  return accessUnit(p, n, c, picture);
}

} }
