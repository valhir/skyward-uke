// SPDX-License-Identifier: BSD-2-Clause-Patent
// PianoDp D6: the macOS-side probe of an external display, with no DP code and no hardware. NativeGopDisplay publishes a second
// IOMobileFramebuffer instance on its own AppleParavirtGPU nub (DisplayPortCount 2), backed by a RAM surface instead of the panel's
// boot framebuffer, that starts disconnected and is hot-plugged on a timer: does WindowServer extend the desktop onto it?
// (docs/drivers/displayport.md D6, section 4.5.) This header is the part both kexts share, portable and host-tested
// (tests/dp_host.cpp): the boot arguments into one configuration, and the plug schedule. NativeGopDisplay includes it (as it includes
// PianoDpu's flip request); PianoDp includes it to log the D6 configuration with its own lines.
//
// Arguments (all off without piano-dp >= 1, like every PianoDp slice):
//   piano-dp-fake=S          hot-plug S seconds after the second display started (1..3600; 0 or absent: no second display)
//   piano-dp-fake-boot=1     the second display connected from its start instead (the "two displays fixed from boot" fallback)
//   piano-dp-fake-unplug=U   then alternate every U seconds (5..3600): unplug, plug, ... (0: stays plugged)
//   piano-dp-fake-cycles=N   with U: N plugs in all (1..50, default 1), ending plugged
//   piano-dp-fake-mode=WxH@HZ  its one timing (default 1920x1080@60; 640..3840 x 480..2160, 24..120 Hz; W even)
//   piano-dp-fake-mm=WxH     its physical size in mm (default 527x296, a 24-inch 16:9 monitor; 100..2000 each)
//   piano-dp-fake-primary=N  the "primary" property it publishes (default 0, as the panel's; 1 to try the other value)
#pragma once
#include <stdint.h>

