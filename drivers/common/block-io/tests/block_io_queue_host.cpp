// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan+UBSan tests for BlockIOQueue.h:
//   1. empty barriers avoid unnecessary worker wakeups
//   2. requests queued after a barrier are chain-woken after it ends
//   3. a barrier drains in-flight and queued pre-fence requests, then releases post-fence I/O
//   4. overlapping barriers acquire exclusivity in FIFO ticket order
//   5. deliver() drains a completion burst in one thread_call invocation
//   6. addWorkers() grows the pool and stop()/destroy() joins workers
#include <IOKit/IOLib.h>
#include <IOKit/storage/IOBlockStorageDevice.h>
#include <kern/thread.h>
#include <kern/thread_call.h>
#include "../BlockIOQueue.h"

#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

struct IOLock {
  std::mutex mu;
  std::unordered_map<void *, std::condition_variable> cvs;
};

struct HostThread {
  std::thread th;
};

struct HostThreadCall {
  thread_call_func_t func = nullptr;
  thread_call_param_t param0 = nullptr;
  std::mutex mu;
  std::condition_variable cv;
  bool stop = false;
  bool pending = false;
  bool paused = false;
  std::thread th;
};

namespace {
std::atomic<uint64_t> gWakeOne{0};
std::atomic<uint64_t> gWakeAll{0};
std::atomic<uint64_t> gSleepCount{0};
std::atomic<uint64_t> gThreadCallEnters{0};
std::atomic<bool> gPauseNewThreadCalls{false};
std::vector<HostThreadCall *> gAllocatedCalls;

void resetWakeCounters() {
  gWakeOne.store(0, std::memory_order_seq_cst);
  gWakeAll.store(0, std::memory_order_seq_cst);
  gSleepCount.store(0, std::memory_order_seq_cst);
}
} // namespace

IOLock *IOLockAlloc() { return new IOLock(); }
void IOLockFree(IOLock *l) { delete l; }
void IOLockLock(IOLock *l) { l->mu.lock(); }
void IOLockUnlock(IOLock *l) { l->mu.unlock(); }

void IOLockSleep(IOLock *l, void *event, int) {
  gSleepCount.fetch_add(1, std::memory_order_relaxed);
  std::unique_lock<std::mutex> lk(l->mu, std::adopt_lock);
  l->cvs[event].wait(lk);
  lk.release();
}

void IOLockWakeup(IOLock *l, void *event, bool oneThread) {
  if (oneThread) gWakeOne.fetch_add(1, std::memory_order_seq_cst);
  else gWakeAll.fetch_add(1, std::memory_order_seq_cst);
  auto it = l->cvs.find(event);
  if (it != l->cvs.end()) {
    if (oneThread) it->second.notify_one();
    else it->second.notify_all();
  }
}

void *IOMalloc(size_t size) { return std::malloc(size ? size : 1); }
void *IOMallocZero(size_t size) { return std::calloc(1, size ? size : 1); }
void IOFree(void *p, size_t) { std::free(p); }

void IOMemoryDescriptor::retain() {}
void IOMemoryDescriptor::release() {}

kern_return_t kernel_thread_start(thread_continue_t cont, void *parameter, thread_t *new_thread) {
  auto *t = new HostThread();
  t->th = std::thread([cont, parameter]() { cont(parameter, 0); });
  *new_thread = t;
  return KERN_SUCCESS;
}

void thread_deallocate(thread_t t) {
  if (!t) return;
  if (t->th.joinable()) t->th.join();
  delete t;
}

void thread_set_thread_name(thread_t, const char *) {}

thread_call_t thread_call_allocate_with_priority(thread_call_func_t func, thread_call_param_t param0, int) {
  auto *c = new HostThreadCall();
  c->func = func;
  c->param0 = param0;
  c->paused = gPauseNewThreadCalls.load(std::memory_order_seq_cst);
  c->th = std::thread([c]() {
    std::unique_lock<std::mutex> lk(c->mu);
    for (;;) {
      c->cv.wait(lk, [&] { return c->stop || (c->pending && !c->paused); });
      if (c->stop && !c->pending) return;
      c->pending = false;
      auto fn = c->func;
      auto p0 = c->param0;
      lk.unlock();
      fn(p0, nullptr);
      lk.lock();
    }
  });
  gAllocatedCalls.push_back(c);
  return c;
}

void thread_call_enter(thread_call_t c) {
  gThreadCallEnters.fetch_add(1, std::memory_order_seq_cst);
  std::lock_guard<std::mutex> lk(c->mu);
  c->pending = true;
  c->cv.notify_one();
}

void thread_call_free(thread_call_t c) {
  if (!c) return;
  {
    std::lock_guard<std::mutex> lk(c->mu);
    c->paused = false;
    c->stop = true;
  }
  c->cv.notify_one();
  if (c->th.joinable()) c->th.join();
  delete c;
}

