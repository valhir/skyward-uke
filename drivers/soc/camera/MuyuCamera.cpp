// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// MuyuCamera.cpp - IOKit service & Sm8750PowerContract bridge for SM8635 (muyu) cameras.
//
// Strictly gated behind opt-in boot-arg `muyu-camera=1` (default `0`).
// When disabled, start() returns cleanly without touching CAMSS MMIO, RPMh votes,
// I2C/CCI buses, or publishing any virtual UVC devices.
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOService.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <pexpert/pexpert.h>
#include <kern/thread.h>
#include <string.h>

#include <Sm8750PowerContract.h>
#include <Sm8750MmVotes.h>

#include "MuyuCameraBoard.h"
#include "MuyuCameraCore.h"
#include "MuyuCameraIsp.h"

extern "C" {

struct MuyuCameraInfo {
    uint32_t enabled;
    uint32_t state;
    uint32_t rearProbed;
    uint32_t rearChipId;
    uint32_t frontProbed;
    uint32_t frontChipId;
    uint32_t heldVotesMask;
    uint32_t activeGdscMask;
    uint32_t stuckVotesMask;
    uint32_t stuckGdscMask;
    uint32_t powerUpCount;
    uint32_t sleepCount;
    uint32_t wakeCount;
    uint32_t rollbackCount;
    int32_t  lastError;
    uint32_t failedStepBit;
};

void   muyu_uvc_start(void) __attribute__((weak_import));
void   muyu_uvc_suspend(void) __attribute__((weak_import));
void   muyu_uvc_resume(void) __attribute__((weak_import));

int    muyu_camera_probe(void);
int    muyu_camera_start(uint32_t camIdx);
void   muyu_camera_stop(uint32_t camIdx);
int    muyu_camera_grab_yuy2(uint32_t camIdx, uint8_t *yuy2Dst, uint32_t dstW, uint32_t dstH,
                             uint32_t *lastSeq, uint32_t timeoutMs);
int    muyu_camera_suspend(void);
int    muyu_camera_resume(void);
void   muyu_camera_get_info(MuyuCameraInfo *out);
size_t muyu_camera_report(char *dst, size_t cap);

// Optional platform MM/MM0 vote hooks wired by the main board build.
int muyu_camera_mm_vote(uint32_t voteBit, uint32_t levelOrOn) __attribute__((weak_import));

} // extern "C"

namespace {

using muyu_cam::CamState;
using muyu_cam::CameraPowerController;
using muyu_cam::ControlBusKind;
using muyu_cam::ControlBusOps;
using muyu_cam::GdscOps;
using muyu_cam::PowerVotesOps;
using muyu_cam::SensorPowerOps;
using muyu_cam::SensorProbeResult;
using muyu_cam::Status;

struct MuyuCameraRuntime {
    bool                  enabled = false;
    bool                  probed = false;
    IOMemoryMap          *camccMap = nullptr;
    volatile uint32_t    *camcc = nullptr;
    CameraPowerController power{};
    SensorProbeResult     probe[muyu_cam::kCamCount]{};
    uint32_t              streamingMask = 0U;
    uint32_t              frameSeq[muyu_cam::kCamCount]{};
};

static MuyuCameraRuntime gCam;

static uint32_t camccRd32(void *ctx, uint32_t off)
{
    auto *rt = static_cast<MuyuCameraRuntime *>(ctx);
    if (!rt || !rt->camcc || off + 4U > muyu_cam::kCamCcSize) return 0U;
    return rt->camcc[off >> 2];
}

static void camccWr32(void *ctx, uint32_t off, uint32_t val)
{
    auto *rt = static_cast<MuyuCameraRuntime *>(ctx);
    if (!rt || !rt->camcc || off + 4U > muyu_cam::kCamCcSize) return;
    rt->camcc[off >> 2] = val;
    __asm__ volatile("dsb sy" ::: "memory");
}

static void camDelayUs(void *, uint32_t us)
{
    IODelay(us);
}

static int camSetVote(void *, uint32_t voteBit, uint32_t levelOrOn)
{
    if (&muyu_camera_mm_vote) {
        return muyu_camera_mm_vote(voteBit, levelOrOn);
    }
    // Fail closed if board vote hook is not wired yet (never silently pretend votes succeeded).
    return -1;
}

static int camStopStreamCb(void *ctx, uint32_t camIdx)
{
    auto *rt = static_cast<MuyuCameraRuntime *>(ctx);
    if (rt && camIdx < muyu_cam::kCamCount) {
        rt->streamingMask &= ~(1U << camIdx);
    }
    return 0;
}

static void camSetResetLowCb(void *, uint32_t) {}
static void camSetMclkCb(void *, uint32_t, bool) {}

static bool parseEnabledBootArg()
{
    uint32_t enabled = muyu_cam::kBootArgCameraDefault;
    (void)PE_parse_boot_argn(muyu_cam::kBootArgCamera, &enabled, sizeof(enabled));
    return enabled != 0U;
}

static bool mapCamCc()
{
    if (gCam.camcc) return true;
    IODeviceMemory *mem = IODeviceMemory::withRange(muyu_cam::kCamCcPa, muyu_cam::kCamCcSize);
    if (!mem) return false;
    gCam.camccMap = mem->map(kIOMapInhibitCache);
    mem->release();
    if (!gCam.camccMap) return false;
    gCam.camcc = reinterpret_cast<volatile uint32_t *>(gCam.camccMap->getVirtualAddress());
    return gCam.camcc != nullptr;
}

static void unmapCamCc()
{
    gCam.camcc = nullptr;
    if (gCam.camccMap) {
        gCam.camccMap->release();
        gCam.camccMap = nullptr;
    }
}

} // namespace