namespace pianodp {

struct FakeArgs {
  uint32_t dp = 0;             // piano-dp
  uint32_t plug = 0;           // piano-dp-fake
  uint32_t boot = 0;           // piano-dp-fake-boot
  uint32_t unplug = 0;         // piano-dp-fake-unplug
  uint32_t cycles = 0;         // piano-dp-fake-cycles (0: not given)
  uint32_t primary = 0;        // piano-dp-fake-primary
  const char *mode = nullptr;  // piano-dp-fake-mode (nullptr: not given)
  const char *mm = nullptr;    // piano-dp-fake-mm
};
struct FakeConfig {
  bool armed = false;          // the second display exists (and the nub reports two display ports)
  bool atBoot = false;         // connected from its start
  uint32_t plugS = 0, unplugS = 0, cycles = 1;
  uint32_t width = 1920, height = 1080, hz = 60, widthMm = 527, heightMm = 296, primary = 0;
  const char *note = "";       // why it is off, or what was replaced by a default
};

// "WxH@HZ" / "WxH": decimal fields; false on anything else.
inline bool parseDecimal(const char *&c, uint32_t &out)
{
  if (*c < '0' || *c > '9') return false;
  uint32_t v = 0;
  while (*c >= '0' && *c <= '9') {
    if (v > 100000) return false;
    v = v * 10 + uint32_t(*c++ - '0');
  }
  out = v;
  return true;
}
inline bool parseMode(const char *s, uint32_t &w, uint32_t &h, uint32_t &hz)
{
  if (!s) return false;
  const char *c = s;
  uint32_t a = 0, b = 0, r = 60;
  if (!parseDecimal(c, a) || *c++ != 'x' || !parseDecimal(c, b)) return false;
  if (*c == '@') {
    ++c;
    if (!parseDecimal(c, r)) return false;
  }
  if (*c) return false;
  w = a;
  h = b;
  hz = r;
  return true;
}
inline bool parseSize(const char *s, uint32_t &w, uint32_t &h)
{
  if (!s) return false;
  const char *c = s;
  uint32_t a = 0, b = 0;
  if (!parseDecimal(c, a) || *c++ != 'x' || !parseDecimal(c, b) || *c) return false;
  w = a;
  h = b;
  return true;
}

inline FakeConfig fakeConfig(const FakeArgs &a)
{
  FakeConfig c;
  if (a.dp < 1) {
    c.note = "piano-dp is 0";
    return c;
  }
  if (!a.plug && !a.boot) {
    c.note = "neither piano-dp-fake=S nor piano-dp-fake-boot=1";
    return c;
  }
  c.atBoot = a.boot != 0;
  if (!c.atBoot) {
    if (a.plug > 3600) {
      c.note = "piano-dp-fake above 3600 s: off";
      return c;
    }
    c.plugS = a.plug;
  }
  c.armed = true;
  if (a.unplug) {
    if (a.unplug >= 5 && a.unplug <= 3600) c.unplugS = a.unplug;
    else c.note = "piano-dp-fake-unplug outside 5..3600: stays plugged";
  }
  if (a.cycles) {
    if (a.cycles <= 50) c.cycles = a.cycles;
    else c.note = "piano-dp-fake-cycles above 50: 1";
  }
  if (!c.unplugS) c.cycles = 1;
  uint32_t w = 0, h = 0, hz = 0;
  if (a.mode) {
    if (parseMode(a.mode, w, h, hz) && w >= 640 && w <= 3840 && !(w & 1u) && h >= 480 && h <= 2160 && hz >= 24 && hz <= 120) {
      c.width = w;
      c.height = h;
      c.hz = hz;
    } else {
      c.note = "piano-dp-fake-mode not WxH@HZ within 640..3840 x 480..2160 @ 24..120 (W even): 1920x1080@60";
    }
  }
  if (a.mm) {
    if (parseSize(a.mm, w, h) && w >= 100 && w <= 2000 && h >= 100 && h <= 2000) {
      c.widthMm = w;
      c.heightMm = h;
    } else {
      c.note = "piano-dp-fake-mm not WxH within 100..2000 mm: 527x296";
    }
  }
  c.primary = a.primary;
  return c;
}

// The schedule: the second display is connected from base = (atBoot ? 0 : plugS) seconds after its start, then with unplugS it
// alternates every unplugS seconds, cycles connections in all, ending connected. Event k (from 0) of that list; the start-up
// connection of piano-dp-fake-boot is the initial state, not an event.
struct PlugStep {
  bool valid = false;
  bool connect = false;
  uint32_t atS = 0;            // seconds after the second display's start
  uint32_t plugNumber = 0;     // 1-based count of connections up to and including this step
};
inline uint32_t plugEvents(const FakeConfig &c)
{
  if (!c.armed) return 0;
  const uint32_t all = c.unplugS ? 2 * c.cycles - 1 : 1;   // the states connected, (disconnected, connected) x (cycles - 1)
  return c.atBoot ? all - 1 : all;
}
inline PlugStep plugStep(const FakeConfig &c, uint32_t k)
{
  PlugStep s;
  if (k >= plugEvents(c)) return s;
  const uint32_t j = k + (c.atBoot ? 1 : 0);   // the index among all states
  s.valid = true;
  s.connect = (j & 1u) == 0;
  s.atS = (c.atBoot ? 0 : c.plugS) + j * c.unplugS;
  s.plugNumber = j / 2 + 1;
  return s;
}

// The second display's identity: a UUID of its own (the panel's ends in 8750), so WindowServer keeps its arrangement apart.
constexpr const char *kFakeUuid = "4E474F50-4449-5350-0001-0000000000D6";
constexpr const char *kFakeProductName = "PianoDp test display";
constexpr uint32_t kFakeProductId = 0xd6;

}  // namespace pianodp

// Optional offline hardware fixture for PianoDp host unit tests (not pulled in by NativeGopDisplay).
#ifdef PIANO_DP_FAKE_HW
#include "PianoDpCore.h"
#include <string.h>

namespace pianodp {

struct FakeDpHardware {
  static constexpr unsigned kMaxTrace = 64u;
  enum EventKind : uint8_t {
    EvNone = 0,
    EvHotplugOff = 1,
    EvHotplugOn = 2,
    EvDpuStart = 3,
    EvDpuStop = 4,
    EvLinkClkOff = 5,
    EvLinkClkOn = 6,
    EvPixelClkOff = 7,
    EvPhyOff = 8,
    EvSinkD3 = 9,
    EvAuxClkOff = 10,
    EvVotesOff = 11,
    EvAuxSwIsolate = 12,
    EvAuxSwL7Off = 13,
    EvUcsiSetUorDfp = 14,
  };

