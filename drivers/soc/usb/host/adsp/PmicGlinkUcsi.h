// SPDX-License-Identifier: BSD-2-Clause-Patent
// Portable PMIC GLINK ("PMIC_RTR_ADSP_APPS") protocol multiplexer for owners:
//   - 0x800c (PAN): USB-C Port Altmode Notifications (PAN_ENABLE, PAN_NOTIFY, PAN_ACK)
//   - 0x800b (UCSI): Full UCSI state machine via pianoucsi::Client
//   - 0x800a (MCA / BATTMGR): Optional battery & charging manager via muyupower::MuyuBattmgrClient
// No I/O, no locks, no allocation; driven synchronously by MuyuAdspGlink or offline tests.
#pragma once
#include <stdint.h>
#include "../PianoUsbHost/Ucsi.h"
#include "../PianoUsbHost/UcsiClient.h"
#if defined(MUYU_USBHOST_STANDALONE) || defined(MUYU_POWER_GLINK)
#include "../../../power/MuyuBattmgrClient.h"
#endif

namespace muyuadsp {

constexpr uint32_t kEvBattery = 1u << 16;

constexpr uint32_t kOwnerMca = 0x800au;
constexpr uint32_t kOwnerUcsi = pianoucsi::kOwner;     // 0x800b
constexpr uint32_t kOwnerPan = pianoucsi::kOwnerPort;  // 0x800c

constexpr uint32_t kPanOpWrite = 0x15u;
constexpr uint32_t kPanOpNotify = pianoucsi::kOpPortNotify;  // 0x16
constexpr uint32_t kPanCmdEnable = 0x10u;
constexpr uint32_t kPanCmdAck = 0x11u;
constexpr uint32_t kPanRequestBytes = 24u;
constexpr unsigned kPanMaxPorts = 3u;
constexpr uint32_t kPanReplyTimeoutMs = 2000u;
constexpr uint32_t kPanSendRetryMs = 20u;

struct PmicGlinkSnapshot {
  uint32_t generation = 0;
  bool channelUp = false;
  bool panEnabled = false;
  bool panSilent = false;
  bool panSeen = false;
  uint8_t panOrientation = 0;   // 0 unknown, 1 CC1/normal, 2 CC2/reverse
  uint8_t panMux = 0;
  uint16_t panSvid = 0;
  bool ucsiReady = false;
  bool ucsiFailed = false;
  uint16_t ucsiVersion = 0;
  bool ucsiConnected = false;
  bool ucsiProvider = false;
  uint8_t ucsiPartnerType = 0;
  uint8_t ucsiPowerMode = 0;
  uint8_t ucsiOrientation = 0;       // 0 unknown, 1 CC1/normal, 2 CC2/reverse
  uint8_t effectiveOrientation = 0;  // ucsiOrientation (when 2.x/valid) else panOrientation
  uint32_t panNotifies = 0;
  uint32_t panAcks = 0;
  uint32_t ucsiNotifies = 0;
  uint32_t ucsiCommands = 0;
  uint32_t ucsiErrors = 0;
  uint32_t mcaMessages = 0;
  uint32_t txCount = 0;
  uint32_t rxCount = 0;
};

struct TxRequest {
  uint32_t length = 0;
  uint8_t data[pianoucsi::kMaxRequest] = {};
};

class PmicGlinkUcsi {
 public:
  uint32_t generation = 0;
  bool channelUp = false;
  bool panEnabled = false;
  bool panSilent = false;
  bool panSeen = false;
  pianoucsi::PortNotification pan;
  uint8_t panOrientation = 0;
  pianoucsi::Client ucsi;
#if defined(MUYU_USBHOST_STANDALONE) || defined(MUYU_POWER_GLINK)
  muyupower::MuyuBattmgrClient battmgr;

  void setPowerConfig(const muyupower::BattmgrConfig &cfg)
  {
    battmgr.configure(cfg);
  }
#endif

  uint32_t panNotifies = 0;
  uint32_t panAcks = 0;
  uint32_t mcaMessages = 0;
  uint32_t txCount = 0;
  uint32_t rxCount = 0;

  void onChannelState(bool up, uint64_t nowMs)
  {
    resetSession();
    channelUp = up;
#if defined(MUYU_USBHOST_STANDALONE) || defined(MUYU_POWER_GLINK)
    battmgr.onChannelState(up, nowMs);
#endif
    if (!up) return;
    ++generation;
    panEnableQueued_ = true;
    pumpPan(nowMs);
  }

