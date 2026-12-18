// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan/UBSan verification for multi-session scheduler, dynamic Arena/ZC SMMU slices,
// shared HFI ResponseDispatcher across 8/10-bit AVC/HEVC/AV1/VP9, TP10 scaling, and IOSurface LRU leak accounting.
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>
#include "VideoSession.h"
#include "VideoArena.h"
#include "VideoGeometry.h"
#include "VideoStreamState.h"
#include "VideoSmmu.h"
#include "VideoDecodeControls.h"
#include "vt/PianoVideoVTSurface.h"

namespace {

int gFailures = 0;
#define CHECK(x)                                                               \
  do {                                                                         \
    if (!(x)) {                                                                \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x);                 \
      ++gFailures;                                                             \
    }                                                                          \
  } while (0)

using namespace pianovideo;

stream::SessionBudgetReq makeReq(session::Codec c, uint32_t w, uint32_t h, unsigned bd, unsigned n,
                                 bool direct = true)
{
  const auto plan = geometry::compute({c, w, h, bd, n, direct, 0u});
  CHECK(plan.valid);
  stream::SessionBudgetReq r;
  r.width = plan.codedW;
  r.height = plan.codedH;
  r.codedW = plan.codedW;
  r.codedH = plan.codedH;
  r.wiredBytes = plan.peakWiredBytes;
  r.arenaBytes = plan.arenaSliceBytes;
  r.zcSlotStride = plan.is8K() ? vsmmu::kZcSlotStride8K
                 : (uint64_t(plan.codedW) * uint64_t(plan.codedH) > 1920ull * 1088ull ? vsmmu::kZcSlotStride4K
                                                                                     : vsmmu::kZcSlotStride1080p);
  r.tenBit = plan.tenBit;
  r.directOutput = direct;
  r.is4K = (uint64_t(plan.codedW) * uint64_t(plan.codedH) > 1920ull * 1088ull) && !plan.is8K();
  r.is8K = plan.is8K();
  return r;
}

bool rangesOverlap(uint64_t a0, uint64_t aLen, uint64_t b0, uint64_t bLen)
{
  return a0 < b0 + bLen && b0 < a0 + aLen;
}

