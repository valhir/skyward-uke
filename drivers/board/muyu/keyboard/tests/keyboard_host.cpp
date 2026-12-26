// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026 xiaomipad7pro-macos contributors.
//
// Host ASan+UBSan unit tests for MuyuKeyboard (DTB constants, BitI2c,
// WN8030 frame parser/command builders, touchpad pointer, Hall debounce,
// fail-safe PollPlan, and HID descriptors).
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "KeyboardBoardMuyu.h"
#include "BitI2c.h"
#include "HidDescriptors.h"
#include "Wn8030Protocol.h"

using namespace muyukb;

static int gFailures = 0;
#define CHECK(expr)                                                                 \
  do {                                                                              \
    if (!(expr)) {                                                                  \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);               \
      ++gFailures;                                                                  \
    }                                                                               \
  } while (0)

struct FakeI2cBus {
  bool sdaOutHigh = true;
  bool sclOutHigh = true;
  bool slavePullSdaLow = false;
  bool slaveHoldSclLow = false;
  unsigned stretchLeft = 0;
  bool busStuckLow = false;
  unsigned clockPulses = 0;
  bool prevScl = true;
  bool ackAddr = true;
  bool ackData = true;

  // Simple byte-level I2C slave responder for protocol test
  uint8_t rxBuf[64] = {};
  size_t rxLen = 0;
  uint8_t txBuf[64] = {};
  size_t txLen = 0;
  size_t txPos = 0;
  bool inFrame = false;
  bool isRead = false;
  uint8_t curByte = 0;
  int bitIdx = 0;
  bool bytePhaseAck = false;
  bool addrPhase = true;
  bool ackThisBit = false;
  bool slaveDriving = false;

  void onLineChange() {
    const bool sda = lineSda();
    const bool scl = lineScl();
    if (scl && !prevScl) {
      ++clockPulses;
      if (inFrame) {
        if (!bytePhaseAck) {
          if (!isRead) {
            curByte = static_cast<uint8_t>((curByte << 1) | (sda ? 1u : 0u));
            if (++bitIdx == 8) {
              bytePhaseAck = true;
              if (addrPhase) {
                isRead = (curByte & 1u) != 0;
                ackThisBit = ackAddr;
                if (isRead) txPos = 0;
              } else {
                if (rxLen < sizeof(rxBuf)) rxBuf[rxLen++] = curByte;
                ackThisBit = ackData;
              }
              curByte = 0;
              bitIdx = 0;
            }
          } else {
            if (++bitIdx == 8) {
              bytePhaseAck = true;
              bitIdx = 0;
            }
          }
        } else {
          // ACK bit sampled
          bytePhaseAck = false;
          if (addrPhase) {
            addrPhase = false;
          }
        }
      }
    }
    prevScl = scl;
  }

  bool lineSda() const {
    if (busStuckLow) return false;
    if (slavePullSdaLow) return false;
    return sdaOutHigh;
  }

  bool lineScl() const {
    if (slaveHoldSclLow) return false;
    return sclOutHigh;
  }
};

static void fakeSda(void *ctx, bool release) {
  auto *b = static_cast<FakeI2cBus *>(ctx);
  const bool oldSda = b->lineSda();
  b->sdaOutHigh = release;
  const bool newSda = b->lineSda();
  if (b->lineScl() && oldSda && !newSda) {
    // START / repeated START
    b->inFrame = true;
    b->addrPhase = true;
    b->isRead = false;
    b->bytePhaseAck = false;
    b->bitIdx = 0;
    b->curByte = 0;
    b->slavePullSdaLow = false;
  } else if (b->lineScl() && !oldSda && newSda) {
    // STOP
    b->inFrame = false;
    b->slavePullSdaLow = false;
  }
}

static void fakeScl(void *ctx, bool release) {
  auto *b = static_cast<FakeI2cBus *>(ctx);
  if (release && b->stretchLeft > 0) {
    --b->stretchLeft;
    b->slaveHoldSclLow = true;
  } else if (release) {
    b->slaveHoldSclLow = false;
  }
  b->sclOutHigh = release;
  if (!release) {
    // Falling edge: drive ACK or read bit
    b->slavePullSdaLow = false;
    if (b->inFrame && b->bytePhaseAck && (!b->isRead || b->addrPhase)) {
      b->slavePullSdaLow = b->ackThisBit;
    } else if (b->inFrame && b->isRead && !b->bytePhaseAck) {
      const uint8_t byte = (b->txPos < b->txLen) ? b->txBuf[b->txPos] : 0xffu;
      const bool bitHigh = ((byte >> (7 - b->bitIdx)) & 1u) != 0;
      b->slavePullSdaLow = !bitHigh;
      if (b->bitIdx == 7 && b->txPos < b->txLen) ++b->txPos;
    }
  }
  b->onLineChange();
}