  uint32_t receive(const uint8_t *data, uint32_t length, uint64_t nowMs)
  {
    if (!channelUp || !data || length < pianoucsi::kHeader) return 0;
    ++rxCount;
    const uint32_t owner = pianoucsi::get32(data);
    uint32_t events = 0;
    if (owner == kOwnerPan) {
      receivePan(data, length, nowMs);
      events |= ucsi.takeEvents();
      syncBattmgrPortHint(events, nowMs);
      return events;
    }
    if (owner == kOwnerUcsi) {
      if (ucsiStarted_) {
        ucsi.receive(data, length, nowMs);
        events |= ucsi.takeEvents();
        syncBattmgrPortHint(events, nowMs);
        maybeStartBattmgrDrSwap();
      }
      return events;
    }
    if (owner == kOwnerMca) {
      ++mcaMessages;
#if defined(MUYU_USBHOST_STANDALONE) || defined(MUYU_POWER_GLINK)
      if (battmgr.config.enabled && battmgr.receive(data, length, nowMs)) {
        maybeStartBattmgrDrSwap();
        return kEvBattery;
      }
#endif
      return 0;
    }
    return 0;
  }

  uint32_t tick(uint64_t nowMs)
  {
    if (!channelUp) return 0;
    uint32_t events = 0;
    if (panInFlight_ && panDue_ && nowMs >= panDue_) {
      panInFlight_ = false;
      panDue_ = 0;
      if (panCmd_ == kPanCmdEnable && !panEnabled) {
        panSilent = true;
        maybeStartUcsi(nowMs);
      }
    }
    pumpPan(nowMs);
    if (ucsiStarted_) {
      ucsi.tick(nowMs);
      events |= ucsi.takeEvents();
      syncBattmgrPortHint(events, nowMs);
    }
#if defined(MUYU_USBHOST_STANDALONE) || defined(MUYU_POWER_GLINK)
    if (battmgr.config.enabled && battmgr.tick(nowMs)) {
      events |= kEvBattery;
    }
    maybeStartBattmgrDrSwap();
#endif
    return events;
  }

  bool takeRequest(TxRequest &out, uint64_t nowMs)
  {
    if (!channelUp) return false;
    pumpPan(nowMs);
    if (panOutboxFull_ && nowMs >= panHoldUntil_) {
      out.length = kPanRequestBytes;
      for (uint32_t i = 0; i < kPanRequestBytes; ++i) out.data[i] = panOutbox_[i];
      lastTaken_ = LastTaken::pan;
      return true;
    }
#if defined(MUYU_USBHOST_STANDALONE) || defined(MUYU_POWER_GLINK)
    auto tryUcsi = [&]() {
      if (!ucsiStarted_) return false;
      pianoucsi::Request ureq;
      if (!ucsi.take(ureq, nowMs)) return false;
      out.length = ureq.length;
      for (uint32_t i = 0; i < ureq.length; ++i) out.data[i] = ureq.data[i];
      lastTaken_ = LastTaken::ucsi;
      return true;
    };
    auto tryBattmgr = [&]() {
      if (!battmgr.config.enabled) return false;
      uint32_t len = 0;
      if (!battmgr.takeRequest(out.data, pianoucsi::kMaxRequest, len, nowMs)) return false;
      out.length = len;
      lastTaken_ = LastTaken::battmgr;
      return true;
    };
    if (preferBattmgr_) {
      if (tryBattmgr()) {
        preferBattmgr_ = false;
        return true;
      }
      if (tryUcsi()) {
        preferBattmgr_ = true;
        return true;
      }
    } else {
      if (tryUcsi()) {
        preferBattmgr_ = true;
        return true;
      }
      if (tryBattmgr()) {
        preferBattmgr_ = false;
        return true;
      }
    }
#else
    if (ucsiStarted_) {
      pianoucsi::Request ureq;
      if (ucsi.take(ureq, nowMs)) {
        out.length = ureq.length;
        for (uint32_t i = 0; i < ureq.length; ++i) out.data[i] = ureq.data[i];
        lastTaken_ = LastTaken::ucsi;
        return true;
      }
    }
#endif
    return false;
  }

