// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

namespace gopcompose {

// Enable NativeGopDisplay -> PianoDpuPanel routing for both level 1 (light) and level 2 (full cold).
constexpr bool dpuPanelEnabled(unsigned bootArg, bool external)
{
    return !external && (bootArg == 1u || bootArg == 2u);
}

// Updates wake-retry and backlight-only state after a PianoDpuPanel(on=true) call.
// kIOReturnBusy means transient shared-lock contention before touching HW: keep
// needsWake=true and do NOT latch backlightOnly so the next wake retries cleanly.
inline void applyPanelWakeResult(bool ok, bool busy, bool &needsWake, bool &backlightOnly)
{
    if (ok) {
        needsWake = false;
    } else if (busy) {
        needsWake = true;
    } else {
        needsWake = false;
        backlightOnly = true;
    }
}

// Fail-safe wake policy: only report panel awake (allowing backlightCallout(true))
// when PianoDpuPanel(on=true) succeeded (!needsWake && live). On kIOReturnBusy or
// failed cold wake (kIOReturnIOError / gAsleep=true), keep needsWake=true, keep
// backlight OFF, and retry with bounded delay.
inline bool shouldFinishPanelWake(bool on, bool wakeConfirmed, bool needsWake)
{
    return !on || (wakeConfirmed && !needsWake);
}

// Tracks "piano-display-power" publication on the work loop. Early boot off
// states before the panel has ever been commanded on (or published on) are
// suppressed so consumers do not suspend or park before kAPIPowerState becomes 1.
struct DisplayPowerPublishState {
    bool published = false;
    bool publishedOn = false;
    bool seenOn = false;
    bool suppressedLogged = false;
    uint32_t suppressedSystem = 0;
    uint32_t suppressedAPI = 0;

    void noteOn() { seenOn = true; }

    bool allowPublish(bool on, uint32_t system, uint32_t api, bool *shouldLog = nullptr)
    {
        if (shouldLog)
            *shouldLog = false;
        if (on) {
            seenOn = true;
            return true;
        }
        if (seenOn || publishedOn)
            return true;
        if (!suppressedLogged || suppressedSystem != system || suppressedAPI != api) {
            suppressedLogged = true;
            suppressedSystem = system;
            suppressedAPI = api;
            if (shouldLog)
                *shouldLog = true;
        }
        return false;
    }

    // Returns true when clients should be notified of a property change.
    bool recordPublish(bool on)
    {
        if (on)
            seenOn = true;
        if (published && on == publishedOn)
            return false;
        published = true;
        publishedOn = on;
        return true;
    }

    bool isPublishedOff() const { return published && !publishedOn; }
};

// Used under the copy lock. A request can supersede the one in flight. Only the
// work loop publishes a completed wake, so a stale completion cannot light the panel.
struct PanelPower {
    bool wantedOn = true;
    bool pending = false;
    bool ready = true;
    bool wakeComplete = false;

    bool request(bool on)
    {
        if (on == wantedOn)
            return false;
        wantedOn = on;
        pending = true;
        wakeComplete = false;
        return true;
    }

    bool begin(bool &on)
    {
        if (!pending)
            return false;
        on = wantedOn;
        pending = false;
        ready = false;
        return true;
    }

    // Both a panel wake and a backlight-only wake release presentation.
    void finish(bool on)
    {
        ready = on;
        wakeComplete = ready && wantedOn && !pending;
    }

    bool requeueWake()
    {
        if (!wantedOn || pending || ready)
            return false;
        pending = true;
        wakeComplete = false;
        return true;
    }

    bool canPresent() const { return wantedOn && !pending && ready; }
};

} // namespace gopcompose
