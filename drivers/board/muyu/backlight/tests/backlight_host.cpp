// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for MuyuBacklight:
//   - generated MuyuBacklightBoard.h constants & monotonic 256-entry KTZ8866 calibration curve
//   - strict register-write contract: applyLamps ONLY ever writes {0x04, 0x05, 0x08}
//   - ON (0x7f) / OFF (0x3f + code 0) readback verification and PolicyState.policyBlank override
//   - syncLamps retry & sequence preemption, stepTarget, and formatSleepLine
#include "BacklightLogic.h"
#include "CabcLogic.h"
#include "MuyuBacklightBoard.h"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <map>
#include <vector>

using namespace muyubacklight;

struct MockLampIo {
  std::map<uint8_t, uint8_t> regs[2];
  std::vector<std::pair<unsigned, uint8_t>> writes;
  unsigned failWritesAfter = 0xffffffffu;
  unsigned failReadsAfter = 0xffffffffu;
  unsigned writeCount = 0u;
  unsigned readCount = 0u;
  unsigned recovers = 0u;

  MockLampIo()
  {
    for (unsigned i = 0u; i < 2u; ++i) {
      regs[i][kRegDevId] = 0x18u;
      regs[i][kRegCfg1] = 0x9cu;
      regs[i][kRegCfg2] = 0x60u;
      regs[i][kRegBrtLsb] = 0x00u;
      regs[i][kRegBrtMsb] = 0x80u;
      regs[i][kRegBlEn] = 0x7fu;
      regs[i][kRegLcdBias1] = 0x9eu;
      regs[i][kRegFlags] = 0x00u;
    }
  }

  bool read(unsigned i, uint8_t reg, uint8_t &value)
  {
    if (++readCount > failReadsAfter) return false;
    value = regs[i][reg];
    return true;
  }

  bool write(unsigned i, uint8_t reg, uint8_t value)
  {
    // Safety contract: NEVER write config/bias/protection registers on KTZ8866.
    assert(reg == kRegBrtLsb || reg == kRegBrtMsb || reg == kRegBlEn);
    if (++writeCount > failWritesAfter) return false;
    writes.push_back({i, reg});
    regs[i][reg] = value;
    return true;
  }

  void recover() { ++recovers; }
};

static void testBoardConstantsAndCurve()
{
  assert(kTlmm == 0x0f100000ULL);
  assert(kPins[0][0] == 52u && kPins[0][1] == 53u);
  assert(kPins[1][0] == 176u && kPins[1][1] == 177u);
  assert(kAddress == 0x11u);
  assert(kSinks == 0x3fu);
  assert(kMinCode == 17u && kMaxCode == 2047u && kDefaultCode == 1400u);
  assert(kMinLevel == 0u && kLastLevel == 255u);
  assert(kPanel[0].code == kMinCode);
  assert(kPanel[255].code == kMaxCode);

  assert(kPanel[1].code - kPanel[0].code <= 10u);
  for (unsigned i = 1u; i <= kLastLevel; ++i) {
    assert(kPanel[i].nits > kPanel[i - 1u].nits);
    assert(kPanel[i].code > kPanel[i - 1u].code);
    assert(kPanel[i].code - kPanel[i - 1u].code <= 10u);
  }
  // Check smooth exponential mapping across 2..800 nits (17..2047, no min-step cliff):
  //   - ~40 nits (midpoint of log-spaced 2..800 curve) -> ~1028.
  //   - 600 nits (Android o81 HBM transition point) -> ~1951.
  //   - 800 nits (Android o81 HBM max) -> 2047.
  assert(kPanel[0].nits == uint32_t(std::lround(2.0 * 65536.0)));
  assert(kPanel[kLastLevel].nits == uint32_t(std::lround(800.0 * 65536.0)));
  const unsigned midIdx = nearestIndex(kPanel, kLastLevel + 1u, uint32_t(std::lround(40.0 * 65536.0)), false);
  assert(kPanel[midIdx].code > 1020u && kPanel[midIdx].code < 1100u);
  const unsigned hbmStartIdx = nearestIndex(kPanel, kLastLevel + 1u, uint32_t(std::lround(600.0 * 65536.0)), false);
  assert(kPanel[hbmStartIdx].code > 1920u && kPanel[hbmStartIdx].code < 1980u);
  const unsigned defIdx = nearestIndex(kPanel, kLastLevel + 1u, kDefaultCode, true);
  assert(kPanel[defIdx].nits > uint32_t(std::lround(105.0 * 65536.0)) &&
         kPanel[defIdx].nits < uint32_t(std::lround(120.0 * 65536.0)));
}

