// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for muyu-osk automatic Accessibility Keyboard policy and HID keyboard classification.
#include "../OskPolicy.h"
#include <cassert>
#include <cstdio>
#include <cstring>

static void testDeviceClassification() {
    // Non-keyboard HID devices and boundary usages are ignored.
    assert(!muyu_osk_is_external_keyboard(false, 0x046d, 0xc52b, "USB", 1u, 2u));
    assert(!muyu_osk_is_external_keyboard(false, 0x05ac, 0x024f, "USB", 0u, 0u));
    assert(!muyu_osk_is_external_keyboard(false, 0x05ac, 0x024f, "USB", 0u, 6u));
    assert(!muyu_osk_is_external_keyboard(false, 0x05ac, 0x024f, "USB", 1u, 0u));
    assert(!muyu_osk_is_external_keyboard(false, 0x05ac, 0x024f, "USB", 1u, 7u));
    assert(!muyu_osk_is_external_keyboard(false, 0x05ac, 0x024f, "USB", 2u, 6u));
    assert(!muyu_osk_is_external_keyboard(false, 0x05ac, 0x024f, "USB", 6u, 1u));

    // Built-In HID services are always excluded regardless of vendor/transport.
    assert(!muyu_osk_is_external_keyboard(true, 0x1af4, 0x5055, "USB", 1u, 6u));
    assert(!muyu_osk_is_external_keyboard(true, 0x1234, 0x5678, "SPI", 1u, 6u));
    assert(!muyu_osk_is_external_keyboard(true, 0x05ac, 0x029c, "Bluetooth", 1u, 6u));

    // Configurable Serial cover VID/PID exclusion works when set, and permits Bluetooth.
    assert(!muyu_osk_is_external_keyboard_ex(false, 0x1234, 0x5678, "Serial", 1u, 6u, 0x1234, 0x5678));
    assert(muyu_osk_is_external_keyboard_ex(false, 0x1234, 0x5678, "Bluetooth", 1u, 6u, 0x1234, 0x5678));
    assert(muyu_osk_is_external_keyboard_ex(false, 0x1234, 0x5678, "Serial", 1u, 6u, 0u, 0u));

    // Software/virtual keyboards never suppress OSK.
    assert(!muyu_osk_is_external_keyboard(false, 0x05ac, 0x024f, "Virtual", 1u, 6u));

    // Composite non-keyboard devices rejected by primary-usage gate.
    assert(!muyu_osk_is_external_keyboard(false, 0x046d, 0xb034, "Bluetooth Low Energy", 1u, 2u));
    assert(!muyu_osk_is_external_keyboard(false, 0x046d, 0xb034, "Bluetooth Low Energy", 1u, 1u));
    assert(!muyu_osk_is_external_keyboard(false, 0x054c, 0x0ce6, "Bluetooth", 1u, 5u));
    assert(!muyu_osk_is_external_keyboard(false, 0x0000, 0x0000, "Bluetooth Low Energy", 12u, 1u));
    assert(!muyu_osk_is_external_keyboard(false, 0x056a, 0x037a, "USB", 13u, 2u));

    // Real external USB and Bluetooth keyboards count.
    assert(muyu_osk_is_external_keyboard(false, 0x05ac, 0x024f, "USB", 1u, 6u));
    assert(muyu_osk_is_external_keyboard(false, 0x3434, 0x0404, "Bluetooth Low Energy", 1u, 6u));
    assert(muyu_osk_is_external_keyboard(false, 0x046d, 0xb35b, "BluetoothLowEnergy", 1u, 6u));
    assert(muyu_osk_is_external_keyboard(false, 0x1af4, 0x0001, "USB", 1u, 6u));
    assert(muyu_osk_is_external_keyboard(false, 0x05ac, 0x029c, "Bluetooth", 1u, 6u));
}

