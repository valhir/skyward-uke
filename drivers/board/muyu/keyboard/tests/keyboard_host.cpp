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

  // Alive states
  p.reset(true);
  p.noteMcuAlive(false, false);
  CHECK(p.nextPollMs() == PollPlan::kDetachedMs);
  p.noteMcuAlive(true, false);
  CHECK(p.nextPollMs() == PollPlan::kIdleMs);
  p.noteMcuAlive(true, true);
  CHECK(p.nextPollMs() == PollPlan::kActiveMs);
}

static void testHidDescriptors() {
  CHECK(kHidVendorId != 0x05acu); // Never spoof Apple VID
  CHECK(sizeof(kKeyboardDescriptor) > 20u);
  CHECK(sizeof(kPointerDescriptor) > 20u);
  CHECK(kKeyboardDescriptor[sizeof(kKeyboardDescriptor) - 1] == 0xc0u);
  CHECK(kPointerDescriptor[sizeof(kPointerDescriptor) - 1] == 0xc0u);
}

int main() {
  testDtbConstants();
  testBitI2c();
  testWn8030Protocol();
  testHallAndPollPlan();
  testHidDescriptors();
  if (gFailures == 0) {
    printf("PASS: MuyuKeyboard host tests (all checks passed)\n");
    return 0;
  }
  fprintf(stderr, "FAIL: %d check(s) failed\n", gFailures);
  return 1;
}
