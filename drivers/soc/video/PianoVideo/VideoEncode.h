// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026 Leo Zhang.
// SM8635 cliffs Iris 3.0 HFI Gen2 hardware video encoder (AVC & HEVC), Annex-B -> AVCC/HVCC,
// avcC/hvcC ConfigRecord, QuickTime ImageDescription (=fds), and CoreMedia CMSampleBuffer (=sbf).
// Portable, header-only, no kernel headers, no floating point.
#pragma once
#include <stdint.h>
#include <string.h>
#include "VideoOps.h"
#include "VideoIrq.h"
#include "VideoHfi.h"
#include "VideoBuffers.h"
#include "VideoSmmu.h"

namespace pianovideo {
namespace encode {

constexpr uint32_t CmdOpen = 0x01000003u, CmdClose = 0x01000004u, CmdStart = 0x01000005u, CmdStop = 0x01000006u,
                   CmdDrain = 0x01000007u, CmdResume = 0x01000008u, CmdBuffers = 0x01000009u, CmdSubscribe = 0x0100000bu;

enum class Codec : uint32_t { Avc = 1, Hevc = 3 };

struct Config {
  Codec codec = Codec::Avc;
  uint32_t width = 1280;
  uint32_t height = 720;
  uint32_t bitrate = 4000000;
  uint32_t fps = 30;
  uint32_t gop = 60;
  bool realTime = true;
};

constexpr uint32_t kEncSlots = 4u;
constexpr uint32_t kEncArpBytes = 0x32000u; // msm_vidc_encoder_arp_size_iris33
constexpr uint32_t kEncIrqWaitMs = virq::kDefaultSliceMs; // 10 ms SPI 174 wait slice (eliminates 1 kHz poll)
constexpr uint32_t kEncPollFallbackMs = 2u;               // safe fallback when SPI 174 is unavailable/storm-tripped
constexpr uint32_t kEncDefaultAvccCap = 4u * 1024u * 1024u;
constexpr uint32_t kEncMaxAvccCap = 6u * 1024u * 1024u;

constexpr uint32_t encWaitMs(bool irqArmed) { return irqArmed ? kEncIrqWaitMs : kEncPollFallbackMs; }

// Reusable page-aligned buffer for encoder frame staging/messages (avoids per-frame IOMalloc(4 MiB) churn).
struct ReusableBuffer {
  uint8_t *data = nullptr;
  uint32_t cap = 0;
  uint32_t allocs = 0;
  uint32_t reuses = 0;
  uint32_t grows = 0;

  template <class AllocFn, class FreeFn>
  bool ensure(uint32_t need, uint32_t maxCap, AllocFn allocFn, FreeFn freeFn)
  {
    if (!need || need > maxCap) return false;
    if (data && need <= cap) {
      ++reuses;
      return true;
    }
    uint32_t nextCap = (need + 4095u) & ~4095u;
    if (nextCap > maxCap) nextCap = maxCap;
    uint8_t *next = allocFn(nextCap);
    if (!next) return false;
    if (data) {
      freeFn(data, cap);
      ++grows;
    }
    data = next;
    cap = nextCap;
    ++allocs;
    return true;
  }

