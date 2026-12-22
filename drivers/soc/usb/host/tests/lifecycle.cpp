// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "ControllerLoan.h"
#include "PortRole.h"
#include <cassert>
#include <initializer_list>

using namespace pianousbhost;

namespace {

struct RoleSwapSession {
  RoleSwitch rs;
  ControllerLoan loan;
  LoanEnd ended = LoanEnd::none;
  bool startOk = true;
  bool returnOk = true;

  RoleSwapSession()
  {
    rs.enabled = true;
    rs.debounceMs = 1000;
  }

  bool hosting() const { return loan.phase == LoanPhase::host && rs.current == Role::host; }

  SwitchAction pass(Role decided, bool connected, uint64_t now)
  {
    SwitchAction a = rs.step(decided, connected, now);
    ended = LoanEnd::none;
    if (loan.phase == LoanPhase::starting || loan.phase == LoanPhase::host) {
      ended = loan.end(now, true, connected, decided == Role::host, false);
      if (ended != LoanEnd::none) a = SwitchAction::toDevice;
    }
    if (a == SwitchAction::toHost) {
      if (loan.begin(now, 0, false)) {
        if (startOk) {
          loan.started();
          rs.done(a, true);
        } else {
          loan.returning();
          loan.returned(true, true, true);
          rs.done(a, false);
        }
      } else {
        rs.done(a, false);
      }
    } else if (a == SwitchAction::toDevice && loan.returning()) {
      loan.returned(returnOk, returnOk, returnOk);
      rs.done(a, returnOk);
      rs.failedThisConnection = loanEndBars(ended) || !returnOk;
    }
    if (!connected) loan.disconnected();
    return a;
  }
};

void testSameConnectionRoleSwap()
{
  RoleSwapSession s;
  uint64_t now = 1000;

  // Initial plug as UFP enters host mode after debounce.
  assert(s.pass(Role::host, true, now) == SwitchAction::none);
  assert(s.rs.deadline() == now + s.rs.debounceMs);
  now += s.rs.debounceMs;
  assert(s.pass(Role::host, true, now) == SwitchAction::toHost);
  assert(s.hosting() && s.rs.toHost == 1);

  // Same-connection swap UFP -> DFP: clean return unlatches and does not bar the connection.
  assert(s.pass(Role::device, true, ++now) == SwitchAction::toDevice);
  assert(s.ended == LoanEnd::role && !s.rs.failedThisConnection);
  assert(s.loan.phase == LoanPhase::device && !s.loan.latched);

  // Same-connection swap DFP -> UFP (no unplug): waits debounce, then resumes host mode.
  assert(s.pass(Role::host, true, ++now) == SwitchAction::none);
  assert(s.rs.deadline() == now + s.rs.debounceMs);
  now += s.rs.debounceMs;
  assert(s.pass(Role::host, true, now) == SwitchAction::toHost);
  assert(s.hosting() && s.rs.toHost == 2);

  // Timeout still bars another session until unplug (and leaves deadline() == 0).
  s.loan.deadline = now + 500;
  now += 500;
  assert(s.pass(Role::host, true, now) == SwitchAction::toDevice);
  assert(s.ended == LoanEnd::timeout && s.rs.failedThisConnection && s.loan.latched);
  assert(s.rs.deadline() == 0);
  now += s.rs.debounceMs;
  assert(s.pass(Role::host, true, now) == SwitchAction::none && !s.hosting() && s.rs.deadline() == 0);
  s.pass(Role::device, false, ++now);
  assert(!s.loan.latched && !s.rs.failedThisConnection);
  assert(s.pass(Role::host, true, ++now) == SwitchAction::none);
  now += s.rs.debounceMs;
  assert(s.pass(Role::host, true, now) == SwitchAction::toHost && s.hosting() && s.rs.toHost == 3);

  // Startup failure bars the connection until unplug without leaving a past deadline.
  s.pass(Role::device, false, ++now);
  s.startOk = false;
  assert(s.pass(Role::host, true, ++now) == SwitchAction::none);
  now += s.rs.debounceMs;
  assert(s.pass(Role::host, true, now) == SwitchAction::toHost && !s.hosting());
  assert(s.rs.failedThisConnection && s.rs.deadline() == 0);
  s.pass(Role::device, false, ++now);
  s.startOk = true;
  assert(s.pass(Role::host, true, ++now) == SwitchAction::none);
  now += s.rs.debounceMs;
  assert(s.pass(Role::host, true, now) == SwitchAction::toHost && s.hosting() && s.rs.toHost == 4);

  // When begin() refuses, rs.done(toHost, false) prevents a past-deadline 1 ms spin.
  {
    RoleSwapSession r;
    uint64_t t = 500;
    r.loan.latched = true;
    assert(r.pass(Role::host, true, t) == SwitchAction::none && r.rs.deadline() == t + r.rs.debounceMs);
    t += r.rs.debounceMs;
    assert(r.pass(Role::host, true, t) == SwitchAction::toHost && !r.hosting());
    assert(r.rs.failedThisConnection && r.rs.deadline() == 0);
    assert(r.pass(Role::host, true, t + 1) == SwitchAction::none && r.rs.deadline() == 0);
  }

  // Failed reclaim after a role swap holds the controller and bars even subsequent plugs.
  {
    RoleSwapSession f;
    uint64_t t = 500;
    assert(f.pass(Role::host, true, t) == SwitchAction::none);
    t += f.rs.debounceMs;
    assert(f.pass(Role::host, true, t) == SwitchAction::toHost && f.hosting());
    f.returnOk = false;
    assert(f.pass(Role::device, true, ++t) == SwitchAction::toDevice && f.ended == LoanEnd::role);
    assert(f.loan.phase == LoanPhase::held && f.loan.latched && f.rs.failedThisConnection && f.rs.deadline() == 0);
    t += f.rs.debounceMs;
    assert(f.pass(Role::host, true, t) == SwitchAction::none && !f.hosting() && f.rs.deadline() == 0);
    f.pass(Role::device, false, ++t);
    assert(f.pass(Role::host, true, ++t) == SwitchAction::none);
    t += f.rs.debounceMs;
    assert(f.pass(Role::host, true, t) == SwitchAction::toHost && !f.hosting());
    assert(f.loan.phase == LoanPhase::held && f.rs.failedThisConnection && f.rs.deadline() == 0);
  }
}

}  // namespace