static bool fakeReadSda(void *ctx) {
  return static_cast<FakeI2cBus *>(ctx)->lineSda();
}

static bool fakeReadScl(void *ctx) {
  auto *b = static_cast<FakeI2cBus *>(ctx)->slaveHoldSclLow ? static_cast<FakeI2cBus *>(ctx) : nullptr;
  if (b) {
    if (b->stretchLeft > 0) {
      --b->stretchLeft;
      return false;
    }
    b->slaveHoldSclLow = false;
  }
  return static_cast<FakeI2cBus *>(ctx)->lineScl();
}

static void fakeDelay(void *, unsigned) {}

static void testDtbConstants() {
  // Verify exact muyu-live-fdt.dtb facts (not SM8750/SM8550).
  CHECK(kQupSe3Base == 0x00a8c000ULL);
  CHECK(kQupSe3Size == 0x4000ULL);
  CHECK(kQupSe3GicSpi == 0x164u);
  CHECK(kQupSe3ClkFreqHz == 1000000u);
  CHECK(kGpioSda == 12u);
  CHECK(kGpioScl == 13u);
  CHECK(kI2cAddr == 0x4cu);
  CHECK(kGpioIrq == 116u);
  CHECK(kGpioReset == 127u);
  CHECK(kGpioStatus == 128u);
  CHECK(kGpioSleep == 98u);
  CHECK(kGpioLidHall == 99u);
  CHECK(kGpioTableHall == 100u);
  CHECK(kVddMillivolts == 3300u);
  CHECK(kDvddMillivolts == 1800u);
  CHECK(kTlmmBase == kTlmmDtBase + 0x100000ULL);
  CHECK(tlmmCtlOffset(116u) == 116u * 0x1000u);
  CHECK(tlmmIoOffset(116u) == 116u * 0x1000u + 4u);
  CHECK(kTouchpadMaxX == 3199u);
  CHECK(kTouchpadMaxY == 2135u);
}

static void testBitI2c() {
  FakeI2cBus bus;
  LineIo io{&bus, fakeSda, fakeScl, fakeReadSda, fakeReadScl, fakeDelay};
  BitI2c i2c;
  i2c.configure(io, 1u, 100u);

  // Write with clock stretching
  bus.stretchLeft = 3;
  uint8_t cmd[2] = {kRegBoot, kRomCmdId};
  CHECK(i2c.write(kI2cAddr, cmd, sizeof(cmd)) == I2cStatus::ok);
  CHECK(bus.rxLen == 2 && bus.rxBuf[0] == kRegBoot && bus.rxBuf[1] == kRomCmdId);

  // Read register returning boot ID 0xc8
  bus.rxLen = 0;
  bus.txBuf[0] = kBootIdExpected;
  bus.txLen = 1;
  uint8_t id = 0;
  CHECK(i2c.readReg(kI2cAddr, kRegBoot, &id, 1u) == I2cStatus::ok);
  CHECK(id == kBootIdExpected);

  // Address NACK (absent keyboard)
  bus.ackAddr = false;
  CHECK(i2c.write(kI2cAddr, cmd, sizeof(cmd)) == I2cStatus::nackAddress);

  // Data NACK
  bus.ackAddr = true;
  bus.ackData = false;
  CHECK(i2c.write(kI2cAddr, cmd, sizeof(cmd)) == I2cStatus::nackData);
  CHECK(i2c.failedByte == 0);

  // Bus stuck low -> busBusy, then recover fails while still stuck, succeeds after clear.
  bus.busStuckLow = true;
  CHECK(i2c.write(kI2cAddr, cmd, sizeof(cmd)) == I2cStatus::busBusy);
  CHECK(!i2c.recover());
  bus.busStuckLow = false;
  CHECK(i2c.recover());

  // Unconfigured safety
  BitI2c empty;
  CHECK(empty.write(kI2cAddr, cmd, 2u) == I2cStatus::notConfigured);
}

