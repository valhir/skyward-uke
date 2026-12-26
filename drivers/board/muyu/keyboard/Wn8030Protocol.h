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
  static constexpr uint32_t kActiveHoldMs = 350u;
  static constexpr uint32_t kIdleMs = 30u;
  static constexpr uint32_t kDetachedMs = 200u;
  static constexpr uint32_t kMaxProbeErrors = 3u;
  static constexpr unsigned kMaxReadAgainDrain = 8u;

  LinkState state = LinkState::disabled;
  uint32_t consecutiveProbeErrors = 0;
  uint32_t lastInputMs = 0;
  bool hasLastInput = false;
  bool absentLogged = false;

  void reset(bool enabled) {
    state = enabled ? LinkState::probing : LinkState::disabled;
    consecutiveProbeErrors = 0;
    lastInputMs = 0;
    hasLastInput = false;
    absentLogged = false;
  }

  // Returns true only on the single transition to absentParked so caller logs once.
  bool noteProbeFailure() {
    if (state == LinkState::absentParked || state == LinkState::disabled) return false;
    if (++consecutiveProbeErrors >= kMaxProbeErrors) {
      state = LinkState::absentParked;
      hasLastInput = false;
      if (!absentLogged) {
        absentLogged = true;
        return true;
      }
    }
    return false;
  }

  void noteMcuAlive(bool attached, bool hadInput, uint32_t nowMs = 0u) {
    consecutiveProbeErrors = 0;
    if (!attached) {
      hasLastInput = false;
      state = LinkState::detachedIdle;
    } else if (hadInput) {
      lastInputMs = nowMs;
      hasLastInput = true;
      state = LinkState::attachedActive;
    } else if (hasLastInput && (nowMs - lastInputMs) < kActiveHoldMs) {
      state = LinkState::attachedActive;
    } else {
      hasLastInput = false;
      state = LinkState::attachedIdle;
    }
  }

  void noteSleep(bool sleep) {
    if (sleep) {
      hasLastInput = false;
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

// ---- TLMM / GENI I2C IRQ constants (qupv3_se3_i2c @ 0x00a8c000, gpio116 irq_pin) ----
constexpr uint32_t kGeniIrqStatusOffset = 0x610u;
constexpr uint32_t kGeniIrqEnableSetOffset = 0x614u;
constexpr uint32_t kGeniIrqClearOffset = 0x618u;
constexpr uint32_t kTlmmIntrEnableBit = (1u << 0);
constexpr uint32_t kTlmmIntrRawStatusEnableBit = (1u << 4);

constexpr uint8_t kLedCapsOn = 0xfdu;
constexpr uint8_t kLedCapsOff = 0xfcu;
constexpr uint8_t kLedMicOn = 0xf7u;
constexpr uint8_t kLedMicOff = 0xf3u;

// ---- Cover HID report packers (Report ID 0x05 keyboard, 0x06 consumer) ----
inline void packCoverKeyboardReport(const KeyboardReport &kb, uint8_t out[9]) {
  out[0] = kReportKeyboard;
  out[1] = kb.modifiers;
  out[2] = 0u;
  for (unsigned i = 0; i < 6u; ++i) out[3u + i] = kb.keys[i];
}

inline void packCoverConsumerReport(const ConsumerReport &c, uint8_t out[3]) {
  out[0] = kReportConsumer;
  out[1] = static_cast<uint8_t>(c.usage & 0xffu);
  out[2] = static_cast<uint8_t>((c.usage >> 8) & 0xffu);
}

// Tracks currently pressed keyboard keys, consumer usage, and mouse buttons so
// s2idle sleep and cover detach cleanly emit release reports with zero stuck keys.
struct KeyStateTracker {
  KeyboardReport keyboard{};
  ConsumerReport consumer{};
  uint8_t mouseButtons = 0;
  bool dirty = false;

  bool hasHeldInput() const {
    if (keyboard.modifiers != 0 || consumer.usage != 0 || mouseButtons != 0) return true;
    for (unsigned i = 0; i < 6u; ++i) {
      if (keyboard.keys[i] != 0) return true;
    }
    return false;
  }

  void onKeyboard(const KeyboardReport &r) {
    keyboard = r;
    dirty = true;
  }

  void onConsumer(const ConsumerReport &r) {
    consumer = r;
    dirty = true;
  }

  void onMouse(const MouseReport &r) {
    mouseButtons = r.buttons;
    dirty = true;
  }

  // Returns true if any non-zero input was held and released.
  bool buildReleaseReports(uint8_t kbOut[9], uint8_t consumerOut[3]) {
    const bool wasHeld = hasHeldInput();
    keyboard = KeyboardReport{};
    consumer = ConsumerReport{};
    mouseButtons = 0;
    dirty = false;
    packCoverKeyboardReport(keyboard, kbOut);
    packCoverConsumerReport(consumer, consumerOut);
    return wasHeld;
  }
};

// ---- Clean-room MTCompactV7 (report 0x31) contact frame assembler ----
// Maps muyu touchpad geometry (X: 0..3199, Y: 0..2135) into AppleTopCaseDriverV2
// Family ID 110 MTCompactV7 signed 13-bit coordinates with Y inversion, palm
// lifting, 1..8 finger PTP hybrid staging, stable slot IDs 1..15, jump retirement
// after > 60 ms pauses, and 4-byte empty convergence frame on last contact lift.
constexpr uint8_t kMtReportId = 0x31u;
constexpr unsigned kMtSlots = 15u;
constexpr unsigned kMtMaxFingers = 8u;
constexpr unsigned kMtMaxReportBytes = 144u;
constexpr unsigned kMtMaxOutFrames = 3u;
constexpr int32_t kMtJumpCounts = 300;
constexpr uint32_t kMtStageTimeoutMs = 8u;
constexpr uint32_t kMtPointerGapMs = 60u;

struct MtFinger {
  uint8_t contactId = 0;
  uint16_t x = 0;
  uint16_t y = 0;
};

struct MtSlot {
  bool active = false;
  bool touching = false;
  uint8_t contactId = 0;
  uint16_t x = 0;
  uint16_t y = 0;
};

struct MtBatch {
  unsigned count = 0;
  uint32_t length[kMtMaxOutFrames] = {};
  uint8_t data[kMtMaxOutFrames][kMtMaxReportBytes] = {};
};

class MtTracker {
 public:
  bool keepLoneContact = true;
  uint32_t reports = 0;
  uint32_t sent = 0;
  uint32_t restarts = 0;
  uint32_t palmsLifted = 0;

  void reset() { *this = MtTracker{}; }

  // Scales a raw muyu touchpad report into MTCompactV7 contact frame(s).
  unsigned processTouchpad(const TouchpadReport &raw, uint32_t nowMs, MtBatch &out) {
    out.count = 0;
    ++reports;

    // Count touching contacts for lone-contact unconfident finger preservation.
    unsigned touching = 0;
    for (unsigned i = 0; i < 3u; ++i) {
      if (raw.fingers[i].tip) ++touching;
    }

    MtFinger pkt[3] = {};
    uint8_t pktCount = 0;
    for (unsigned i = 0; i < 3u; ++i) {
      const TouchpadFinger &f = raw.fingers[i];
      if (!f.tip) continue;
      bool confident = f.valid;
      if (!confident) {
        bool trackedActive = false;
        for (unsigned s = 0; s < kMtSlots; ++s) {
          if (slots_[s].active && slots_[s].touching && slots_[s].contactId == f.id) {
            trackedActive = true;
            break;
          }
        }
        if ((keepLoneContact && touching == 1u) || trackedActive) {
          confident = true;
        } else {
          ++palmsLifted;
          continue;
        }
      }
      uint16_t cx = f.x > kTouchpadMaxX ? kTouchpadMaxX : f.x;
      uint16_t cy = f.y > kTouchpadMaxY ? kTouchpadMaxY : f.y;
      // Invert Y so origin matches Apple trackpad convention (bottom-left -> top-left hinge).
      cy = static_cast<uint16_t>(kTouchpadMaxY - cy);
      stageAdd(pkt, pktCount, f.id, cx, cy);
    }

    const uint8_t rawButtons = raw.buttons;
    const uint8_t count = raw.count;

    // Handle continuation packets for 4..8 finger hybrid PTP reports.
    if (stagedPacketsLeft_ > 0) {
      if (count == 0 && pktCount > 0 && (nowMs - stagedAtMs_) <= kMtStageTimeoutMs) {
        stagedButtons_ |= rawButtons;
        for (uint8_t i = 0; i < pktCount; ++i) {
          stageAdd(staged_, stagedCount_, pkt[i].contactId, pkt[i].x, pkt[i].y);
        }
        --stagedPacketsLeft_;
        if (stagedPacketsLeft_ == 0) {
          commitFrame(staged_, stagedCount_, stagedButtons_, nowMs, out);
          stagedCount_ = 0;
          stagedButtons_ = 0;
        }
        return out.count;
      }
      stagedPacketsLeft_ = 0;
      commitFrame(staged_, stagedCount_, stagedButtons_, stagedAtMs_, out);
      stagedCount_ = 0;
      stagedButtons_ = 0;
    }

    if (count == 0 && pktCount > 0) return out.count;

    if (count > 3u && pktCount > 0) {
      const uint8_t capped = count > kMtMaxFingers ? static_cast<uint8_t>(kMtMaxFingers) : count;
      stagedCount_ = 0;
      for (uint8_t i = 0; i < pktCount; ++i) {
        stageAdd(staged_, stagedCount_, pkt[i].contactId, pkt[i].x, pkt[i].y);
      }
      stagedButtons_ = rawButtons;
      stagedAtMs_ = nowMs;
      stagedPacketsLeft_ = static_cast<uint8_t>((capped - 1u) / 3u);
      return out.count;
    }

    commitFrame(pkt, pktCount, rawButtons, nowMs, out);
    return out.count;
  }

  // Emits lift frames (state 7) for any active contacts + 4-byte empty convergence frame,
  // clearing all slots and staged packets so no ghost fingers survive sleep or detach.
  unsigned releaseAll(uint32_t nowMs, MtBatch &out) {
    out.count = 0;
    stagedCount_ = 0;
    stagedPacketsLeft_ = 0;
    stagedButtons_ = 0;
    MtFinger empty[1] = {};
    const bool hadActive = (fingersDown_ != 0) || (buttons_ != 0);
    commitFrame(empty, 0, 0, nowMs, out);
    if (!hadActive) out.count = 0;
    return out.count;
  }

  uint8_t activeContacts() const { return fingersDown_; }

 private:
  MtSlot slots_[kMtSlots] = {};
  MtFinger staged_[kMtMaxFingers] = {};
  uint8_t stagedCount_ = 0;
  uint8_t stagedPacketsLeft_ = 0;
  uint8_t stagedButtons_ = 0;
  uint32_t stagedAtMs_ = 0;
  uint8_t buttons_ = 0;
  uint8_t fingersDown_ = 0;
  bool tsStarted_ = false;
  uint16_t retiredLast_ = 0;
  uint32_t atMs_ = 0;
  uint32_t lastTs21_ = 0;

  static void stageAdd(MtFinger *list, uint8_t &count, uint8_t id, uint16_t x, uint16_t y) {
    for (uint8_t i = 0; i < count; ++i) {
      if (list[i].contactId == id) {
        list[i].x = x;
        list[i].y = y;
        return;
      }
    }
    if (count < kMtMaxFingers) {
      list[count].contactId = id;
      list[count].x = x;
      list[count].y = y;
      ++count;
    }
  }

  uint32_t nextTs21(uint32_t targetMs) {
    if (!tsStarted_) {
      tsStarted_ = true;
      lastTs21_ = targetMs;
    } else if (static_cast<int32_t>(targetMs - lastTs21_) <= 0) {
      lastTs21_ += 1u;
    } else {
      lastTs21_ = targetMs;
    }
    return lastTs21_ & 0x1fffffu;
  }

  static void packHeader(uint8_t out[4], uint8_t button, uint32_t ts21) {
    const uint32_t hdr = (uint32_t(button & 1u)) | ((ts21 & 0x1fffffu) << 3);
    out[0] = kMtReportId;
    out[1] = static_cast<uint8_t>(hdr & 0xffu);
    out[2] = static_cast<uint8_t>((hdr >> 8) & 0xffu);
    out[3] = static_cast<uint8_t>((hdr >> 16) & 0xffu);
  }

  static void packContact(uint8_t c[9], uint16_t x, uint16_t y, uint8_t cstate,
                          uint8_t pressure, uint8_t slotId) {
    const uint32_t cx = x > kTouchpadMaxX ? kTouchpadMaxX : x;
    const uint32_t cy = y > kTouchpadMaxY ? kTouchpadMaxY : y;
    // Scale muyu coordinates (0..3199, 0..2135) into MTCompactV7 signed 13-bit surface range.
    const int32_t rawX = static_cast<int32_t>((cx * 4674u + (kTouchpadMaxX / 2u)) / kTouchpadMaxX) - 2337;
    const int32_t rawY = static_cast<int32_t>((cy * 2775u + (kTouchpadMaxY / 2u)) / kTouchpadMaxY) - 2500;
    const uint32_t ux = static_cast<uint32_t>(rawX) & 0x1fffu;
    const uint32_t uy = static_cast<uint32_t>(rawY) & 0x1fffu;
    c[0] = static_cast<uint8_t>(ux & 0xffu);
    c[1] = static_cast<uint8_t>(((ux >> 8) & 0x1fu) | ((uy & 0x07u) << 5));
    c[2] = static_cast<uint8_t>((uy >> 3) & 0xffu);
    c[3] = static_cast<uint8_t>(((uy >> 11) & 0x03u) | (2u << 2) | ((uint32_t(cstate) & 0x07u) << 5));
    if (cstate == 7u) {
      c[4] = 0; c[5] = 0; c[6] = 0; c[7] = 0;
    } else {
      c[4] = 100u; c[5] = 100u; c[6] = 30u; c[7] = pressure;
    }
    // Angle = 4 (none) in bits [7:5], slot ID 1..15 in bits [3:0].
    c[8] = static_cast<uint8_t>((slotId & 0x0fu) | (4u << 5));
  }

  void commitFrame(const MtFinger *fingers, uint8_t nfingers, uint8_t rawButtons,
                   uint32_t frameMs, MtBatch &out) {
    const uint8_t button = (rawButtons & 3u) ? 1u : 0u;
    const bool hadFingers = (fingersDown_ != 0);
    const bool paused = hadFingers && ((frameMs - atMs_) > kMtPointerGapMs);
    atMs_ = frameMs;

    uint8_t matchedSlot[kMtSlots] = {};
    uint8_t retiredSlot[kMtSlots] = {};
    int fingerSlot[kMtMaxFingers];
    for (uint8_t i = 0; i < nfingers && i < kMtMaxFingers; ++i) fingerSlot[i] = -1;

    for (uint8_t i = 0; i < nfingers && i < kMtMaxFingers; ++i) {
      for (unsigned s = 0; s < kMtSlots; ++s) {
        if (!slots_[s].active || matchedSlot[s] || retiredSlot[s]) continue;
        if (slots_[s].contactId != fingers[i].contactId) continue;
        const int32_t dx = int32_t(fingers[i].x) - int32_t(slots_[s].x);
        const int32_t dy = int32_t(fingers[i].y) - int32_t(slots_[s].y);
        const int32_t dist = (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy);
        if (paused && dist > kMtJumpCounts) {
          retiredSlot[s] = 1u;
          ++restarts;
        } else {
          matchedSlot[s] = 1u;
          fingerSlot[i] = static_cast<int>(s);
        }
        break;
      }
    }
    for (unsigned s = 0; s < kMtSlots; ++s) {
      if (slots_[s].active && !matchedSlot[s]) retiredSlot[s] = 1u;
    }

    uint16_t usedMask = 0;
    for (unsigned s = 0; s < kMtSlots; ++s) {
      if (matchedSlot[s] || retiredSlot[s]) usedMask |= static_cast<uint16_t>(1u << s);
    }

    if (out.count >= kMtMaxOutFrames) return;
    uint8_t *frame = out.data[out.count];
    unsigned nrecords = 0;
    bool hadRetired = false;

    for (unsigned s = 0; s < kMtSlots; ++s) {
      if (!retiredSlot[s]) continue;
      packContact(frame + 4u + 9u * nrecords, slots_[s].x, slots_[s].y, 7u, 0u, static_cast<uint8_t>(s + 1u));
      ++nrecords;
      hadRetired = true;
      slots_[s].active = false;
      slots_[s].touching = false;
    }

    bool primaryAssigned = false;
    for (uint8_t i = 0; i < nfingers && i < kMtMaxFingers; ++i) {
      int slot = fingerSlot[i];
      uint8_t cstate = 4u;
      if (slot < 0) {
        // Avoid reusing a slot lifted on the previous frame unless no other slot is free.
        for (unsigned pass = 0; pass < 2u && slot < 0; ++pass) {
          const uint16_t avoid = static_cast<uint16_t>(usedMask | (pass ? 0u : retiredLast_));
          for (unsigned s = 0; s < kMtSlots; ++s) {
            if ((avoid & static_cast<uint16_t>(1u << s)) == 0) {
              slot = static_cast<int>(s);
              usedMask |= static_cast<uint16_t>(1u << s);
              break;
            }
          }
        }
        if (slot < 0) continue;
        cstate = 3u;
        slots_[slot].active = true;
        slots_[slot].contactId = fingers[i].contactId;
      }
      slots_[slot].touching = true;
      slots_[slot].x = fingers[i].x;
      slots_[slot].y = fingers[i].y;
      const uint8_t pressure = (button && !primaryAssigned) ? 100u : 10u;
      primaryAssigned = true;
      packContact(frame + 4u + 9u * nrecords, fingers[i].x, fingers[i].y, cstate,
                  pressure, static_cast<uint8_t>(slot + 1));
      ++nrecords;
    }

    unsigned activeNow = 0;
    for (unsigned s = 0; s < kMtSlots; ++s) {
      if (slots_[s].active) ++activeNow;
    }
    fingersDown_ = static_cast<uint8_t>(activeNow);

    if (nrecords == 0 && button == buttons_) return;
    buttons_ = button;
    uint16_t retiredMask = 0;
    for (unsigned s = 0; s < kMtSlots; ++s) {
      if (retiredSlot[s]) retiredMask |= static_cast<uint16_t>(1u << s);
    }
    retiredLast_ = retiredMask;

    packHeader(frame, button, nextTs21(frameMs));
    out.length[out.count] = 4u + 9u * nrecords;
    ++out.count;
    ++sent;

    if (hadRetired && activeNow == 0 && button == 0 && out.count < kMtMaxOutFrames) {
      uint8_t *empty = out.data[out.count];
      packHeader(empty, 0u, nextTs21(lastTs21_ + 1u));
      out.length[out.count] = 4u;
      ++out.count;
      ++sent;
      retiredLast_ = 0;
    }
  }
};

// ---- WN8030 RAM firmware upload helper (callback-driven, host-testable) ----
enum class FwUploadStatus : uint8_t {
  ok = 0,
  invalidImage,
  badRomId,
  ioError,
  headerRejected,
  verifyRejected,
  aborted,
};

struct FirmwareUploadOps {
  void *ctx = nullptr;
  bool (*writeBytes)(void *ctx, const uint8_t *data, size_t len) = nullptr;
  bool (*readBootByte)(void *ctx, uint8_t *out) = nullptr;
  bool (*shouldAbort)(void *ctx) = nullptr;
};

inline FwUploadStatus uploadWn8030Firmware(const uint8_t *image, size_t imageLen,
                                           const FirmwareUploadOps &ops) {
  if (!ops.writeBytes || !ops.readBootByte) return FwUploadStatus::ioError;
  const FirmwareHeader hdr = parseFirmwareImage(image, imageLen);
  if (!hdr.valid) return FwUploadStatus::invalidImage;

  auto aborted = [&]() { return ops.shouldAbort && ops.shouldAbort(ops.ctx); };
  auto queryState = [&](uint8_t &stateOut) -> bool {
    uint8_t cmd[2] = {};
    buildRomCmd(kRomCmdState, cmd);
    return ops.writeBytes(ops.ctx, cmd, sizeof(cmd)) && ops.readBootByte(ops.ctx, &stateOut);
  };

  if (aborted()) return FwUploadStatus::aborted;

  uint8_t idCmd[2] = {};
  uint8_t bootId = 0;
  buildRomCmd(kRomCmdId, idCmd);
  if (!ops.writeBytes(ops.ctx, idCmd, sizeof(idCmd)) || !ops.readBootByte(ops.ctx, &bootId)) {
    return FwUploadStatus::ioError;
  }
  if (bootId != kBootIdExpected) return FwUploadStatus::badRomId;

  uint8_t hdrPkt[kRomHeaderWireBytes] = {};
  if (!buildRomHeaderPacket(image, imageLen, hdrPkt)) return FwUploadStatus::invalidImage;
  if (!ops.writeBytes(ops.ctx, hdrPkt, sizeof(hdrPkt))) return FwUploadStatus::ioError;

  uint8_t state = 0;
  if (!queryState(state)) return FwUploadStatus::ioError;
  if (state != kRomStateHeader) return FwUploadStatus::headerRejected;

  uint32_t offset = 0;
  uint8_t dataPkt[kRomDataWireBytes] = {};
  while (offset < hdr.codeSize) {
    if (aborted()) return FwUploadStatus::aborted;
    const uint32_t rem = hdr.codeSize - offset;
    const size_t chunkLen = rem < kRomDataChunkBytes ? rem : kRomDataChunkBytes;
    const size_t pktLen = buildRomDataPacket(image + kImageCodeOffset + offset, chunkLen, offset, dataPkt);
    if (pktLen == 0) return FwUploadStatus::invalidImage;
    if (!ops.writeBytes(ops.ctx, dataPkt, pktLen)) return FwUploadStatus::ioError;
    offset += static_cast<uint32_t>(chunkLen);
  }

  if (aborted()) return FwUploadStatus::aborted;
  uint8_t verifyCmd[2] = {};
  buildRomCmd(kRomCmdVerify, verifyCmd);
  if (!ops.writeBytes(ops.ctx, verifyCmd, sizeof(verifyCmd))) return FwUploadStatus::ioError;
  if (!queryState(state)) return FwUploadStatus::ioError;
  if (state != kRomStateVerified) return FwUploadStatus::verifyRejected;

  if (aborted()) return FwUploadStatus::aborted;
  uint8_t bootCmd[2] = {};
  buildRomCmd(kRomCmdBoot, bootCmd);
  if (!ops.writeBytes(ops.ctx, bootCmd, sizeof(bootCmd))) return FwUploadStatus::ioError;
  return FwUploadStatus::ok;
}

// ---- s2idle suspend/resume recovery coordinator ----
// Parks IRQ (GPIO116) & sleep_pin (GPIO98) on sleep, releases held keys/MT contacts,
// and cleanly re-syncs WN8030 + Hall state on wake without stranding either.
struct SleepResumeState {
  bool sleepPinAsserted = false;
  bool irqArmed = false;
  bool needsResync = false;
  bool wasMcuAlive = false;
  uint32_t sleepCycles = 0;
  uint32_t resyncCount = 0;
  uint32_t stuckKeyReleases = 0;
  uint32_t resetPulses = 0;

  // Returns true if any held keyboard/consumer/touchpad state had to be released.
  bool enterSleep(bool mcuAlive, KeyStateTracker &keys, MtTracker &mt, uint32_t nowMs,
                  uint8_t kbRel[9], uint8_t consRel[3], MtBatch &mtRel, PollPlan &poll) {
    wasMcuAlive = mcuAlive;
    irqArmed = false;
    sleepPinAsserted = true;
    needsResync = mcuAlive;
    ++sleepCycles;
    poll.noteSleep(true);

    const bool hadKeys = keys.buildReleaseReports(kbRel, consRel);
    const unsigned mtFrames = mt.releaseAll(nowMs, mtRel);
    if (hadKeys || mtFrames > 0) {
      ++stuckKeyReleases;
      return true;
    }
    return false;
  }

  // Returns true if the caller must pulse reset_pin (GPIO127) and re-sync WN8030.
  bool exitSleep(bool rawLidHigh, bool rawTableHigh, HallDebounce &lid, HallDebounce &table,
                 PollPlan &poll) {
    sleepPinAsserted = false;
    // Re-anchor Hall debouncers directly to fresh post-wake pin levels so lid/tablet
    // state can never stay stranded across s2idle.
    lid.initialized = false;
    table.initialized = false;
    lid.update(rawLidHigh);
    table.update(rawTableHigh);
    poll.noteSleep(false);
    return needsResync && wasMcuAlive;
  }

  void beginResetPulse() { ++resetPulses; }

  void completeResync(bool ok, PollPlan &poll) {
    needsResync = false;
    if (ok) {
      irqArmed = true;
      ++resyncCount;
      poll.noteMcuAlive(false, false);
    } else {
      irqArmed = false;
      poll.noteProbeFailure();
    }
  }
};

}  // namespace muyukb

#endif  // MUYU_KEYBOARD_WN8030_PROTOCOL_H