int main()
{
  ControllerLoan c;
  assert(c.begin(100, 0, false));
  c.started();
  assert(!c.deadline);
  assert(c.end(864000000, true, true, true, true) == LoanEnd::none);
  assert(c.end(864000001, true, false, true, false) == LoanEnd::unplug);
  assert(c.returning());
  c.returned(true, true, true);
  assert(!c.begin(0, 0, false));
  c.disconnected();

  assert(c.begin(0, 3600000, false));
  c.started();
  assert(c.end(3600001, true, true, true, true) == LoanEnd::none);
  assert(c.end(3600001, true, true, false, true) == LoanEnd::role);
  assert(c.returning());
  c.returned(true, true, true);
  assert(c.phase == LoanPhase::device && !c.latched);
  // A role swap that returned cleanly allows another loan on the same connection without disconnected().
  assert(c.begin(3600002, 0, false));
  c.started();
  assert(c.end(3600003, true, true, false, true) == LoanEnd::role);
  assert(c.end(3600003, false, true, true, true) == LoanEnd::relay);
  assert(c.returning());
  c.returned(true, true, true);
  // A later barring reason (relay) overrides an earlier LoanEnd::role.
  assert(c.latched && !c.begin(3600004, 0, false));
  c.disconnected();

  assert(c.begin(3600005, 0, false));
  c.started();
  assert(c.end(3600006, true, true, false, true) == LoanEnd::role);
  assert(c.returning());
  c.returned(false, true, true);  // failed return stays held even after a role swap
  assert(c.phase == LoanPhase::held && !c.begin(3600007, 0, false));
  c.disconnected();
  assert(!c.begin(3600008, 0, false));

  assert(!loanEndBars(LoanEnd::unplug));
  assert(!loanEndBars(LoanEnd::role));
  for (auto barred : {LoanEnd::none, LoanEnd::timeout, LoanEnd::relay, LoanEnd::failure, LoanEnd::overcurrent,
                      LoanEnd::smmuFault, LoanEnd::suspend, LoanEnd::release, LoanEnd::retrain}) {
    assert(loanEndBars(barred));
  }

  ControllerLoan test;
  assert(!test.begin(0, 0, true));
  assert(test.begin(100, 1000, true));
  test.started();
  assert(test.end(1099, false, false, false, false) == LoanEnd::none);
  assert(test.end(1100, false, false, false, false) == LoanEnd::timeout);
  assert(test.returning());
  test.returned(false, true, true);
  test.disconnected();
  assert(!test.begin(0, 1000, true));

  testSameConnectionRoleSwap();
  return 0;
}