static void testWn8030Protocol() {
  // Runtime command checksum
  uint8_t cmdWire[kCommandWireBytes] = {};
  buildRuntimeCommand(kCmdTouchpadEnable, 1u, cmdWire);
  CHECK(cmdWire[0] == kRegRuntime);
  CHECK(cmdWire[1] == 0x32u);
  CHECK(cmdWire[6] == 0x38u);
  CHECK(cmdWire[7] == kCmdTouchpadEnable);
  CHECK(cmdWire[8] == 0x01u);
  CHECK(cmdWire[9] == 0x01u);
  CHECK(cmdWire[10] == sum8(cmdWire + 3u, 7u));

  // Firmware image validation
  uint8_t fw[kImageCodeOffset + 16] = {};
  memcpy(fw + kImageHeaderOffset, "NANO IC", 7);
  fw[kImageHeaderOffset + 48] = 16;
  uint32_t s = 0;
  for (uint32_t i = 0; i < 16; ++i) {
    fw[kImageCodeOffset + i] = static_cast<uint8_t>(i + 1);
    s += fw[kImageCodeOffset + i];
  }
  fw[kImageHeaderOffset + 52] = static_cast<uint8_t>(s);
  fw[kImageHeaderOffset + 53] = static_cast<uint8_t>(s >> 8);
  FirmwareHeader hdr = parseFirmwareImage(fw, sizeof(fw));
  CHECK(hdr.valid && hdr.codeSize == 16 && hdr.codeSum == s);

  // Corrupt checksum rejected
  fw[kImageCodeOffset] ^= 0xff;
  CHECK(!parseFirmwareImage(fw, sizeof(fw)).valid);

  // Boot ROM header & data packets
  uint8_t romHdr[kRomHeaderWireBytes] = {};
  CHECK(buildRomHeaderPacket(fw, sizeof(fw), romHdr));
  CHECK(romHdr[0] == kRegBoot && romHdr[1] == kRomCmdHeader);

  uint8_t chunk[10] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
  uint8_t romData[kRomDataWireBytes] = {};
  CHECK(buildRomDataPacket(chunk, sizeof(chunk), 0x1020u, romData) == kRomDataWireBytes);
  CHECK(romData[0] == kRegBoot && romData[1] == kRomCmdData);
  CHECK(romData[2] == 0x00 && romData[3] == 0x00 && romData[4] == 0x10 && romData[5] == 0x20);
  CHECK(romData[9] == 10 && romData[10] == 1 && romData[19] == 10);
  CHECK(buildRomDataPacket(chunk, kRomDataChunkBytes + 1u, 0, romData) == 0);

  // Frame parser: keyboard + consumer + attach vendor + frame checksum
  uint8_t frame[kFrameBytes] = {};
  frame[0] = kFrameMagic;
  frame[1] = 0x07;
  frame[2] = 0x39;
  // Keyboard report (9 bytes) at offset 3
  frame[3] = kReportKeyboard;
  frame[4] = 0x02;  // Left Shift
  frame[6] = 0x04;  // 'a'
  // Consumer report (5 bytes) at offset 12
  frame[12] = kReportConsumer;
  frame[13] = 0xe9; // Volume Up LE16
  frame[14] = 0x00;
  // Vendor16 attach report at offset 17
  frame[17] = kReportVendor16;
  frame[19] = 0x38;
  frame[20] = 0x80;
  frame[21] = kVendorAttach;
  frame[22] = 4;
  frame[26] = 0x23;  // bit 0 set = attached
  frame[27] = sum8(frame + 17, 10);
  frame[67] = sum8(frame + 2, 65);

  FrameResult r = parseFrame(frame, nullptr);
  CHECK(r.validHeader && r.frameSumOk && r.readAgain);
  CHECK(r.hasKeyboard && r.keyboard.modifiers == 0x02 && r.keyboard.keys[0] == 0x04);
  CHECK(r.hasConsumer && r.consumer.usage == 0x00e9u);
  CHECK(r.hasVendor && r.vendor.hasAttach && r.vendor.attached && r.vendor.sumOk);

  // ErrorRollOver preserves previous keys
  uint8_t roFrame[kFrameBytes] = {};
  roFrame[0] = kFrameMagic;
  roFrame[2] = 0x4a;
  roFrame[3] = kReportKeyboard;
  roFrame[6] = 0x01; // ErrorRollOver
  roFrame[67] = sum8(roFrame + 2, 65);
  FrameResult rr = parseFrame(roFrame, &r.keyboard);
  CHECK(rr.hasKeyboard && rr.errorRollOver && rr.keyboard.keys[0] == 0x04);

  // Bad magic rejected
  uint8_t bad[kFrameBytes] = {};
  CHECK(!parseFrame(bad, nullptr).validHeader);

  // Truncated report counted cleanly (3 + 32 + 16 = 51; 16 remaining < 27 for touchpad)
  uint8_t trunc[kFrameBytes] = {};
  trunc[0] = kFrameMagic;
  trunc[2] = 0x5b;
  trunc[3] = kReportVendor32;
  trunc[35] = kReportVendor16;
  trunc[51] = kReportTouchpad; // needs 27, only 16 remaining
  trunc[67] = sum8(trunc + 2, 65);
  FrameResult rt = parseFrame(trunc, nullptr);
  CHECK(rt.validHeader && rt.truncatedReports == 1);

  // Touchpad clamping & relative pointer synthesis
  uint8_t tpFrame[kFrameBytes] = {};
  tpFrame[0] = kFrameMagic;
  tpFrame[2] = 0x6c;
  tpFrame[3] = kReportTouchpad;
  tpFrame[4] = 0x01; // left button
  tpFrame[5] = 0x07; // tip + inRange + valid
  tpFrame[6] = 0x01; // contact id 1
  tpFrame[9] = 100;  // X=100
  tpFrame[11] = 200; // Y=200
  tpFrame[29] = 1;   // count = 1
  tpFrame[67] = sum8(tpFrame + 2, 65);
  FrameResult tp1 = parseFrame(tpFrame, nullptr);
  CHECK(tp1.hasTouchpad && tp1.touchpad.count == 1 && tp1.touchpad.fingers[0].x == 100);

  TouchpadPointer ptr;
  PointerDelta d1 = ptr.update(tp1.touchpad);
  CHECK(d1.valid && d1.dx == 0 && d1.dy == 0 && d1.buttons == 1);

  // Move to X=150, Y=180
  tpFrame[9] = 150;
  tpFrame[11] = 180;
  tpFrame[67] = sum8(tpFrame + 2, 65);
  FrameResult tp2 = parseFrame(tpFrame, nullptr);
  PointerDelta d2 = ptr.update(tp2.touchpad);
  CHECK(d2.valid && d2.dx == 50 && d2.dy == -20);

  // Oversize X/Y clamped to DTB limits
  tpFrame[9] = 0xff;
  tpFrame[10] = 0xff;
  tpFrame[11] = 0xff;
  tpFrame[12] = 0xff;
  tpFrame[67] = sum8(tpFrame + 2, 65);
  FrameResult tp3 = parseFrame(tpFrame, nullptr);
  CHECK(tp3.touchpad.fingers[0].x == kTouchpadMaxX && tp3.touchpad.fingers[0].y == kTouchpadMaxY);
}