void testSchedulerAdmissionAndEviction()
{
  // 1. 1x4K + 2x1080p admitted with non-overlapping Arena slices and ZC windows; 3rd 1080p rejected (-12910).
  {
    stream::SessionScheduler sched;
    const auto req4k = makeReq(session::Codec::Hevc, 3840u, 2160u, 10u, 8u);
    const auto req1080 = makeReq(session::Codec::Av1, 1920u, 1080u, 10u, 8u);
    uint32_t s0 = 0, s1 = 0, s2 = 0, s3 = 0;
    unsigned k0 = 0, k1 = 0, k2 = 0;
    CHECK(sched.admit(req4k, 1000000ull, &s0, &k0) == stream::AdmitError::Ok && sched.start(s0));
    CHECK(sched.admit(req1080, 1000000ull, &s1, &k1) == stream::AdmitError::Ok && sched.start(s1));
    CHECK(sched.admit(req1080, 1000000ull, &s2, &k2) == stream::AdmitError::Ok && sched.start(s2));
    CHECK(sched.activeDecoderCount() == 3u && sched.active4KCount() == 1u);
    CHECK(sched.activePixels() <= geometry::kMultiSessionPixelBudget);
    CHECK(sched.activeWiredBytes() <= geometry::kMultiSessionWiredBudgetBytes);

    // Verify all 3 Arena slices and low ZC windows lie in bounds and never overlap.
    const unsigned idx[3] = {k0, k1, k2};
    for (unsigned a = 0; a < 3; ++a) {
      const auto &sa = sched.slots[idx[a]];
      CHECK(sa.arenaBase >= session::kArenaBase);
      CHECK(uint64_t(sa.arenaBase) + sa.arenaBytes <= uint64_t(session::kArenaBase) + session::kMaxArenaBytes);
      CHECK(sa.zcBase >= vsmmu::kZcMultiLowBase);
      CHECK(uint64_t(sa.zcBase) + sa.zcBytes <= vsmmu::kZcMultiLowEnd);
      for (unsigned b = a + 1; b < 3; ++b) {
        const auto &sb = sched.slots[idx[b]];
        CHECK(!rangesOverlap(sa.arenaBase, sa.arenaBytes, sb.arenaBase, sb.arenaBytes));
        CHECK(!rangesOverlap(sa.zcBase, sa.zcBytes, sb.zcBase, sb.zcBytes));
      }
    }

    // 4th 1080p pushes pixel count (8.29M + 3*2.07M = 14.51M > 13.5M) over budget -> -12910 immediately.
    const auto err = sched.admit(req1080, 1000000ull, &s3);
    CHECK(err == stream::AdmitError::OverBudget && int(err) == -12910);
  }

  // 2. 4x1080p concurrent admitted; 5th 1080p rejected (-12910).
  {
    stream::SessionScheduler sched;
    const auto req1080 = makeReq(session::Codec::Avc, 1920u, 1080u, 8u, 8u);
    uint32_t s[5] = {};
    for (unsigned i = 0; i < 4; ++i) {
      CHECK(sched.admit(req1080, 1000000ull + i * 1000ull, &s[i]) == stream::AdmitError::Ok && sched.start(s[i]));
    }
    CHECK(sched.activeDecoderCount() == 4u);
    CHECK(sched.admit(req1080, 2000000ull, &s[4]) == stream::AdmitError::OverBudget);

    // LRU eviction: busy / non-idle-drained slots must NOT be evicted.
    uint32_t vSid = 0;
    unsigned vSlot = 0;
    CHECK(!sched.findEvictVictim(req1080, 5000000ull, &vSid, &vSlot));

    // Repeated idle probes preserve the idle start. Activity resets it, then
    // repeated probes leave that new interval intact until the 500 ms threshold.
    sched.touch(s[1], 1001000ull, true);
    sched.touch(s[1], 1200000ull, true);
    sched.touch(s[1], 1310000ull, false);
    sched.touch(s[1], 1320000ull, true);
    sched.touch(s[2], 1002000ull, true);
    sched.touch(s[2], 1400000ull, true);
    CHECK(!sched.findEvictVictim(req1080, 1501999ull, &vSid, &vSlot));
    CHECK(sched.findEvictVictim(req1080, 1502000ull, &vSid, &vSlot));
    CHECK(vSid == s[2]);

    // Once the older session is closed, recent activity delays the next eviction.
    CHECK(sched.closing(vSid, false, &vSlot) == 0);
    sched.closed(vSlot, false);
    CHECK(!sched.findEvictVictim(req1080, 1819999ull, &vSid, &vSlot));
    CHECK(sched.findEvictVictim(req1080, 1820000ull, &vSid, &vSlot));
    CHECK(vSid == s[1]);

    // Re-admit 5th 1080p into the slot released above.
    CHECK(sched.admit(req1080, 2000000ull, &s[4]) == stream::AdmitError::Ok && sched.start(s[4]));
    CHECK(sched.activeDecoderCount() == 4u);
  }

  // 3. Dual 4K explicitly rejected with -12910 (pad8pro 874365c1 rule).
  {
    stream::SessionScheduler sched;
    const auto req4k = makeReq(session::Codec::Av1, 3840u, 2160u, 10u, 11u);
    uint32_t s0 = 0, s1 = 0;
    CHECK(sched.admit(req4k, 1000000ull, &s0) == stream::AdmitError::Ok && sched.start(s0));
    const auto errDual4k = sched.admit(req4k, 1000000ull, &s1);
    CHECK(errDual4k == stream::AdmitError::OverBudget && int(errDual4k) == -12910);
  }

  // 4. 8K exclusive & encoder mutual exclusion & quarantine.
  {
    stream::SessionScheduler sched;
    const auto req8k = makeReq(session::Codec::Hevc, 7680u, 4320u, 8u, 8u);
    const auto req1080 = makeReq(session::Codec::Avc, 1920u, 1080u, 8u, 8u);
    uint32_t s8k = 0, sOther = 0, encSid = 0;
    unsigned s8kSlot = 0;
    CHECK(sched.admit(req8k, 1000000ull, &s8k, &s8kSlot) == stream::AdmitError::Ok && sched.start(s8k));
    CHECK(sched.admit(req1080, 1000000ull, &sOther) == stream::AdmitError::OverBudget);
    CHECK(sched.acquireEncoder(&encSid) == int(stream::AdmitError::OverBudget));
    CHECK(sched.closing(s8k, false, &s8kSlot) == 0);
    sched.closed(s8kSlot, false);

    CHECK(sched.acquireEncoder(&encSid) == 0 && sched.startEncoder(encSid));
    CHECK(sched.admit(req1080, 1000000ull, &sOther) == stream::AdmitError::OverBudget);
    CHECK(sched.closingEncoder(encSid, false) == 0);
    sched.closedEncoder(false);

    sched.quarantine();
    CHECK(sched.isQuarantined());
    CHECK(sched.admit(req1080, 1000000ull, &sOther) == stream::AdmitError::Quarantined);
    sched = stream::SessionScheduler{};
    CHECK(sched.admit(req1080, 1000000ull, &sOther) == stream::AdmitError::Ok);
  }
}