  EventKind trace[kMaxTrace]{};
  unsigned traceCount = 0u;
  void record(EventKind k) {
    if (traceCount < kMaxTrace) trace[traceCount++] = k;
  }
  void clearTrace() { traceCount = 0u; }
  int findEvent(EventKind k) const {
    for (unsigned i = 0; i < traceCount; ++i) {
      if (trace[i] == k) return static_cast<int>(i);
    }
    return -1;
  }

  // WCD9395 paged 16-bit I2C fake state (page 0x00..0x04)
  uint8_t wcdPage = 0u;
  uint8_t wcdPagedRegs[0x0500]{};
  uint32_t wcdPageWrites = 0u;
  uint32_t wcdWrites = 0u;
  uint32_t wcdDelayUsTotal = 0u;
  uint32_t wcdMaxSingleDelayUs = 0u;
  uint32_t wcdResetPulses = 0u;
  bool wcdResetAsserted = false;
  bool wcdSupplyOn = false;
  uint32_t wcdSupplyUv = 0u;
  bool wcdFailSupply = false;
  bool wcdFailI2c = false;
  bool wcdFailReset = false;
  bool wcdSawPreIsolate = false;
  bool wcdOverrideStatus1 = false;
  uint8_t wcdForcedStatus1 = 0u;

  // AUX / DPCD / EDID fake state
  uint8_t dpcd[16]{};
  uint8_t sinkCount = 1u;
  uint8_t edid[512]{};
  unsigned edidBlocks = 1u;
  uint8_t edidSeg = 0u;
  uint8_t edidOffset = 0u;
  uint8_t trainPat = 0u;
  uint8_t powerState = 1u;
  uint32_t auxWrites = 0u;
  uint32_t auxReads = 0u;
  uint32_t auxNackInject = 0u;
  uint32_t auxTimeoutInject = 0u;
  uint32_t auxDeferInject = 0u;

  // Scripted CR+EQ behavior
  uint32_t crPassAfterReads = 1u;
  uint32_t eqPassAfterReads = 1u;
  uint32_t statusReadCount = 0u;
  uint32_t forceFailRateAboveKhz = 0u; // e.g. 270000 to force HBR2 -> HBR fallback
  uint32_t forceFailLanesAbove = 0u;   // e.g. 2 to force 4 -> 2 lane fallback
  bool forceAlwaysCrFail = false;
  bool forceAlwaysEqFail = false;
  uint8_t reqSwing = 0u;
  uint8_t reqPre = 0u;
  uint32_t trainedRateKhz = 0u;
  uint8_t trainedLanes = 0u;
  uint8_t lastTrainLaneSet = 0u;

  // QMP DP PHY v6.0.0 fake state
  uint8_t auxCfgVals[10]{};
  uint32_t auxCfgWriteCount = 0u;
  bool phyBiasOn = false;
  bool phyPllLocked = false;
  bool phyLanesOn = false;
  bool phyFailPllLock = false;
  uint32_t phyPowerOffCount = 0u;
  uint32_t phyLastRateKhz = 0u;
  uint8_t phyLastLanes = 0u;
  uint8_t phyLastSwing = 0u;
  uint8_t phyLastPre = 0u;

  // Votes / clocks fake state
  bool mdssGdscOn = false;
  bool usbGdscOn = false;
  bool phySuppliesOn = false;
  bool auxClkOn = false;
  bool linkClkOn = false;
  bool pixelClkOn = false;
  uint32_t lastPclkHalfKhz = 0u;
  uint32_t ucsiSentCount = 0u;
  uint8_t ucsiLastMsg[kUcsiWriteMsgBytes]{};

  // Scanout / hotplug fake state
  bool dpuRunning = false;
  uint32_t dpuStarts = 0u;
  uint32_t dpuStops = 0u;
  uint32_t dpuFlips = 0u;
  uint32_t lastFlipIova = 0u;
  bool lastFlipUbwc = false;
  bool hotplugConnected = false;
  uint32_t hotplugEvents = 0u;

  void setValidDpcd14(uint8_t bwCode = 0x14u, uint8_t lanes = 4u, bool tps4 = true) {
    memset(dpcd, 0, sizeof(dpcd));
    dpcd[0] = 0x14u;
    dpcd[1] = bwCode;
    dpcd[2] = static_cast<uint8_t>(lanes | 0xc0u); // enhanced frame + TPS3
    dpcd[3] = tps4 ? 0x81u : 0x01u;                // TPS4 + downspread
    dpcd[14] = 0u;
  }

