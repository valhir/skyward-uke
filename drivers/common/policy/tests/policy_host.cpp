// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for Sm8750Policy's portable Policy.h state machine.
#include "Policy.h"
#include <cassert>
#include <cstdio>
#include <string>

using namespace sm8750policy;

static std::string str(const Actions &a)
{
  std::string s;
  for (unsigned i = 0u; i < a.n; ++i) {
    if (!s.empty()) s += ' ';
    const Action &x = a.a[i];
    switch (x.kind) {
      case Kind::root: s += "root:" + std::to_string(x.value); break;
      case Kind::userActive: s += "userActive"; break;
      case Kind::backlightBlank: s += "blBlank:" + std::to_string(x.value); break;
      case Kind::touchBlank: s += "touchBlank:" + std::to_string(x.value); break;
      case Kind::displayPower: s += "dispPwr:" + std::to_string(x.value); break;
    }
  }
  return s;
}

static void testResolveSleep()
{
  bool on = false;
  uint32_t mask = 0u;

  // Legacy "on; ... wake mask 0x13" format.
  assert(resolveSleep(0, "on; state 1, poll 100 ms, wake mask 0x13, idle 0", 0u, 0u, &on, &mask) == SleepSource::kernel);
  assert(on && mask == 0x13u);

  // Leading whitespace and explicit wake mask 0x0 must be honored strictly.
  assert(resolveSleep(0, "  on; state 1, wake mask 0x0, idle 0", 1u, 0x13u, &on, &mask) == SleepSource::kernel);
  assert(on && mask == 0u);

  // Full real-length winZ29 machdep.piano_sleep string (>700 bytes, exceeding the old 640-byte buffer).
  const char *winZ29 =
      "on; state 3, pd=1, pdc=1, disp_rsc=0, rpmh_flush=1, bcm_all=1 (withdrawn=12), "
      "poll 100 ms, wake mask 0x1, max 45 s; suspends 6 (aborted 0), last 1000 ms, "
      "total 6000 ms, s2idle entries 6 (ss1 0 ss2 0 ss3 6, pd_resume 6, pd_err 0, pd_denied 0); "
      "wakes: power-key 0 lid 0 usb 0 volume-down 0 timer 6 other 0; "
      "driver cancels on (0 cancelled, 0 refused); "
      "llcc island1 reserved [early]; "
      "rpmh aosd 6 entries 4.120 s, cxsd 6 entries 4.050 s, ddr 6 entries 4.010 s [@0x48/0x68/0x88]; "
      "smem adsp 6 entries 3.900 s, cdsp 6 entries 5.100 s, modem 0 entries 0.000 s, wpss 6 entries 4.900 s; "
      "rpmh-tx 42 (first tcs0 0x30000=0x1 rb 0x30000=0x1 ok), flush 6 (s:12 w:12 busy:0 err:0), adsp 1; "
      "pdc v3.2 (v3.2+, spi hall:1 spmi:1, irqs hall:0 pon:0 rtc:6 foreign:0)\n";
  assert(std::string(winZ29).size() > 700u);
  assert(resolveSleep(0, winZ29, 0u, 0u, &on, &mask) == SleepSource::kernel);
  assert(on && mask == kWakePowerKey);

  // "on;" format omitting "wake mask " with "power-key" / "pdc=1".
  assert(resolveSleep(0, "on; state 3, pd=1, pdc=1; wakes: power-key 0 timer 2", 0u, 0u, &on, &mask) == SleepSource::kernel);
  assert(on && mask == kWakePowerKey);

  assert(resolveSleep(0, "on; state 3, pd=1, pdc=1, disp_rsc=0", 0u, 0u, &on, &mask) == SleepSource::kernel);
  assert(on && mask == kWakePowerKey);

  assert(resolveSleep(0, "on; state 3, wakes: power-key 1", 0u, 0u, &on, &mask) == SleepSource::kernel);
  assert(on && mask == kWakePowerKey);

  // "on;" format omitting "wake mask ", "power-key", and "pdc=1" -> falls back to argWake, else kWakePowerKey.
  assert(resolveSleep(0, "on; state 3, custom", 0u, 0x3u, &on, &mask) == SleepSource::kernel);
  assert(on && mask == 0x3u);

  assert(resolveSleep(0, "on; state 3, custom", 0u, 0u, &on, &mask) == SleepSource::kernel);
  assert(on && mask == kWakePowerKey);

  // Truncated / empty "wake mask " and "wake mask 0x" at end of string (ASan OOB guard).
  assert(resolveSleep(0, "on; wake mask ", 0u, 0u, &on, &mask) == SleepSource::kernel);
  assert(on && mask == kWakePowerKey);
  assert(resolveSleep(0, "on; wake mask 0x", 0u, 0x3u, &on, &mask) == SleepSource::kernel);
  assert(on && mask == 0x3u);
  assert(resolveSleep(0, "on; wake mask wake mask 0x5", 0u, 0u, &on, &mask) == SleepSource::kernel);
  assert(on && mask == 0x5u);
  assert(resolveSleep(0, "on; wake mask 0xfffffffff wake mask 0x7", 0u, 0u, &on, &mask) == SleepSource::kernel);
  assert(on && mask == 0x7u);
  assert(resolveSleep(0, "on; wake mask 0xfffffffff", 0u, 0u, &on, &mask) == SleepSource::kernel);
  assert(on && mask == kWakePowerKey);

  // Malformed "wake mask ," before a valid "wake mask 0x5".
  assert(resolveSleep(0, "on; wake mask , wake mask 0x5;", 0u, 0u, &on, &mask) == SleepSource::kernel);
  assert(on && mask == 0x5u);

  // "off;" string overrides boot-arg sleep=1.
  assert(resolveSleep(0, "off; state 0, wake mask 0x01", 1u, 0x13u, &on, &mask) == SleepSource::kernel);
  assert(!on && mask == 1u);

  // EPERM falls back to boot-args (and defaults wake mask to kWakePowerKey when argWake==0).
  assert(resolveSleep(kErrPerm, "", 1u, 0x15u, &on, &mask) == SleepSource::bootArgs);
  assert(on && mask == 0x15u);
  assert(resolveSleep(kErrPerm, "", 1u, 0u, &on, &mask) == SleepSource::bootArgs);
  assert(on && mask == kWakePowerKey);

  // ENOENT / ENOMEM / unknown error.
  assert(resolveSleep(kErrNoEnt, "", 1u, 0x15u, &on, &mask) == SleepSource::absent);
  assert(!on && mask == 0u);
  assert(resolveSleep(kErrNoMem, "", 1u, 0x15u, &on, &mask) == SleepSource::unreadable);
  assert(!on && mask == 0u);
  assert(resolveSleep(99, "", 1u, 0x15u, &on, &mask) == SleepSource::unreadable);
  assert(!on && mask == 0u);

  // Deferred/lazy reload: absent/unreadable -> retry; once kernel answers ("on;" or "off;"), stop retrying.
  SleepSource src = resolveSleep(kErrNoEnt, "", 1u, kWakePowerKey, &on, &mask);
  assert(src == SleepSource::absent && !on && mask == 0u);
  assert(shouldRetrySleepQuery(src, on, 1u));
  assert(shouldRetrySleepQuery(src, on, 0u));

  src = resolveSleep(kErrNoMem, "", 0u, kWakePowerKey, &on, &mask);
  assert(src == SleepSource::unreadable && !on && mask == 0u);
  assert(shouldRetrySleepQuery(src, on, 0u));

  src = resolveSleep(0, winZ29, 1u, kWakePowerKey, &on, &mask);
  assert(src == SleepSource::kernel && on && mask == kWakePowerKey);
  assert(!shouldRetrySleepQuery(src, on, 1u));

  src = resolveSleep(0, "off; state 0", 1u, kWakePowerKey, &on, &mask);
  assert(src == SleepSource::kernel && !on && mask == 0u);
  assert(!shouldRetrySleepQuery(src, on, 1u));
  assert(!shouldRetrySleepQuery(src, on, 0u));
}

