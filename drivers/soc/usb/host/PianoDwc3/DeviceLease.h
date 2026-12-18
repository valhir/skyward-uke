// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "UsbHandoff.h"
#include "UsbDomain.h"
#include "Dwc3Regs.h"

namespace pianousb {
// All transitions and polling are serialized by the device service lock.
// The loan includes the entire controller, QSCRATCH, PHY and the pinned S1.
struct DeviceLease {
  uint32_t state = kHoStarting;
  void *borrower = nullptr;
  bool awake = true;

  bool canInspect(void *token) const { return awake && token && token == borrower && state == kHoReleased; }
  bool canPoll() const { return awake && state == kHoDevice; }

  template<class Halt, class Start>
  bool request(uint32_t ask, void *token, Halt halt, Start start)
  {
    if (ask == kAskState || ask == kAskCancel) return !borrower || token == borrower;
    if (!awake || !token) return false;
    if (handoffDecide(state, ask) == HandoffDo::release) {
      state = kHoReleasing;
      if (!halt()) {
        state = kHoUnsafe;
        return true;
      }
      borrower = token;
      state = kHoReleased;
      return true;
    }
    if (ask != kAskReclaim || state != kHoReleased || token != borrower) return false;
    state = kHoReclaiming;
    borrower = nullptr;
    state = start() ? kHoDevice : kHoFailed;
    return true;
  }
};

template<class Hal, class Controller>
bool parkDevice(Hal &hal, Controller &controller)
{
  using namespace dwc3;
  if (!hal.clocked() || !controller.deviceRole()) return false;
  hal.wr(GEVNTSIZ, hal.rd(GEVNTSIZ) | GEVNTSIZ_INTMASK);
  if (!controller.halt(100) || !hal.clocked() || !controller.deviceRole()) return false;
  hal.barrier();
  return (hal.rd(GEVNTSIZ) & GEVNTSIZ_INTMASK) && !(hal.rd(DCTL) & DCTL_RUN_STOP) &&
         (hal.rd(DSTS) & DSTS_DEVCTRLHLT);
}

inline bool validDomain(const DomainInfo &d, uint32_t faults)
{
  return d.version == 1 && d.state == uint32_t(DomainState::ready) && d.table &&
         !(d.table & 4095) && d.slot < 128 && d.bank < 128 && !(d.fsr & faults);
}
} // namespace pianousb