  void setValidEdid1080p60(bool withCeaAudio = false) {
    memset(edid, 0, sizeof(edid));
    static constexpr uint8_t kMagic[8] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00};
    memcpy(edid, kMagic, 8u);
    // PNP ID "PNO" -> P=16, N=14, O=15 -> (16<<10)|(14<<5)|15 = 0x41cf
    edid[8] = 0x41u;
    edid[9] = 0xcfu;
    edid[10] = 0x34u;
    edid[11] = 0x12u;
    edid[21] = 53u; // cm
    edid[22] = 30u; // cm
    // DTD 0: 1920x1080@60 (148.5 MHz = 14850 * 10 kHz = 0x3a02)
    uint8_t *d = edid + 54u;
    d[0] = 0x02u; d[1] = 0x3au;
    d[2] = 0x80u; d[3] = 0x18u; d[4] = 0x71u; // hActive=1920, hBlank=280
    d[5] = 0x38u; d[6] = 0x2du; d[7] = 0x40u; // vActive=1080, vBlank=45
    d[8] = 0x58u; d[9] = 0x2cu; d[10] = 0x45u; d[11] = 0x00u; // hfp=88, hsw=44, vfp=4, vsw=5
    d[17] = 0x1eu; // +H +V
    // Monitor name descriptor at slot 1
    uint8_t *nm = edid + 72u;
    nm[3] = 0xfcu;
    static constexpr char kName[] = "PianoTestDP\n ";
    memcpy(nm + 5u, kName, 13u);

    edid[126] = withCeaAudio ? 1u : 0u;
    uint8_t sum = 0u;
    for (unsigned i = 0; i < 127u; ++i) sum = static_cast<uint8_t>(sum + edid[i]);
    edid[127] = static_cast<uint8_t>(0u - sum);

    edidBlocks = withCeaAudio ? 2u : 1u;
    if (withCeaAudio) {
      uint8_t *x = edid + 128u;
      x[0] = 0x02u; x[1] = 0x03u; x[2] = 0x08u; x[3] = 0x40u; // basic audio
      x[4] = (1u << 5) | 3u; // audio data block len 3
      x[5] = (1u << 3) | 1u; // LPCM 2ch
      x[6] = 0x04u;          // 48 kHz
      x[7] = 0x01u;
      uint8_t xsum = 0u;
      for (unsigned i = 0; i < 127u; ++i) xsum = static_cast<uint8_t>(xsum + x[i]);
      x[127] = static_cast<uint8_t>(0u - xsum);
    }
  }

