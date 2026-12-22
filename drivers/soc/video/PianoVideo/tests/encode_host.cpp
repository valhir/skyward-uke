// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for VideoEncode.h: sizing/layout, Annex-B -> AVCC/HVCC + avcC/hvcC,
// QuickTime ImageDescription (=fds) round-trip with vtwire::imageDescription, and CMSampleBuffer (=sbf).
#include <cstdio>
#include <cstring>
#include <vector>
#include "../VideoEncode.h"
#include "../vt/PianoVideoVTWire.h"
#include "../vt/PianoVideoVTContract.h"

static int failures = 0;
#define CHECK(x) do { if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); ++failures; } } while (0)

static void testLayout()
{
  pianovideo::session::Layout l;
  pianovideo::encode::Config cfg;
  cfg.codec = pianovideo::encode::Codec::Avc;
  cfg.width = 1920;
  cfg.height = 1080;
  CHECK(pianovideo::encode::initEncLayout(l, cfg));
  CHECK(l.find(pianovideo::session::Raw, 0) && l.find(pianovideo::session::Raw, 3));
  CHECK(l.find(pianovideo::session::Bitstream, 0) && l.find(pianovideo::session::Bitstream, 3));
  CHECK(l.find(pianovideo::session::Persist, 0)->capacity == pianovideo::encode::kEncArpBytes);
  CHECK(l.find(pianovideo::session::Bin, 0) && l.find(pianovideo::session::Comv, 0) &&
        l.find(pianovideo::session::NonComv, 0) && l.find(pianovideo::session::Line, 0) &&
        l.find(pianovideo::session::Dpb, 3));
  CHECK(l.arenaBytes <= pianovideo::session::kMaxArenaBytes);

  cfg.width = 64; // below 128 minimum
  CHECK(!pianovideo::encode::initEncLayout(l, cfg));
}

static void testAvcAnnexBAndWire()
{
  // Synthetic Annex-B IDR: start4 + SPS(7) + start4 + PPS(8) + start3 + IDR(5)
  const uint8_t annexB[] = {
      0x00, 0x00, 0x00, 0x01, 0x67, 0x64, 0x00, 0x28, 0xac, 0xd9, // SPS
      0x00, 0x00, 0x00, 0x01, 0x68, 0xeb, 0xe3, 0xcb,             // PPS
      0x00, 0x00, 0x01,       0x65, 0x88, 0x84, 0x21, 0xa0        // IDR
  };
  uint8_t avcc[256] = {}, cfg[256] = {};
  uint32_t avccLen = 0, cfgLen = 0;
  bool isKey = false;
  CHECK(pianovideo::encode::convertAnnexB(pianovideo::encode::Codec::Avc, annexB, sizeof annexB,
                                          avcc, sizeof avcc, avccLen, cfg, sizeof cfg, cfgLen, isKey));
  CHECK(isKey);
  CHECK(avccLen == 4u + 5u);
  CHECK(vtwire::be32(avcc) == 5u && avcc[4] == 0x65u);
  CHECK(cfgLen > 8u && cfg[0] == 1u && cfg[1] == 0x64u && cfg[2] == 0x00u && cfg[3] == 0x28u);

  uint8_t desc[256] = {};
  const uint32_t dlen = pianovideo::encode::buildImageDescription(
      pianovideo::encode::Codec::Avc, 1920, 1080, cfg, cfgLen, desc, sizeof desc);
  CHECK(dlen == 86u + 8u + cfgLen);
  vtwire::ImageDescription parsed;
  CHECK(vtwire::imageDescription(desc, dlen, parsed));
  CHECK(parsed.codec == vtwire::cc("avc1") && parsed.width == 1920 && parsed.height == 1080);
  vtwire::Atom avcAtom;
  CHECK(vtwire::find(parsed.extensions, parsed.extensionsSize, vtwire::cc("avcC"), avcAtom));
  CHECK(avcAtom.size == cfgLen && !memcmp(avcAtom.body, cfg, cfgLen));

  uint8_t sbf[512] = {};
  const uint32_t sbfLen = pianovideo::encode::buildSampleBuffer(3000, 90000, 3000, 90000, true, avcc, avccLen, sbf, sizeof sbf);
  CHECK(sbfLen > 100u);
  vtwire::Atom sbuf, sdat, nsmp, ssiz, stia;
  CHECK(vtwire::find(sbf, sbfLen, vtwire::cc("sbuf"), sbuf));
  CHECK(vtwire::find(sbuf.body, sbuf.size, vtwire::cc("nsmp"), nsmp) && nsmp.size == 4);
  CHECK(vtwire::find(sbuf.body, sbuf.size, vtwire::cc("ssiz"), ssiz) && ssiz.size == 4);
  CHECK(vtwire::find(sbuf.body, sbuf.size, vtwire::cc("stia"), stia) && stia.size == 72);
  CHECK(vtwire::find(sbuf.body, sbuf.size, vtwire::cc("sdat"), sdat) && sdat.size == avccLen && !memcmp(sdat.body, avcc, avccLen));
}

