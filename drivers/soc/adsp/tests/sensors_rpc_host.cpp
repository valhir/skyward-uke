// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests (ASan + UBSan) for MuyuAdspCore FastRPC reverse file service:
// SensorsPack.c, SensorsLoad.c, SensorsArena.c (with SAR_CHECK), SensorsRpc.c.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

extern "C" {
#include "MuyuSensorsBoard.h"
#include "SensorsArena.h"
#include "SensorsLoad.h"
#include "SensorsPack.h"
#include "SensorsRpc.h"
}

static uint64_t gArenaStart = 0, gArenaEnd = 0;
static int gSarDepth = 0;
extern "C" void sar_enter(void) { gSarDepth++; }
extern "C" void sar_leave(void) { assert(gSarDepth > 0); gSarDepth--; }
extern "C" void sar_access(const volatile void *address, unsigned bytes) {
  const uint64_t p = (uint64_t)(uintptr_t)address;
  assert(gSarDepth > 0);
  assert(bytes == 1 || bytes == 4 || bytes == 8);
  assert((p & (bytes - 1u)) == 0);
  assert(p >= gArenaStart && p + bytes <= gArenaEnd);
}

static uint32_t get32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t get64(const uint8_t *p) {
  return (uint64_t)get32(p) | ((uint64_t)get32(p + 4) << 32);
}
static void put32(uint8_t *p, uint32_t v) {
  for (int i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i));
}

struct MockDsp {
  SsrCore *core = nullptr;
  uint64_t now = 1000;
  std::vector<uint8_t> packBytes;
  std::vector<uint8_t> allocBuf = std::vector<uint8_t>(65536, 0);
  size_t allocOff = 0;
  int tellable = 1;
  int failAllInit2 = 0;
  int failFirstInit2 = 0;
  int attaches = 0;
  int releases = 0;
  int opens = 0;
  int registers = 0;
  int closes = 0;
  int init2s = 0;
  int next2s = 0;
  uint32_t lastFrameCtx = 0;
  bool abortOnOpen = false;
  bool testSink = false;
  uint32_t abortCount = 0;
  std::vector<uint8_t> arena;
  uint64_t arenaPa = 0x99900000ULL;

  static void appendBuf(std::vector<uint8_t> &b, const void *data, uint32_t len) {
    size_t p = b.size();
    b.resize(p + 4, 0);
    put32(b.data() + p, len);
    if (!len) return;
    size_t aligned = (b.size() + 7u) & ~7u;
    b.resize(aligned + len, 0);
    memcpy(b.data() + aligned, data, len);
  }

  static void appendOutLen(std::vector<uint8_t> &b, uint32_t len) {
    size_t p = b.size();
    b.resize(p + 4, 0);
    put32(b.data() + p, len);
  }

  static uint32_t makeSc(uint32_t method, uint32_t inC, uint32_t outC) {
    return (method << 24) | (inC << 16) | (outC << 8);
  }

  static std::vector<uint8_t> makeFopenBlob(const char *path, const char *mode) {
    uint32_t pl = (uint32_t)strlen(path) + 1u;
    uint32_t ml = (uint32_t)strlen(mode) + 1u;
    uint8_t hdr[8];
    put32(hdr, pl);
    put32(hdr + 4, ml);
    std::vector<uint8_t> b;
    appendBuf(b, hdr, 8);
    appendBuf(b, path, pl);
    appendBuf(b, mode, ml);
    appendOutLen(b, 4);
    return b;
  }

  static std::vector<uint8_t> makeFwriteBlob(uint32_t fd, const char *data, uint32_t len) {
    uint8_t hdr[8];
    put32(hdr, fd);
    put32(hdr + 4, len);
    std::vector<uint8_t> b;
    appendBuf(b, hdr, 8);
    appendBuf(b, data, len);
    appendOutLen(b, 8);
    return b;
  }

  static std::vector<uint8_t> makeFcloseBlob(uint32_t fd) {
    uint8_t hdr[4];
    put32(hdr, fd);
    std::vector<uint8_t> b;
    appendBuf(b, hdr, 4);
    return b;
  }

  static std::vector<uint8_t> makeFremoveBlob(const char *path) {
    uint32_t pl = (uint32_t)strlen(path) + 1u;
    uint8_t hdr[4];
    put32(hdr, pl);
    std::vector<uint8_t> b;
    appendBuf(b, hdr, 4);
    appendBuf(b, path, pl);
    return b;
  }

