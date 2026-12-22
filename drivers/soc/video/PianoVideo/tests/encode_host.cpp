// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for VideoEncode.h: sizing/layout, Annex-B -> AVCC/HVCC + avcC/hvcC,
// QuickTime ImageDescription (=fds) round-trip with vtwire::imageDescription, and CMSampleBuffer (=sbf).
#include <cstdio>
#include <cstring>
#include <vector>
#include "../VideoEncode.h"
#include "../vt/PianoVideoVTWire.h"
#include "../vt/PianoVideoVTContract.h"
#include "../vt/PianoVideoVTEnc.h"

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

static void testVtInventoryAndEncWire()
{
  namespace vte = pianovideo::vtenc;
  using namespace vtwire;

  // 1. Decoder inventory with all 4 codecs (AVC, HEVC, AV1, VP9) fits cleanly in kDecoderReplyBytes (3072).
  {
    Plist p;
    int entries[4] = {};
    unsigned count = 0;
    vte::buildDecoderInventory(p, true, true, entries, count);
    CHECK(count == 4u && p.ok());
    const int list = p.array(entries, count);
    uint8_t buf[vte::kDecoderReplyBytes] = {};
    uint8_t uuid[16] = {};
    Writer w(buf, sizeof buf);
    w.header(cc("decs"), FlagReply, uuid, 7);
    w.plist(cc(",dec"), p, list);
    w.u32(cc(",ver"), 6);
    CHECK(w.ok() && w.size() < vte::kDecoderReplyBytes);
    Param decP;
    CHECK(param(buf, w.size(), cc(",dec"), decP) && decP.type == cc("=pls"));
    vte::BplistReader br;
    CHECK(br.parse(decP.value, decP.size) && br.numObjects <= 160u);
    uint64_t off = 0;
    CHECK(br.objectOffset(br.topObject, off) && (br.data[off] & 0xf0u) == 0xa0u && (br.data[off] & 0x0fu) == 4u);
  }

  // 2. Encoder inventory uses integer FourCC VTCodecType + VTCodecName (macOS 27.3 format).
  {
    Plist p;
    int entries[2] = {
      vte::buildEncoderInventoryEntry(p, false),
      vte::buildEncoderInventoryEntry(p, true),
    };
    const int list = p.array(entries, 2);
    CHECK(p.ok());
    uint8_t buf[vte::kDecoderReplyBytes] = {};
    uint8_t uuid[16] = {};
    Writer w(buf, sizeof buf);
    w.header(cc("encs"), FlagReply, uuid, 8);
    w.plist(cc(",enc"), p, list);
    w.u32(cc(",ver"), 6);
    CHECK(w.ok() && w.size() < 1024u);
    Param encP;
    CHECK(param(buf, w.size(), cc(",enc"), encP) && encP.type == cc("=pls"));
    vte::BplistReader br;
    CHECK(br.parse(encP.value, encP.size));
    uint64_t arrOff = 0;
    CHECK(br.objectOffset(br.topObject, arrOff) && (br.data[arrOff] & 0x0fu) == 2u);
    for (unsigned i = 0; i < 2; ++i) {
      uint64_t dictRef = 0;
      CHECK(br.readRef(arrOff + 1 + i * br.refSize, dictRef));
      bool sawId = false, sawName = false, sawCodecName = false, sawCodecType = false, sawRating = false;
      CHECK(br.forEachDict(dictRef, [&](const char *k, uint64_t vRef) {
        char s[96] = {};
        int64_t iv = 0;
        if (!strcmp(k, "CMClassImplementationID") && br.asString(vRef, s, sizeof s)) {
          sawId = !strcmp(s, i ? vte::kHevcEncoderId : vte::kAvcEncoderId);
        } else if (!strcmp(k, "CMClassImplementationName") && br.asString(vRef, s, sizeof s)) {
          sawName = (s[0] != '\0');
        } else if (!strcmp(k, "VTCodecName") && br.asString(vRef, s, sizeof s)) {
          sawCodecName = !strcmp(s, i ? "HEVC" : "H.264");
        } else if (!strcmp(k, "VTCodecType") && br.asNumber(vRef, iv)) {
          sawCodecType = (uint32_t(iv) == cc(i ? "hvc1" : "avc1"));
        } else if (!strcmp(k, "VTRating") && br.asNumber(vRef, iv)) {
          sawRating = (iv == 400);
        }
        return true;
      }));
      CHECK(sawId && sawName && sawCodecName && sawCodecType && sawRating);
    }
  }

  // 3. +enc matching accepts ,cid only, ,cod only, or matching pair, and rejects conflicts.
  {
    auto mkOpen = [](const char *cid, uint32_t cod, bool withCod) {
      uint8_t uuid[16] = {};
      std::vector<uint8_t> out(512);
      Writer w(out.data(), uint32_t(out.size()));
      w.header(cc("+enc"), FlagRequest, uuid, 1);
      if (cid) {
        Plist p;
        const int top = p.string(cid);
        w.plist(cc(",cid"), p, top);
      }
      if (withCod) w.s32(cc(",cod"), int32_t(cod));
      out.resize(w.size());
      return out;
    };
    bool isHevc = false;
    uint32_t fc = 0;
    auto m1 = mkOpen(vte::kAvcEncoderId, 0, false);
    CHECK(vte::matchEncOpenCodec(m1.data(), uint32_t(m1.size()), isHevc, fc) && !isHevc && fc == cc("avc1"));
    auto m2 = mkOpen(vte::kHevcEncoderId, 0, false);
    CHECK(vte::matchEncOpenCodec(m2.data(), uint32_t(m2.size()), isHevc, fc) && isHevc && fc == cc("hvc1"));
    auto m3 = mkOpen(nullptr, cc("hev1"), true);
    CHECK(vte::matchEncOpenCodec(m3.data(), uint32_t(m3.size()), isHevc, fc) && isHevc && fc == cc("hev1"));
    auto m4 = mkOpen(vte::kHevcEncoderId, cc("hvc1"), true);
    CHECK(vte::matchEncOpenCodec(m4.data(), uint32_t(m4.size()), isHevc, fc) && isHevc && fc == cc("hvc1"));
    auto mBad1 = mkOpen(vte::kAvcEncoderId, cc("hvc1"), true);
    CHECK(!vte::matchEncOpenCodec(mBad1.data(), uint32_t(mBad1.size()), isHevc, fc));
    auto mBad2 = mkOpen("com.example.other", 0, false);
    CHECK(!vte::matchEncOpenCodec(mBad2.data(), uint32_t(mBad2.size()), isHevc, fc));
  }

  // 4. IEEE754 pure-integer conversion (30.0f / 60.0d / NaN).
  {
    int64_t out = 0;
    CHECK(vte::ieee754ToInt64(0x41f00000u, false, out) && out == 30);
    CHECK(vte::ieee754ToInt64(0x404e000000000000ull, true, out) && out == 60);
    CHECK(!vte::ieee754ToInt64(0x7fc00000u, false, out));
  }

  // 5. Epba attributes advertise 420v/420f, BytesPerRowAlignment=16, no PlaneAlignment.
  {
    Plist p;
    const int top = vte::buildEpbaAttributes(p, 1920, 1080);
    uint8_t bp[512] = {};
    const uint32_t bn = p.write(top, bp, sizeof bp);
    CHECK(bn > 40u);
    vte::BplistReader br;
    CHECK(br.parse(bp, bn));
    bool sawAlign = false, sawPlaneAlign = false;
    br.forEachDict(br.topObject, [&](const char *k, uint64_t vRef) {
      int64_t iv = 0;
      if (!strcmp(k, "BytesPerRowAlignment") && br.asNumber(vRef, iv)) sawAlign = (iv == 16);
      if (!strcmp(k, "PlaneAlignment")) sawPlaneAlign = true;
      return true;
    });
    CHECK(sawAlign && !sawPlaneAlign);
  }

  // 6. Efds carries ,ext (=pls) with FormatName and SampleDescriptionExtensionAtoms.
  {
    Plist p;
    uint8_t uuid[16] = {1, 2, 3, 4}, cfg[12] = {1, 100, 0, 41, 0xff, 0xe1, 0, 2, 0x67, 0x64, 1, 0};
    uint8_t msg[1024] = {};
    const uint32_t mn = vte::buildEfdsMessage(p, uuid, 42, 1920, 1080, false, cfg, sizeof cfg, msg, sizeof msg);
    CHECK(mn > HeaderBytes && pianovideo::vtcontract::message(msg, mn));
    Param extP;
    CHECK(param(msg, mn, cc(",ext"), extP) && extP.type == cc("=pls"));
    vte::BplistReader br;
    CHECK(br.parse(extP.value, extP.size));
    bool sawFmtName = false, sawAtoms = false;
    br.forEachDict(br.topObject, [&](const char *k, uint64_t vRef) {
      char s[32] = {};
      if (!strcmp(k, "FormatName") && br.asString(vRef, s, sizeof s)) sawFmtName = !strcmp(s, "H.264");
      if (!strcmp(k, "SampleDescriptionExtensionAtoms")) sawAtoms = true;
      return true;
    });
    CHECK(sawFmtName && sawAtoms);
  }

  // 7. buildSampleBufferV2 + emitEemtFragmented round-trip across 16 KiB chunks.
  {
    std::vector<uint8_t> avcc(40000, 0x5a);
    uint8_t cfg[8] = {1, 0x64, 0x00, 0x28, 0xff, 0xe1, 0, 0};
    std::vector<uint8_t> sbf(avcc.size() + 2048);
    const uint32_t sbfLen = vte::buildSampleBufferV2(
        3000, 90000, 3000, 90000, true, false, 3840, 2160,
        cfg, sizeof cfg, avcc.data(), uint32_t(avcc.size()), sbf.data(), uint32_t(sbf.size()));
    CHECK(sbfLen > avcc.size());
    Atom sbuf, opts, stia, sdat, nsmp, ssiz, fdsc, sary;
    CHECK(find(sbf.data(), sbfLen, cc("sbuf"), sbuf));
    CHECK(find(sbuf.body, sbuf.size, cc("opts"), opts) && opts.size == 24);
    CHECK(find(sbuf.body, sbuf.size, cc("stia"), stia) && stia.size == 72);
    CHECK(find(sbuf.body, sbuf.size, cc("sdat"), sdat) && sdat.size == avcc.size());
    CHECK(find(sbuf.body, sbuf.size, cc("nsmp"), nsmp) && nsmp.size == 4);
    CHECK(find(sbuf.body, sbuf.size, cc("ssiz"), ssiz) && ssiz.size == 4);
    CHECK(find(sbuf.body, sbuf.size, cc("fdsc"), fdsc));
    CHECK(find(sbuf.body, sbuf.size, cc("sary"), sary));
    CHECK(!memcmp(stia.body + 48, opts.body, 24)); // dts == pts

    uint8_t uuid[16] = {9, 8, 7, 6};
    uint8_t chunk[vte::kEemtChunkLimit] = {};
    std::vector<uint8_t> reassembled;
    unsigned chunks = 0;
    bool ok = vte::emitEemtFragmented(uuid, 77, 1234, 0, 1, sbf.data(), sbfLen, chunk,
                                      [&](const uint8_t *b, uint32_t n, bool isFinal) {
      Header h;
      if (n > vte::kEemtChunkLimit || !header(b, n, h) || h.type != cc("Eemt")) return false;
      if (isFinal) { if (h.flags != FlagHostRequest || h.request != 77) return false; }
      else { if (h.flags != FlagFragment || h.request != 0) return false; }
      Param sp;
      if (!param(b, n, cc(",sbf"), sp) || sp.type != cc("=sbf")) return false;
      reassembled.insert(reassembled.end(), sp.value, sp.value + sp.size);
      ++chunks;
      return true;
    });
    CHECK(ok && chunks >= 3u && reassembled.size() == sbfLen && !memcmp(reassembled.data(), sbf.data(), sbfLen));
  }
}

int main()
{
  testLayout();
  testAvcAnnexBAndWire();
  testHevcAnnexBAndWire();
  test4KQueueSizingAndBufferReuse();
  testEncoderCacheMaintenanceGating();
  testVtInventoryAndEncWire();
  if (failures) {
    std::printf("PianoVideo encode host tests: %d failed\n", failures);
    return 1;
  }
  std::printf("PianoVideo encode host tests: all passed\n");
  return 0;
}