static void testReadAndApplyContract()
{
  MockLampIo io;
  LampState s[2]{};
  assert(readLampState(io, 0u, s[0]) && readLampState(io, 1u, s[1]));
  assert(s[0].code == (0x80u << 3) && s[0].on() && !s[0].fullyOff());

  // Turning off clears BL_EN bit 6 -> 0x3f and writes code 0, leaving LCD bias / cfg registers untouched.
  LampState rb[2]{};
  assert(applyLamps(io, 0u, false, kSinks, rb));
  for (unsigned i = 0u; i < 2u; ++i) {
    assert(rb[i].code == 0u && rb[i].blEn == 0x3fu && !rb[i].on() && rb[i].fullyOff());
    assert(io.regs[i][kRegDevId] == 0x18u);
    assert(io.regs[i][kRegCfg1] == 0x9cu);
    assert(io.regs[i][kRegCfg2] == 0x60u);
    assert(io.regs[i][kRegLcdBias1] == 0x9eu);
  }

  // Redundant OFF emits zero writes.
  const size_t beforeWrites = io.writes.size();
  assert(applyLamps(io, 1200u, false, kSinks, rb));
  assert(io.writes.size() == beforeWrites);

  // Turning ON writes LSB/MSB and 0x7f to BL_EN.
  assert(applyLamps(io, 1405u, true, kSinks, rb));
  for (unsigned i = 0u; i < 2u; ++i) {
    assert(rb[i].code == 1405u && rb[i].blEn == 0x7fu && rb[i].on());
    assert(io.regs[i][kRegBrtLsb] == (1405u & 7u));
    assert(io.regs[i][kRegBrtMsb] == (1405u >> 3));
  }

  // Code clamp > 2047 clamps to 2047; code == 0 with on=true forces BL off safely.
  assert(applyLamps(io, 5000u, true, kSinks, rb));
  assert(rb[0].code == 2047u && rb[1].code == 2047u && rb[0].on());
  assert(applyLamps(io, 0u, true, kSinks, rb));
  assert(rb[0].code == 0u && rb[0].blEn == 0x3fu && !rb[0].on());
}

static void testPolicyAndSync()
{
  PolicyState p{};
  assert(!p.wantOn() && p.wantCode() == 0u);
  p.ready = true;
  p.displayPower = true;
  p.systemAwake = true;
  p.target = 1400u;
  assert(p.wantOn() && p.wantCode() == 1400u);

  p.policyBlank = true;
  assert(!p.wantOn() && p.wantCode() == 0u);

  p.policyBlank = false;
  p.systemAwake = false;
  assert(!p.wantOn() && p.wantCode() == 0u);

  // Retry succeeds on second attempt when write transiently fails.
  MockLampIo io;
  p.systemAwake = true;
  p.seq = 5u;
  io.failWritesAfter = 1u;  // first apply fails on 2nd write, second apply succeeds
  LampState rb[2]{};
  unsigned appliedCalls = 0u;
  const bool ok = syncLamps(
      io, kSinks,
      [&](bool &r, unsigned &c, bool &o, uint64_t &s) {
        if (io.writeCount >= 1u) io.failWritesAfter = 0xffffffffu;
        r = p.ready;
        c = p.wantCode();
        o = p.wantOn();
        s = p.seq;
      },
      [&](uint64_t seq, bool appliedOk, unsigned, bool, const LampState[2]) {
        p.appliedSeq = seq;
        ++appliedCalls;
        assert(appliedOk);
      },
      rb);
  assert(ok && appliedCalls == 1u && io.recovers == 1u && p.appliedSeq == 5u && rb[0].code == 1400u);

  // Stepper & sleep line formatting.
  const unsigned up = stepTarget(kPanel, kLastLevel + 1u, kDefaultCode, 1);
  const unsigned down = stepTarget(kPanel, kLastLevel + 1u, kDefaultCode, -1);
  assert(up > kDefaultCode && down < kDefaultCode);

  LampState off[2] = {{0u, 0x3fu}, {0u, 0x3fu}};
  char line[160]{};
  formatSleepLine(line, sizeof(line), 3u, true, off);
  assert(std::string_view(line).find("lamps off") != std::string_view::npos);
}