static void testHevcAnnexBAndWire()
{
  const uint8_t annexB[] = {
      0x00, 0x00, 0x00, 0x01, 0x40, 0x01, 0x0c, 0x01, // VPS (32)
      0x00, 0x00, 0x00, 0x01, 0x42, 0x01, 0x01, 0x01, // SPS (33)
      0x00, 0x00, 0x00, 0x01, 0x44, 0x01, 0xc1, 0x72, // PPS (34)
      0x00, 0x00, 0x00, 0x01, 0x26, 0x01, 0xaf, 0x08  // IDR_W_RADL (19)
  };
  uint8_t hvcc[256] = {}, cfg[256] = {};
  uint32_t hvccLen = 0, cfgLen = 0;
  bool isKey = false;
  CHECK(pianovideo::encode::convertAnnexB(pianovideo::encode::Codec::Hevc, annexB, sizeof annexB,
                                          hvcc, sizeof hvcc, hvccLen, cfg, sizeof cfg, cfgLen, isKey));
  CHECK(isKey && hvccLen == 4u + 4u);
  CHECK(cfgLen == 23u + 3u * (5u + 4u));
  CHECK(cfg[0] == 1u && cfg[22] == 3u);

  uint8_t desc[256] = {};
  const uint32_t dlen = pianovideo::encode::buildImageDescription(
      pianovideo::encode::Codec::Hevc, 1280, 720, cfg, cfgLen, desc, sizeof desc);
  vtwire::ImageDescription parsed;
  CHECK(vtwire::imageDescription(desc, dlen, parsed));
  CHECK(parsed.codec == vtwire::cc("hvc1") && parsed.width == 1280 && parsed.height == 720);
  vtwire::Atom hvcAtom;
  CHECK(vtwire::find(parsed.extensions, parsed.extensionsSize, vtwire::cc("hvcC"), hvcAtom));
  CHECK(hvcAtom.size == cfgLen);

  // Portrait 4K & DCI 4K encode layouts + real PTL level extraction into hvcC
  pianovideo::session::Layout lp;
  pianovideo::encode::Config cp;
  cp.codec = pianovideo::encode::Codec::Hevc;
  cp.width = 2160; cp.height = 3840;
  CHECK(pianovideo::encode::initEncLayout(lp, cp));
  cp.width = 4096; cp.height = 2160;
  CHECK(pianovideo::encode::initEncLayout(lp, cp));
  const uint8_t spsFull[] = {
      0x00, 0x00, 0x00, 0x01, 0x40, 0x01, 0x0c, 0x01,
      0x00, 0x00, 0x00, 0x01, 0x42, 0x01, 0x01, 0x01, 0x60, 0x00, 0x00, 0x03, 0x00, 0x90, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00, 153u,
      0x00, 0x00, 0x00, 0x01, 0x44, 0x01, 0xc1, 0x72,
      0x00, 0x00, 0x00, 0x01, 0x26, 0x01, 0xaf, 0x08
  };
  CHECK(pianovideo::encode::convertAnnexB(pianovideo::encode::Codec::Hevc, spsFull, sizeof spsFull,
                                          hvcc, sizeof hvcc, hvccLen, cfg, sizeof cfg, cfgLen, isKey));
  CHECK(cfg[12] == 153u);
}