void testSmmuSlicesAndMuyuHoles()
{
  const unsigned tablePages = vsmmu::kMaxSessionTablePages;
  std::vector<uint64_t> words(tablePages * 512u, 0);
  std::vector<uint64_t> uc(vsmmu::kUcPages);
  std::vector<uint64_t> tablePas(tablePages);
  for (unsigned i = 0; i < vsmmu::kUcPages; ++i)
    uc[i] = 0x8d0000000ull + uint64_t(i) * 4096ull;
  for (unsigned i = 0; i < tablePages; ++i)
    tablePas[i] = 0x8e0000000ull + uint64_t(i) * 4096ull;

  vsmmu::Tables t{words.data(), tablePas[0], tablePages, tablePas.data()};
  const uint64_t scratchPa = 0x8e8000000ull;
  CHECK(vsmmu::build(t, uc.data(), unsigned(uc.size()), scratchPa));

  // Build two non-overlapping 64 MiB Arena slices on the shared page table + distinct low ZC windows.
  session::Layout l0, l1;
  CHECK(l0.init() && l0.setBase(session::kArenaBase, session::kArenaBytes));
  CHECK(l1.init() && l1.setBase(session::kArenaBase + session::kArenaBytes, session::kArenaBytes));
  std::vector<uint64_t> p0(session::kArenaPages), p1(session::kArenaPages);
  for (unsigned i = 0; i < session::kArenaPages; ++i) {
    p0[i] = 0x900000000ull + uint64_t(i) * 4096ull;
    p1[i] = 0x920000000ull + uint64_t(i) * 4096ull;
  }
  unsigned nextPage = vsmmu::kTablePages;
  CHECK(session::mapArenaSlice(t, nextPage, l0, p0.data()));
  CHECK(session::mapArenaSlice(t, nextPage, l1, p1.data()));
  CHECK(vsmmu::walk(t, l0.buf[0].iova()) == p0[l0.buf[0].off / 4096u]);
  CHECK(vsmmu::walk(t, l1.buf[0].iova()) == p1[l1.buf[0].off / 4096u]);

  // Distinct low ZC windows (16 pages each) must not interfere when rewritten/restored.
  uint64_t zcP0[4], zcP1[4];
  for (unsigned i = 0; i < 4; ++i) {
    zcP0[i] = 0x940000000ull + i * 4096ull;
    zcP1[i] = 0x950000000ull + i * 4096ull;
  }
  const uint32_t zcBase0 = vsmmu::zcWindowSlotIova(vsmmu::kZcMultiLowBase, vsmmu::kZcSlotStride1080p, 0);
  const uint32_t zcBase1 = vsmmu::zcWindowSlotIova(vsmmu::kZcMultiLowBase + 16u * vsmmu::kZcSlotStride1080p,
                                                  vsmmu::kZcSlotStride1080p, 0);
  CHECK(vsmmu::rewriteL3Leaves(t, nextPage, zcBase0, zcP0, 4u));
  CHECK(vsmmu::rewriteL3Leaves(t, nextPage, zcBase1, zcP1, 4u));
  CHECK(vsmmu::walk(t, zcBase0) == zcP0[0]);
  CHECK(vsmmu::walk(t, zcBase1) == zcP1[0]);
  CHECK(vsmmu::restoreL3Leaves(t, zcBase0, 4u, nullptr));
  CHECK(vsmmu::walk(t, zcBase0) == 0ull);
  CHECK(vsmmu::walk(t, zcBase1) == zcP1[0]);
  CHECK(vsmmu::restoreL3Leaves(t, zcBase1, 4u, nullptr));

  // Unmapping slice 0 must leave slice 1 L3 entries intact.
  CHECK(session::unmapArenaSlice(t, l0));
  CHECK(vsmmu::walk(t, l0.buf[0].iova()) == 0ull);
  CHECK(vsmmu::walk(t, l1.buf[0].iova()) == p1[l1.buf[0].off / 4096u]);

  // Verify muyu's 3 high-RAM non-granted holes are strictly rejected by mapArenaSlice.
  const uint64_t holes[3] = {0x800000000ull, 0x87b700000ull, 0x8be400000ull};
  for (uint64_t hole : holes) {
    CHECK(!isXnuDramPage(hole));
    const uint64_t saved = p1[0];
    p1[0] = hole;
    CHECK(!session::mapArenaSlice(t, nextPage, l1, p1.data()));
    p1[0] = saved;
  }
}