static void testRequestDeduplicationAndLastWriteWins()
{
  using Kind = PolicyState::RequestKind;
  PolicyState st{};
  st.ready = true;
  st.displayPower = true;
  st.systemAwake = true;
  st.target = 1400u;
  st.seq = 0u;
  st.appliedSeq = 0u;
  st.appliedOk = true;

  // 1. Repeated same-code request when cleanly applied is coalesced.
  assert(!st.updateRequest(Kind::Target, 1400u));
  assert(st.seq == 0u);

  // 2. Real change bumps seq; duplicate while in flight is coalesced.
  assert(st.updateRequest(Kind::Target, 1405u));
  assert(st.seq == 1u && st.wantCode() == 1405u);
  assert(!st.updateRequest(Kind::Target, 1405u));
  assert(st.seq == 1u);

  // 3. Reversal while in flight bumps seq so the latest target wins.
  assert(st.updateRequest(Kind::Target, 1400u));
  assert(st.seq == 2u && st.wantCode() == 1400u);

  // 4. Failed previous apply forces retry even for the same code.
  st.appliedSeq = st.seq;
  st.appliedOk = false;
  assert(st.updateRequest(Kind::Target, 1400u));
  assert(st.seq == 3u);
  st.appliedSeq = st.seq;
  st.appliedOk = true;

  // 5. While blanked, target updates are stored without waking I2C, and unblank restores the new target.
  assert(st.updateRequest(Kind::Blank, 1u));
  assert(st.seq == 4u && !st.wantOn() && st.wantCode() == 0u);
  st.appliedSeq = st.seq;
  st.appliedOk = true;
  assert(!st.updateRequest(Kind::Target, 1200u));
  assert(st.seq == 4u && st.target == 1200u && !st.wantOn());
  assert(st.updateRequest(Kind::Blank, 0u));
  assert(st.seq == 5u && st.wantOn() && st.wantCode() == 1200u);
  st.appliedSeq = st.seq;
  st.appliedOk = true;

  // 6. Display off caches target; display on clears policyBlank and restores target.
  assert(st.updateRequest(Kind::DisplayPower, 0u));
  assert(st.seq == 6u && !st.wantOn());
  st.appliedSeq = st.seq;
  st.appliedOk = true;
  assert(!st.updateRequest(Kind::Target, 1550u));
  assert(st.seq == 6u && st.target == 1550u);
  assert(st.updateRequest(Kind::DisplayPower, 1u));
  assert(st.seq == 7u && st.wantOn() && st.wantCode() == 1550u);
  st.appliedSeq = st.seq;
  st.appliedOk = true;

  // 7. Forced synchronous request on unchanged state still bumps seq.
  assert(st.updateRequest(Kind::DisplayPower, 1u, true));
  assert(st.seq == 8u);

  // 8. End-to-end with syncLamps(): burst of requests applies final target ("last write wins"),
  //    then repeated same-code requests emit zero I2C writes.
  MockLampIo io;
  PolicyState e2e{};
  e2e.ready = true;
  e2e.displayPower = true;
  e2e.systemAwake = true;
  e2e.target = 1024u;
  e2e.appliedOk = true;
  assert(e2e.updateRequest(Kind::Target, 1100u));
  assert(!e2e.updateRequest(Kind::Target, 1100u));
  assert(e2e.updateRequest(Kind::Target, 1250u));
  assert(e2e.updateRequest(Kind::Target, 1333u));
  LampState rb[2]{};
  bool ok = syncLamps(
      io, kSinks,
      [&](bool &r, unsigned &c, bool &o, uint64_t &s) {
        r = e2e.ready;
        c = e2e.wantCode();
        o = e2e.wantOn();
        s = e2e.seq;
      },
      [&](uint64_t seq, bool appliedOk, unsigned, bool, const LampState[2]) {
        e2e.appliedSeq = seq;
        e2e.appliedOk = appliedOk;
      },
      rb);
  assert(ok && e2e.appliedOk && rb[0].code == 1333u && rb[1].code == 1333u);
  io.writes.clear();
  assert(!e2e.updateRequest(Kind::Target, 1333u));
  assert(io.writes.empty());
}