  static void setNextHandleCall(std::vector<uint8_t> &arena, uint32_t handle, uint32_t sc, const std::vector<uint8_t> &blob) {
    memcpy(arena.data() + 0x1000, blob.data(), blob.size());
    put32(arena.data() + 0x800, 0x77);
    put32(arena.data() + 0x804, handle);
    put32(arena.data() + 0x808, sc);
    put32(arena.data() + 0x80c, (uint32_t)blob.size());
  }

  void reply(uint64_t ctx, int32_t rv) {
    uint8_t rsp[12];
    for (int i = 0; i < 8; ++i) rsp[i] = (uint8_t)(ctx >> (8 * i));
    put32(rsp + 8, (uint32_t)rv);
    ssr_core_receive(core, rsp, sizeof(rsp));
  }

  int handleSend(const uint8_t *msg, uint32_t len) {
    assert(len == SSR_MESSAGE);
    const uint64_t ctx = get64(msg + 8);
    const uint32_t handle = get32(msg + 16);
    const uint32_t sc = get32(msg + 20);
    const uint32_t method = (sc >> 24) & 0x1fu;
    const uint64_t addr = get64(msg + 24);
    const uint64_t size = get64(msg + 32);
    assert(size == 0x1000 && (addr >> 32) == PS_CONTEXT_BANK);
    if (handle == 1 && method == 0) {
      attaches++;
      reply(ctx, 0);
      return 0;
    }
    if (handle == 1 && method == 1) {
      releases++;
      reply(ctx, 0);
      return 0;
    }
    if (handle == 0 && method == 0) {
      opens++;
      if (abortOnOpen && abortCount++ == 0) {
        ssr_core_abort(core, "test abort before listen");
        return -1;
      }
      put32(arena.data() + 0x800, 0x42);
      put32(arena.data() + 0x804, 0);
      reply(ctx, 0);
      return 0;
    }
    if (handle == 0x42 && method == 0) {
      registers++;
      reply(ctx, 0);
      return 0;
    }
    if (handle == 0 && method == 1) {
      closes++;
      reply(ctx, 0);
      return 0;
    }
    if (handle == 3 && method == 3) {
      init2s++;
      lastFrameCtx = (uint32_t)ctx;
      if (failAllInit2 || (failFirstInit2 && init2s == 1)) {
        reply(ctx, SSR_EBADPARM);
      } else {
        reply(ctx, 0);
      }
      return 0;
    }
    if (handle == 3 && method == 4) {
      next2s++;
      // Verify first next2 call triggers clean stop once tested
      if (next2s == 1) {
        // Ask remotectl open("apps_std") using SensorsRpc.c packed layout:
        // in0: u32 len=8, pad4, 8 bytes {len(name), len(err)}
        // in1: u32 len=9, pad7, 9 bytes "apps_std\0"
        // out lengths (unaligned right after in1): u32 8, u32 64
        const char *name = "apps_std";
        uint8_t *inBlob = arena.data() + 0x1000;
        memset(inBlob, 0, 64);
        uint32_t p = 0;
        put32(inBlob + p, 8); p = (p + 4 + 7) & ~7u;
        put32(inBlob + p, 9);
        put32(inBlob + p + 4, 64); p += 8;
        put32(inBlob + p, 9); p = (p + 4 + 7) & ~7u;
        memcpy(inBlob + p, name, 9); p += 9;
        put32(inBlob + p, 8); p += 4;
        put32(inBlob + p, 64); p += 4;
        put32(arena.data() + 0x800, 0x77);
        put32(arena.data() + 0x804, 0);
        put32(arena.data() + 0x808, (2u << 16) | (2u << 8)); // remotectl open: m=0, in=2, out=2
        put32(arena.data() + 0x80c, p);
        reply(ctx, 0);
        return 0;
      }
      // After remotectl open("apps_std") answered, verify out blob and stop (or run sink tests)
      if (!testSink) {
        assert(core->result == 0);
        assert(get32(arena.data() + 0x10000 + 8) == 1u); // kLocalStd handle
        ssr_core_abort(core, "done serving");
        reply(ctx, 0);
        return 0;
      }
      const char *dirPath = "/mnt/vendor/persist/sensors/registry/registry/DIR";
      const char *otherPath = "/mnt/vendor/persist/sensors/registry/registry/OTHER";
      if (next2s == 2) {
        assert(core->result == 0 && get32(arena.data() + 0x10000 + 8) == 1u);
        setNextHandleCall(arena, 1u, makeSc(0, 3, 1), makeFopenBlob(dirPath, "w"));
      } else if (next2s == 3) {
        assert(core->result == SSR_OK && get32(arena.data() + 0x10000 + 8) == 99u);
        setNextHandleCall(arena, 1u, makeSc(5, 2, 1), makeFwriteBlob(99u, "probe", 5u));
      } else if (next2s == 4) {
        assert(core->result == SSR_OK && get32(arena.data() + 0x10000 + 8) == 5u);
        setNextHandleCall(arena, 1u, makeSc(3, 1, 0), makeFcloseBlob(99u));
      } else if (next2s == 5) {
        assert(core->result == SSR_OK);
        setNextHandleCall(arena, 1u, makeSc(24, 2, 0), makeFremoveBlob(dirPath));
      } else if (next2s == 6) {
        assert(core->result == SSR_OK && core->status.refused == 0);
        setNextHandleCall(arena, 1u, makeSc(0, 3, 1), makeFopenBlob(otherPath, "w"));
      } else if (next2s == 7) {
        assert(core->result == SSR_EUNSUPPORTED && core->status.refused == 1);
        setNextHandleCall(arena, 1u, makeSc(5, 2, 1), makeFwriteBlob(16u, "nope", 4u));
      } else if (next2s == 8) {
        assert(core->result == SSR_EUNSUPPORTED && core->status.refused == 2);
        setNextHandleCall(arena, 1u, makeSc(24, 2, 0), makeFremoveBlob(otherPath));
      } else if (next2s == 9) {
        assert(core->result == SSR_EUNSUPPORTED && core->status.refused == 3);
        memset(arena.data() + 0x800, 0, 16);
        ssr_core_abort(core, "done sink tests");
        reply(ctx, SSR_EINTERRUPTED);
        return 0;
      }
      reply(ctx, 0);
      return 0;
    }
    assert(false && "unexpected FastRPC call");
    return -1;
  }
};