static void test4KQueueSizingAndBufferReuse()
{
  // 1. Reply queue must be 8 MiB (old 256 KiB silently dropped 4K IDR keyframes).
  namespace vtc = pianovideo::vtcontract;
  CHECK(vtc::kReplyQueueBytes == 8u * 1024u * 1024u);
  CHECK(vtc::kMaxEncSampleBytes >= 4u * 1024u * 1024u);
  const uint32_t idr4K = 3u * 1024u * 1024u; // typical 3 MiB 4K IDR keyframe
  const uint32_t idr4KMsg = vtc::kEncMsgOverheadBytes + vtc::kEncSbfOverheadBytes + idr4K;
  CHECK(!vtc::encReplyFitsQueue(idr4KMsg, 256u * 1024u)); // old 256 KiB queue would drop 4K IDR
  CHECK(vtc::encReplyFitsQueue(idr4KMsg));
  const uint32_t maxMsg = vtc::kEncMsgOverheadBytes + vtc::kEncSbfOverheadBytes + vtc::kMaxEncSampleBytes;
  CHECK(vtc::encReplyFitsQueue(maxMsg));
  CHECK(!vtc::encReplyFitsQueue(vtc::kReplyQueueBytes)); // no framing headroom

  // 2. SPI 174 wait replaces 1000 Hz (1 ms) polling when IRQ is armed; safe fallback when disarmed.
  CHECK(pianovideo::encode::encWaitMs(true) >= 10u);
  CHECK(pianovideo::encode::encWaitMs(false) >= 1u && pianovideo::encode::encWaitMs(false) < pianovideo::encode::encWaitMs(true));

  // 3. ReusableBuffer allocates once across 60 steady frames, grows once for a larger 4K IDR, and releases cleanly.
  struct Pool {
    uint32_t allocCalls = 0, freeCalls = 0;
    uint64_t liveBytes = 0;
  } pool;
  auto allocFn = [&](uint32_t n) -> uint8_t * {
    ++pool.allocCalls;
    pool.liveBytes += n;
    return new uint8_t[n];
  };
  auto freeFn = [&](uint8_t *p, uint32_t n) {
    ++pool.freeCalls;
    pool.liveBytes -= n;
    delete[] p;
  };
  pianovideo::encode::ReusableBuffer rb;
  CHECK(rb.ensure(vtc::kDefaultEncAvccBytes, vtc::kMaxEncSampleBytes, allocFn, freeFn));
  uint8_t *firstPtr = rb.data;
  for (unsigned i = 0; i < 60u; ++i) {
    const uint32_t sz = (i % 30u == 0u) ? (3u << 20) : (128u << 10);
    CHECK(rb.ensure(sz, vtc::kMaxEncSampleBytes, allocFn, freeFn));
    CHECK(rb.data == firstPtr);
  }
  CHECK(rb.allocs == 1u && rb.reuses == 60u && rb.grows == 0u && pool.allocCalls == 1u);
  // Larger 5 MiB 4K IDR grows once and reuses thereafter.
  CHECK(rb.ensure(5u << 20, vtc::kMaxEncSampleBytes, allocFn, freeFn));
  uint8_t *grownPtr = rb.data;
  CHECK(rb.allocs == 2u && rb.grows == 1u && pool.allocCalls == 2u && pool.freeCalls == 1u);
  CHECK(rb.ensure(5u << 20, vtc::kMaxEncSampleBytes, allocFn, freeFn) && rb.data == grownPtr);
  CHECK(rb.reuses == 61u);
  // Over-cap rejected without leaking or clobbering existing buffer.
  CHECK(!rb.ensure(vtc::kMaxEncSampleBytes + 4096u, vtc::kMaxEncSampleBytes, allocFn, freeFn));
  CHECK(rb.data == grownPtr);
  rb.release(freeFn);
  CHECK(rb.data == nullptr && pool.liveBytes == 0u && pool.allocCalls == pool.freeCalls);
}

static void testEncoderCacheMaintenanceGating()
{
  struct CoherentHw {
    uint32_t cleans = 0;
    uint64_t cleanedBytes = 0;
    bool coherent = true;
    bool dmaCoherent() const { return coherent; }
    void cleanToPoc(const void *, uint64_t bytes) { ++cleans; cleanedBytes += bytes; }
  };
  struct LegacyHw {
    uint32_t cleans = 0;
    uint64_t cleanedBytes = 0;
    void cleanToPoc(const void *, uint64_t bytes) { ++cleans; cleanedBytes += bytes; }
  };

  uint8_t dummy[4096] = {};
  CoherentHw ch;
  ch.coherent = true;
  pianovideo::encode::cleanDmaRangeIfNonCoherent(ch, dummy, sizeof dummy);
  CHECK(ch.cleans == 0u && ch.cleanedBytes == 0u); // coherent skips redundant DC CIVAC

  ch.coherent = false;
  pianovideo::encode::cleanDmaRangeIfNonCoherent(ch, dummy, sizeof dummy);
  CHECK(ch.cleans == 1u && ch.cleanedBytes == sizeof dummy); // non-coherent cleans full encoder DMA range

  LegacyHw lh;
  pianovideo::encode::cleanDmaRangeIfNonCoherent(lh, dummy, sizeof dummy);
  CHECK(lh.cleans == 1u && lh.cleanedBytes == sizeof dummy); // unknown coherence cleans conservatively
}

int main()
{
  testLayout();
  testAvcAnnexBAndWire();
  testHevcAnnexBAndWire();
  test4KQueueSizingAndBufferReuse();
  testEncoderCacheMaintenanceGating();
  if (failures) {
    std::printf("PianoVideo encode host tests: %d failed\n", failures);
    return 1;
  }
  std::printf("PianoVideo encode host tests: all passed\n");
  return 0;
}