static void testCabcEncodingAndStateMachine()
{
  using namespace muyubacklight::cabc;

  // Default state is strictly OFF and unverified until CP2 hardware check.
  State st{};
  assert(!st.enabled());
  assert(st.requested == Mode::Off && st.applied == Mode::Off);
  assert(!st.panelVerified && !st.dirty && st.transitions == 0u && st.failures == 0u);

  // Mode parsing accepts only 0 (off), 1 (ui), 2 (still).
  Mode m = Mode::Ui;
  assert(parseMode(0, &m) && m == Mode::Off);
  assert(parseMode(1, &m) && m == Mode::Ui);
  assert(parseMode(2, &m) && m == Mode::Still);
  assert(!parseMode(-1, &m) && !parseMode(3, &m) && !parseMode(99, &m));
  assert(!parseMode(1, nullptr));

  // DCS 0x55 (WRCABC) encoding for off / ui / still.
  assert(encodePowerSave(Mode::Off).bytes[0] == 0x55u && encodePowerSave(Mode::Off).bytes[1] == 0x00u);
  assert(encodePowerSave(Mode::Ui).bytes[0] == 0x55u && encodePowerSave(Mode::Ui).bytes[1] == 0x01u);
  assert(encodePowerSave(Mode::Still).bytes[0] == 0x55u && encodePowerSave(Mode::Still).bytes[1] == 0x02u);

  // DCS 0x53 (WRCTRLD) control display bitmask encoding.
  assert(encodeControlDisplay(false, false, false).bytes[0] == 0x53u);
  assert(encodeControlDisplay(false, false, false).bytes[1] == 0x00u);
  assert(encodeControlDisplay(true, false, true).bytes[1] == 0x24u);
  assert(encodeControlDisplay(true, true, true).bytes[1] == 0x2cu);

  // DCS 0x51 (WRDISBV) 12-bit brightness awareness encoding + clamping.
  const auto brBe = encodeBrightness12(0x0abcu, true);
  assert(brBe.bytes[0] == 0x51u && brBe.bytes[1] == 0x0au && brBe.bytes[2] == 0xbcu);
  const auto brLe = encodeBrightness12(0x0abcu, false);
  assert(brLe.bytes[0] == 0x51u && brLe.bytes[1] == 0xbcu && brLe.bytes[2] == 0x0au);
  const auto brClamp = encodeBrightness12(0xffffu, true);
  assert(brClamp.bytes[0] == 0x51u && brClamp.bytes[1] == 0x0fu && brClamp.bytes[2] == 0xffu);

  // State machine transitions, dedup, and error retry.
  assert(!st.request(Mode::Off));
  assert(st.request(Mode::Ui));
  assert(st.enabled() && st.dirty);
  st.markApplied(Mode::Ui, false);
  assert(st.failures == 1u && st.applied == Mode::Off && st.dirty);
  st.markApplied(Mode::Ui, true);
  assert(st.transitions == 1u && st.applied == Mode::Ui && !st.dirty);
  assert(!st.request(Mode::Ui)); // unchanged target deduplicated
  assert(st.request(Mode::Still));
  st.markApplied(Mode::Still, true);
  assert(st.transitions == 2u && st.applied == Mode::Still && !st.dirty);
  assert(st.request(Mode::Off));
  st.markApplied(Mode::Off, true);
  assert(!st.enabled() && st.transitions == 3u && st.applied == Mode::Off && !st.dirty);

  // Verify DCS 0x15 short-write header words match PianoDpu's FIFO packet format for 0/1/2.
  const auto headerFor = [](const Cmd2 &c) -> uint32_t {
    return 0x80000000u | (0x15u << 16) | (uint32_t(c.bytes[1]) << 8) | c.bytes[0];
  };
  assert(headerFor(encodePowerSave(Mode::Off)) == 0x80150055u);
  assert(headerFor(encodePowerSave(Mode::Ui)) == 0x80150155u);
  assert(headerFor(encodePowerSave(Mode::Still)) == 0x80150255u);
  assert(headerFor(encodeControlDisplay(true, false, true)) == 0x80152453u);
  // CABC disable uses DCS 0x55 = 0x00 only; never clear BCTRL/BL via 0x53 = 0x00 on CSOT O81.
  assert(encodePowerSave(Mode::Off).bytes[0] == kDcsWritePowerSave && encodePowerSave(Mode::Off).bytes[1] == 0x00u);

  // Invalid mode values are strictly rejected and never mutate state.
  assert(!isValidMode(-1) && !isValidMode(3) && !isValidMode(4) && !isValidMode(255));
  assert(!st.request(static_cast<Mode>(3u)));
  assert(st.requested == Mode::Off && st.applied == Mode::Off && !st.dirty && st.transitions == 3u);
}