static uint64_t mockNow(void *ctx) { return static_cast<MockDsp *>(ctx)->now; }
static int mockSend(void *ctx, const uint8_t *m, uint32_t n) { return static_cast<MockDsp *>(ctx)->handleSend(m, n); }
static void mockWait(void *ctx, uint32_t ms) { static_cast<MockDsp *>(ctx)->now += ms ? ms : 1; }
static int mockPrepare(void *) { return 0; }
static int mockPackSize(void *ctx, uint64_t *sz) {
  auto *d = static_cast<MockDsp *>(ctx);
  if (d->packBytes.empty()) return SsrPackAbsent;
  *sz = d->packBytes.size();
  return SsrPackOk;
}
static int mockPackRead(void *ctx, uint64_t off, void *to, uint32_t len) {
  auto *d = static_cast<MockDsp *>(ctx);
  if (off + len > d->packBytes.size()) return -1;
  memcpy(to, d->packBytes.data() + off, len);
  return 0;
}
static void *mockAlloc(void *ctx, uint32_t bytes) {
  auto *d = static_cast<MockDsp *>(ctx);
  bytes = (bytes + 7u) & ~7u;
  if (d->allocOff + bytes > d->allocBuf.size()) return nullptr;
  void *p = d->allocBuf.data() + d->allocOff;
  d->allocOff += bytes;
  return p;
}
static int mockTellable(void *ctx) { return static_cast<MockDsp *>(ctx)->tellable; }