struct SharedMultiPeer {
  struct Hw {
    uint64_t clock = 1000000ull;
    void barrier() {}
    void stage(int, const char *) {}
    void sleepMs(unsigned ms) { clock += uint64_t(ms) * 1000ull; }
    uint64_t nowUs() { return clock; }
    void note(const char *, ...) {}
    void hashActive(const volatile uint8_t *, char h[65]) { std::memset(h, '0', 64); h[64] = 0; }
    void hashActive(const volatile uint8_t *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, char h[65]) {
      std::memset(h, '0', 64); h[64] = 0;
    }
  } hw;
  struct Ops {
    uint32_t rd(uint64_t) { return 0u; }
  } ops;
  vsmmu::Plan plan;
  hfi::Mem mem;
  hfi::Ids ids;
  uint32_t tx[hfi::kBufferWords] = {}, rx[hfi::kBufferWords] = {};
  struct { volatile uint8_t *arena = nullptr; } dma;
  struct { uint32_t fsr = 0; } rep;
  unsigned watchdogSamples = 0, watchdogSeen = 0, rxEvents = 0;

  struct CapturedProps {
    uint32_t colorFmt = 0;
    uint32_t strideScan[2] = {};
    uint32_t ubwcQuad[4] = {};
    bool hasUbwcQuad = false;
    uint32_t stage = 0;
    uint32_t pipe = 0;
    uint32_t av1ComvCount = 0;
    bool sawSignalColorInfo = false;
    uint32_t persistCap = 0;
    std::vector<uint32_t> scratchTypes;
    bool opened = false;
  };
  CapturedProps cap[stream::kMaxDecoderSlots];
  std::vector<uint32_t> uc;

  SharedMultiPeer() : uc(kUcBytes / 4u) {
    mem.uc = uc.data();
    hfi::initQueues(mem);
    plan.bank = 3;
    plan.pages = vsmmu::kMaxSessionTablePages;
  }

  static int findSlot(uint32_t sid) {
    return (sid >= 0x56360001u && sid <= 0x56360004u) ? int(sid - 0x56360001u) : -1;
  }
  void packetTrace(const char *, unsigned, const uint32_t *, unsigned) {}
  void drainDebug() {}
  int send(unsigned bytes, const char *) {
    CHECK(hfi::write(mem, hfi::kCmdq, tx, bytes, [] {}) == 0);
    uint32_t data[hfi::kBufferWords] = {}, sz = 0;
    CHECK(hfi::read(mem, hfi::kCmdq, data, sizeof data, &sz, [] {}) == 0);
    const uint32_t *p = data + 8;
    const uint32_t type = p[1];
    int idx = (type == 0x01000003u) ? findSlot(p[8]) : findSlot(data[1]);
    CHECK(idx >= 0 && idx < int(stream::kMaxDecoderSlots));
    auto &c = cap[idx];
    if (type == 0x01000003u) c.opened = true;
    else if (type == 0x03000101u) c.colorFmt = p[8];
    else if (type == 0x03000104u && p[0] >= 40) { c.strideScan[0] = p[8]; c.strideScan[1] = p[9]; }
    else if (type == 0x03000190u && p[0] >= 48) {
      c.hasUbwcQuad = true;
      for (int k = 0; k < 4; ++k) c.ubwcQuad[k] = p[8 + k];
    }
    else if (type == 0x0300010au) c.stage = p[8];
    else if (type == 0x0300010bu) c.pipe = p[8];
    else if (type == 0x03000193u) c.av1ComvCount = p[8];
    else if (type == 0x03000155u) c.sawSignalColorInfo = true;
    else if (type == 0x01000009u && (p[2] & 1u) == 0u) {
      if (p[8] == session::Persist) c.persistCap = p[13];
      if (p[8] == session::Bin || p[8] == session::Comv || p[8] == session::NonComv ||
          p[8] == session::Line || p[8] == session::Partial)
        c.scratchTypes.push_back(p[8]);
    }
    return 0;
  }
};

