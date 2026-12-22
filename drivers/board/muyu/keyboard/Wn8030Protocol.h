// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026 xiaomipad7pro-macos contributors.
//
// Clean-room Nanosic WN8030 (nanosic,803) protocol codec, Hall sensor state
// machine, and fail-safe polling planner for Xiaomi Pad 7 Pro (muyu).
// Pure header, zero I/O, zero heap allocation, host-testable under ASan/UBSan.
#ifndef MUYU_KEYBOARD_WN8030_PROTOCOL_H
#define MUYU_KEYBOARD_WN8030_PROTOCOL_H

#include <stddef.h>
#include <stdint.h>
#include "KeyboardBoardMuyu.h"

namespace muyukb {

// ---- Wire constants ----
constexpr uint8_t kRegBoot = 0x5cu;
constexpr uint8_t kRegRuntime = 0x4cu;
constexpr uint8_t kBootIdExpected = 0xc8u;
constexpr uint8_t kFrameMagic = 0x57u;
constexpr unsigned kFrameBytes = 68u;
constexpr unsigned kCommandPayloadBytes = 66u;
constexpr unsigned kCommandWireBytes = 67u;
constexpr unsigned kRomHeaderWireBytes = 66u;
constexpr unsigned kRomDataWireBytes = 513u;
constexpr unsigned kRomDataChunkBytes = 503u;
constexpr uint32_t kImageHeaderOffset = 0x7fc0u;
constexpr uint32_t kImageCodeOffset = 0x8000u;
constexpr uint32_t kImageMaxCodeBytes = 0x10000u;

enum : uint8_t {
  kRomCmdId = 0x04u,
  kRomCmdState = 0x05u,
  kRomCmdHeader = 0x06u,
  kRomCmdData = 0x07u,
  kRomCmdVerify = 0x08u,
  kRomCmdBoot = 0x09u,
};

enum : uint8_t {
  kRomStateIdle = 0u,
  kRomStateHeader = 1u,
  kRomStateVerified = 3u,
};

// Frame report IDs inside the 68-byte runtime frame.
enum : uint8_t {
  kReportEnd = 0x00u,
  kReportMouse = 0x02u,       // 8 bytes
  kReportKeyboard = 0x05u,    // 9 bytes
  kReportConsumer = 0x06u,    // 5 bytes
  kReportTouchpad = 0x19u,    // 27 bytes
  kReportVendor16 = 0x22u,    // 16 bytes
  kReportVendor32 = 0x23u,    // 32 bytes
  kReportVendorTail24 = 0x24u,
  kReportVendorTail26 = 0x26u,
};

// Vendor sub-commands & event kinds.
enum : uint8_t {
  kCmdKeyboardPower = 0x21u,
  kCmdCapsLed = 0x25u,
  kCmdTouchpadEnable = 0x2eu,
  kCmdMicLed = 0x2fu,
  kCmdBacklight = 0x30u,
  kVendorAttach = 0xa2u,
  kVendorAccel = 0x64u,
  kVendorAck = 0xf0u,
};

// Checksum helper: 8-bit wrapping sum over [data, data + len).
inline uint8_t sum8(const uint8_t *data, size_t len) {
  uint8_t s = 0;
  for (size_t i = 0; i < len; ++i) s = static_cast<uint8_t>(s + data[i]);
  return s;
}

inline uint32_t readLe32(const uint8_t *p) {
  return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

inline uint16_t readLe16(const uint8_t *p) {
  return static_cast<uint16_t>(uint16_t(p[0]) | (uint16_t(p[1]) << 8));
}

inline void writeBe32(uint8_t *p, uint32_t v) {
  p[0] = static_cast<uint8_t>(v >> 24);
  p[1] = static_cast<uint8_t>(v >> 16);
  p[2] = static_cast<uint8_t>(v >> 8);
  p[3] = static_cast<uint8_t>(v);
}

// ---- Boot ROM packet builders ----
struct FirmwareHeader {
  uint32_t codeSize = 0;
  uint32_t codeSum = 0;
  bool valid = false;
};

// Validates a WN8030 RAM firmware image ("NANO IC" header at 0x7fc0, code at 0x8000).
inline FirmwareHeader parseFirmwareImage(const uint8_t *image, size_t len) {
  FirmwareHeader out;
  if (!image || len < kImageCodeOffset) return out;
  static constexpr char kMagic[7] = {'N', 'A', 'N', 'O', ' ', 'I', 'C'};
  for (size_t i = 0; i < sizeof(kMagic); ++i) {
    if (image[kImageHeaderOffset + i] != static_cast<uint8_t>(kMagic[i])) return out;
  }
  const uint32_t codeSize = readLe32(image + kImageHeaderOffset + 48u);
  const uint32_t expectedSum = readLe32(image + kImageHeaderOffset + 52u);
  if (codeSize == 0 || codeSize > kImageMaxCodeBytes || kImageCodeOffset + codeSize > len) {
    return out;
  }
  uint32_t sum = 0;
  for (uint32_t i = 0; i < codeSize; ++i) sum += image[kImageCodeOffset + i];
  if (sum != expectedSum) return out;
  out.codeSize = codeSize;
  out.codeSum = expectedSum;
  out.valid = true;
  return out;
}

inline void buildRomCmd(uint8_t cmd, uint8_t out[2]) {
  out[0] = kRegBoot;
  out[1] = cmd;
}

inline bool buildRomHeaderPacket(const uint8_t *image, size_t len, uint8_t out[kRomHeaderWireBytes]) {
  if (!image || len < kImageHeaderOffset + 64u) return false;
  out[0] = kRegBoot;
  out[1] = kRomCmdHeader;
  for (size_t i = 0; i < 64u; ++i) out[2u + i] = image[kImageHeaderOffset + i];
  return true;
}

inline size_t buildRomDataPacket(const uint8_t *chunk, size_t chunkLen, uint32_t offset,
                                 uint8_t out[kRomDataWireBytes]) {
  if (!chunk || chunkLen == 0 || chunkLen > kRomDataChunkBytes) return 0;
  for (size_t i = 0; i < kRomDataWireBytes; ++i) out[i] = 0;
  out[0] = kRegBoot;
  out[1] = kRomCmdData;
  writeBe32(out + 2u, offset);
  writeBe32(out + 6u, static_cast<uint32_t>(chunkLen));
  for (size_t i = 0; i < chunkLen; ++i) out[10u + i] = chunk[i];
  return kRomDataWireBytes;
}

// ---- Runtime command builder ----
// Wire layout: [reg=0x4c, 0x32, 0x00, 0x4e, 0x31, 0x80, 0x38, cmd, 0x01, val, sum8(bytes 2..8), zeros...]
inline void buildRuntimeCommand(uint8_t cmd, uint8_t value, uint8_t out[kCommandWireBytes]) {
  for (unsigned i = 0; i < kCommandWireBytes; ++i) out[i] = 0;
  out[0] = kRegRuntime;
  out[1] = 0x32u;
  out[2] = 0x00u;
  out[3] = 0x4eu;
  out[4] = 0x31u;
  out[5] = 0x80u;
  out[6] = 0x38u;
  out[7] = cmd;
  out[8] = 0x01u;
  out[9] = value;
  out[10] = sum8(out + 3u, 7u);
}

// ---- Decoded reports ----
struct KeyboardReport {
  uint8_t modifiers = 0;
  uint8_t keys[6] = {};
};

struct ConsumerReport {
  uint16_t usage = 0;
};

struct MouseReport {
  uint8_t buttons = 0;
  int16_t dx = 0;
  int16_t dy = 0;
  int8_t wheel = 0;
};

struct TouchpadFinger {
  bool tip = false;
  bool inRange = false;
  bool valid = false;
  uint8_t id = 0;
  uint16_t x = 0;
  uint16_t y = 0;
};

struct TouchpadReport {
  uint8_t buttons = 0;
  uint8_t count = 0;
  TouchpadFinger fingers[3] = {};
};

struct VendorEvent {
  uint8_t kind = 0;
  uint8_t len = 0;
  uint8_t ackCmd = 0;
  uint8_t ackStatus = 0;
  bool hasAttach = false;
  bool attached = false;
  bool isAck = false;
  bool sumOk = false;
};

struct FrameResult {
  bool validHeader = false;
  bool frameSumOk = false;
  bool readAgain = false;
  uint8_t seq = 0;
  uint8_t frameType = 0;
  bool hasKeyboard = false;
  bool hasConsumer = false;
  bool hasMouse = false;
  bool hasTouchpad = false;
  bool hasVendor = false;
  bool errorRollOver = false;
  KeyboardReport keyboard{};
  ConsumerReport consumer{};
  MouseReport mouse{};
  TouchpadReport touchpad{};
  VendorEvent vendor{};
  uint8_t truncatedReports = 0;
  uint8_t unknownReports = 0;
};

inline bool isKnownFrameType(uint8_t t) {
  return t == 0x00u || t == 0x39u || t == 0x4au || t == 0x5bu || t == 0x6cu;
}

inline unsigned reportSize(uint8_t id, unsigned remaining) {
  switch (id) {
  case kReportMouse: return 8u;
  case kReportKeyboard: return 9u;
  case kReportConsumer: return 5u;
  case kReportTouchpad: return 27u;
  case kReportVendor16: return 16u;
  case kReportVendor32: return 32u;
  case kReportVendorTail24:
  case kReportVendorTail26: return remaining;
  default: return 0u;
  }
}

inline bool isErrorRollOverReport(const uint8_t *keys) {
  return keys[0] == 0x01u || keys[1] == 0x01u || keys[2] == 0x01u;
}

// Decodes one 68-byte frame read from register 0x4c.
// `prevKeyboard` is preserved when the MCU sends a HID ErrorRollOver (0x01).
inline FrameResult parseFrame(const uint8_t frame[kFrameBytes], const KeyboardReport *prevKeyboard) {
  FrameResult r;
  if (!frame) return r;
  if ((frame[0] & 0x7fu) != kFrameMagic) return r;
  r.seq = frame[1];
  r.frameType = frame[2];
  if (!isKnownFrameType(r.frameType)) return r;
  r.validHeader = true;
  r.frameSumOk = (sum8(frame + 2u, 65u) == frame[67]);
  if (r.frameType == 0x00u) return r;

  unsigned pos = 3u;
  while (pos < 67u) {
    const uint8_t id = frame[pos];
    if (id == kReportEnd) break;
    const unsigned remaining = 67u - pos;
    const unsigned sz = reportSize(id, remaining);
    if (sz == 0u) {
      ++r.unknownReports;
      break;
    }
    if (sz > remaining) {
      ++r.truncatedReports;
      break;
    }
    const uint8_t *p = frame + pos;
    r.readAgain = true;

    if (id == kReportKeyboard) {
      r.hasKeyboard = true;
      if (isErrorRollOverReport(p + 3u)) {
        r.errorRollOver = true;
        if (prevKeyboard) r.keyboard = *prevKeyboard;
      } else {
        r.keyboard.modifiers = p[1];
        for (unsigned k = 0; k < 6u; ++k) r.keyboard.keys[k] = p[3u + k];
      }
    } else if (id == kReportConsumer) {
      r.hasConsumer = true;
      r.consumer.usage = readLe16(p + 1u);
    } else if (id == kReportMouse) {
      r.hasMouse = true;
      r.mouse.buttons = p[1];
      r.mouse.dx = static_cast<int16_t>(readLe16(p + 2u));
      r.mouse.dy = static_cast<int16_t>(readLe16(p + 4u));
      r.mouse.wheel = static_cast<int8_t>(p[6]);
    } else if (id == kReportTouchpad) {
      r.hasTouchpad = true;
      r.touchpad.buttons = p[1];
      for (unsigned f = 0; f < 3u; ++f) {
        const uint8_t *fp = p + 2u + f * 8u;
        const uint8_t flags = fp[0];
        uint16_t x = readLe16(fp + 4u);
        uint16_t y = readLe16(fp + 6u);
        if (x > kTouchpadMaxX) x = kTouchpadMaxX;
        if (y > kTouchpadMaxY) y = kTouchpadMaxY;
        r.touchpad.fingers[f] = TouchpadFinger{
            (flags & 0x01u) != 0,
            (flags & 0x02u) != 0,
            (flags & 0x04u) != 0,
            fp[1],
            x,
            y,
        };
      }
      r.touchpad.count = p[26] > 3u ? 3u : p[26];
    } else if (id == kReportVendor16 || id == kReportVendor32 ||
               id == kReportVendorTail24 || id == kReportVendorTail26) {
      if (sz >= 12u && p[2] == 0x38u && p[3] == 0x80u) {
        r.hasVendor = true;
        const uint8_t kind = p[4];
        const uint8_t vlen = p[5];
        r.vendor.kind = kind;
        r.vendor.len = vlen;
        if (static_cast<unsigned>(6u + vlen) < sz) {
          r.vendor.sumOk = (sum8(p, 6u + vlen) == p[6u + vlen]);
        }
        if (kind == kVendorAttach && sz >= 10u) {
          r.vendor.hasAttach = true;
          r.vendor.attached = (p[9] & 0x01u) != 0;
        } else if (kind == kVendorAck && sz >= 8u) {
          r.vendor.isAck = true;
          r.vendor.ackCmd = p[6];
          r.vendor.ackStatus = p[7];
        }
      }
    }
    pos += sz;
  }
  return r;
}

// ---- Relative pointer synthesizer from absolute touchpad reports ----
struct PointerDelta {
  bool valid = false;
  uint8_t buttons = 0;
  int16_t dx = 0;
  int16_t dy = 0;
  int8_t wheel = 0;
  int8_t pan = 0;
};

class TouchpadPointer {
 public:
  void reset() {
    havePrev_ = false;
    prevId_ = 0;
    prevX_ = 0;
    prevY_ = 0;
  }

  PointerDelta update(const TouchpadReport &tp) {
    PointerDelta out;
    out.buttons = tp.buttons & 0x07u;
    const TouchpadFinger *active = nullptr;
    for (unsigned i = 0; i < tp.count && i < 3u; ++i) {
      if (tp.fingers[i].tip && tp.fingers[i].valid) {
        active = &tp.fingers[i];
        break;
      }
    }
    if (!active) {
      havePrev_ = false;
      out.valid = true;
      return out;
    }
    if (havePrev_ && active->id == prevId_) {
      int32_t dx = static_cast<int32_t>(active->x) - static_cast<int32_t>(prevX_);
      int32_t dy = static_cast<int32_t>(active->y) - static_cast<int32_t>(prevY_);
      if (dx > 256) dx = 256;
      if (dx < -256) dx = -256;
      if (dy > 256) dy = 256;
      if (dy < -256) dy = -256;
      out.dx = static_cast<int16_t>(dx);
      out.dy = static_cast<int16_t>(dy);
    }
    prevId_ = active->id;
    prevX_ = active->x;
    prevY_ = active->y;
    havePrev_ = true;
    out.valid = true;
    return out;
  }

 private:
  bool havePrev_ = false;
  uint8_t prevId_ = 0;
  uint16_t prevX_ = 0;
  uint16_t prevY_ = 0;
};

// ---- Hall sensor debounce state machine (active-low GPIO99 lid / GPIO100 table) ----
struct HallDebounce {
  bool initialized = false;
  bool closed = false;
  bool candidate = false;
  uint32_t stableCount = 0;
  uint32_t requiredSamples = 2u;

  // rawLevelHigh = true means pin reads 1 (open for active-low hall); false means 0 (closed).
  // Returns true if the debounced state changed.
  bool update(bool rawLevelHigh) {
    const bool sampleClosed = !rawLevelHigh;
    if (!initialized) {
      initialized = true;
      closed = sampleClosed;
      candidate = sampleClosed;
      stableCount = requiredSamples;
      return true;
    }
    if (sampleClosed == closed) {
      candidate = closed;
      stableCount = requiredSamples;
      return false;
    }
    if (sampleClosed != candidate) {
      candidate = sampleClosed;
      stableCount = 1u;
      return false;
    }
    if (stableCount < requiredSamples) {
      ++stableCount;
      if (stableCount >= requiredSamples) {
        closed = candidate;
        return true;
      }
    }
    return false;
  }
};

// ---- Fail-safe poll / backoff planner ----
// When no physical keyboard is attached or the MCU never ACKs, the planner backs off
// to parked mode (zero polling wakeups, zero error spam).
enum class LinkState : uint8_t {
  disabled = 0,
  probing,
  absentParked,   // No physical keyboard detected — zero polling wakeups, zero spam.
  detachedIdle,   // MCU alive, cover detached.
  attachedIdle,   // Cover attached, no recent input.
  attachedActive, // Cover attached, reports flowing.
  sleeping,       // System in s2idle.
};

struct PollPlan {
  static constexpr uint32_t kActiveMs = 4u;
  static constexpr uint32_t kIdleMs = 30u;
  static constexpr uint32_t kDetachedMs = 200u;
  static constexpr uint32_t kMaxProbeErrors = 3u;

  LinkState state = LinkState::disabled;
  uint32_t consecutiveProbeErrors = 0;
  bool absentLogged = false;

  void reset(bool enabled) {
    state = enabled ? LinkState::probing : LinkState::disabled;
    consecutiveProbeErrors = 0;
    absentLogged = false;
  }

  // Returns true only on the single transition to absentParked so caller logs once.
  bool noteProbeFailure() {
    if (state == LinkState::absentParked || state == LinkState::disabled) return false;
    if (++consecutiveProbeErrors >= kMaxProbeErrors) {
      state = LinkState::absentParked;
      if (!absentLogged) {
        absentLogged = true;
        return true;
      }
    }
    return false;
  }

  void noteMcuAlive(bool attached, bool hadInput) {
    consecutiveProbeErrors = 0;
    if (!attached) {
      state = LinkState::detachedIdle;
    } else if (hadInput) {
      state = LinkState::attachedActive;
    } else {
      state = LinkState::attachedIdle;
    }
  }

  void noteSleep(bool sleep) {
    if (sleep) {
      state = LinkState::sleeping;
    } else if (state == LinkState::sleeping) {
      state = absentLogged ? LinkState::absentParked : LinkState::probing;
    }
  }

  // Returns 0 when no periodic polling wakeup should be scheduled (disabled/absent/sleeping).
  uint32_t nextPollMs() const {
    switch (state) {
    case LinkState::attachedActive: return kActiveMs;
    case LinkState::attachedIdle: return kIdleMs;
    case LinkState::detachedIdle: return kDetachedMs;
    case LinkState::probing: return kDetachedMs;
    case LinkState::disabled:
    case LinkState::absentParked:
    case LinkState::sleeping: return 0u;
    }
    return 0u;
  }

  bool shouldEmitErrorLog() const {
    return state != LinkState::absentParked && state != LinkState::disabled &&
           consecutiveProbeErrors < kMaxProbeErrors;
  }
};

}  // namespace muyukb

#endif  // MUYU_KEYBOARD_WN8030_PROTOCOL_H