  template <class FreeFn>
  void release(FreeFn freeFn)
  {
    if (data) {
      freeFn(data, cap);
      data = nullptr;
      cap = 0;
    }
  }
};

// Coherence-gated DC CIVAC dispatch for encoder DMA input/output buffers.
// Coherent platforms skip redundant CPU cache maintenance; non-coherent (and legacy mocks without dmaCoherent()) clean to PoC.
namespace detail {
template <class T, class = void> struct HasDmaCoherent { static constexpr bool value = false; };
template <class T>
struct HasDmaCoherent<T, decltype(void(static_cast<const T *>(nullptr)->dmaCoherent()))> {
  static constexpr bool value = true;
};
template <class T, class = void> struct HasCleanToPoc { static constexpr bool value = false; };
template <class T>
struct HasCleanToPoc<T, decltype(void(static_cast<T *>(nullptr)->cleanToPoc(static_cast<const void *>(nullptr), uint64_t(0))))> {
  static constexpr bool value = true;
};
template <class Hw, bool Has = HasDmaCoherent<Hw>::value> struct CoherenceQuery {
  static bool isCoherent(const Hw &) { return false; }
};
template <class Hw> struct CoherenceQuery<Hw, true> {
  static bool isCoherent(const Hw &hw) { return hw.dmaCoherent(); }
};
template <class Hw, bool Has = HasCleanToPoc<Hw>::value> struct CacheMaint {
  static void clean(Hw &, const void *, uint64_t) {}
};
template <class Hw> struct CacheMaint<Hw, true> {
  static void clean(Hw &hw, const void *ptr, uint64_t bytes)
  {
    if (ptr && bytes) hw.cleanToPoc(ptr, bytes);
  }
};
}  // namespace detail

template <class Hw>
inline bool isDmaCoherent(const Hw &hw) { return detail::CoherenceQuery<Hw>::isCoherent(hw); }

template <class Hw>
inline void cleanDmaRangeIfNonCoherent(Hw &hw, const void *ptr, uint64_t bytes)
{
  if (!isDmaCoherent(hw)) detail::CacheMaint<Hw>::clean(hw, ptr, bytes);
}

constexpr uint32_t encRawBytes(uint32_t w, uint32_t h) { return session::nv12Bytes(w, h); }
constexpr uint32_t encBitstreamBytes(uint32_t w, uint32_t h)
{
  const uint32_t est = session::alignUp(w * h, 4096u);
  const uint32_t minSz = 2u * 1024u * 1024u;
  const uint32_t maxSz = 8u * 1024u * 1024u;
  return est < minSz ? minSz : (est > maxSz ? maxSz : est);
}
constexpr uint32_t encBinBytes(uint32_t w, uint32_t h)
{
  const uint32_t est = session::alignUp(session::alignUp(w, 64u) * session::alignUp(h, 64u) * 3u / 2u, 4096u);
  return est > (4u * 1024u * 1024u) ? est : (4u * 1024u * 1024u);
}
constexpr uint32_t encComvBytes(uint32_t w, uint32_t h)
{
  return session::alignUp(((w + 15u) / 16u) * ((h + 15u) / 16u) * 256u + 4096u, 4096u);
}
constexpr uint32_t encNonComvBytes(uint32_t w, uint32_t h)
{
  const uint32_t est = encComvBytes(w, h);
  return est > (1024u * 1024u) ? est : (1024u * 1024u);
}
constexpr uint32_t encLineBytes(Codec c, uint32_t w, uint32_t h)
{
  return session::lineBytesFor(c == Codec::Avc ? session::Codec::Avc : session::Codec::Hevc, w, h);
}
constexpr uint32_t encDpbBytes(uint32_t w, uint32_t h) { return session::dpbUbwcBytes(w, h); }

inline bool initEncLayout(session::Layout &layout, const Config &cfg)
{
  using namespace session;
  if (cfg.width < 128u || cfg.height < 96u || cfg.width > 4096u || cfg.height > 4096u ||
      uint64_t(cfg.width) * uint64_t(cfg.height) > 4096ull * 2176ull || (cfg.width & 1u) || (cfg.height & 1u))
    return false;
  layout.used = 0;
  layout.bytes = 0;
  layout.codec = (cfg.codec == Codec::Avc) ? session::Codec::Avc : session::Codec::Hevc;
  layout.tenBit = false;
  layout.maxWidth = alignUp(cfg.width, 16u);
  layout.maxHeight = alignUp(cfg.height, 16u);
  layout.maxN = kEncSlots;
  layout.persistCap = kEncArpBytes;
  layout.dpbCap = encDpbBytes(layout.maxWidth, layout.maxHeight);
  layout.rawCap = encRawBytes(layout.maxWidth, layout.maxHeight);
  const uint32_t bsCap = encBitstreamBytes(layout.maxWidth, layout.maxHeight);

  for (unsigned i = 0; i < kEncSlots; ++i)
    if (!layout.add(Raw, i, layout.rawCap, 1u) || !layout.add(Bitstream, i, bsCap, 2u))
      return false;
  if (!layout.add(Persist, 0, kEncArpBytes, 0u)) return false;
  if (!layout.add(Bin, 0, encBinBytes(layout.maxWidth, layout.maxHeight), 2u)) return false;
  if (!layout.add(Comv, 0, encComvBytes(layout.maxWidth, layout.maxHeight), 2u)) return false;
  if (!layout.add(NonComv, 0, encNonComvBytes(layout.maxWidth, layout.maxHeight), 2u)) return false;
  if (!layout.add(Line, 0, encLineBytes(cfg.codec, layout.maxWidth, layout.maxHeight), 2u)) return false;
  for (unsigned i = 0; i < kEncSlots; ++i)
    if (!layout.add(Dpb, i, layout.dpbCap, 2u))
      return false;

  layout.arenaBytes = alignUp(layout.bytes, 2u * 1024u * 1024u);
  if (layout.arenaBytes > kMaxArenaBytes) return false;
  layout.arenaPages = layout.arenaBytes / kVideoIommuGranule;
  layout.tablePages = 4u + layout.arenaBytes / (2u * 1024u * 1024u);
  return true;
}

inline void putBe16(uint8_t *p, uint16_t v) { p[0] = uint8_t(v >> 8); p[1] = uint8_t(v); }
inline void putBe32(uint8_t *p, uint32_t v) { p[0] = uint8_t(v >> 24); p[1] = uint8_t(v >> 16); p[2] = uint8_t(v >> 8); p[3] = uint8_t(v); }
inline void putLe32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
inline void putLe64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
constexpr uint32_t cc(const char (&s)[5])
{
  return (uint32_t(uint8_t(s[0])) << 24) | (uint32_t(uint8_t(s[1])) << 16) | (uint32_t(uint8_t(s[2])) << 8) | uint8_t(s[3]);
}

// Converts an Annex-B bitstream from Iris HFI encoder into 4-byte BE length-prefixed AVCC/HVCC NALs.
// If SPS/PPS (AVC) or VPS/SPS/PPS (HEVC) parameter sets are present in the frame, also writes the
// ISO 14496-15 avcC or hvcC configuration record into cfgOut (setting cfgLen > 0).
inline bool convertAnnexB(Codec codec, const uint8_t *src, uint32_t srcLen,
                          uint8_t *avccOut, uint32_t avccCap, uint32_t &avccLen,
                          uint8_t *cfgOut, uint32_t cfgCap, uint32_t &cfgLen, bool &isKey)
{
  avccLen = 0;
  cfgLen = 0;
  isKey = false;
  if (!src || !srcLen || !avccOut) return false;

  const uint8_t *vpsPtr = nullptr, *spsPtr = nullptr, *ppsPtr = nullptr;
  uint32_t vpsLen = 0, spsLen = 0, ppsLen = 0;

  auto findStart = [&](uint32_t from, uint32_t &scLen) -> uint32_t {
    for (uint32_t i = from; i + 2 < srcLen; ++i) {
      if (src[i] == 0 && src[i + 1] == 0) {
        if (src[i + 2] == 1) { scLen = 3; return i; }
        if (i + 3 < srcLen && src[i + 2] == 0 && src[i + 3] == 1) { scLen = 4; return i; }
      }
    }
    scLen = 0;
    return srcLen;
  };

  uint32_t scLen = 0;
  uint32_t pos = findStart(0, scLen);
  if (pos >= srcLen) return false;

  while (pos < srcLen) {
    const uint32_t nalStart = pos + scLen;
    uint32_t nextSc = 0;
    const uint32_t nextPos = findStart(nalStart, nextSc);
    uint32_t nalEnd = nextPos;
    while (nalEnd > nalStart && src[nalEnd - 1] == 0) --nalEnd;
    const uint32_t nalLen = nalEnd - nalStart;
    if (nalLen > 0) {
      const uint8_t *nal = src + nalStart;
      bool isParamSet = false;
      if (codec == Codec::Avc) {
        const uint8_t type = nal[0] & 0x1fu;
        if (type == 7u) { spsPtr = nal; spsLen = nalLen; isParamSet = true; }
        else if (type == 8u) { ppsPtr = nal; ppsLen = nalLen; isParamSet = true; }
        else if (type == 5u) { isKey = true; }
      } else {
        if (nalLen >= 2u) {
          const uint8_t type = (nal[0] >> 1) & 0x3fu;
          if (type == 32u) { vpsPtr = nal; vpsLen = nalLen; isParamSet = true; }
          else if (type == 33u) { spsPtr = nal; spsLen = nalLen; isParamSet = true; }
          else if (type == 34u) { ppsPtr = nal; ppsLen = nalLen; isParamSet = true; }
          else if (type == 19u || type == 20u || type == 21u) { isKey = true; }
        }
      }
      if (!isParamSet) {
        if (avccLen + 4u + nalLen > avccCap) return false;
        putBe32(avccOut + avccLen, nalLen);
        memcpy(avccOut + avccLen + 4u, nal, nalLen);
        avccLen += 4u + nalLen;
      }
    }
    pos = nextPos;
    scLen = nextSc;
  }

  if (cfgOut && cfgCap) {
    if (codec == Codec::Avc && spsPtr && spsLen >= 4u && ppsPtr && ppsLen >= 1u) {
      const uint32_t need = 8u + spsLen + 3u + ppsLen;
      if (need <= cfgCap) {
        uint32_t o = 0;
        cfgOut[o++] = 1u;
        cfgOut[o++] = spsPtr[1];
        cfgOut[o++] = spsPtr[2];
        cfgOut[o++] = spsPtr[3];
        cfgOut[o++] = 0xffu; // lengthSizeMinusOne = 3 (4 bytes)
        cfgOut[o++] = 0xe1u; // numOfSPS = 1
        putBe16(cfgOut + o, uint16_t(spsLen)); o += 2;
        memcpy(cfgOut + o, spsPtr, spsLen); o += spsLen;
        cfgOut[o++] = 1u;    // numOfPPS = 1
        putBe16(cfgOut + o, uint16_t(ppsLen)); o += 2;
        memcpy(cfgOut + o, ppsPtr, ppsLen); o += ppsLen;
        cfgLen = o;
      }
    } else if (codec == Codec::Hevc && vpsPtr && spsPtr && ppsPtr) {
      const uint32_t need = 23u + 5u + vpsLen + 5u + spsLen + 5u + ppsLen;
      if (need <= cfgCap) {
        memset(cfgOut, 0, 23u);
        cfgOut[0] = 1u;
        // Extract RBSP bytes [0..12] after the 2-byte HEVC NAL header so hvcC carries real PTL/level_idc.
        uint8_t ptl[13] = {};
        unsigned got = 0, z = 0;
        for (uint32_t j = 2u; j < spsLen && got < 13u; ++j) {
          const uint8_t b = spsPtr[j];
          if (z >= 2u && b == 3u) { z = 0; continue; }
          z = (b == 0u) ? (z + 1u) : 0u;
          ptl[got++] = b;
        }
        if (got == 13u) {
          memcpy(cfgOut + 1u, ptl + 1u, 12u);
        } else {
          cfgOut[1] = 0x01u; // general_profile_idc = Main (1)
          cfgOut[2] = 0x60u; // profile_compatibility_flags
          cfgOut[12] = 93u;  // general_level_idc fallback when synthetic SPS is short
        }
        cfgOut[13] = 0xf0u;
        cfgOut[15] = 0xfcu;
        cfgOut[16] = 0xfcu;
        cfgOut[17] = 0xf8u;
        cfgOut[18] = 0xf8u;
        cfgOut[21] = 0x03u; // lengthSizeMinusOne = 3 (4 bytes)
        cfgOut[22] = 3u;    // 3 NAL arrays: VPS, SPS, PPS
        uint32_t o = 23u;
        auto addArr = [&](uint8_t naluType, const uint8_t *p, uint32_t n) {
          cfgOut[o++] = uint8_t(0x80u | (naluType & 0x3fu));
          putBe16(cfgOut + o, 1u); o += 2;
          putBe16(cfgOut + o, uint16_t(n)); o += 2;
          memcpy(cfgOut + o, p, n); o += n;
        };
        addArr(32u, vpsPtr, vpsLen);
        addArr(33u, spsPtr, spsLen);
        addArr(34u, ppsPtr, ppsLen);
        cfgLen = o;
      }
    }
  }
  return avccLen > 0;
}

// Builds a QuickTime ImageDescription ("=fds") wrapping avcC/hvcC. Returns written bytes or 0.
inline uint32_t buildImageDescription(Codec codec, uint32_t w, uint32_t h, const uint8_t *cfg, uint32_t cfgLen,
                                      uint8_t *out, uint32_t cap)
{
  if (!out || !cfg || !cfgLen || w > 0xffffu || h > 0xffffu) return 0;
  const uint32_t extAtomLen = 8u + cfgLen;
  const uint32_t totalLen = 86u + extAtomLen;
  if (totalLen > cap) return 0;
  memset(out, 0, 86u);
  putBe32(out, totalLen);
  putBe32(out + 4u, codec == Codec::Avc ? cc("avc1") : cc("hvc1"));
  putBe16(out + 24u, 1u);          // data_ref_index
  putBe16(out + 32u, uint16_t(w)); // width
  putBe16(out + 34u, uint16_t(h)); // height
  putBe32(out + 36u, 72u << 16);   // horizresolution 72 dpi
  putBe32(out + 40u, 72u << 16);   // vertresolution 72 dpi
  putBe16(out + 48u, 1u);          // frame_count
  putBe16(out + 82u, 24u);         // depth
  putBe16(out + 84u, 0xffffu);     // color_table_id
  putBe32(out + 86u, extAtomLen);
  putBe32(out + 90u, codec == Codec::Avc ? cc("avcC") : cc("hvcC"));
  memcpy(out + 94u, cfg, cfgLen);
  return totalLen;
}

// Builds a CoreMedia serialized CMSampleBuffer ("=sbf") atom payload matching macOS 27's FigAtom format.
inline uint32_t buildSampleBuffer(int64_t ptsVal, int32_t ptsScale, int64_t durVal, int32_t durScale, bool isKey,
                                  const uint8_t *avcc, uint32_t avccLen, uint8_t *out, uint32_t cap)
{
  (void)isKey;
  if (!out || !avcc || !avccLen) return 0;
  // sbuf: nsmp(12) + ssiz(12) + stia(80) + sdat(8 + avccLen)
  const uint32_t inner = 12u + 12u + 80u + 8u + avccLen;
  const uint32_t total = 8u + inner;
  if (total > cap) return 0;
  uint32_t o = 0;
  putBe32(out + o, total); putBe32(out + o + 4u, cc("sbuf")); o += 8u;
  putBe32(out + o, 12u); putBe32(out + o + 4u, cc("nsmp")); putLe32(out + o + 8u, 1u); o += 12u;
  putBe32(out + o, 12u); putBe32(out + o + 4u, cc("ssiz")); putLe32(out + o + 8u, avccLen); o += 12u;
  putBe32(out + o, 80u); putBe32(out + o + 4u, cc("stia")); o += 8u;
  memset(out + o, 0, 72u);
  if (durScale > 0) {
    putLe64(out + o, uint64_t(durVal));
    putLe32(out + o + 8u, uint32_t(durScale));
    putLe32(out + o + 12u, 1u);
  }
  const int32_t effectiveScale = ptsScale > 0 ? ptsScale : 90000;
  putLe64(out + o + 24u, uint64_t(ptsVal));
  putLe32(out + o + 32u, uint32_t(effectiveScale));
  putLe32(out + o + 36u, 1u);
  o += 72u;
  putBe32(out + o, 8u + avccLen); putBe32(out + o + 4u, cc("sdat")); o += 8u;
  memcpy(out + o, avcc, avccLen);
  return total;
}

template <class Owner>
class Session {
 public:
  struct Output {
    uint64_t token = 0;
    uint32_t index = 0;
    uint32_t bytes = 0;
    uint32_t picture = 0;
    bool isKey = false;
  };
  Owner &o;
  session::Layout &layout;
  Config cfg;
  uint32_t sessionId = 0x56450001u;
  int error = 0;
  bool opened = false, inputStarted = false, outputStarted = false;
  bool draining = false, drainAck = false, lastSeen = false, paused = false, closed = false, cleanup = false;
  bool stopInDone = false, stopOutDone = false;
  uint32_t stopPending = 0, lastPicture = 0;
  bool rawOwned[kEncSlots] = {};
  bool bsQueued[kEncSlots] = {};
  Output outputs[kEncSlots] = {};
  unsigned outHead = 0, outCount = 0;
  uint64_t deadline = 0;
  uint32_t submitted = 0, encoded = 0;

