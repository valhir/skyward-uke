// SPDX-License-Identifier: MIT
// Minimal host-test stub for <IOKit/IOLib.h> (uses macOS SDK <IOKit/IOReturn.h>).
#pragma once
#include <IOKit/IOReturn.h>
#include <stdint.h>

static inline void IODelay(unsigned int microseconds) { (void)microseconds; }
static inline void IOSleep(unsigned int milliseconds) { (void)milliseconds; }