static void testHallAndPollPlan() {
  HallDebounce lid;
  CHECK(lid.update(true) && !lid.closed);      // initial open
  CHECK(!lid.update(true) && !lid.closed);     // steady open
  CHECK(!lid.update(false) && !lid.closed);    // bounce 1
  CHECK(lid.update(false) && lid.closed);      // confirmed closed
  CHECK(!lid.update(true) && lid.closed);      // bounce 1
  CHECK(lid.update(true) && !lid.closed);      // confirmed open

  // Fail-safe PollPlan: default disabled -> 0 wakeup
  PollPlan p;
  CHECK(p.state == LinkState::disabled && p.nextPollMs() == 0u && !p.shouldEmitErrorLog());

  // Absent keyboard -> parks after kMaxProbeErrors, logs exactly once, 0 wakeups, 0 error spam
  p.reset(true);
  CHECK(p.state == LinkState::probing && p.nextPollMs() == PollPlan::kDetachedMs);
  CHECK(!p.noteProbeFailure());
  CHECK(!p.noteProbeFailure());
  CHECK(p.noteProbeFailure());   // single transition log
  CHECK(p.state == LinkState::absentParked);
  CHECK(p.nextPollMs() == 0u);
  CHECK(!p.shouldEmitErrorLog());
  CHECK(!p.noteProbeFailure());  // no repeat log!
  CHECK(!p.noteProbeFailure());

  // Sleep/wake stays parked if absent
  p.noteSleep(true);
  CHECK(p.nextPollMs() == 0u);
  p.noteSleep(false);
  CHECK(p.state == LinkState::absentParked && p.nextPollMs() == 0u);

  // Alive states & active-hold grace window (prevents 4 ms -> 30 ms drop on first idle poll)
  p.reset(true);
  p.noteMcuAlive(false, false, 100u);
  CHECK(p.nextPollMs() == PollPlan::kDetachedMs);
  p.noteMcuAlive(true, false, 200u);
  CHECK(p.nextPollMs() == PollPlan::kIdleMs);
  p.noteMcuAlive(true, true, 1000u);
  CHECK(p.nextPollMs() == PollPlan::kActiveMs);
  // Idle polls within kActiveHoldMs (350 ms) stay at 4 ms (250 Hz) instead of dropping to 30 ms!
  p.noteMcuAlive(true, false, 1004u);
  CHECK(p.state == LinkState::attachedActive && p.nextPollMs() == PollPlan::kActiveMs);
  p.noteMcuAlive(true, false, 1000u + PollPlan::kActiveHoldMs - 1u);
  CHECK(p.state == LinkState::attachedActive && p.nextPollMs() == PollPlan::kActiveMs);
  // Once grace expires, cleanly drops to 30 ms idle polling.
  p.noteMcuAlive(true, false, 1000u + PollPlan::kActiveHoldMs);
  CHECK(p.state == LinkState::attachedIdle && p.nextPollMs() == PollPlan::kIdleMs);
  // Detach clears active hold immediately.
  p.noteMcuAlive(true, true, 2000u);
  CHECK(p.nextPollMs() == PollPlan::kActiveMs);
  p.noteMcuAlive(false, false, 2010u);
  CHECK(p.nextPollMs() == PollPlan::kDetachedMs);
  p.noteMcuAlive(true, false, 2020u);
  CHECK(p.nextPollMs() == PollPlan::kIdleMs);
}