static void testPowerKeyLevelsAndGuards()
{
  Inputs in{};
  in.screen = Screen::on;
  in.sleepOn = false;

  // Level 1: decisions only -> passThrough.
  {
    Config c{};
    c.act = false;
    Engine e(c);
    Actions out;
    const char *why = "";
    assert(e.powerKey(in, 200u, out, &why) == Key::passThrough && out.n == 0u);
  }

  // Level 2 with powerKey disabled -> passThrough.
  {
    Config c{};
    c.act = true;
    c.powerKey = false;
    Engine e(c);
    Actions out;
    const char *why = "";
    assert(e.powerKey(in, 200u, out, &why) == Key::passThrough && out.n == 0u);
  }

  // Long press (>= 600 ms) always passes through to macOS.
  {
    Config c{};
    c.act = true;
    Engine e(c);
    Actions out;
    const char *why = "";
    assert(e.powerKey(in, 599u, out, &why) == Key::blankDisplay);
    in.blanked = false;
    assert(e.powerKey(in, 600u, out, &why) == Key::passThrough && out.n == 0u);
    assert(e.powerKey(in, 1500u, out, &why) == Key::passThrough && out.n == 0u);
  }
}

static void testPowerKeyBlankToggleAndSleep()
{
  Config c{};
  c.act = true;
  c.powerKey = true;
  c.blankOnNoSleep = true;
  Engine e(c);
  Actions out;
  const char *why = "";

  // 1. sleepOn == false, screen == on, blanked == false -> blank backlight + touch + displayPower(0).
  Inputs in{};
  in.screen = Screen::on;
  in.sleepOn = false;
  in.blanked = false;
  assert(e.powerKey(in, 250u, out, &why) == Key::blankDisplay);
  assert(str(out) == "blBlank:1 touchBlank:1 dispPwr:0");

  // 2. Press again while blanked -> unblank backlight + touch + displayPower(1) + requestUserActive.
  in.blanked = true;
  assert(e.powerKey(in, 250u, out, &why) == Key::unblankDisplay);
  assert(str(out) == "blBlank:0 touchBlank:0 dispPwr:1 userActive");

  // 3. Simulated external display power change resets blanked and Screen::off -> wakeDisplay.
  in.blanked = false;
  in.screen = Screen::off;
  assert(e.powerKey(in, 250u, out, &why) == Key::wakeDisplay);
  assert(str(out) == "userActive");

  // 4. Screen::off while blanked -> also clears backlightBlank, touchBlank, displayPower(1) + userActive.
  in.blanked = true;
  assert(e.powerKey(in, 250u, out, &why) == Key::wakeDisplay);
  assert(str(out) == "blBlank:0 touchBlank:0 dispPwr:1 userActive");

  // 5. sleepOn == true, screen == on -> kIOPMSleepNow.
  in.blanked = false;
  in.screen = Screen::on;
  in.sleepOn = true;
  assert(e.powerKey(in, 250u, out, &why) == Key::sleep);
  assert(str(out) == "root:1");

  // 6. sleepOn == true, screen == off -> wakeDisplay.
  in.screen = Screen::off;
  assert(e.powerKey(in, 250u, out, &why) == Key::wakeDisplay);
  assert(str(out) == "userActive");

  // 7. sleepOn == false and blankOnNoSleep == false -> passThrough.
  c.blankOnNoSleep = false;
  Engine eNoBlank(c);
  in.screen = Screen::on;
  in.sleepOn = false;
  assert(eNoBlank.powerKey(in, 250u, out, &why) == Key::passThrough && out.n == 0u);
}