// ============================================================================
// MuyuCamera : IOService (Sm8750PowerContract participant)
// ============================================================================
class MuyuCamera : public IOService {
    OSDeclareDefaultStructors(MuyuCamera)
    using super = IOService;

public:
    bool     enabled_ = false;
    bool     pmJoined_ = false;
    thread_t probeThread_ = nullptr;

    bool start(IOService *provider) override {
        if (!super::start(provider)) return false;
        enabled_ = parseEnabledBootArg();
        gCam.enabled = enabled_;

        setProperty("muyu-camera-enabled", enabled_);
        if (!enabled_) {
            setProperty("muyu-camera-status", "disabled (pass muyu-camera=1 to enable)");
            return true;
        }

        // Join the IOPMrootDomain power tree via Sm8750PowerContract so setPowerState(kOff)
        // collapses cam_cc_titan_top_gdsc (+ sub-GDSCs) and withdraws MMCX/MXC/MM0/MM1 votes.
        if (sm8750power::join(this) == kIOReturnSuccess) {
            pmJoined_ = true;
        }

        registerService();
        if (kernel_thread_start(probeWorkerEntry, this, &probeThread_) == KERN_SUCCESS) {
            thread_deallocate(probeThread_);
            probeThread_ = nullptr;
        }
        return true;
    }

    void stop(IOService *provider) override {
        if (enabled_) {
            (void)muyu_camera_suspend();
            unmapCamCc();
        }
        if (pmJoined_) {
            PMstop();
            pmJoined_ = false;
        }
        super::stop(provider);
    }

    IOReturn setPowerState(unsigned long powerStateOrdinal, IOService *) override {
        if (!enabled_) return sm8750power::kAckNow;
        if (powerStateOrdinal == sm8750power::kOff) {
            if (&muyu_uvc_suspend) muyu_uvc_suspend();
            const int rc = muyu_camera_suspend();
            setProperty("muyu-camera-pm-state", rc == 0 ? "suspended" : "suspend-error");
        } else if (powerStateOrdinal == sm8750power::kOn) {
            const int rc = muyu_camera_resume();
            if (rc == 0 && &muyu_uvc_resume) muyu_uvc_resume();
            setProperty("muyu-camera-pm-state", rc == 0 ? "ready" : "resume-error");
        }
        return sm8750power::kAckNow;
    }

private:
    static void probeWorkerEntry(void *arg, wait_result_t) {
        auto *self = static_cast<MuyuCamera *>(arg);
        IOSleep(4500U); // Allow IOUSBHostFamily / power rail providers to finish attaching.
        const int rc = muyu_camera_probe();
        if (rc == 0 && &muyu_uvc_start) {
            muyu_uvc_start();
        }
        char buf[256]{};
        (void)muyu_camera_report(buf, sizeof(buf));
        if (self) self->setProperty("muyu-camera-status", buf);
        thread_terminate(current_thread());
    }
};

OSDefineMetaClassAndStructors(MuyuCamera, IOService)

// ============================================================================
// C bridge API for Virtual UVC & board integration
// ============================================================================
extern "C" int muyu_camera_probe(void)
{
    if (!gCam.enabled) return static_cast<int>(Status::kDisabled);
    if (!mapCamCc()) return static_cast<int>(Status::kBusError);

    PowerVotesOps votes{};
    votes.ctx = &gCam;
    votes.setVote = camSetVote;

    GdscOps gdsc{};
    gdsc.ctx = &gCam;
    gdsc.rd32 = camccRd32;
    gdsc.wr32 = camccWr32;
    gdsc.udelay = camDelayUs;

    SensorPowerOps spwr{};
    spwr.ctx = &gCam;
    spwr.stopStream = camStopStreamCb;
    spwr.setResetLow = camSetResetLowCb;
    spwr.setMclkEnable = camSetMclkCb;

    gCam.power.configure(votes, gdsc, spwr, true);

    const Status pwrRc = gCam.power.powerUp();
    if (pwrRc != Status::kOk) {
        return static_cast<int>(pwrRc);
    }

    // Probe sensors using the explicit fail-closed table (no fabricated SM8635 IDs).
    ControlBusOps bus{};
    for (uint32_t cam = 0U; cam < muyu_cam::kCamCount; ++cam) {
        const auto *route = muyu_cam::boardRoute(cam);
        if (!route) continue;
        gCam.probe[cam] = muyu_cam::probeSensorFailClosed(
            bus, *route, muyu_cam::kDefaultProbeTable, muyu_cam::kDefaultProbeTableCount);
    }

    gCam.probed = true;
    // Park sensors safely idle / suspended until UVC actually streams.
    if (gCam.probe[muyu_cam::kCamRear].status != Status::kOk &&
        gCam.probe[muyu_cam::kCamFront].status != Status::kOk) {
        (void)gCam.power.enterSleep();
        return static_cast<int>(Status::kUnknownChipId);
    }
    return 0;
}