  Wcd939xIo makeWcdIo() {
    Wcd939xIo io;
    io.ctx = this;
    io.i2cRead = [](void *c, uint8_t addr, uint8_t reg, uint8_t *out) -> int {
      auto *f = static_cast<FakeDpHardware *>(c);
      if (addr != board::kWcdUsbssI2cAddr || f->wcdFailI2c || !out) return -1;
      if (reg == wcd939x_reg::kPageSelect) {
        *out = f->wcdPage;
        return 0;
      }
      const uint16_t fullReg = static_cast<uint16_t>((static_cast<uint16_t>(f->wcdPage) << 8) | reg);
      if (fullReg == wcd939x_reg::kRegSwitchStatus1 && f->wcdOverrideStatus1) {
        *out = f->wcdForcedStatus1;
        return 0;
      }
      *out = (fullReg < sizeof(f->wcdPagedRegs)) ? f->wcdPagedRegs[fullReg] : 0u;
      return 0;
    };
    io.i2cWrite = [](void *c, uint8_t addr, uint8_t reg, uint8_t val) -> int {
      auto *f = static_cast<FakeDpHardware *>(c);
      if (addr != board::kWcdUsbssI2cAddr || f->wcdFailI2c) return -1;
      ++f->wcdWrites;
      if (reg == wcd939x_reg::kPageSelect) {
        f->wcdPage = val;
        ++f->wcdPageWrites;
        return 0;
      }
      const uint16_t fullReg = static_cast<uint16_t>((static_cast<uint16_t>(f->wcdPage) << 8) | reg);
      if (fullReg == wcd939x_reg::kRegSwitchSettingsEnable &&
          (f->wcdPagedRegs[fullReg] & wcd939x_reg::kEnSbuMask) &&
          !(val & wcd939x_reg::kEnSbuMask)) {
        f->wcdSawPreIsolate = true;
      }
      if (fullReg < sizeof(f->wcdPagedRegs)) f->wcdPagedRegs[fullReg] = val;
      if (fullReg == wcd939x_reg::kRegSwitchSettingsEnable || fullReg == wcd939x_reg::kRegSwitchSelect0) {
        const uint8_t en = f->wcdPagedRegs[wcd939x_reg::kRegSwitchSettingsEnable];
        const uint8_t sel = f->wcdPagedRegs[wcd939x_reg::kRegSwitchSelect0];
        const bool active = (en & wcd939x_reg::kEnDevice) != 0u &&
                            (en & wcd939x_reg::kEnSbuMask) == wcd939x_reg::kEnSbuMask;
        uint8_t st1 = wcd939x_reg::kStatus1SbuOpen;
        if (active) {
          st1 = ((sel & wcd939x_reg::kSelSbuFlipped) == wcd939x_reg::kSelSbuFlipped)
                    ? wcd939x_reg::kStatus1SbuFlipped
                    : wcd939x_reg::kStatus1SbuNormal;
        }
        // Preserve unrelated status bits (~0xcc) to test strict 0xcc masking on readback.
        f->wcdPagedRegs[wcd939x_reg::kRegSwitchStatus1] = static_cast<uint8_t>(st1 | 0x33u);
        if (fullReg == wcd939x_reg::kRegSwitchSettingsEnable && val == 0u) {
          f->record(EvAuxSwIsolate);
        }
      }
      return 0;
    };
    io.setSupply = [](void *c, bool on, uint32_t uv) -> int {
      auto *f = static_cast<FakeDpHardware *>(c);
      if (f->wcdFailSupply) return -1;
      f->wcdSupplyOn = on;
      f->wcdSupplyUv = on ? uv : 0u;
      if (!on) f->record(EvAuxSwL7Off);
      return 0;
    };
    io.setReset = [](void *c, bool asserted) -> int {
      auto *f = static_cast<FakeDpHardware *>(c);
      if (f->wcdFailReset) return -1;
      if (asserted && !f->wcdResetAsserted) ++f->wcdResetPulses;
      f->wcdResetAsserted = asserted;
      return 0;
    };
    io.delayUs = [](void *c, uint32_t us) {
      auto *f = static_cast<FakeDpHardware *>(c);
      f->wcdDelayUsTotal += us;
      if (us > f->wcdMaxSingleDelayUs) f->wcdMaxSingleDelayUs = us;
    };
    return io;
  }