  void requestSent(bool ok, uint64_t nowMs)
  {
    const LastTaken which = lastTaken_;
    lastTaken_ = LastTaken::none;
    if (ok) ++txCount;
    if (which == LastTaken::pan) {
      if (!ok) {
        panHoldUntil_ = nowMs + kPanSendRetryMs;
        return;
      }
      panOutboxFull_ = false;
      panInFlight_ = true;
      panCmd_ = panOutboxCmd_;
      panDue_ = nowMs + kPanReplyTimeoutMs;
      if (panCmd_ == kPanCmdAck) ++panAcks;
    } else if (which == LastTaken::ucsi && ucsiStarted_) {
      ucsi.sent(ok, nowMs);
    }
#if defined(MUYU_USBHOST_STANDALONE) || defined(MUYU_POWER_GLINK)
    else if (which == LastTaken::battmgr && battmgr.config.enabled) {
      battmgr.requestSent(ok, nowMs);
    }
#endif
    pumpPan(nowMs);
  }

  bool requestRole(uint64_t ucsiControl)
  {
    return channelUp && ucsiStarted_ && ucsi.request(ucsiControl);
  }

  uint64_t deadline(uint64_t nowMs) const
  {
    if (!channelUp) return 0;
    uint64_t d = 0;
    const auto earliest = [&d](uint64_t t) {
      if (t && (!d || t < d)) d = t;
    };
    if (panOutboxFull_) earliest(panHoldUntil_ ? panHoldUntil_ : (nowMs ? nowMs : 1));
    else if (panInFlight_ && panDue_) earliest(panDue_);
    if (ucsiStarted_) earliest(ucsi.deadline());
#if defined(MUYU_USBHOST_STANDALONE) || defined(MUYU_POWER_GLINK)
    if (battmgr.config.enabled) earliest(battmgr.deadline(nowMs));
#endif
    return d;
  }

  PmicGlinkSnapshot snapshot() const
  {
    PmicGlinkSnapshot s;
    s.generation = generation;
    s.channelUp = channelUp;
    s.panEnabled = panEnabled;
    s.panSilent = panSilent;
    s.panSeen = panSeen;
    s.panOrientation = panOrientation;
    s.panMux = panSeen ? pan.mux : 0;
    s.panSvid = panSeen ? pan.svid : 0;
    s.ucsiReady = ucsiStarted_ && ucsi.phase == pianoucsi::Phase::ready;
    s.ucsiFailed = ucsiStarted_ && ucsi.phase == pianoucsi::Phase::failed;
    s.ucsiVersion = ucsi.version;
    s.ucsiConnected = s.ucsiReady && ucsi.status.valid && ucsi.status.connected;
    s.ucsiProvider = s.ucsiConnected && ucsi.status.provider;
    s.ucsiPartnerType = ucsi.status.valid ? ucsi.status.partnerType : 0;
    s.ucsiPowerMode = ucsi.status.valid ? ucsi.status.powerMode : 0;
    if (s.ucsiConnected && ucsi.status.orientation >= 0) {
      s.ucsiOrientation = ucsi.status.orientation == 0 ? 1u : 2u;
    }
    s.effectiveOrientation = s.ucsiOrientation ? s.ucsiOrientation : s.panOrientation;
    s.panNotifies = panNotifies;
    s.panAcks = panAcks;
    s.ucsiNotifies = ucsi.count.notifies;
    s.ucsiCommands = ucsi.count.commands;
    s.ucsiErrors = ucsi.count.errors + ucsi.count.timeouts;
    s.mcaMessages = mcaMessages;
    s.txCount = txCount;
    s.rxCount = rxCount;
    return s;
  }

 private:
  enum class LastTaken : uint8_t { none, pan, ucsi, battmgr };

  void syncBattmgrPortHint(uint32_t events, uint64_t nowMs)
  {
#if defined(MUYU_USBHOST_STANDALONE) || defined(MUYU_POWER_GLINK)
    if (!battmgr.config.enabled) return;
    if (events & (pianoucsi::kEvReady | pianoucsi::kEvStatus)) {
      muyupower::PortHint hint;
      hint.known = ucsi.status.valid;
      hint.connected = ucsi.status.valid && ucsi.status.connected;
      hint.sink = hint.connected && !ucsi.status.provider;
      hint.pd = hint.connected && (ucsi.status.powerMode == pianoucsi::kModePd);
      hint.powerMode = ucsi.status.powerMode;
      hint.partnerType = ucsi.status.partnerType;
      hint.rdo = ucsi.status.rdo;
      battmgr.setPortHint(hint, nowMs);
    }
#else
    (void)events;
    (void)nowMs;
#endif
  }