extern "C" int muyu_camera_start(uint32_t camIdx)
{
    if (!gCam.enabled) return static_cast<int>(Status::kDisabled);
    if (camIdx >= muyu_cam::kCamCount) return static_cast<int>(Status::kBadArg);
    if (gCam.probe[camIdx].status != Status::kOk) return static_cast<int>(Status::kUnknownChipId);
    if (gCam.power.state() == CamState::kSuspended) {
        const Status wrc = gCam.power.exitSleep();
        if (wrc != Status::kOk) return static_cast<int>(wrc);
    }
    if (gCam.power.state() == CamState::kReady) {
        const Status src = gCam.power.markStreaming();
        if (src != Status::kOk) return static_cast<int>(src);
    }
    gCam.streamingMask |= (1U << camIdx);
    return 0;
}

extern "C" void muyu_camera_stop(uint32_t camIdx)
{
    if (camIdx >= muyu_cam::kCamCount) return;
    gCam.streamingMask &= ~(1U << camIdx);
    if (gCam.streamingMask == 0U && gCam.power.state() == CamState::kStreaming) {
        (void)gCam.power.markReadyFromStream();
    }
}

extern "C" int muyu_camera_grab_yuy2(uint32_t camIdx, uint8_t *yuy2Dst,
                                     uint32_t dstW, uint32_t dstH,
                                     uint32_t *lastSeq, uint32_t)
{
    if (!gCam.enabled) return static_cast<int>(Status::kDisabled);
    if (!yuy2Dst || camIdx >= muyu_cam::kCamCount) return static_cast<int>(Status::kBadArg);
    if ((gCam.streamingMask & (1U << camIdx)) == 0U) return static_cast<int>(Status::kInvalidState);
    if (muyu_cam_isp::yuy2Bytes(dstW, dstH) == 0U) return static_cast<int>(Status::kBadArg);
    // Hardware frame capture requires verified sensor mode tables; fail explicitly with kNoFrame
    // so Virtual UVC falls back cleanly to neutral BT.601 black rather than garbage memory.
    if (lastSeq) *lastSeq = gCam.frameSeq[camIdx];
    return static_cast<int>(Status::kNoFrame);
}

extern "C" int muyu_camera_suspend(void)
{
    if (!gCam.enabled) return 0;
    return static_cast<int>(gCam.power.enterSleep());
}

extern "C" int muyu_camera_resume(void)
{
    if (!gCam.enabled) return 0;
    return static_cast<int>(gCam.power.exitSleep());
}

extern "C" void muyu_camera_get_info(MuyuCameraInfo *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    const auto &r = gCam.power.report();
    out->enabled        = gCam.enabled ? 1U : 0U;
    out->state          = static_cast<uint32_t>(r.state);
    out->rearProbed     = (gCam.probe[muyu_cam::kCamRear].status == Status::kOk) ? 1U : 0U;
    out->rearChipId     = gCam.probe[muyu_cam::kCamRear].observedChipId;
    out->frontProbed    = (gCam.probe[muyu_cam::kCamFront].status == Status::kOk) ? 1U : 0U;
    out->frontChipId    = gCam.probe[muyu_cam::kCamFront].observedChipId;
    out->heldVotesMask  = r.heldVotesMask;
    out->activeGdscMask = r.activeGdscMask;
    out->stuckVotesMask = r.stuckVotesMask;
    out->stuckGdscMask  = r.stuckGdscMask;
    out->powerUpCount   = r.powerUpCount;
    out->sleepCount     = r.sleepCount;
    out->wakeCount      = r.wakeCount;
    out->rollbackCount  = r.rollbackCount;
    out->lastError      = static_cast<int32_t>(r.lastError);
    out->failedStepBit  = r.failedStepBit;
}

extern "C" size_t muyu_camera_report(char *dst, size_t cap)
{
    if (!dst || cap == 0U) return 0U;
    MuyuCameraInfo info{};
    muyu_camera_get_info(&info);
    const int n = snprintf(
        dst, cap,
        "muyu-cam: en=%u state=%u rear=%u(0x%x) front=%u(0x%x) "
        "votes=0x%x gdsc=0x%x stuck=0x%x/0x%x pwr=%u/%u/%u rb=%u err=%d(0x%x)\n",
        info.enabled, info.state,
        info.rearProbed, info.rearChipId,
        info.frontProbed, info.frontChipId,
        info.heldVotesMask, info.activeGdscMask,
        info.stuckVotesMask, info.stuckGdscMask,
        info.powerUpCount, info.sleepCount, info.wakeCount,
        info.rollbackCount, info.lastError, info.failedStepBit);
    return (n > 0) ? ((static_cast<size_t>(n) < cap) ? static_cast<size_t>(n) : cap - 1U) : 0U;
}