static void testHidDescriptors() {
  CHECK(kHidVendorId != 0x05acu); // Never spoof Apple VID
  CHECK(sizeof(kKeyboardDescriptor) > 20u);
  CHECK(sizeof(kPointerDescriptor) > 20u);
  CHECK(kKeyboardDescriptor[sizeof(kKeyboardDescriptor) - 1] == 0xc0u);
  CHECK(kPointerDescriptor[sizeof(kPointerDescriptor) - 1] == 0xc0u);
}

static void testMtCompactV7Descriptors() {
  // Cover keyboard stays generic (non-Apple VID) and omits iPadOS usage 0x66 power key.
  CHECK(kCoverKeyboardVendorId != 0x05acu);
  CHECK(kCoverKeyboardVendorId == 0x15d9u);
  CHECK(kCoverKeyboardProductId == 0x00a3u);
  CHECK(sizeof(kCoverKeyboardDescriptor) > 30u);
  CHECK(kCoverKeyboardDescriptor[sizeof(kCoverKeyboardDescriptor) - 1] == 0xc0u);
  for (size_t i = 0; i + 1 < sizeof(kCoverKeyboardDescriptor); ++i) {
    CHECK(!(kCoverKeyboardDescriptor[i] == 0x09u && kCoverKeyboardDescriptor[i + 1] == 0x66u));
  }

  // Trackpad matches AppleTopCaseDriverV2 FIFO / Family ID 110 identity.
  CHECK(strcmp(kCoverTrackpadTransport, "FIFO") == 0);
  CHECK(kCoverTrackpadVendorId == 0u && kCoverTrackpadProductId == 0u);
  CHECK(kCoverMtFamilyId == 110u);
  CHECK(kTrackpadMtDescriptor[sizeof(kTrackpadMtDescriptor) - 1] == 0xc0u);

  // Verify all 6 static device-property Feature Reports and reject unknown IDs.
  const uint8_t ids[6] = {0xd1u, 0xd3u, 0xd9u, 0xd0u, 0xa1u, 0x7fu};
  const size_t lens[6] = {2u, 15u, 17u, 16u, 7u, 3u};
  for (unsigned i = 0; i < 6u; ++i) {
    const uint8_t *bytes = nullptr;
    size_t len = 0;
    CHECK(lookupMtFeatureReport(ids[i], &bytes, &len));
    CHECK(bytes != nullptr && len == lens[i] && bytes[0] == ids[i]);
  }
  CHECK(kMtFeatureD1[1] == kCoverMtFamilyId);
  const uint8_t *bad = nullptr;
  size_t badLen = 0;
  CHECK(!lookupMtFeatureReport(0xeeu, &bad, &badLen));
}

static int16_t decodeMtX(const uint8_t c[9]) {
  const uint32_t ux = uint32_t(c[0]) | (uint32_t(c[1] & 0x1fu) << 8);
  return static_cast<int16_t>((ux & 0x1000u) ? (int32_t(ux) - 0x2000) : int32_t(ux));
}

static int16_t decodeMtY(const uint8_t c[9]) {
  const uint32_t uy = (uint32_t(c[1]) >> 5) | (uint32_t(c[2]) << 3) | (uint32_t(c[3] & 0x03u) << 11);
  return static_cast<int16_t>((uy & 0x1000u) ? (int32_t(uy) - 0x2000) : int32_t(uy));
}