static void testStartupAndCoverTransitions() {
    MuyuOskPolicy p;
    muyu_osk_init(&p);
    MuyuOskDecision d = muyu_osk_evaluate(&p, true, 0, true, false);
    assert(d.action == MUYU_OSK_HIDE && d.hasKeyboard);
    assert(std::strcmp(d.reason, "startup-keyboard-present") == 0);

    d = muyu_osk_evaluate(&p, true, 0, true, false);
    assert(d.action == MUYU_OSK_NONE && std::strcmp(d.reason, "unchanged") == 0);

    d = muyu_osk_evaluate(&p, false, 0, false, false);
    assert(d.action == MUYU_OSK_SHOW && !d.hasKeyboard);
    assert(std::strcmp(d.reason, "keyboard-removed") == 0);

    d = muyu_osk_evaluate(&p, false, 0, false, false);
    assert(d.action == MUYU_OSK_SHOW && !d.hasKeyboard);
    assert(std::strcmp(d.reason, "closed-without-keyboard") == 0);

    d = muyu_osk_evaluate(&p, false, 0, true, false);
    assert(d.action == MUYU_OSK_NONE && std::strcmp(d.reason, "unchanged") == 0);

    d = muyu_osk_evaluate(&p, true, 0, true, false);
    assert(d.action == MUYU_OSK_HIDE && d.hasKeyboard);
    assert(std::strcmp(d.reason, "keyboard-present") == 0);

    muyu_osk_init(&p);
    d = muyu_osk_evaluate(&p, false, 0, false, false);
    assert(d.action == MUYU_OSK_SHOW && !d.hasKeyboard);
    assert(std::strcmp(d.reason, "startup-no-keyboard") == 0);

    muyu_osk_init(&p);
    d = muyu_osk_evaluate(&p, false, 0, true, false);
    assert(d.action == MUYU_OSK_NONE && !d.hasKeyboard);
    assert(std::strcmp(d.reason, "startup-already-shown") == 0);
}

static void testExternalKeyboardInteraction() {
    MuyuOskPolicy p;
    muyu_osk_init(&p);

    MuyuOskDecision d = muyu_osk_evaluate(&p, false, 0, false, false);
    assert(d.action == MUYU_OSK_SHOW);

    d = muyu_osk_evaluate(&p, false, 1, true, false);
    assert(d.action == MUYU_OSK_HIDE && d.hasKeyboard);

    d = muyu_osk_evaluate(&p, true, 1, false, false);
    assert(d.action == MUYU_OSK_NONE && d.hasKeyboard);

    d = muyu_osk_evaluate(&p, false, 1, false, false);
    assert(d.action == MUYU_OSK_NONE && d.hasKeyboard);

    d = muyu_osk_evaluate(&p, false, 1, true, false);
    assert(d.action == MUYU_OSK_NONE && d.hasKeyboard);
    d = muyu_osk_evaluate(&p, false, 1, false, false);
    assert(d.action == MUYU_OSK_NONE && d.hasKeyboard);

    d = muyu_osk_evaluate(&p, false, 0, false, false);
    assert(d.action == MUYU_OSK_SHOW && !d.hasKeyboard);
}

static void testSwitchControl() {
    MuyuOskPolicy p;
    muyu_osk_init(&p);
    MuyuOskDecision d = muyu_osk_evaluate(&p, false, 0, false, true);
    assert(d.action == MUYU_OSK_NONE && std::strcmp(d.reason, "switch-control-active") == 0);
    d = muyu_osk_evaluate(&p, true, 0, true, true);
    assert(d.action == MUYU_OSK_NONE && std::strcmp(d.reason, "switch-control-active") == 0);

    d = muyu_osk_evaluate(&p, false, 0, false, false);
    assert(d.action == MUYU_OSK_SHOW && std::strcmp(d.reason, "keyboard-removed") == 0);
}

int main() {
    testDeviceClassification();
    testStartupAndCoverTransitions();
    testExternalKeyboardInteraction();
    testSwitchControl();
    std::puts("muyu-osk policy PASS");
    return 0;
}