std::vector<uint32_t> makePkt(uint32_t type, uint32_t flags, uint32_t port, const std::vector<uint32_t> &payload = {})
{
  std::vector<uint32_t> p = {uint32_t(32 + 4 * payload.size()), type, flags, uint32_t(payload.size() ? 1 : 0), port, 0xaaaa, 0, 0};
  p.insert(p.end(), payload.begin(), payload.end());
  return p;
}

void pushMsg(hfi::Mem &mem, uint32_t sid, const std::vector<std::vector<uint32_t>> &pkts)
{
  std::vector<uint32_t> b = {32, sid, 0xbbbb, 0, 0, 0, 0, uint32_t(pkts.size())};
  for (const auto &p : pkts) b.insert(b.end(), p.begin(), p.end());
  b[0] = uint32_t(4 * b.size());
  CHECK(hfi::write(mem, hfi::kMsgq, b.data(), b[0], [] {}) == 0);
}

void testSharedDispatcherAndHfiProperties()
{
  auto peer = std::make_unique<SharedMultiPeer>();
  session::ResponseDispatcher<SharedMultiPeer> disp;
  unsigned wakeCount = 0;
  disp.wakeFn = [](void *ctx) { ++(*static_cast<unsigned *>(ctx)); };
  disp.wakeCtx = &wakeCount;

  // Allocate small 16 MiB layouts (enough metadata for open + initial props, while using real 10-bit/VP9/AV1 PSC paths).
  std::vector<uint8_t> arena0(32u << 20, 0), arena1(32u << 20, 0), arena2(32u << 20, 0);
  session::Layout l0, l1, l2;
  CHECK(l0.init(session::Codec::Hevc, 1920u, 1080u, 8u, 0, 0, true, true));
  CHECK(l1.init(session::Codec::Av1, 1920u, 1080u, 11u, 0, 0, true, true));
  CHECK(l2.init(session::Codec::Vp9, 1920u, 1080u, 8u, 0, 0, true, true));
  const uint32_t ap0 = session::alignUp(l0.arenaBytes, 2u << 20);
  const uint32_t ap1 = session::alignUp(l1.arenaBytes, 2u << 20);
  const uint32_t ap2 = session::alignUp(l2.arenaBytes, 2u << 20);
  CHECK(l0.setBase(session::kArenaBase, ap0));
  CHECK(l1.setBase(session::kArenaBase + ap0, ap1));
  CHECK(l2.setBase(session::kArenaBase + ap0 + ap1, ap2));

  auto s0 = std::make_unique<session::SelfTest<SharedMultiPeer>>(*peer, l0);
  auto s1 = std::make_unique<session::SelfTest<SharedMultiPeer>>(*peer, l1);
  auto s2 = std::make_unique<session::SelfTest<SharedMultiPeer>>(*peer, l2);
  s0->sessionId = 0x56360001u; s0->dmaArena = arena0.data();
  s1->sessionId = 0x56360002u; s1->dmaArena = arena1.data();
  s2->sessionId = 0x56360003u; s2->dmaArena = arena2.data();
  s0->codec = session::Codec::Hevc; s0->expectedBitDepth = 10u; s0->expectedCodedW = 1920u; s0->expectedCodedH = 1080u;
  s1->codec = session::Codec::Av1;  s1->expectedBitDepth = 10u; s1->expectedCodedW = 1920u; s1->expectedCodedH = 1080u;
  s2->codec = session::Codec::Vp9;  s2->expectedBitDepth = 10u; s2->expectedCodedW = 1920u; s2->expectedCodedH = 1080u;

  bool s0Reclaimed = false;
  s0->scratch0ReclaimCtx = &s0Reclaimed;
  s0->scratch0ReclaimFn = [](void *ctx) { *static_cast<bool *>(ctx) = true; return true; };

  CHECK(disp.attach(0, *s0) && disp.attach(1, *s1) && disp.attach(2, *s2));

  // Verify initial OPEN + properties for each session (VP9 must omit 0x03000155 and use 2 scratch buffers + 9268992 Persist).
  CHECK(s0->psc.n == 4u && s1->psc.n == 4u);
  s0->psc.n = 8u; s1->psc.n = 11u; s2->psc.n = 8u;
  CHECK(s0->tx(session::Open, 3, 0, 1, &s0->sessionId, 1, true) == 0);
  CHECK(s0->property(0x0300010a, session::decoderStage(1920u, 1080u), 0) == 0);
  CHECK(s0->property(0x0300010b, kVppPipes, 0) == 0);
  CHECK(peer->cap[0].opened && peer->cap[0].stage == 2u && peer->cap[0].pipe == 2u);
  CHECK(session::decoderStage(640u, 360u) == 1u && session::decoderStage(1920u, 1080u) == 2u);

  CHECK(s1->tx(session::Open, 3, 0, 1, &s1->sessionId, 1, true) == 0);
  CHECK(s1->property(0x03000101, 3u, 2, 9) == 0); // P010 = 3
  CHECK(s1->pair(0x03000104, ((session::p010Stride(1920u) / 2u) << 16) | 1088u,
                             ((session::p010Stride(1920u) / 2u) << 16) | 544u, 2) == 0);
  {
    const uint32_t tp10W = session::irisTp10Width(1920u);
    const uint32_t uStride = session::alignUp(tp10W * 4u / 3u, 256u);
    const uint32_t ubwc[4] = {(uStride << 16) | 1088u, (uStride << 16) | 544u, (64u << 16) | 272u, (64u << 16) | 144u};
    CHECK(s1->quad(0x03000190, ubwc, 2) == 0);
    CHECK(s1->property(0x03000193, 11u, 1) == 0);
  }
  CHECK(peer->cap[1].colorFmt == 3u);
  CHECK((peer->cap[1].strideScan[0] >> 16) == 1920u); // pixel stride, NOT 3840 byte stride
  CHECK(peer->cap[1].hasUbwcQuad && peer->cap[1].av1ComvCount == 11u);

  // Verify VP9 persist size + only 2 scratch buffers (Bin + Line) in Layout and omission of 0x03000155.
  CHECK(session::persistBytes(session::Codec::Vp9, 1920u, 1080u) == 9268992u);
  CHECK(session::persistBytes(session::Codec::Av1, 1920u, 1080u) == 1865728u);
  unsigned vp9ScratchSet0 = 0;
  for (unsigned i = 0; i < l2.used; ++i)
    if (l2.buf[i].port == 1 && l2.buf[i].index == 0 && l2.buf[i].type != session::Bitstream) ++vp9ScratchSet0;
  CHECK(vp9ScratchSet0 == 2u);
  CHECK(!peer->cap[2].sawSignalColorInfo);

  // Session-local error routed via slot 0 pump must fault ONLY slot 1 and wake Peer while returning 0 from slot 0 pump!
  pushMsg(peer->mem, s1->sessionId, {makePkt(0x04000001u, 4u, 1u)});
  CHECK(s0->pump() == 0);
  CHECK(s0->r.error == 0 && s2->r.error == 0 && s1->r.error == kErrHfi && wakeCount == 1u);

  // Stale packet for closed/detached slot 2 must drop silently (rc == 0) unless core-global system error.
  s2->r.closed = true;
  disp.detach(*s2);
  pushMsg(peer->mem, s2->sessionId, {makePkt(0x01000005u, 1u, 1u)});
  CHECK(s0->pump() == 0);

  // Core-global system error on stale/unmatched session must propagate kErrSysError.
  pushMsg(peer->mem, s2->sessionId, {makePkt(0x05000001u, 8u, 0u)});
  CHECK(s0->pump() == kErrSysError);

  disp.detach(*s0);
  disp.detach(*s1);
  // Exercise scratch0ReclaimFn callback contract directly.
  CHECK(s0->scratch0ReclaimFn(s0->scratch0ReclaimCtx) && s0Reclaimed);
}