static void testMtTrackerContacts() {
  MtTracker mt;
  MtBatch batch{};

  // Single contact land at (0, kTouchpadMaxY) -> after Y inversion (0, 0) -> (-2337, -2500).
  TouchpadReport r{};
  r.count = 1;
  r.fingers[0] = TouchpadFinger{true, true, true, 1u, 0u, kTouchpadMaxY};
  CHECK(mt.processTouchpad(r, 100u, batch) == 1u);
  CHECK(batch.length[0] == 4u + 9u);
  CHECK(batch.data[0][0] == kMtReportId);
  CHECK(((batch.data[0][4 + 3] >> 5) & 0x7u) == 3u);  // state 3 = land
  const uint8_t firstSlot = batch.data[0][4 + 8] & 0x0fu;
  CHECK(firstSlot >= 1u && firstSlot <= 15u);
  CHECK(decodeMtX(batch.data[0] + 4) == -2337);
  CHECK(decodeMtY(batch.data[0] + 4) == -2500);

  // Move to (kTouchpadMaxX, 0) -> after Y inversion (3199, 2135) -> (+2337, +275).
  r.fingers[0].x = kTouchpadMaxX;
  r.fingers[0].y = 0u;
  CHECK(mt.processTouchpad(r, 110u, batch) == 1u);
  CHECK(((batch.data[0][4 + 3] >> 5) & 0x7u) == 4u);  // state 4 = tracking
  CHECK((batch.data[0][4 + 8] & 0x0fu) == firstSlot);
  CHECK(decodeMtX(batch.data[0] + 4) == 2337);
  CHECK(decodeMtY(batch.data[0] + 4) == 275);

  // Lift last finger -> state 7 lift frame + 4-byte empty convergence frame.
  TouchpadReport empty{};
  CHECK(mt.processTouchpad(empty, 120u, batch) == 2u);
  CHECK(batch.length[0] == 4u + 9u);
  CHECK(((batch.data[0][4 + 3] >> 5) & 0x7u) == 7u);
  CHECK(batch.length[1] == 4u && batch.data[1][0] == kMtReportId);
  CHECK(mt.activeContacts() == 0u);

  // Slot reuse avoidance: after frame lift without empty frame (e.g., button held or
  // direct replacement), new landing contact picks a different slot.
  r.fingers[0] = TouchpadFinger{true, true, true, 2u, 100u, 100u};
  CHECK(mt.processTouchpad(r, 130u, batch) == 1u);
  const uint8_t sA = batch.data[0][4 + 8] & 0x0fu;
  TouchpadReport rNew{};
  rNew.count = 1;
  rNew.fingers[0] = TouchpadFinger{true, true, true, 3u, 200u, 200u};
  CHECK(mt.processTouchpad(rNew, 140u, batch) == 1u);
  CHECK(batch.length[0] == 4u + 18u);  // 1 retired + 1 landing
  CHECK((batch.data[0][4 + 8] & 0x0fu) == sA);
  CHECK((batch.data[0][4 + 9 + 8] & 0x0fu) != sA);

  // Jump retirement after > 60 ms pause with distance > 300 counts.
  const uint32_t restartsBefore = mt.restarts;
  rNew.fingers[0].x = 1200u;
  rNew.fingers[0].y = 1000u;
  CHECK(mt.processTouchpad(rNew, 250u, batch) == 1u);
  CHECK(mt.restarts == restartsBefore + 1u);
  CHECK(batch.length[0] == 4u + 18u);

  // 4-finger PTP hybrid staging (count=4 + continuation count=0 within 8 ms).
  mt.reset();
  TouchpadReport p1{};
  p1.count = 4;
  p1.fingers[0] = TouchpadFinger{true, true, true, 10u, 100u, 100u};
  p1.fingers[1] = TouchpadFinger{true, true, true, 11u, 300u, 100u};
  p1.fingers[2] = TouchpadFinger{true, true, true, 12u, 500u, 100u};
  CHECK(mt.processTouchpad(p1, 300u, batch) == 0u);  // staged
  TouchpadReport p2{};
  p2.count = 0;
  p2.fingers[0] = TouchpadFinger{true, true, true, 13u, 700u, 100u};
  CHECK(mt.processTouchpad(p2, 304u, batch) == 1u);  // flushed 4 fingers
  CHECK(batch.length[0] == 4u + 9u * 4u);
  CHECK(mt.activeContacts() == 4u);

  // releaseAll emits lift frame + 4-byte empty convergence frame and clears all contacts.
  CHECK(mt.releaseAll(310u, batch) == 2u);
  CHECK(batch.length[0] == 4u + 9u * 4u);
  CHECK(batch.length[1] == 4u);
  CHECK(mt.activeContacts() == 0u);

  // Palm filtering: lone unconfident contact kept when keepLoneContact=true, lifted when false.
  mt.reset();
  TouchpadReport lonePalm{};
  lonePalm.count = 1;
  lonePalm.fingers[0] = TouchpadFinger{true, true, false, 20u, 500u, 500u};
  CHECK(mt.processTouchpad(lonePalm, 400u, batch) == 1u);
  CHECK(mt.activeContacts() == 1u);
  mt.reset();
  mt.keepLoneContact = false;
  CHECK(mt.processTouchpad(lonePalm, 410u, batch) == 0u);
  CHECK(mt.palmsLifted == 1u && mt.activeContacts() == 0u);
  // Two unconfident contacts lifted even with keepLoneContact=true.
  mt.reset();
  mt.keepLoneContact = true;
  TouchpadReport twoPalms{};
  twoPalms.count = 2;
  twoPalms.fingers[0] = TouchpadFinger{true, true, false, 21u, 400u, 400u};
  twoPalms.fingers[1] = TouchpadFinger{true, true, false, 22u, 800u, 400u};
  CHECK(mt.processTouchpad(twoPalms, 420u, batch) == 0u);
  CHECK(mt.palmsLifted == 2u && mt.activeContacts() == 0u);
}