static std::vector<uint8_t> makeMiniPack() {
  const char *paths[] = {
      "/", "/.muyu", "/.muyu/library_path",
      "/odm", "/odm/etc", "/odm/etc/sensors", "/odm/etc/sensors/config",
      "/odm/etc/sensors/config/json.lst",
      "/sys", "/sys/devices", "/sys/devices/soc0", "/sys/devices/soc0/soc_id",
      "/vendor", "/vendor/etc", "/vendor/etc/sensors", "/vendor/etc/sensors/sns_reg_config",
      "/mnt", "/mnt/vendor", "/mnt/vendor/persist", "/mnt/vendor/persist/sensors",
      "/mnt/vendor/persist/sensors/registry", "/mnt/vendor/persist/sensors/registry/registry",
      "/mnt/vendor/persist/sensors/registry/registry/a.json",
  };
  std::vector<const char *> sorted(paths, paths + sizeof(paths) / sizeof(paths[0]));
  std::sort(sorted.begin(), sorted.end(), [](const char *a, const char *b) { return strcmp(a, b) < 0; });
  std::vector<uint8_t> names;
  std::vector<uint32_t> nameOffs;
  for (auto *s : sorted) {
    nameOffs.push_back((uint32_t)names.size());
    size_t l = strlen(s) + 1;
    names.insert(names.end(), s, s + l);
  }
  const uint32_t count = (uint32_t)sorted.size();
  uint32_t at = SSP_HEADER + count * SSP_ENTRY + (uint32_t)names.size();
  std::vector<uint8_t> table(count * SSP_ENTRY, 0), data;
  for (uint32_t i = 0; i < count; ++i) {
    const char *s = sorted[i];
    bool isFile = strstr(s, "library_path") || strstr(s, "json.lst") ||
                  strstr(s, "soc_id") || strstr(s, "sns_reg_config") || strstr(s, "a.json");
    uint8_t *e = table.data() + i * SSP_ENTRY;
    if (!isFile) {
      put32(e + 16, nameOffs[i]);
      put32(e + 20, SSP_DIRECTORY);
    } else {
      const char *body = strstr(s, "library_path") ? "/odm/lib/rfsa/adsp\n" : "ok\n";
      uint32_t blen = (uint32_t)strlen(body);
      put32(e + 0, at);
      put32(e + 8, blen);
      put32(e + 16, nameOffs[i]);
      put32(e + 20, 0);
      data.insert(data.end(), body, body + blen);
      at += blen;
    }
  }
  std::vector<uint8_t> head = table;
  head.insert(head.end(), names.begin(), names.end());
  uint32_t sum = 0;
  for (uint8_t b : head) sum += b;
  std::vector<uint8_t> out(SSP_HEADER, 0);
  memcpy(out.data(), "SSCPACK1", 8);
  put32(out.data() + 8, count);
  put32(out.data() + 12, (uint32_t)names.size());
  put32(out.data() + 16, at);
  put32(out.data() + 24, sum);
  out.insert(out.end(), head.begin(), head.end());
  out.insert(out.end(), data.begin(), data.end());
  return out;
}

static void runMock(MockDsp &dsp, SsrCore &core, int noLadder = 0) {
  static std::vector<uint8_t> bounce(SSR_BOUNCE, 0);
  static std::vector<uint8_t> shadow(SSR_SHADOW_BYTES, 0);
  dsp.arena.assign(SSR_ARENA_BYTES, 0);
  gArenaStart = (uint64_t)(uintptr_t)dsp.arena.data();
  gArenaEnd = gArenaStart + dsp.arena.size();
  SsrOps ops = {&dsp, mockNow, mockSend, mockWait, nullptr, nullptr,
                mockPrepare, mockPackSize, mockPackRead, mockAlloc, nullptr, mockTellable};
  SsrConfig cfg = {};
  cfg.arena = dsp.arena.data();
  cfg.arena_pa = dsp.arenaPa;
  cfg.arena_size = SSR_ARENA_BYTES;
  cfg.bounce = bounce.data();
  cfg.process = 5;
  cfg.bank = PS_CONTEXT_BANK;
  cfg.no_ladder = noLadder;
  cfg.shadow = shadow.data();
  memset(&core, 0, sizeof(core));
  dsp.core = &core;
  ssr_core_init(&core, &ops, &cfg);
  ssr_core_channel(&core, 1);
  for (int i = 0; i < 64; ++i) {
    if (!ssr_core_step(&core)) break;
  }
}