  Session(Owner &owner, session::Layout &l) : o(owner), layout(l) {}

  int fail(int rc)
  {
    if (!error) error = rc;
    return error;
  }
  int tx(uint32_t type, uint32_t flags, uint32_t port, uint32_t payload, const uint32_t *data = nullptr,
         unsigned words = 0, bool sysOpen = false)
  {
    if (words > hfi::kBufferWords - 16u) return fail(kErrHfi);
    hfi::begin(o.tx, sysOpen ? 0u : sessionId, o.ids);
    hfi::add(o.tx, type, flags, payload, data, words, o.ids, port);
    const int rc = o.send(o.tx[0], "VEnc-session");
    return rc ? fail(rc) : 0;
  }
  int prop(uint32_t id, uint32_t val, uint32_t port, uint32_t payload = 1u)
  {
    return tx(id, 0, port, payload, &val, 1u);
  }
  int pairProp(uint32_t id, uint32_t a, uint32_t b, uint32_t port)
  {
    const uint32_t v[2] = {a, b};
    return tx(id, 0, port, 13u, v, 2u);
  }
  int queueBuf(session::Buffer &b, uint32_t dataSize, uint64_t token)
  {
    if (!b.size || b.size > b.capacity || b.queued || dataSize > b.size) return fail(kErrHfi);
    uint32_t v[16] = {b.type, b.index, b.iova(), 0, 0, b.size, 0, dataSize,
                      dataSize ? uint32_t(token) : 0u, dataSize ? uint32_t(token >> 32) : 0u, 0x200u,
                      0, 0, 0, 0, 0};
    b.queued = true;
    const int rc = tx(CmdBuffers, 1u, b.port, 5u, v, 16u);
    if (rc) b.queued = false;
    return rc;
  }

