// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026 Leo Zhang. A loan's budget starts BEFORE changing roles.
#pragma once
#include <stdint.h>
#include "UsbHostHw.h"
namespace pianousbhost {
enum class LoanPhase:uint8_t { idle, starting, host, returning, device, held };
enum class LoanEnd:uint8_t { none, timeout, unplug, role, relay, failure, overcurrent, smmuFault, suspend, release, retrain };
inline LoanEnd loanFault(uint32_t status, uint32_t ports, bool readable, uint32_t faults)
{
  if (!readable || faults) return LoanEnd::smmuFault;
  if (ports & (kPortOcc | kPortOca)) return LoanEnd::overcurrent;
  return status & (kUsbStsHse | kUsbStsHce | kUsbStsHalted | kUsbStsCnr) ? LoanEnd::failure : LoanEnd::none;
}
inline bool loanMustDefer(LoanEnd reason, bool media)
{
  return media && (reason == LoanEnd::timeout || reason == LoanEnd::release ||
                   reason == LoanEnd::suspend || reason == LoanEnd::retrain);
}
struct ControllerLoan {
  LoanPhase phase=LoanPhase::idle;
  uint64_t deadline=0;
  LoanEnd endReason=LoanEnd::none;
  bool diagnostic=false,sawDevice=false,latched=false;
  bool begin(uint64_t now,uint32_t budgetMs,bool test) {
    if((test && (!budgetMs || budgetMs>3600000)) || latched || (phase!=LoanPhase::idle && phase!=LoanPhase::device))return false;
    diagnostic=test;deadline=test ? now+budgetMs : 0;endReason=LoanEnd::none;sawDevice=false;latched=true;phase=LoanPhase::starting;return true;
  }
  void started() {if(phase==LoanPhase::starting)phase=LoanPhase::host;}
  LoanEnd end(uint64_t now,bool relay,bool connected,bool hostRole,bool devicePresent) {
    if(phase!=LoanPhase::starting && phase!=LoanPhase::host)return LoanEnd::none;
    LoanEnd e=LoanEnd::none;
    if(deadline && now>=deadline)e=LoanEnd::timeout;
    else if(!relay && !diagnostic)e=LoanEnd::relay;
    else if(diagnostic) {if(devicePresent)sawDevice=true;e=sawDevice&&!devicePresent?LoanEnd::unplug:LoanEnd::none;}
    else if(!connected)e=LoanEnd::unplug;
    else if(!hostRole)e=LoanEnd::role;
    if(e!=LoanEnd::none)endReason=e;
    return e;
  }
  bool returning() {
    if(phase!=LoanPhase::starting && phase!=LoanPhase::host)return false;
    phase=LoanPhase::returning;return true;
  }
  void returned(bool stopped,bool deviceRole,bool reclaimed) {
    phase=stopped&&deviceRole&&reclaimed?LoanPhase::device:LoanPhase::held;deadline=0;
    if(phase==LoanPhase::device && endReason==LoanEnd::role)latched=false;
  }
  void disconnected() {if(phase==LoanPhase::device || phase==LoanPhase::idle)latched=false;}
};
inline const char *loanEndName(LoanEnd e) {
  switch(e) {
    case LoanEnd::overcurrent:return "overcurrent";
    case LoanEnd::smmuFault:return "smmu";
    case LoanEnd::release:return "release";
    case LoanEnd::suspend:return "suspend";
    case LoanEnd::retrain:return "retrain";
    case LoanEnd::timeout:return "deadline";case LoanEnd::unplug:return "unplug";
    case LoanEnd::role:return "role";case LoanEnd::relay:return "relay";case LoanEnd::failure:return "failure";default:return "none";}
}
// Whether a loan's end bars its connection from another loan until the partner goes away (RoleSwitch::failedThisConnection):
// an unplug is the partner gone, and a data-role swap may swap back on the same connection (ucsi.c ucsi_partner_change).
inline bool loanEndBars(LoanEnd e) { return e != LoanEnd::unplug && e != LoanEnd::role; }
} // namespace pianousbhost