static void testFirmwareUpload() {
  // Build valid image spanning 2 data chunks (503 + 17 = 520 bytes).
  constexpr uint32_t kCodeLen = kRomDataChunkBytes + 17u;
  uint8_t fw[kImageCodeOffset + kCodeLen] = {};
  memcpy(fw + kImageHeaderOffset, "NANO IC", 7);
  fw[kImageHeaderOffset + 48] = static_cast<uint8_t>(kCodeLen & 0xffu);
  fw[kImageHeaderOffset + 49] = static_cast<uint8_t>((kCodeLen >> 8) & 0xffu);
  uint32_t s = 0;
  for (uint32_t i = 0; i < kCodeLen; ++i) {
    fw[kImageCodeOffset + i] = static_cast<uint8_t>((i * 7u + 3u) & 0xffu);
    s += fw[kImageCodeOffset + i];
  }
  fw[kImageHeaderOffset + 52] = static_cast<uint8_t>(s);
  fw[kImageHeaderOffset + 53] = static_cast<uint8_t>(s >> 8);
  fw[kImageHeaderOffset + 54] = static_cast<uint8_t>(s >> 16);
  fw[kImageHeaderOffset + 55] = static_cast<uint8_t>(s >> 24);

  struct MockRom {
    uint8_t romId = kBootIdExpected;
    uint8_t headerState = kRomStateHeader;
    uint8_t verifyState = kRomStateVerified;
    uint8_t lastReply = 0;
    unsigned dataPackets = 0;
    bool sawBoot = false;
    int abortAtData = -1;
  } rom;

  FirmwareUploadOps ops{};
  ops.ctx = &rom;
  ops.writeBytes = [](void *p, const uint8_t *data, size_t len) -> bool {
    auto *m = static_cast<MockRom *>(p);
    if (len == 2 && data[0] == kRegBoot && data[1] == kRomCmdId) {
      m->lastReply = m->romId;
    } else if (len == kRomHeaderWireBytes && data[1] == kRomCmdHeader) {
      m->lastReply = m->headerState;
    } else if (len == kRomDataWireBytes && data[1] == kRomCmdData) {
      ++m->dataPackets;
    } else if (len == 2 && data[1] == kRomCmdVerify) {
      m->lastReply = m->verifyState;
    } else if (len == 2 && data[1] == kRomCmdBoot) {
      m->sawBoot = true;
    }
    return true;
  };
  ops.readBootByte = [](void *p, uint8_t *out) -> bool {
    *out = static_cast<MockRom *>(p)->lastReply;
    return true;
  };
  ops.shouldAbort = [](void *p) -> bool {
    auto *m = static_cast<MockRom *>(p);
    return m->abortAtData >= 0 && static_cast<int>(m->dataPackets) == m->abortAtData;
  };

  CHECK(uploadWn8030Firmware(fw, sizeof(fw), ops) == FwUploadStatus::ok);
  CHECK(rom.dataPackets == 2u && rom.sawBoot);

  rom = MockRom{};
  rom.romId = 0x11u;
  CHECK(uploadWn8030Firmware(fw, sizeof(fw), ops) == FwUploadStatus::badRomId);

  rom = MockRom{};
  rom.headerState = 0u;
  CHECK(uploadWn8030Firmware(fw, sizeof(fw), ops) == FwUploadStatus::headerRejected);

  rom = MockRom{};
  rom.verifyState = 0u;
  CHECK(uploadWn8030Firmware(fw, sizeof(fw), ops) == FwUploadStatus::verifyRejected);

  rom = MockRom{};
  rom.abortAtData = 1;
  CHECK(uploadWn8030Firmware(fw, sizeof(fw), ops) == FwUploadStatus::aborted);

  fw[kImageCodeOffset] ^= 0xffu;
  CHECK(uploadWn8030Firmware(fw, sizeof(fw), ops) == FwUploadStatus::invalidImage);
}