  int openAndStart(uint32_t sid, const Config &c)
  {
    cfg = c;
    sessionId = sid;
    deadline = o.hw.nowUs() + 5000000ull;
    const uint32_t openSid = sessionId;
    if (tx(CmdOpen, 3u, 0u, 1u, &openSid, 1u, true)) return error;
    opened = true;
    const uint32_t target = o.mem.ld(hfi::qhdr(hfi::kCmdq) + hfi::kQWrite);
    if (wait([this, target] { return o.mem.ld(hfi::qhdr(hfi::kCmdq) + hfi::kQRead) == target; })) return error;

    const uint32_t w = cfg.width, h = cfg.height;
    const uint32_t cw = session::alignUp(w, 16u), ch = session::alignUp(h, 16u);
    const uint32_t yStr = session::nv12Stride(cw), yScan = session::nv12Scanlines(ch), uvScan = session::nv12UvScanlines(ch);
    const uint32_t res = (w << 16) | h;
    const uint32_t cropRight = (cw > w) ? (cw - w) : 0u;
    const uint32_t cropBottom = (ch > h) ? (ch - h) : 0u;
    const uint32_t cropRB = (cropRight << 16) | cropBottom;
    const uint32_t fps = (cfg.fps >= 1u && cfg.fps <= 120u) ? cfg.fps : 30u;
    const uint32_t bitrate = cfg.bitrate < 250000u ? 250000u : (cfg.bitrate > 160000000u ? 160000000u : cfg.bitrate);
    const uint32_t gop = cfg.gop > 0u ? (cfg.gop - 1u) : 59u;
    const uint32_t profile = (cfg.codec == Codec::Avc) ? 4u : 0u; // AVC High / HEVC Main
    const uint32_t level = (uint64_t(w) * uint64_t(h) > 1920ull * 1088ull) ? 15u : 12u; // L5.1 or L4.1
    const uint32_t subOut[4] = {2u, 0x03000162u, 0x0300016cu, 0x03000174u};

    if (prop(0x03000100u, uint32_t(cfg.codec), 0u, 9u) ||
        prop(0x0300010au, 2u, 0u, 1u) ||
        prop(0x0300010bu, 2u, 0u, 1u) ||
        prop(0x03000101u, 1u, 1u, 9u) || // HFI_COLOR_FMT_NV12 linear
        prop(0x03000178u, res, 1u, 1u) || // HFI_PROP_RAW_RESOLUTION
        pairProp(0x03000105u, 0u, cropRB, 1u) ||
        pairProp(0x03000104u, (yStr << 16) | yScan, (yStr << 16) | uvScan, 1u) ||
        prop(0x03000103u, res, 2u, 1u) || // HFI_PROP_BITSTREAM_RESOLUTION
        pairProp(0x03000105u, 0u, cropRB, 2u) ||
        prop(0x03000107u, profile, 2u, 9u) ||
        prop(0x03000108u, level, 2u, 9u) ||
        prop(0x0300012au, 2u, 2u, 9u) || // RC: VBR_CFR
        prop(0x0300013bu, bitrate, 2u, 1u) ||
        prop(0x0300010cu, fps << 16, 2u, 1u) ||
        prop(0x03000146u, gop, 2u, 1u) ||
        prop(0x03000149u, 1u, 2u, 9u) || // PREPEND_SPSPPS_TO_IDR
        tx(CmdSubscribe, 3u, 2u, 11u, subOut, 4u))
      return error;

    const uint32_t intTypes[5] = {session::Persist, session::Bin, session::Comv, session::NonComv, session::Line};
    for (uint32_t t : intTypes) {
      auto *b = layout.find(t, 0u);
      if (!b || queueBuf(*b, 0u, 0u)) return error ? error : fail(kErrHfi);
    }
    for (unsigned i = 0; i < kEncSlots; ++i) {
      auto *db = layout.find(session::Dpb, i);
      if (!db || queueBuf(*db, 0u, 0u)) return error ? error : fail(kErrHfi);
    }
    for (unsigned i = 0; i < kEncSlots; ++i) {
      auto *bs = layout.find(session::Bitstream, i);
      if (!bs || queueBuf(*bs, 0u, 0u)) return error ? error : fail(kErrHfi);
      bsQueued[i] = true;
    }

    if (tx(CmdStart, 3u, 2u, 0u)) return error;
    outputStarted = true;
    if (tx(CmdStart, 3u, 1u, 0u)) return error;
    inputStarted = true;
    const uint32_t qTarget = o.mem.ld(hfi::qhdr(hfi::kCmdq) + hfi::kQWrite);
    return wait([this, qTarget] { return o.mem.ld(hfi::qhdr(hfi::kCmdq) + hfi::kQRead) == qTarget; });
  }