int main() {
  // 1. Board constants sanity
  assert(PS_CONTEXT_BANK == 5u);
  assert(PS_STREAM_A == 0x1005u && PS_STREAM_A_MASK == 0x80u);
  assert(PS_STREAM_B == 0x1045u && PS_STREAM_B_MASK == 0x20u);
  assert(PS_ARENA_DEFAULT == 0x99900000ULL);
  assert(PS_ARENA_DEFAULT >= PS_CDSP_BASE && PS_ARENA_DEFAULT + SSR_ARENA_BYTES <= PS_CDSP_BASE + PS_CDSP_BYTES);

  // 2. Pack lookup, aliases, and path traversal rejection
  auto mini = makeMiniPack();
  SspHeader h = {};
  SspPack pk = {};
  assert(ssp_header(mini.data(), (uint32_t)mini.size(), &h) == 0);
  assert(ssp_open(&pk, &h, mini.data() + SSP_HEADER) == 0);
  assert((sl_contents(&pk) & (SL_HAS_REG_CONFIG | SL_HAS_JSON_LIST | SL_HAS_REGISTRY | SL_HAS_SOC0)) ==
         (SL_HAS_REG_CONFIG | SL_HAS_JSON_LIST | SL_HAS_REGISTRY | SL_HAS_SOC0));
  char canon[SSP_PATH];
  assert(ssp_path("/persist/sensors/registry/registry/a.json", 42, canon, sizeof(canon)) > 0);
  assert(strcmp(canon, "/mnt/vendor/persist/sensors/registry/registry/a.json") == 0);
  assert(ssp_path("/system/vendor/etc/sensors/sns_reg_config", 42, canon, sizeof(canon)) > 0);
  assert(strcmp(canon, "/vendor/etc/sensors/sns_reg_config") == 0);
  assert(ssp_path("/vendor/../secret", 17, canon, sizeof(canon)) < 0);

  // 3. Full bring-up with framing ladder (init2 fails on meta, passes on meta+ctx4)
  {
    MockDsp d;
    SsrCore core;
    d.packBytes = mini;
    d.failFirstInit2 = 1;
    runMock(d, core);
    assert(d.attaches == 1 && d.opens == 1 && d.registers == 1 && d.closes == 1);
    assert(d.init2s == 2 && d.next2s == 2);
    printf("Mock bring-up OK: attaches=%d opens=%d reg=%d close=%d init2=%d next2=%d rel=%d frame=0x%x\n",
           d.attaches, d.opens, d.registers, d.closes, d.init2s, d.next2s, d.releases, core.status.frame);
    assert(d.releases == 1 && core.status.release == SSR_RELEASE_DONE);
    assert(core.status.frame == (SSR_FRAME_META | SSR_FRAME_CTX4));
  }

  // 4. Exhausted init2 ladder -> mandatory release (sns_watchdog 59 s rule)
  {
    MockDsp d;
    SsrCore core;
    d.packBytes = mini;
    d.failAllInit2 = 1;
    runMock(d, core);
    assert(d.attaches == 1 && d.releases == 1);
    assert(core.status.release == SSR_RELEASE_DONE);
  }

  // 5. Abort between attach and listen with tellable=1 -> release sent
  {
    MockDsp d;
    SsrCore core;
    d.packBytes = mini;
    d.abortOnOpen = true;
    d.tellable = 1;
    runMock(d, core);
    assert(d.attaches == 1 && d.releases == 1);
    assert(core.status.release == SSR_RELEASE_DONE);
  }

  // 6. Abort with tellable=0 (dying DSP) -> release withheld
  {
    MockDsp d;
    SsrCore core;
    d.packBytes = mini;
    d.abortOnOpen = true;
    d.tellable = 0;
    runMock(d, core);
    assert(d.attaches == 1 && d.releases == 0);
    assert(core.status.release == SSR_RELEASE_WITHHELD);
  }

  // 6b. kSinkFd discard sink strictly for .../registry/DIR (refuses non-DIR writes)
  {
    MockDsp d;
    SsrCore core;
    d.packBytes = mini;
    d.testSink = true;
    runMock(d, core);
    assert(d.next2s == 9);
    assert(core.status.refused == 3);
    assert(core.status.opens == 1);
    printf("kSinkFd DIR probe OK (refused non-DIR=%u)\n", core.status.refused);
  }

  // 7. Verify real generated pack outside git if present
  const char *home = getenv("HOME");
  if (home) {
    char pbuf[512];
    snprintf(pbuf, sizeof(pbuf), "%s/muyu-inputs/android-z63/muyu-sensors.pack", home);
    FILE *fp = fopen(pbuf, "rb");
    if (fp) {
      fseek(fp, 0, SEEK_END);
      long sz = ftell(fp);
      fseek(fp, 0, SEEK_SET);
      assert(sz > SSP_HEADER && sz <= (long)SL_MAX_BYTES);
      std::vector<uint8_t> real((size_t)sz);
      assert(fread(real.data(), 1, (size_t)sz, fp) == (size_t)sz);
      fclose(fp);
      SspHeader rh = {};
      SspPack rpk = {};
      assert(ssp_header(real.data(), (uint32_t)real.size(), &rh) == 0);
      assert(rh.total == (uint64_t)real.size());
      assert(ssp_open(&rpk, &rh, real.data() + SSP_HEADER) == 0);
      uint32_t bits = sl_contents(&rpk);
      assert(bits == (SL_HAS_REG_CONFIG | SL_HAS_JSON_LIST | SL_HAS_REGISTRY | SL_HAS_SOC0));
      assert(ssp_find(&rpk, "/.muyu/library_path") >= 0);
      printf("Real pack OK: %u entries, %zu bytes, bits=0x%x\n", rpk.count, real.size(), bits);
    }
  }

  printf("sensors_rpc_host: ALL CHECKS PASSED\n");
  return 0;
}