static void testDualHallLidOptIn()
{
  // Verified SM8635 TLMM geometry from muyu-live-fdt.dtb + DevProxyPolicy.h.
  static_assert(kTlmmBase == 0x0f100000ULL);
  static_assert(kLidHallGpio == 99u && kTableHallGpio == 100u);
  assert(decodeHallActiveLow(0u) == Lid::closed);
  assert(decodeHallActiveLow(1u) == Lid::open);
  assert(decodeTableFoldedActiveLow(0u));
  assert(!decodeTableFoldedActiveLow(1u));

  // Default Config::lid MUST remain false (opt-in).
  {
    Config def{};
    assert(!def.lid);
    def.act = true;
    Engine e(def);
    Inputs in{};
    in.lid = Lid::closed;
    in.power = Power::battery;
    in.sleepOn = true;
    in.wakeMask = kWakeLid;
    Actions out;
    const char *why = "";
    assert(e.stepLid(in, out, &why) == Close::none && out.n == 0u);
  }

  // Opt-in lid=true: never sleep before seeing lid open once since boot.
  {
    Config c{};
    c.act = true;
    c.lid = true;
    Engine e(c);
    Actions out;
    const char *why = "";
    Inputs in{};
    in.power = Power::battery;
    in.sleepOn = true;
    in.wakeMask = kWakeLid;
    in.lid = Lid::closed;
    assert(e.stepLid(in, out, &why) == Close::lock);
    assert(!e.seenOpen());
    // Now open -> records seenOpen_, enables clamshell sleep.
    in.lid = Lid::open;
    assert(e.stepLid(in, out, &why) == Close::sleep);
    assert(e.seenOpen());
    assert(str(out).find("root:" + std::to_string(kEnableClamshell)) != std::string::npos);
    // Close on battery with sleepOn + kWakeLid -> closes clamshell to sleep.
    in.lid = Lid::closed;
    assert(e.stepLid(in, out, &why) == Close::sleep);
    assert(str(out).find("root:" + std::to_string(kClamshellClosed)) != std::string::npos);
    // Open -> clamshell opened + userActive.
    in.lid = Lid::open;
    assert(e.stepLid(in, out, &why) == Close::sleep);
    assert(str(out).find("root:" + std::to_string(kClamshellOpened)) != std::string::npos);
    assert(str(out).find("userActive") != std::string::npos);
    // Folded flat behind tablet (table_hall=0 -> tableClosed=true) disables clamshell and suppresses false sleep.
    in.lid = Lid::closed;
    in.tableClosed = true;
    assert(e.stepLid(in, out, &why) == Close::lock);
    assert(str(out).find("root:" + std::to_string(kDisableClamshell)) != std::string::npos);
    assert(str(out).find("root:" + std::to_string(kClamshellClosed)) == std::string::npos);
    // External power locks only (never sleeps) and reports AC adaptor connected.
    in.tableClosed = false;
    in.power = Power::external;
    assert(e.stepLid(in, out, &why) == Close::lock);
    assert(str(out).find("root:" + std::to_string(kSetAcAdaptorConnected | kSetValue)) != std::string::npos);
    assert(str(out).find("root:" + std::to_string(kClamshellClosed)) != std::string::npos);
  }

  // Opt-in lid=true with sleepOn=false blanks backlight + touch + displayPower on close and restores on open.
  {
    Config c{};
    c.act = true;
    c.lid = true;
    c.blankOnNoSleep = true;
    Engine e(c);
    Actions out;
    const char *why = "";
    Inputs in{};
    in.power = Power::battery;
    in.sleepOn = false;
    in.lid = Lid::open;
    assert(e.stepLid(in, out, &why) == Close::lock);
    in.lid = Lid::closed;
    assert(e.stepLid(in, out, &why) == Close::lock);
    assert(str(out).find("blBlank:1 touchBlank:1 dispPwr:0") != std::string::npos);
    assert(e.lidBlanked());
    in.lid = Lid::open;
    assert(e.stepLid(in, out, &why) == Close::lock);
    assert(str(out).find("blBlank:0 touchBlank:0 dispPwr:1 userActive") != std::string::npos);
    assert(!e.lidBlanked());
  }
}

int main()
{
  testResolveSleep();
  testPowerKeyLevelsAndGuards();
  testPowerKeyBlankToggleAndSleep();
  testDualHallLidOptIn();
  std::printf("policy_host: all passed\n");
  return 0;
}