  int submit(const uint8_t *yPlane, uint32_t yStride, const uint8_t *uvPlane, uint32_t uvStride,
             uint32_t w, uint32_t h, uint64_t token, bool forceKey)
  {
    if (!inputStarted || cleanup || error || !yPlane || !uvPlane || w != cfg.width || h != cfg.height) return -22;
    if (paused) {
      const uint32_t cause = CmdDrain;
      if (tx(CmdResume, 3u, 1u, 1u, &cause, 1u) || tx(CmdResume, 3u, 2u, 1u, &cause, 1u))
        return error;
      paused = draining = drainAck = lastSeen = false;
      for (unsigned i = 0; i < kEncSlots; ++i) {
        auto *bs = layout.find(session::Bitstream, i);
        if (bs && !bs->queued && !bsQueued[i] && queueBuf(*bs, 0u, 0u) == 0) bsQueued[i] = true;
      }
    }
    int freeIdx = -1;
    for (unsigned i = 0; i < kEncSlots; ++i)
      if (!rawOwned[i]) { freeIdx = int(i); break; }
    if (freeIdx < 0) return 1; // back-pressure
    auto *rb = layout.find(session::Raw, unsigned(freeIdx));
    if (!rb || rb->queued) return fail(kErrHfi);

    const uint32_t dstStride = session::nv12Stride(session::alignUp(w, 16u));
    const uint32_t dstUvOff = session::nv12UvOffset(session::alignUp(w, 16u), session::alignUp(h, 16u));
    uint8_t *dstY = const_cast<uint8_t *>(o.dma.arena) + rb->off;
    uint8_t *dstUv = dstY + dstUvOff;
    for (uint32_t y = 0; y < h; ++y) memcpy(dstY + uint64_t(y) * dstStride, yPlane + uint64_t(y) * yStride, w);
    const uint32_t uvRows = (h + 1u) / 2u;
    for (uint32_t y = 0; y < uvRows; ++y) memcpy(dstUv + uint64_t(y) * dstStride, uvPlane + uint64_t(y) * uvStride, w);
    const uint32_t filled = session::nv12Bytes(session::alignUp(w, 16u), session::alignUp(h, 16u));
    if (filled > rb->capacity) return fail(kErrHfi);
    cleanDmaRangeIfNonCoherent(o.hw, dstY, filled);
    o.hw.barrier();

    if (forceKey && prop(0x03000145u, 1u, 1u, 9u)) return error;
    rawOwned[freeIdx] = true;
    ++submitted;
    deadline = o.hw.nowUs() + 5000000ull;
    rb->size = filled;
    const int rc = queueBuf(*rb, filled, token);
    if (rc) rawOwned[freeIdx] = false;
    return rc;
  }