  AuxBus makeAuxBus() {
    AuxBus b;
    b.ctx = this;
    b.xfer = [](void *c, bool native, bool isRead, uint32_t addr,
                uint8_t *buf, uint8_t size, bool noStop) -> AuxStatus {
      auto *f = static_cast<FakeDpHardware *>(c);
      (void)noStop;
      if (!buf || !size || size > 16u) return AuxStatus::BadArg;
      if (f->auxTimeoutInject > 0u) { --f->auxTimeoutInject; return AuxStatus::Timeout; }
      if (f->auxDeferInject > 0u) { --f->auxDeferInject; return AuxStatus::Defer; }
      if (f->auxNackInject > 0u) { --f->auxNackInject; return AuxStatus::Nack; }

      if (!native) {
        if (!isRead && addr == 0x30u) { f->edidSeg = buf[0]; return AuxStatus::Ok; }
        if (!isRead && addr == 0x50u) { f->edidOffset = buf[0]; return AuxStatus::Ok; }
        if (isRead && addr == 0x50u) {
          const unsigned start = static_cast<unsigned>(f->edidSeg) * 256u + f->edidOffset;
          if (start + size <= f->edidBlocks * 128u && start + size <= sizeof(f->edid)) {
            memcpy(buf, f->edid + start, size);
            return AuxStatus::Ok;
          }
          return AuxStatus::Nack;
        }
        return AuxStatus::Nack;
      }

      if (isRead) {
        ++f->auxReads;
        if (addr == kDpcdRev && size <= 16u) {
          memcpy(buf, f->dpcd, size);
          return AuxStatus::Ok;
        }
        if (addr == kDpcdSinkCount) {
          memset(buf, 0, size);
          buf[0] = f->sinkCount;
          if (size >= 8u && f->trainedLanes > 0u) {
            buf[2] = (f->trainedLanes >= 2u) ? 0x77u : 0x07u;
            buf[3] = (f->trainedLanes >= 4u) ? 0x77u : 0x00u;
            buf[4] = 0x01u;
          }
          return AuxStatus::Ok;
        }
        if (addr == kDpcdLane01Status && size == 6u) {
          memset(buf, 0, 6u);
          ++f->statusReadCount;
          const bool badCfg =
              (f->forceFailRateAboveKhz && f->trainedRateKhz > f->forceFailRateAboveKhz) ||
              (f->forceFailLanesAbove && f->trainedLanes > f->forceFailLanesAbove);
          const uint8_t reqNibble = static_cast<uint8_t>((f->reqSwing & 3u) | ((f->reqPre & 3u) << 2));
          buf[4] = static_cast<uint8_t>(reqNibble | (reqNibble << 4));
          buf[5] = buf[4];

          const bool inCr = (f->trainPat == 0x21u);
          const bool inEq = (f->trainPat == 0x22u || f->trainPat == 0x23u || f->trainPat == 0x07u);
          if (inCr) {
            if (!badCfg && !f->forceAlwaysCrFail && f->statusReadCount >= f->crPassAfterReads) {
              buf[0] = (f->trainedLanes >= 2u) ? 0x11u : 0x01u;
              buf[1] = (f->trainedLanes >= 4u) ? 0x11u : 0x00u;
            }
          } else if (inEq) {
            buf[0] = (f->trainedLanes >= 2u) ? 0x11u : 0x01u;
            buf[1] = (f->trainedLanes >= 4u) ? 0x11u : 0x00u;
            if (!badCfg && !f->forceAlwaysEqFail && f->statusReadCount >= f->eqPassAfterReads) {
              buf[0] = (f->trainedLanes >= 2u) ? 0x77u : 0x07u;
              buf[1] = (f->trainedLanes >= 4u) ? 0x77u : 0x00u;
              buf[2] = 0x01u; // INTERLANE_ALIGN_DONE
            }
          }
          return AuxStatus::Ok;
        }
        return AuxStatus::Nack;
      }

      // Native DPCD write
      ++f->auxWrites;
      if (addr == kDpcdLinkBwSet && size >= 2u) {
        f->trainedRateKhz = bwCodeToKhz(buf[0]);
        f->trainedLanes = buf[1] & 0x1fu;
        return AuxStatus::Ok;
      }
      if (addr == kDpcdTrainPatSet && size >= 1u) {
        f->trainPat = buf[0];
        f->statusReadCount = 0u;
        return AuxStatus::Ok;
      }
      if (addr == kDpcdTrainLane0Set && size >= 1u) {
        f->lastTrainLaneSet = buf[0];
        return AuxStatus::Ok;
      }
      if (addr == kDpcdSetPower && size >= 1u) {
        f->powerState = buf[0];
        if (buf[0] == 0x02u) f->record(EvSinkD3);
        return AuxStatus::Ok;
      }
      return AuxStatus::Ok;
    };
    return b;
  }

  QmpDpPhyOps makePhyOps() {
    QmpDpPhyOps o;
    o.ctx = this;
    o.writeAuxCfg = [](void *c, uint16_t off, uint8_t val) -> int {
      auto *f = static_cast<FakeDpHardware *>(c);
      for (size_t i = 0; i < board::kDpAuxCfgCount; ++i) {
        if (board::kDpAuxCfg[i].off == off) {
          f->auxCfgVals[i] = val;
          ++f->auxCfgWriteCount;
          return 0;
        }
      }
      return -1;
    };
    o.enableAuxBias = [](void *c, bool, bool) -> int {
      static_cast<FakeDpHardware *>(c)->phyBiasOn = true;
      return 0;
    };
    o.configurePll = [](void *c, uint32_t rate, uint8_t lanes, bool) -> int {
      auto *f = static_cast<FakeDpHardware *>(c);
      f->phyLastRateKhz = rate;
      f->phyLastLanes = lanes;
      return 0;
    };
    o.waitPllLock = [](void *c, uint32_t) -> int {
      auto *f = static_cast<FakeDpHardware *>(c);
      if (f->phyFailPllLock) return -1;
      f->phyPllLocked = true;
      return 0;
    };
    o.enableLanes = [](void *c, uint8_t, bool) -> int {
      static_cast<FakeDpHardware *>(c)->phyLanesOn = true;
      return 0;
    };
    o.setSwingPre = [](void *c, uint32_t, uint8_t v, uint8_t p) -> int {
      auto *f = static_cast<FakeDpHardware *>(c);
      f->phyLastSwing = v;
      f->phyLastPre = p;
      return 0;
    };
    o.powerOff = [](void *c, bool keepAux) -> int {
      auto *f = static_cast<FakeDpHardware *>(c);
      f->phyPllLocked = false;
      f->phyLanesOn = false;
      if (!keepAux) f->phyBiasOn = false;
      ++f->phyPowerOffCount;
      f->record(EvPhyOff);
      return 0;
    };
    return o;
  }