namespace {

struct FakeDevice {
  std::atomic<int> retains{1};
  std::atomic<int> transferDelayUs{0};
  std::atomic<int> inFlight{0};
  std::atomic<int> maxInFlight{0};
  std::atomic<uint64_t> transfers{0};
  std::mutex transferMu;
  std::condition_variable transferCv;
  bool holdTransfers = false;
  int enteredTransfers = 0;
  int releasedTransfers = 0;

  void retain() { retains.fetch_add(1, std::memory_order_relaxed); }
  void release() { retains.fetch_sub(1, std::memory_order_relaxed); }

  BlockIOResult transfer(IOMemoryDescriptor *, UInt64, UInt64 count, UInt64) {
    int cur = inFlight.fetch_add(1, std::memory_order_relaxed) + 1;
    int prev = maxInFlight.load(std::memory_order_relaxed);
    while (cur > prev && !maxInFlight.compare_exchange_weak(prev, cur)) {}
    {
      std::unique_lock<std::mutex> lk(transferMu);
      ++enteredTransfers;
      transferCv.notify_all();
      transferCv.wait(lk, [&] { return !holdTransfers || releasedTransfers >= enteredTransfers; });
    }
    const int d = transferDelayUs.load(std::memory_order_relaxed);
    if (d > 0) std::this_thread::sleep_for(std::chrono::microseconds(d));
    transfers.fetch_add(1, std::memory_order_relaxed);
    inFlight.fetch_sub(1, std::memory_order_relaxed);
    return {kIOReturnSuccess, count * 512};
  }
};

struct CompletionBox {
  std::mutex mu;
  std::condition_variable cv;
  int done = 0;
  uint64_t totalBytes = 0;

  static void onDone(void *target, void *, IOReturn status, UInt64 bytes) {
    assert(status == kIOReturnSuccess);
    auto *self = static_cast<CompletionBox *>(target);
    std::lock_guard<std::mutex> lk(self->mu);
    ++self->done;
    self->totalBytes += bytes;
    self->cv.notify_all();
  }

  void waitFor(int expected) {
    std::unique_lock<std::mutex> lk(mu);
    const bool ready = cv.wait_for(lk, std::chrono::seconds(3), [&] { return done >= expected; });
    assert(ready);
  }

