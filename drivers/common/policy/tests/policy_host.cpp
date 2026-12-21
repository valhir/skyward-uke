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
    }
  }
  return s;
}

static void testResolveSleep()
{
  bool on = false;
  uint32_t mask = 0u;
  assert(resolveSleep(0, "on; state 1, poll 100 ms, wake mask 0x13, idle 0", 0u, 0u, &on, &mask) == SleepSource::kernel);
  assert(on && mask == 0x13u);

  assert(resolveSleep(0, "off; state 0, wake mask 0x01", 1u, 0x13u, &on, &mask) == SleepSource::kernel);
  assert(!on && mask == 1u);

  assert(resolveSleep(kErrPerm, "", 1u, 0x15u, &on, &mask) == SleepSource::bootArgs);
  assert(on && mask == 0x15u);

  assert(resolveSleep(kErrNoEnt, "", 1u, 0x15u, &on, &mask) == SleepSource::absent);
  assert(!on && mask == 0u);

  assert(resolveSleep(99, "", 1u, 0x15u, &on, &mask) == SleepSource::unreadable);
  assert(!on && mask == 0u);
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

  // 1. sleepOn == false, screen == on, blanked == false -> blank backlight + touch.
  Inputs in{};
  in.screen = Screen::on;
  in.sleepOn = false;
  in.blanked = false;
  assert(e.powerKey(in, 250u, out, &why) == Key::blankDisplay);
  assert(str(out) == "blBlank:1 touchBlank:1");

  // 2. Press again while blanked -> unblank backlight + touch + requestUserActive.
  in.blanked = true;
  assert(e.powerKey(in, 250u, out, &why) == Key::unblankDisplay);
  assert(str(out) == "blBlank:0 touchBlank:0 userActive");

  // 3. Simulated external display power change resets blanked and Screen::off -> wakeDisplay.
  in.blanked = false;
  in.screen = Screen::off;
  assert(e.powerKey(in, 250u, out, &why) == Key::wakeDisplay);
  assert(str(out) == "userActive");

  // 4. Screen::off while blanked -> also clears backlightBlank & touchBlank + userActive.
  in.blanked = true;
  assert(e.powerKey(in, 250u, out, &why) == Key::wakeDisplay);
  assert(str(out) == "blBlank:0 touchBlank:0 userActive");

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

int main()
{
  testResolveSleep();
  testPowerKeyLevelsAndGuards();
  testPowerKeyBlankToggleAndSleep();
  std::printf("policy_host: all passed\n");
  return 0;
}
