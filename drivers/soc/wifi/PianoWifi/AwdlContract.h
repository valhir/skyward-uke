// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

#include <cstdint>

// Offline-only AWDL contract model. It deliberately contains no OS interface
// registration, firmware command, address, SSID, key, or raw action-frame data.
namespace awdl_contract {

enum class Lifecycle : uint8_t { Empty, Created, Configured, Running, Stopping, Removed };
enum class Role : uint8_t { None, Master, Client };
enum class RoleState : uint8_t { Idle, Requested, Granted, Active };
enum class Result : uint8_t {
  Ok, BadState, BadRole, RolePending, NotAssociated, Busy, QueueFull,
  RateLimited, BluetoothPriority, Unsupported
};
enum class FrameClass : uint8_t { PublicAction, VendorAction, OtherAction };
enum class LengthBucket : uint8_t { UpTo64, UpTo128, UpTo256, Over256 };

struct Counters {
  uint32_t create = 0, configure = 0, start = 0, stop = 0, remove = 0;
  uint32_t roleRequested = 0, roleGranted = 0, roleRejected = 0, roleActivated = 0;
  uint32_t queued = 0, sent = 0, queueFull = 0, rateLimited = 0;
  uint32_t btBusy = 0, btDeferred = 0, droppedOnStop = 0;
};

struct FrameMeta {
  FrameClass kind = FrameClass::OtherAction;
  LengthBucket length = LengthBucket::UpTo64;
};

class Contract {
 public:
  static constexpr uint8_t kQueueCapacity = 4;
  static constexpr uint8_t kTokenCapacity = 4;
  static constexpr uint64_t kTokenPeriodMs = 100;

  Result create() {
    if (life_ != Lifecycle::Empty && life_ != Lifecycle::Removed) return Result::BadState;
    clearTransient(); life_ = Lifecycle::Created; ++count_.create; return Result::Ok;
  }
  Result configure() {
    if (life_ != Lifecycle::Created) return Result::BadState;
    life_ = Lifecycle::Configured; ++count_.configure; return Result::Ok;
  }
  Result start() {
    if (life_ != Lifecycle::Configured) return Result::BadState;
    life_ = Lifecycle::Running; ++count_.start; return Result::Ok;
  }
  Result requestRole(Role role) {
    if (life_ != Lifecycle::Running || roleState_ != RoleState::Idle) return Result::BadState;
    if (role != Role::Master && role != Role::Client) return Result::BadRole;
    requestedRole_ = role; roleState_ = RoleState::Requested; ++count_.roleRequested;
    return Result::Ok;
  }
  Result roleGranted(bool accepted) {
    if (roleState_ != RoleState::Requested) return Result::BadState;
    if (!accepted) { roleState_ = RoleState::Idle; requestedRole_ = Role::None; ++count_.roleRejected; return Result::Unsupported; }
    roleState_ = RoleState::Granted; ++count_.roleGranted; return Result::Ok;
  }
  Result activateRole(bool infrastructureAssociated) {
    if (roleState_ != RoleState::Granted) return Result::BadState;
    if (!infrastructureAssociated) return Result::NotAssociated;
    roleState_ = RoleState::Active; ++count_.roleActivated; return Result::Ok;
  }
  Result roleTimeout() {
    if (roleState_ != RoleState::Requested && roleState_ != RoleState::Granted) return Result::BadState;
    roleState_ = RoleState::Idle; requestedRole_ = Role::None; return Result::Unsupported;
  }
  void setInfrastructureState(bool associated, bool scanning, bool recovering) {
    associated_ = associated; scanning_ = scanning; recovering_ = recovering;
  }
  void setBluetoothHighPriority(bool busy) { bluetoothBusy_ = busy; if (busy) ++count_.btBusy; }
  Result enqueue(FrameMeta meta, uint64_t nowMs) {
    if (life_ != Lifecycle::Running || roleState_ != RoleState::Active) return Result::BadState;
    if (!associated_) return Result::NotAssociated;
    if (scanning_ || recovering_) return Result::Busy;
    refill(nowMs);
    if (bluetoothBusy_) { ++count_.btDeferred; return Result::BluetoothPriority; }
    if (tokens_ == 0) { ++count_.rateLimited; return Result::RateLimited; }
    if (queueSize_ == kQueueCapacity) { ++count_.queueFull; return Result::QueueFull; }
    --tokens_; queue_[tail_] = meta; tail_ = (tail_ + 1) % kQueueCapacity; ++queueSize_; ++count_.queued;
    return Result::Ok;
  }
  Result dequeue(FrameMeta *out) {
    if (!out || queueSize_ == 0) return Result::BadState;
    if (bluetoothBusy_) { ++count_.btDeferred; return Result::BluetoothPriority; }
    *out = queue_[head_]; head_ = (head_ + 1) % kQueueCapacity; --queueSize_; ++count_.sent;
    return Result::Ok;
  }
  Result stop() {
    if (life_ != Lifecycle::Running && life_ != Lifecycle::Configured) return Result::BadState;
    life_ = Lifecycle::Stopping; count_.droppedOnStop += queueSize_; queueSize_ = head_ = tail_ = 0;
    roleState_ = RoleState::Idle; requestedRole_ = Role::None; bluetoothBusy_ = false;
    life_ = Lifecycle::Configured; ++count_.stop; return Result::Ok;
  }
  Result remove() {
    if (life_ == Lifecycle::Running || life_ == Lifecycle::Stopping) return Result::BadState;
    if (life_ != Lifecycle::Configured && life_ != Lifecycle::Created) return Result::BadState;
    clearTransient(); life_ = Lifecycle::Removed; ++count_.remove; return Result::Ok;
  }
  Lifecycle lifecycle() const { return life_; }
  RoleState roleState() const { return roleState_; }
  Role requestedRole() const { return requestedRole_; }
  uint8_t queued() const { return queueSize_; }
  const Counters &counters() const { return count_; }

 private:
  void refill(uint64_t nowMs) {
    if (!clockStarted_) { clockStarted_ = true; lastRefillMs_ = nowMs; return; }
    if (nowMs < lastRefillMs_) return;
    uint64_t periods = (nowMs - lastRefillMs_) / kTokenPeriodMs;
    if (!periods) return;
    uint64_t updated = tokens_ + periods;
    tokens_ = updated > kTokenCapacity ? kTokenCapacity : static_cast<uint8_t>(updated);
    lastRefillMs_ += periods * kTokenPeriodMs;
  }
  void clearTransient() {
    roleState_ = RoleState::Idle; requestedRole_ = Role::None; queueSize_ = head_ = tail_ = 0;
    associated_ = scanning_ = recovering_ = bluetoothBusy_ = false;
    clockStarted_ = false; tokens_ = kTokenCapacity; lastRefillMs_ = 0;
  }
  Lifecycle life_ = Lifecycle::Empty;
  RoleState roleState_ = RoleState::Idle;
  Role requestedRole_ = Role::None;
  bool associated_ = false, scanning_ = false, recovering_ = false, bluetoothBusy_ = false;
  bool clockStarted_ = false;
  uint8_t tokens_ = kTokenCapacity, head_ = 0, tail_ = 0, queueSize_ = 0;
  uint64_t lastRefillMs_ = 0;
  FrameMeta queue_[kQueueCapacity]{};
  Counters count_{};
};

}  // namespace awdl_contract