static void testSleepResumeRecovery() {
  PollPlan poll;
  poll.reset(true);
  poll.noteMcuAlive(true, true);

  HallDebounce lid, table;
  lid.update(true);    // open
  table.update(true);  // dock

  KeyStateTracker keys;
  KeyboardReport kb{};
  kb.modifiers = 0x08u;  // Left GUI
  kb.keys[0] = 0x04u;    // 'a'
  keys.onKeyboard(kb);
  keys.onConsumer(ConsumerReport{0x00e9u});
  keys.onMouse(MouseReport{0x01u, 0, 0, 0});
  CHECK(keys.hasHeldInput());

  MtTracker mt;
  TouchpadReport tp{};
  tp.count = 2;
  tp.fingers[0] = TouchpadFinger{true, true, true, 1u, 100u, 100u};
  tp.fingers[1] = TouchpadFinger{true, true, true, 2u, 300u, 300u};
  MtBatch tmp{};
  CHECK(mt.processTouchpad(tp, 1000u, tmp) == 1u);
  CHECK(mt.activeContacts() == 2u);

  SleepResumeState sr;
  sr.irqArmed = true;
  uint8_t kbRel[9] = {};
  uint8_t consRel[3] = {};
  MtBatch mtRel{};
  const bool released = sr.enterSleep(true, keys, mt, 1050u, kbRel, consRel, mtRel, poll);
  CHECK(released);
  CHECK(!sr.irqArmed && sr.sleepPinAsserted && sr.needsResync);
  CHECK(sr.sleepCycles == 1u && sr.stuckKeyReleases == 1u);
  CHECK(poll.state == LinkState::sleeping && poll.nextPollMs() == 0u);
  CHECK(!keys.hasHeldInput());
  CHECK(kbRel[0] == kReportKeyboard && kbRel[1] == 0u && kbRel[3] == 0u);
  CHECK(consRel[0] == kReportConsumer && consRel[1] == 0u && consRel[2] == 0u);
  CHECK(mtRel.count == 2u && mtRel.length[1] == 4u && mt.activeContacts() == 0u);

  // Simulate lid closing and folding into tablet mode during s2idle sleep.
  const bool needResync = sr.exitSleep(false, false, lid, table, poll);
  CHECK(needResync && !sr.sleepPinAsserted);
  CHECK(lid.closed && table.closed);  // No stranded Hall state!

  sr.beginResetPulse();
  sr.completeResync(true, poll);
  CHECK(sr.resetPulses == 1u && sr.resyncCount == 1u && sr.irqArmed && !sr.needsResync);
  CHECK(poll.state == LinkState::detachedIdle);

  // Absent-parked keyboard stays parked across s2idle without reset pulse.
  PollPlan absentPoll;
  absentPoll.reset(true);
  absentPoll.noteProbeFailure();
  absentPoll.noteProbeFailure();
  absentPoll.noteProbeFailure();
  CHECK(absentPoll.state == LinkState::absentParked);
  SleepResumeState srAbsent;
  srAbsent.enterSleep(false, keys, mt, 2000u, kbRel, consRel, mtRel, absentPoll);
  CHECK(!srAbsent.exitSleep(true, true, lid, table, absentPoll));
  CHECK(!lid.closed && !table.closed);
  CHECK(absentPoll.state == LinkState::absentParked && absentPoll.nextPollMs() == 0u);
}

int main() {
  testDtbConstants();
  testBitI2c();
  testWn8030Protocol();
  testHallAndPollPlan();
  testHidDescriptors();
  testMtCompactV7Descriptors();
  testMtTrackerContacts();
  testFirmwareUpload();
  testSleepResumeRecovery();
  if (gFailures == 0) {
    printf("PASS: MuyuKeyboard host tests (all checks passed)\n");
    return 0;
  }
  fprintf(stderr, "FAIL: %d check(s) failed\n", gFailures);
  return 1;
}