  VoteOps makeVoteOps() {
    VoteOps v;
    v.ctx = this;
    v.setMdssGdsc = [](void *c, bool on) -> int {
      auto *f = static_cast<FakeDpHardware *>(c);
      f->mdssGdscOn = on;
      if (!on) f->record(EvVotesOff);
      return 0;
    };
    v.setUsbPhyGdsc = [](void *c, bool on) -> int {
      static_cast<FakeDpHardware *>(c)->usbGdscOn = on;
      return 0;
    };
    v.setPhySupplies = [](void *c, bool on) -> int {
      static_cast<FakeDpHardware *>(c)->phySuppliesOn = on;
      return 0;
    };
    v.setAuxClk = [](void *c, bool on) -> int {
      auto *f = static_cast<FakeDpHardware *>(c);
      f->auxClkOn = on;
      if (!on) f->record(EvAuxClkOff);
      return 0;
    };
    v.setLinkClks = [](void *c, bool on) -> int {
      auto *f = static_cast<FakeDpHardware *>(c);
      f->linkClkOn = on;
      f->record(on ? EvLinkClkOn : EvLinkClkOff);
      return 0;
    };
    v.setPixelClk = [](void *c, uint32_t pclkHalfKhz, uint32_t) -> int {
      auto *f = static_cast<FakeDpHardware *>(c);
      f->pixelClkOn = (pclkHalfKhz != 0u);
      f->lastPclkHalfKhz = pclkHalfKhz;
      if (!pclkHalfKhz) f->record(EvPixelClkOff);
      return 0;
    };
    v.sendUcsiSetUorDfp = [](void *c, const uint8_t msg[kUcsiWriteMsgBytes], uint32_t len) -> int {
      auto *f = static_cast<FakeDpHardware *>(c);
      if (len != kUcsiWriteMsgBytes) return -1;
      memcpy(f->ucsiLastMsg, msg, kUcsiWriteMsgBytes);
      ++f->ucsiSentCount;
      f->record(EvUcsiSetUorDfp);
      return 0;
    };
    return v;
  }

  ScanoutOps makeScanoutOps() {
    ScanoutOps s;
    s.ctx = this;
    s.start = [](void *c, const DpTiming &, const DpuPlan &, bool) -> bool {
      auto *f = static_cast<FakeDpHardware *>(c);
      f->dpuRunning = true;
      ++f->dpuStarts;
      f->record(EvDpuStart);
      return true;
    };
    s.flip = [](void *c, uint32_t iova, uint32_t, bool, const UbwcDesc *ubwc) -> bool {
      auto *f = static_cast<FakeDpHardware *>(c);
      if (!f->dpuRunning) return false;
      f->lastFlipIova = iova;
      f->lastFlipUbwc = (ubwc && ubwc->active);
      ++f->dpuFlips;
      return true;
    };
    s.stop = [](void *c) {
      auto *f = static_cast<FakeDpHardware *>(c);
      f->dpuRunning = false;
      ++f->dpuStops;
      f->record(EvDpuStop);
    };
    return s;
  }

  static void hotplugCb(bool connected, void *c) {
    auto *f = static_cast<FakeDpHardware *>(c);
    f->hotplugConnected = connected;
    ++f->hotplugEvents;
    f->record(connected ? EvHotplugOn : EvHotplugOff);
  }
};

}  // namespace pianodp
#endif  // PIANO_DP_FAKE_HW