void testIrisTp10AndAv1Capacity()
{
  // pad8pro aa16d12a: bitwise ALIGN(192) is non-monotonic around 1984 vs 2048.
  CHECK(session::irisTp10Width(1984u) == 2112u);
  CHECK(session::irisTp10Width(2048u) == 2048u);
  CHECK(session::irisTp10WidestWidth(2048u) >= session::irisTp10Width(1984u));
  CHECK(session::partialBytesFor(session::Codec::Av1, 2048u, 1080u, true) >=
        session::partialBytesFor(session::Codec::Av1, 1984u, 1080u, false));
  CHECK(session::partialBytesFor(session::Codec::Vp9, 3840u, 2160u, true) == 0u);
  // 4K AV1 Main10 N=11 fits within 448 MiB Direct Output cap thanks to Persist=1865728 + exact COMV.
  const auto pAv1_4k = geometry::compute({session::Codec::Av1, 3840u, 2160u, 10u, 11u, true, 0u});
  CHECK(pAv1_4k.valid && pAv1_4k.dpbCount == 11u && pAv1_4k.peakWiredBytes <= geometry::kMuyuDirectSessionCapBytes);
}

void testVtSurfaceLruLifecycle()
{
  vtsurface::LruCache<16u> cache;
  cache.ensureRootOpen();

  // Simulate 1000 frames churning across 64 surface IDs, pinning busy ZC slots + testing stale ID reuse.
  int busySlot = -1;
  auto unmapFn = [](unsigned) { return true; };
  auto isBusyFn = [&](unsigned idx) { return int(idx) == busySlot; };

  for (uint32_t frame = 0; frame < 1000u; ++frame) {
    const uint32_t sid = 1000u + ((frame < 500u) ? (frame % 24u) : (frame % 12u));
    const uint64_t handleKey = 0x100000ull + sid;
    const uint64_t memKey = (frame < 500u || (frame % 36u < 12u)) ? (0x2000000ull + sid) : (0x9000000ull + frame);
    const int hit = cache.findHit(sid, handleKey, memKey, 16u << 20);
    if (hit >= 0) {
      busySlot = hit;
      continue;
    }
    const int idx = cache.insert(sid, handleKey, memKey, 16u << 20, busySlot, unmapFn, isBusyFn);
    CHECK(idx >= 0 && idx != busySlot);
    cache.markZcMapped(unsigned(idx));
    busySlot = idx;
    // Confirm busy slot is never evicted while marked busy.
    CHECK(cache.slots[busySlot].occupied);
  }

  CHECK(cache.acct.busySkips > 0u);
  CHECK(cache.acct.staleEvicts > 0u);
  cache.closeAll(true, unmapFn);
  cache.closeRoot();
  CHECK(cache.acct.balanced());
  CHECK(cache.acct.rootOpens == cache.acct.rootCloses);
  CHECK(cache.acct.surfRetains == cache.acct.surfReleases);
  CHECK(cache.acct.memPrepares == cache.acct.memCompletes);
  CHECK(cache.acct.mapsCreated == cache.acct.mapsReleased);
  CHECK(cache.acct.zcMaps == cache.acct.zcUnmaps);
}

}  // namespace

int main()
{
  testSchedulerAdmissionAndEviction();
  testSmmuSlicesAndMuyuHoles();
  testSharedDispatcherAndHfiProperties();
  testIrisTp10AndAv1Capacity();
  testVtSurfaceLruLifecycle();
  if (gFailures) {
    std::printf("PianoVideo multi-session host tests: %d failed\n", gFailures);
    return 1;
  }
  std::printf("PianoVideo multi-session host tests: all passed\n");
  return 0;
}