  bool popOutput(Output &out)
  {
    if (!outCount) return false;
    out = outputs[outHead];
    outHead = (outHead + 1u) % kEncSlots;
    --outCount;
    return true;
  }

  int releaseOutput(unsigned index)
  {
    if (index >= kEncSlots) return -22;
    auto *bs = layout.find(session::Bitstream, index);
    if (!bs || bs->queued || bsQueued[index]) return -22;
    if (!cleanup && !(drainAck && lastSeen)) {
      const int rc = queueBuf(*bs, 0u, 0u);
      if (rc) return rc;
      bsQueued[index] = true;
    }
    return 0;
  }

  int beginDrain()
  {
    if (error || cleanup) return -22;
    if (paused || draining) return 0;
    draining = true; drainAck = lastSeen = false;
    deadline = o.hw.nowUs() + 5000000ull;
    return tx(CmdDrain, 7u, 1u, 0u);
  }
  bool inputsEmpty() const
  {
    for (bool owned : rawOwned) if (owned) return false;
    return true;
  }
  bool drainDone()
  {
    if (paused) return true;
    if (draining && drainAck && lastSeen && inputsEmpty() && !outCount) {
      draining = false; paused = true; return true;
    }
    return false;
  }

  int receive(const uint32_t *b, uint32_t bytes)
  {
    if (bytes < 64u || b[0] != bytes || b[1] != sessionId || closed) return 0;
    lastPicture = 0;
    const uint32_t before = uint32_t(error != 0);
    for (unsigned at = 32u; at < bytes; at += b[at / 4u]) {
      const uint32_t *p = b + at / 4u;
      if (p[0] < 32u || (p[0] & 3u) || at + p[0] > bytes) return fail(kErrHfi);
      const uint32_t type = p[1], flags = p[2], port = p[4];
      if ((flags & 8u) || (flags & 4u) || (type > 0x04000000u && type < 0x04ffffffu) || (type > 0x05000000u && type < 0x05ffffffu))
        fail(kErrHfi);
      if (type == 0x03000162u && port == 2u && p[0] >= 36u) lastPicture = p[8];
      if (type == 0x06000006u && draining) lastSeen = true;
      if (type == CmdDrain && draining && port == 1u && (flags & 1u)) drainAck = true;
      if (type == CmdStop && stopPending == port && (flags & 1u)) {
        if (port == 1u) stopInDone = true;
        else if (port == 2u) stopOutDone = true;
        stopPending = 0;
      }
      if (type == CmdClose && !(flags & 4u) && (flags & 1u)) closed = true;
      if (type == CmdBuffers && p[0] >= 96u) {
        const uint32_t *v = p + 8u;
        auto *buf = layout.find(v[0], v[1]);
        if (!buf) continue;
        buf->queued = false;
        if (v[0] == session::Raw && v[1] < kEncSlots) {
          rawOwned[v[1]] = false;
        } else if (v[0] == session::Bitstream && v[1] < kEncSlots) {
          bsQueued[v[1]] = false;
          if (v[10] & 0x10000000u) lastSeen = true;
          if (v[7] > 0u && !cleanup) {
            if (outCount == kEncSlots) { fail(kErrHfi); continue; }
            if (v[7] <= buf->capacity)
              cleanDmaRangeIfNonCoherent(o.hw, const_cast<const uint8_t *>(o.dma.arena) + buf->off, v[7]);
            const uint64_t tok = uint64_t(v[8]) | (uint64_t(v[9]) << 32);
            outputs[(outHead + outCount) % kEncSlots] = {tok, v[1], v[7], lastPicture, (lastPicture & 1u) != 0};
            ++outCount; ++encoded;
          } else if (!(v[10] & 0x10000000u) && !cleanup && !draining && outputStarted) {
            if (queueBuf(*buf, 0u, 0u) == 0) bsQueued[v[1]] = true;
          }
        }
      }
    }
    return error && !before ? error : 0;
  }