  bool waitUntilDone(int expected, std::chrono::milliseconds timeout) {
    std::unique_lock<std::mutex> lk(mu);
    return cv.wait_for(lk, timeout, [&] { return done >= expected; });
  }
};

static bool waitForTransfers(FakeDevice &dev, int expected, std::chrono::milliseconds timeout = std::chrono::seconds(3)) {
  std::unique_lock<std::mutex> lk(dev.transferMu);
  return dev.transferCv.wait_for(lk, timeout, [&] { return dev.enteredTransfers >= expected; });
}

static void releaseTransfers(FakeDevice &dev, int count) {
  std::lock_guard<std::mutex> lk(dev.transferMu);
  dev.releasedTransfers += count;
  dev.transferCv.notify_all();
}

static bool waitForSleepCount(uint64_t target, std::chrono::milliseconds timeout = std::chrono::seconds(3)) {
  const auto until = std::chrono::steady_clock::now() + timeout;
  while (std::chrono::steady_clock::now() < until) {
    if (gSleepCount.load(std::memory_order_relaxed) >= target) return true;
    std::this_thread::yield();
  }
  return gSleepCount.load(std::memory_order_relaxed) >= target;
}

static void waitUntilSleepsAtLeast(uint64_t targetSleeps) {
  for (int i = 0; i < 200 && gSleepCount.load(std::memory_order_relaxed) < targetSleeps; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  assert(gSleepCount.load(std::memory_order_relaxed) >= targetSleeps);
}

// Test 1: Empty queue beginBarrier()/endBarrier() must emit 0 wakeups (no 31-thread thundering herd).
static void testEmptyBarrierZeroWakeups() {
  resetWakeCounters();
  BlockIOQueue<FakeDevice, 31, false> q{};
  assert(q.start(31, "Test.Empty") == 31);
  waitUntilSleepsAtLeast(31);
  resetWakeCounters();

  for (int i = 0; i < 20; ++i) {
    assert(q.beginBarrier());
    q.endBarrier();
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(5));
  assert(gWakeOne.load(std::memory_order_seq_cst) == 0);
  assert(gWakeAll.load(std::memory_order_seq_cst) == 0);

  q.stop();
  q.destroy();
}

// Test 2: Barrier with 8 queued requests wakes via oneThread=true chain-wakeup (0 broadcast wakeups on &head).
static void testQueuedBarrierChainWakeup() {
  resetWakeCounters();
  BlockIOQueue<FakeDevice, 8, false> q{};
  assert(q.start(4, "Test.Queued") == 4);
  waitUntilSleepsAtLeast(4);

  FakeDevice dev;
  dev.transferDelayUs.store(1000, std::memory_order_relaxed);
  IOMemoryDescriptor buf;
  CompletionBox box;
  IOStorageCompletion comp{&box, &CompletionBox::onDone, nullptr};

  resetWakeCounters();
  assert(q.beginBarrier());
  for (int i = 0; i < 8; ++i) {
    assert(q.submit(&dev, &buf, static_cast<UInt64>(i) * 8, 8, comp, 0) == kIOReturnSuccess);
  }
  q.endBarrier();
  box.waitFor(8);

  // None of the 8 submit()s or endBarrier() or work() chain-wakeups broadcast &head (oneThread=false).
  // No second barrier queued, so gWakeAll must be strictly 0!
  assert(gWakeAll.load(std::memory_order_seq_cst) == 0);
  assert(gWakeOne.load(std::memory_order_seq_cst) >= 8);
  assert(dev.transfers.load(std::memory_order_relaxed) == 8);
  assert(box.totalBytes == 8ULL * 4096ULL);

  q.stop();
  q.destroy();
  assert(dev.retains.load(std::memory_order_relaxed) == 1);
}

// Test 3: beginBarrier drains in-flight work and keeps post-fence requests out until released.
static void testBarrierDrainsAndHoldsPostFenceIO() {
  resetWakeCounters();
  BlockIOQueue<FakeDevice, 8, false> q{};
  assert(q.start(2, "Test.Fence") == 2);
  waitUntilSleepsAtLeast(2);
  FakeDevice dev;
  {
    std::lock_guard<std::mutex> lk(dev.transferMu);
    dev.holdTransfers = true;
  }
  IOMemoryDescriptor buf;
  CompletionBox box;
  IOStorageCompletion comp{&box, &CompletionBox::onDone, nullptr};
  assert(q.submit(&dev, &buf, 0, 1, comp, 0) == kIOReturnSuccess);
  assert(q.submit(&dev, &buf, 8, 1, comp, 0) == kIOReturnSuccess);
  assert(q.submit(&dev, &buf, 16, 1, comp, 0) == kIOReturnSuccess);
  assert(waitForTransfers(dev, 2));

  const uint64_t sleepsBeforeBarrier = gSleepCount.load(std::memory_order_relaxed);
  std::atomic<bool> barrierEntered{false};
  std::atomic<bool> releaseBarrier{false};
  std::thread barrier([&] {
    assert(q.beginBarrier());
    barrierEntered.store(true, std::memory_order_release);
    while (!releaseBarrier.load(std::memory_order_acquire)) std::this_thread::yield();
    q.endBarrier();
  });
  assert(waitForSleepCount(sleepsBeforeBarrier + 1)); // barrier waits for the held transfer
  assert(q.submit(&dev, &buf, 24, 1, comp, 0) == kIOReturnSuccess);

  releaseTransfers(dev, 2);
  assert(waitForTransfers(dev, 3)); // the pre-fence request that was queued must also drain
  releaseTransfers(dev, 1);
  assert(box.waitUntilDone(3, std::chrono::seconds(3)));
  for (int i = 0; i < 3000 && !barrierEntered.load(std::memory_order_acquire); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  assert(barrierEntered.load(std::memory_order_acquire));
  {
    std::lock_guard<std::mutex> lk(dev.transferMu);
    assert(dev.enteredTransfers == 3); // only the three pre-fence requests have started
  }
  releaseBarrier.store(true, std::memory_order_release);
  assert(waitForTransfers(dev, 4));
  releaseTransfers(dev, 1);
  box.waitFor(4);
  barrier.join();
  assert(dev.transfers.load(std::memory_order_relaxed) == 4);
  q.stop();
  q.destroy();
}

// Test 4: overlapping barriers enter in ticket order and never own the queue together.
static void testConcurrentBarriersAreFifoAndExclusive() {
  resetWakeCounters();
  BlockIOQueue<FakeDevice, 8, false> q{};
  assert(q.start(2, "Test.Barriers") == 2);
  waitUntilSleepsAtLeast(2);
  FakeDevice dev;
  {
    std::lock_guard<std::mutex> lk(dev.transferMu);
    dev.holdTransfers = true;
  }
  IOMemoryDescriptor buf;
  CompletionBox box;
  IOStorageCompletion comp{&box, &CompletionBox::onDone, nullptr};
  assert(q.submit(&dev, &buf, 0, 1, comp, 0) == kIOReturnSuccess);
  assert(waitForTransfers(dev, 1));

  std::atomic<int> entered{0};
  std::atomic<int> order{0};
  std::atomic<bool> releaseFirst{false};
  int firstOrder = 0;
  int secondOrder = 0;
  uint64_t sleeps = gSleepCount.load(std::memory_order_relaxed);
  std::thread first([&] {
    assert(q.beginBarrier());
    firstOrder = order.fetch_add(1, std::memory_order_relaxed) + 1;
    entered.fetch_add(1, std::memory_order_release);
    while (!releaseFirst.load(std::memory_order_acquire)) std::this_thread::yield();
    q.endBarrier();
  });
  assert(waitForSleepCount(sleeps + 1));
  sleeps = gSleepCount.load(std::memory_order_relaxed);
  std::thread second([&] {
    assert(q.beginBarrier());
    secondOrder = order.fetch_add(1, std::memory_order_relaxed) + 1;
    entered.fetch_add(1, std::memory_order_release);
    q.endBarrier();
  });
  assert(waitForSleepCount(sleeps + 1));
  releaseTransfers(dev, 1);
  box.waitFor(1);
  for (int i = 0; i < 3000 && entered.load(std::memory_order_acquire) == 0; ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  assert(entered.load(std::memory_order_acquire) == 1);
  releaseFirst.store(true, std::memory_order_release);
  first.join();
  second.join();
  assert(entered.load(std::memory_order_acquire) == 2);
  assert(firstOrder == 1 && secondOrder == 2);
  q.stop();
  q.destroy();
}

// Test 5: deliver() drains a 16-request completion burst in 1 thread_call_enter without re-arming per item.
static void testBatchedDeliverSingleThreadCall() {
  gPauseNewThreadCalls.store(true, std::memory_order_seq_cst);
  gAllocatedCalls.clear();
  gThreadCallEnters.store(0, std::memory_order_seq_cst);

  BlockIOQueue<FakeDevice, 8, false> q{};
  assert(q.start(1, "Test.Burst") == 1);
  assert(gAllocatedCalls.size() == 1);
  HostThreadCall *deliveryCall = gAllocatedCalls[0];
  gPauseNewThreadCalls.store(false, std::memory_order_seq_cst);

  FakeDevice dev;
  IOMemoryDescriptor buf;
  CompletionBox box;
  IOStorageCompletion comp{&box, &CompletionBox::onDone, nullptr};

  for (int i = 0; i < 16; ++i) {
    assert(q.submit(&dev, &buf, static_cast<UInt64>(i) * 8, 8, comp, 0) == kIOReturnSuccess);
  }
  for (int i = 0; i < 200 && dev.transfers.load(std::memory_order_relaxed) < 16; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  assert(dev.transfers.load(std::memory_order_relaxed) == 16);
  // While delivery was paused, doneHead stayed non-null -> only ONE thread_call_enter should have occurred!
  assert(gThreadCallEnters.load(std::memory_order_seq_cst) == 1);

  {
    std::lock_guard<std::mutex> lk(deliveryCall->mu);
    deliveryCall->paused = false;
  }
  deliveryCall->cv.notify_one();
  box.waitFor(16);

  // deliver() looped and drained all 16 items without scheduling extra thread_call_enters.
  assert(gThreadCallEnters.load(std::memory_order_seq_cst) == 1);
  assert(box.totalBytes == 16ULL * 4096ULL);

  q.stop();
  q.destroy();
  assert(dev.retains.load(std::memory_order_relaxed) == 1);
}

// Test 6: addWorkers(4, ...) grows worker pool cleanly from 1 to 4 and achieves concurrent transfers.
static void testAddWorkersGrowth() {
  BlockIOQueue<FakeDevice, 8, false> q{};
  assert(q.start(1, "Test.Grow") == 1);
  assert(q.addWorkers(4, "Test.Grow") == 4);

  FakeDevice dev;
  dev.transferDelayUs.store(5000, std::memory_order_relaxed);
  IOMemoryDescriptor buf;
  CompletionBox box;
  IOStorageCompletion comp{&box, &CompletionBox::onDone, nullptr};

  for (int i = 0; i < 8; ++i) {
    assert(q.submit(&dev, &buf, static_cast<UInt64>(i) * 8, 8, comp, 0) == kIOReturnSuccess);
  }
  box.waitFor(8);
  assert(dev.maxInFlight.load(std::memory_order_relaxed) >= 2);

  q.stop();
  q.destroy();
  assert(dev.retains.load(std::memory_order_relaxed) == 1);
}

} // namespace

int main() {
  testEmptyBarrierZeroWakeups();
  testQueuedBarrierChainWakeup();
  testBarrierDrainsAndHoldsPostFenceIO();
  testConcurrentBarriersAreFifoAndExclusive();
  testBatchedDeliverSingleThreadCall();
  testAddWorkersGrowth();
  std::printf("block-io-queue: all tests passed\n");
  return 0;
}
