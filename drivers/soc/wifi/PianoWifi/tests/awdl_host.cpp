// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "AwdlContract.h"
#include <cassert>

using namespace awdl_contract;

static Contract running() {
  Contract c;
  assert(c.create() == Result::Ok);
  assert(c.configure() == Result::Ok);
  assert(c.start() == Result::Ok);
  return c;
}

int main() {
  {
    Contract c;
    assert(c.start() == Result::BadState);
    assert(c.create() == Result::Ok);
    assert(c.configure() == Result::Ok);
    assert(c.start() == Result::Ok);
    assert(c.requestRole(Role::Client) == Result::Ok);
    assert(c.roleGranted(false) == Result::Unsupported);
    assert(c.roleState() == RoleState::Idle);
    assert(c.requestRole(Role::Master) == Result::Ok);
    assert(c.roleTimeout() == Result::Unsupported);
    assert(c.roleState() == RoleState::Idle);
  }
  {
    Contract c = running();
    assert(c.requestRole(Role::Client) == Result::Ok);
    assert(c.roleGranted(true) == Result::Ok);
    assert(c.activateRole(false) == Result::NotAssociated);
    assert(c.activateRole(true) == Result::Ok);
    FrameMeta f{FrameClass::PublicAction, LengthBucket::UpTo128};
    assert(c.enqueue(f, 1000) == Result::NotAssociated);
    c.setInfrastructureState(true, false, false);
    for (int i = 0; i < Contract::kQueueCapacity; ++i) assert(c.enqueue(f, 1000) == Result::Ok);
    assert(c.enqueue(f, 1000) == Result::RateLimited);
    FrameMeta out{};
    assert(c.dequeue(&out) == Result::Ok);
    assert(c.enqueue(f, 1100) == Result::Ok);
    c.setBluetoothHighPriority(true);
    assert(c.dequeue(&out) == Result::BluetoothPriority);
    c.setBluetoothHighPriority(false);
    assert(c.dequeue(&out) == Result::Ok);
    assert(out.kind == FrameClass::PublicAction && out.length == LengthBucket::UpTo128);
    c.setInfrastructureState(true, true, false);
    assert(c.enqueue(f, 1200) == Result::Busy);
    c.setInfrastructureState(true, false, true);
    assert(c.enqueue(f, 1200) == Result::Busy);
    assert(c.stop() == Result::Ok);
    assert(c.lifecycle() == Lifecycle::Configured && c.queued() == 0);
    assert(c.remove() == Result::Ok);
  }
  {
    Contract c = running();
    assert(c.requestRole(Role::Client) == Result::Ok);
    assert(c.roleGranted(true) == Result::Ok);
    assert(c.activateRole(true) == Result::Ok);
    c.setInfrastructureState(true, false, false);
    FrameMeta f{};
    for (int i = 0; i < Contract::kQueueCapacity; ++i) assert(c.enqueue(f, 0) == Result::Ok);
    assert(c.enqueue(f, 0) == Result::RateLimited);
    assert(c.counters().rateLimited == 1);
  }
}