  int pump()
  {
    int rc = 0;
    for (unsigned n = 0; n < 64u; ++n) {
      uint32_t bytes = 0;
      const int rd = hfi::read(o.mem, hfi::kMsgq, o.rx, sizeof o.rx, &bytes, [this] { o.hw.barrier(); });
      if (rd == 1) break;
      if (rd) return fail(kErrHfi);
      const int got = receive(o.rx, bytes);
      if (got) rc = got;
    }
    o.drainDebug();
    if (o.ops.rd(kIris + kWrapperIntrStatus) & (1u << 3)) rc = fail(kErrWatchdog);
    const vsmmu::Fault fault = vsmmu::fault(o.plan, o.ops);
    if (fault.fsr & vsmmu::kFsrFaults) rc = fail(kErrFault);
    return rc;
  }

  template <class Done>
  int wait(Done done, unsigned ms = 1000u)
  {
    virq::DeadlineWatchdog wdog;
    wdog.begin(o.hw.nowUs(), ms, virq::hwGen(o.hw));
    for (;;) {
      const uint64_t seen = virq::hwGen(o.hw);
      const int rc = pump();
      if (rc && !cleanup) return rc;
      if (done()) return 0;
      const uint64_t now = o.hw.nowUs();
      if (wdog.expired(now)) return fail(kErrHfiTimeout);
      if (virq::hwActive(o.hw)) virq::hwWait(o.hw, seen, wdog.sliceMs(now, true));
      else o.hw.sleepMs(1u);
    }
  }

  int shutdown()
  {
    cleanup = true;
    int rc = 0;
    if (inputStarted) {
      stopPending = 1u;
      if (!tx(CmdStop, 7u, 1u, 0u)) { int w = wait([this] { return stopInDone; }); if (w && !rc) rc = w; }
    }
    if (outputStarted) {
      stopPending = 2u;
      if (!tx(CmdStop, 7u, 2u, 0u)) { int w = wait([this] { return stopOutDone; }); if (w && !rc) rc = w; }
    }
    if (opened) {
      if (!tx(CmdClose, 7u, 0u, 0u)) { int w = wait([this] { return closed; }); if (w && !rc) rc = w; }
    }
    (void)pump();
    return rc;
  }
};

} // namespace encode
} // namespace pianovideo