static void testZeroNitsClampsToMinLitCode()
{
  // macOS asks for 0 nits at the slider's bottom; clamp to kPanel[0].code (kMinCode), never 0.
  unsigned code = 0u;
  assert(codeForNits(kPanel, kLastLevel + 1u, 0, code) && code == kMinCode && code != 0u);
  assert(codeForNits(kPanel, kLastLevel + 1u, 1, code) && code == kMinCode);
  assert(codeForNits(kPanel, kLastLevel + 1u, int64_t(kPanel[0].nits), code) && code == kMinCode);
  assert(codeForNits(kPanel, kLastLevel + 1u, INT64_MAX, code) && code == kMaxCode);
  assert(!codeForNits(kPanel, kLastLevel + 1u, -1, code));
  assert(!codeForNits(kPanel, 0u, 0, code));

  // Feeding 0-nit slider request into PolicyState + applyLamps keeps BL_EN enabled at kMinCode;
  // only an explicit DisplayPower=0 or Blank=1 turns off BL_EN.
  PolicyState p{};
  p.ready = true;
  p.displayPower = true;
  p.systemAwake = true;
  p.target = kDefaultCode;
  assert(codeForNits(kPanel, kLastLevel + 1u, 0, code));
  assert(p.updateRequest(PolicyState::RequestKind::Target, code));
  assert(p.wantOn() && p.wantCode() == kMinCode);

  MockLampIo io;
  LampState rb[2]{};
  assert(applyLamps(io, p.wantCode(), p.wantOn(), kSinks, rb));
  for (unsigned i = 0u; i < 2u; ++i) {
    assert(rb[i].on() && rb[i].code == kMinCode && rb[i].blEn == uint8_t(kBlEnBit | kSinks));
  }

  assert(p.updateRequest(PolicyState::RequestKind::DisplayPower, 0u));
  assert(!p.wantOn() && p.wantCode() == 0u);
  assert(applyLamps(io, p.wantCode(), p.wantOn(), kSinks, rb));
  for (unsigned i = 0u; i < 2u; ++i) {
    assert(rb[i].fullyOff() && rb[i].blEn == kSinks);
  }
}

int main()
{
  testBoardConstantsAndCurve();
  testReadAndApplyContract();
  testPolicyAndSync();
  testRequestDeduplicationAndLastWriteWins();
  testCabcEncodingAndStateMachine();
  testZeroNitsClampsToMinLitCode();
  std::printf("backlight_host: all passed\n");
  return 0;
}