  void maybeStartBattmgrDrSwap()
  {
#if defined(MUYU_USBHOST_STANDALONE) || defined(MUYU_POWER_GLINK)
    if (battmgr.config.enabled && ucsiStarted_ && ucsi.phase == pianoucsi::Phase::ready &&
        !ucsi.busy() && battmgr.takeDrSwapToHost()) {
      (void)ucsi.request(pianoucsi::setUor(pianoucsi::kConnector, true, true));
    }
#endif
  }

  bool panEnableQueued_ = false;
#if defined(MUYU_USBHOST_STANDALONE) || defined(MUYU_POWER_GLINK)
  bool preferBattmgr_ = false;
#endif
  uint8_t panAckMask_ = 0;
  bool panOutboxFull_ = false;
  uint8_t panOutbox_[kPanRequestBytes] = {};
  uint8_t panOutboxCmd_ = 0;
  uint64_t panHoldUntil_ = 0;
  bool panInFlight_ = false;
  uint8_t panCmd_ = 0;
  uint64_t panDue_ = 0;
  bool ucsiStarted_ = false;
  LastTaken lastTaken_ = LastTaken::none;

  void resetSession()
  {
    channelUp = false;
    panEnabled = false;
    panSilent = false;
    panSeen = false;
    pan = pianoucsi::PortNotification();
    panOrientation = 0;
    panEnableQueued_ = false;
    panAckMask_ = 0;
    panOutboxFull_ = false;
    panOutboxCmd_ = 0;
    panHoldUntil_ = 0;
    panInFlight_ = false;
    panCmd_ = 0;
    panDue_ = 0;
    ucsiStarted_ = false;
    lastTaken_ = LastTaken::none;
    ucsi.stop();
  }

  static uint8_t orientTo12(int o) { return o == 0 ? 1u : o == 1 ? 2u : 0u; }

  void maybeStartUcsi(uint64_t nowMs)
  {
    if (!channelUp || ucsiStarted_ || (!panEnabled && !panSilent)) return;
    ucsiStarted_ = true;
    ucsi.start(generation, nowMs);
  }

  void buildPanWrite(uint32_t cmd, uint32_t arg)
  {
    for (uint32_t i = 0; i < kPanRequestBytes; ++i) panOutbox_[i] = 0;
    pianoucsi::put32(panOutbox_, kOwnerPan);
    pianoucsi::put32(panOutbox_ + 4, pianoucsi::kTypeRequest);
    pianoucsi::put32(panOutbox_ + 8, kPanOpWrite);
    pianoucsi::put32(panOutbox_ + 12, cmd);
    pianoucsi::put32(panOutbox_ + 16, arg);
    panOutboxFull_ = true;
    panOutboxCmd_ = static_cast<uint8_t>(cmd);
    panHoldUntil_ = 0;
  }

  void pumpPan(uint64_t nowMs)
  {
    (void)nowMs;
    if (!channelUp || panOutboxFull_ || panInFlight_) return;
    if (panEnableQueued_) {
      panEnableQueued_ = false;
      buildPanWrite(kPanCmdEnable, 0u);
      return;
    }
    for (unsigned p = 0; p < kPanMaxPorts; ++p) {
      if ((panAckMask_ >> p) & 1u) {
        panAckMask_ = static_cast<uint8_t>(panAckMask_ & ~(1u << p));
        buildPanWrite(kPanCmdAck, p);
        return;
      }
    }
  }

  void receivePan(const uint8_t *data, uint32_t length, uint64_t nowMs)
  {
    const uint32_t opcode = pianoucsi::get32(data + 8) & 0xffu;
    if (opcode == kPanOpWrite) {
      if (!panInFlight_) return;
      panInFlight_ = false;
      panDue_ = 0;
      if (panCmd_ == kPanCmdEnable && !panEnabled) {
        panEnabled = true;
        maybeStartUcsi(nowMs);
      }
      pumpPan(nowMs);
      return;
    }
    if (opcode == kPanOpNotify && length >= 13 && data[12] < kPanMaxPorts) {
      ++panNotifies;
      panAckMask_ |= static_cast<uint8_t>(1u << data[12]);
      const pianoucsi::PortNotification p = pianoucsi::decodePort(data, length);
      if (p.ok && p.port == 0) {
        panSeen = true;
        pan = p;
        panOrientation = p.mux == pianoucsi::kMuxNone ? 0u : orientTo12(pianoucsi::portOrientation(p.orientation));
      }
      pumpPan(nowMs);
    }
  }
};

}  // namespace muyuadsp
