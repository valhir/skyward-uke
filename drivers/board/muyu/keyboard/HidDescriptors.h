// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026 xiaomipad7pro-macos contributors.
//
// Standard HID 1.11 report descriptors for the Xiaomi Pad 7 Pro (muyu) Nanosic
// WN8030 keyboard cover: boot-compatible keyboard + consumer control, and
// relative pointer (touchpad). Uses non-Apple vendor ID 0x1af4 so Apple's
// built-in AppleMultitouchHIDService does not hijack the device.
#ifndef MUYU_KEYBOARD_HID_DESCRIPTORS_H
#define MUYU_KEYBOARD_HID_DESCRIPTORS_H

#include <stdint.h>

namespace muyukb {

constexpr uint32_t kHidVendorId = 0x1af4u;
constexpr uint32_t kHidKeyboardProductId = 0x4b42u;    // 'KB'
constexpr uint32_t kHidPointerProductId = 0x5450u;     // 'TP'
constexpr uint32_t kHidKeyboardLocationId = 0x4d4b4200u;
constexpr uint32_t kHidPointerLocationId = 0x4d545000u;

constexpr uint8_t kHidReportIdKeyboard = 1u;
constexpr uint8_t kHidReportIdConsumer = 2u;
constexpr uint8_t kHidReportIdPointer = 1u;

// Keyboard (Report ID 1: 1 mod + 1 reserved + 6 key usages = 9 bytes total) +
// Consumer Control (Report ID 2: 1x LE16 usage = 3 bytes total).
constexpr uint8_t kKeyboardDescriptor[] = {
    0x05, 0x01,        // Usage Page (Generic Desktop)
    0x09, 0x06,        // Usage (Keyboard)
    0xa1, 0x01,        // Collection (Application)
    0x85, kHidReportIdKeyboard,
    0x05, 0x07,        //   Usage Page (Keyboard/Keypad)
    0x19, 0xe0,        //   Usage Minimum (Left Control)
    0x29, 0xe7,        //   Usage Maximum (Right GUI)
    0x15, 0x00,        //   Logical Minimum (0)
    0x25, 0x01,        //   Logical Maximum (1)
    0x75, 0x01,        //   Report Size (1)
    0x95, 0x08,        //   Report Count (8)
    0x81, 0x02,        //   Input (Data, Variable, Absolute)
    0x95, 0x01,        //   Report Count (1)
    0x75, 0x08,        //   Report Size (8)
    0x81, 0x01,        //   Input (Constant)
    0x95, 0x06,        //   Report Count (6)
    0x75, 0x08,        //   Report Size (8)
    0x15, 0x00,        //   Logical Minimum (0)
    0x26, 0xff, 0x00,  //   Logical Maximum (255)
    0x05, 0x07,        //   Usage Page (Keyboard/Keypad)
    0x19, 0x00,        //   Usage Minimum (0)
    0x29, 0xff,        //   Usage Maximum (255)
    0x81, 0x00,        //   Input (Data, Array, Absolute)
    0xc0,              // End Collection

    0x05, 0x0c,        // Usage Page (Consumer)
    0x09, 0x01,        // Usage (Consumer Control)
    0xa1, 0x01,        // Collection (Application)
    0x85, kHidReportIdConsumer,
    0x15, 0x00,        //   Logical Minimum (0)
    0x26, 0xff, 0x03,  //   Logical Maximum (0x03ff)
    0x19, 0x00,        //   Usage Minimum (0)
    0x2a, 0xff, 0x03,  //   Usage Maximum (0x03ff)
    0x75, 0x10,        //   Report Size (16)
    0x95, 0x01,        //   Report Count (1)
    0x81, 0x00,        //   Input (Data, Array, Absolute)
    0xc0,              // End Collection
};

// Relative pointer (Report ID 1: 3 buttons + 5 pad + LE16 X + LE16 Y + i8 wheel + i8 pan = 8 bytes).
constexpr uint8_t kPointerDescriptor[] = {
    0x05, 0x01,        // Usage Page (Generic Desktop)
    0x09, 0x02,        // Usage (Mouse)
    0xa1, 0x01,        // Collection (Application)
    0x85, kHidReportIdPointer,
    0x09, 0x01,        //   Usage (Pointer)
    0xa1, 0x00,        //   Collection (Physical)
    0x05, 0x09,        //     Usage Page (Button)
    0x19, 0x01,        //     Usage Minimum (1)
    0x29, 0x03,        //     Usage Maximum (3)
    0x15, 0x00,        //     Logical Minimum (0)
    0x25, 0x01,        //     Logical Maximum (1)
    0x75, 0x01,        //     Report Size (1)
    0x95, 0x03,        //     Report Count (3)
    0x81, 0x02,        //     Input (Data, Variable, Absolute)
    0x75, 0x05,        //     Report Size (5)
    0x95, 0x01,        //     Report Count (1)
    0x81, 0x01,        //     Input (Constant)
    0x05, 0x01,        //     Usage Page (Generic Desktop)
    0x09, 0x30,        //     Usage (X)
    0x09, 0x31,        //     Usage (Y)
    0x16, 0x01, 0x80,  //     Logical Minimum (-32767)
    0x26, 0xff, 0x7f,  //     Logical Maximum (32767)
    0x75, 0x10,        //     Report Size (16)
    0x95, 0x02,        //     Report Count (2)
    0x81, 0x06,        //     Input (Data, Variable, Relative)
    0x09, 0x38,        //     Usage (Wheel)
    0x15, 0x81,        //     Logical Minimum (-127)
    0x25, 0x7f,        //     Logical Maximum (127)
    0x75, 0x08,        //     Report Size (8)
    0x95, 0x01,        //     Report Count (1)
    0x81, 0x06,        //     Input (Data, Variable, Relative)
    0x05, 0x0c,        //     Usage Page (Consumer)
    0x0a, 0x38, 0x02,  //     Usage (AC Pan)
    0x15, 0x81,        //     Logical Minimum (-127)
    0x25, 0x7f,        //     Logical Maximum (127)
    0x75, 0x08,        //     Report Size (8)
    0x95, 0x01,        //     Report Count (1)
    0x81, 0x06,        //     Input (Data, Variable, Relative)
    0xc0,              //   End Collection
    0xc0,              // End Collection
};

}  // namespace muyukb

#endif  // MUYU_KEYBOARD_HID_DESCRIPTORS_H
