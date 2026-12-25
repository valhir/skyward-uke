// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include <cstdio>

#include "../driver/Hazards.h"

struct FakeMemory {
    bool _tracked = true;
    std::atomic<uint64_t> _place{0};
};

int main() {
    HazardTracker<FakeMemory> tracker;
    FakeMemory a, b, c;

    // Empty / read-only tracker has zero dirty write units.
    assert(tracker.dirtyWrites() == 0);
    tracker.beginScope();
    tracker.access(&a, bit(UnitFragment), 0);
    assert(tracker.dirtyWrites() == 0);

    // Blit-only write records only UnitTransfer.
    tracker.beginScope();
    tracker.access(&b, 0, bit(UnitTransfer));
    assert(tracker.dirtyWrites() == bit(UnitTransfer));

    // Compute write adds UnitCompute (still no UnitAttachment).
    tracker.beginScope();
    tracker.access(&c, bit(UnitCompute), bit(UnitCompute));
    assert(tracker.dirtyWrites() == (bit(UnitTransfer) | bit(UnitCompute)));
    assert(!(tracker.dirtyWrites() & bit(UnitAttachment)));

    // Clear resets dirty write units.
    tracker.clear();
    assert(tracker.dirtyWrites() == 0);

    // Bindless / indirect write marking (useHeap:, useResidencySet:, useResource:Write, ArgumentBuffer bind)
    // ensures end-of-CB cache flush is never skipped even when direct resource accesses are read-only.
    tracker.beginScope();
    tracker.access(&a, bit(UnitFragment), 0);
    assert(tracker.dirtyWrites() == 0);
    tracker.markIndirectWrites(bit(UnitVertex) | bit(UnitFragment) | bit(UnitCompute));
    assert(tracker.dirtyWrites() == (bit(UnitVertex) | bit(UnitFragment) | bit(UnitCompute)));
    {
        Barrier ending;
        ending.add(tracker.dirtyWrites(), everyUnit);
        assert(ending.waits[UnitVertex] == everyUnit);
        assert(ending.waits[UnitFragment] == everyUnit);
        assert(ending.waits[UnitCompute] == everyUnit);
        assert(ending.waits[UnitAttachment] == 0);
        assert(ending.waits[UnitTransfer] == 0);
    }

    // Clear resets indirect dirty writes too.
    tracker.clear();
    assert(tracker.dirtyWrites() == 0);

    // Attachment write records UnitAttachment only.
    tracker.beginScope();
    tracker.access(&a, 0, bit(UnitAttachment));
    assert(tracker.dirtyWrites() == bit(UnitAttachment));

    // Verify end-of-CB barrier uses only dirty writes.
    Barrier ending;
    ending.add(tracker.dirtyWrites(), everyUnit);
    assert(ending.waits[UnitAttachment] == everyUnit);
    assert(ending.waits[UnitTransfer] == 0);
    assert(ending.waits[UnitCompute] == 0);
    assert(ending.waits[UnitVertex] == 0);
    assert(ending.waits[UnitFragment] == 0);

    std::printf("PASS: test_hazards_dirty_writes\n");
    return 0;
}
