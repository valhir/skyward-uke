// SPDX-License-Identifier: BSD-2-Clause-Patent
// Adapted from yzddmr6/onepluspad-2pro-macos userland/osk/OskPolicy.h
// (commit 619a2d3b81c0f02ed9cee28880305500d4e489d9).
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

// Policy for automatically showing macOS's Accessibility Keyboard when neither
// the magnetic cover (MuyuKeyboard) nor an external physical keyboard is attached.
enum MuyuOskAction {
    MUYU_OSK_NONE = 0,
    MUYU_OSK_SHOW = 1,
    MUYU_OSK_HIDE = 2,
};

typedef struct {
    bool initialized;
    bool coverAttached;
    unsigned externalCount;
    bool lastHasKeyboard;
} MuyuOskPolicy;

typedef struct {
    enum MuyuOskAction action;
    bool hasKeyboard;
    const char *reason;
} MuyuOskDecision;

static inline void muyu_osk_init(MuyuOskPolicy *p) {
    memset(p, 0, sizeof(*p));
}

static inline bool muyu_osk_streq(const char *a, const char *b) {
    return a && b && strcmp(a, b) == 0;
}

// USB HID Usage Tables 1.4: Generic Desktop Page (0x01), Keyboard (0x06).
#define MUYU_OSK_HID_PAGE_GENERIC_DESKTOP 0x01u
#define MUYU_OSK_HID_USAGE_GD_KEYBOARD 0x06u

// Optional pogo cover VID/PID exclusion for Serial transport (0 = disabled until
// verified on hardware; Built-In services are always excluded regardless).
static inline bool muyu_osk_is_external_keyboard_ex(bool builtIn,
                                                    uint32_t vendorId,
                                                    uint32_t productId,
                                                    const char *transport,
                                                    uint32_t primaryUsagePage,
                                                    uint32_t primaryUsage,
                                                    uint32_t coverVendorId,
                                                    uint32_t coverProductId) {
    if (builtIn) return false;
    if (primaryUsagePage != MUYU_OSK_HID_PAGE_GENERIC_DESKTOP ||
        primaryUsage != MUYU_OSK_HID_USAGE_GD_KEYBOARD) {
        return false;
    }
    // Exclude the pogo cover when bound over Serial if its VID/PID is configured.
    // The same cover paired over Bluetooth uses a non-Serial transport and counts.
    if (coverVendorId != 0u && coverProductId != 0u &&
        vendorId == coverVendorId && productId == coverProductId &&
        muyu_osk_streq(transport, "Serial")) {
        return false;
    }
    return !muyu_osk_streq(transport, "Virtual");
}

// Classify an IOHIDDevice as an external physical keyboard. The tablet's own HID
// services publish Built-In (the Nanosic pogo cover is tracked via MuyuKeyboard's
// muyu-keyboard-attached property), software keyboards must not hide the OSK, and
// composite non-keyboard HID devices (BLE styluses, mice, gamepads, remotes whose
// PrimaryUsage is not Generic Desktop / Keyboard) must not suppress OSK merely
// because they expose a secondary keyboard usage pair.
static inline bool muyu_osk_is_external_keyboard(bool builtIn,
                                                 uint32_t vendorId,
                                                 uint32_t productId,
                                                 const char *transport,
                                                 uint32_t primaryUsagePage,
                                                 uint32_t primaryUsage) {
    return muyu_osk_is_external_keyboard_ex(builtIn, vendorId, productId, transport,
                                            primaryUsagePage, primaryUsage, 0u, 0u);
}

// Without a physical keyboard the on-screen keyboard is the only way to type, at
// the login window too, so it comes back whenever it is closed. With one, it hides
// when the keyboard arrives and is otherwise the user's to open.
static inline MuyuOskDecision muyu_osk_evaluate(MuyuOskPolicy *p,
                                                bool coverAttached,
                                                unsigned externalCount,
                                                bool oskEnabled,
                                                bool switchControlActive) {
    p->coverAttached = coverAttached;
    p->externalCount = externalCount;
    const bool hasKeyboard = coverAttached || externalCount > 0;
    MuyuOskDecision out = {MUYU_OSK_NONE, hasKeyboard, "unchanged"};
    const bool wasInit = p->initialized;
    const bool changed = !wasInit || (hasKeyboard != p->lastHasKeyboard);
    p->initialized = true;
    p->lastHasKeyboard = hasKeyboard;

    // Never interfere when Switch Control is active.
    if (switchControlActive) {
        if (changed) out.reason = "switch-control-active";
        return out;
    }

    if (!hasKeyboard) {
        if (oskEnabled) {
            if (changed) out.reason = wasInit ? "already-shown" : "startup-already-shown";
            return out;
        }
        out.action = MUYU_OSK_SHOW;
        out.reason = !wasInit ? "startup-no-keyboard" : changed ? "keyboard-removed" : "closed-without-keyboard";
        return out;
    }

    if (!changed) return out;
    if (!oskEnabled) {
        out.reason = wasInit ? "already-hidden" : "startup-already-hidden";
        return out;
    }
    out.action = MUYU_OSK_HIDE;
    out.reason = wasInit ? "keyboard-present" : "startup-keyboard-present";
    return out;
}

#ifdef __cplusplus
}
#endif
