// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <algorithm>
#include "device.h"
#include "tu_cmd_buffer.h"

namespace adreno {

struct Event {
    uint64_t handle;
    uint32_t slot;
};

Queue *makeQueue(Device *d) { return state(d).jobs.open(state(d).tu); }
void freeQueue(Device *d, Queue *queue) { state(d).jobs.close(queue); }

static Event *event(const GpuEventCreate &request) {
    GpuEventCreated made;
    if (kernel::call(GpuMethodEventCreate, request, &made) != KERN_SUCCESS)
        return nullptr;
    return new Event{made.handle, made.value_slot};
}

Event *makeEvent(Device *, uint64_t value) { return event({.initial = value}); }
Event *openEvent(Device *, mach_port_t port) { return event({.port = port}); }

mach_port_t exportEvent(Device *, Event *event) {
    GpuPort port;
    return kernel::call(GpuMethodEventExport, GpuHandle{event->handle}, &port) == KERN_SUCCESS ? port.name : MACH_PORT_NULL;
}

uint64_t value(const Event *event) { return kernel::slot(event->slot); }
void signal(Device *, Event *event, uint64_t value) { kernel::call(GpuMethodEventSignal, GpuPoint{event->handle, value}); }

void freeEvent(Device *, Event *event) {
    kernel::call(GpuMethodClose, GpuHandle{event->handle});
    delete event;
}

// The heap may have moved since the commands, or some of the commands they execute, were recorded.
static void moveToHeap(tu_cmd_buffer *cmd, uint64_t address) {
    util_dynarray_foreach (&cmd->set0_base_points, uint32_t *, base) {
        (*base)[0] = uint32_t(address) | BINDLESS_DESCRIPTOR_64B;
        (*base)[1] = address >> 32;
    }
}

static constexpr size_t kStackSurfaces = 16;
static constexpr size_t kStackEvents = 8;
static constexpr size_t kStackCommands = 16;

static std::span<const GpuPoint> packPoints(std::span<const EventPoint> events, GpuPoint *stack, std::vector<GpuPoint> &heap) {
    if (events.size() <= kStackEvents) {
        for (size_t i = 0; i < events.size(); i++)
            stack[i] = {events[i].event->handle, events[i].value};
        return {stack, events.size()};
    }
    heap.reserve(events.size());
    for (const EventPoint &point : events)
        heap.push_back({point.event->handle, point.value});
    return heap;
}

uint64_t submit(Device *d, Queue *queue, std::span<const VkCommandBuffer> commands, std::span<const SurfaceUse> surfaces,
                std::span<const EventPoint> waits, std::span<const EventPoint> signals) {
    GpuSurfaceUse stackUses[kStackSurfaces];
    std::vector<GpuSurfaceUse> heapUses;
    std::span<const GpuSurfaceUse> uses;
    if (surfaces.size() <= kStackSurfaces) {
        for (size_t i = 0; i < surfaces.size(); i++)
            stackUses[i] = {.bo = tu_darwin_handle(tu_device_memory_from_handle(surfaces[i].surface)->bo),
                            .access = uint32_t(surfaces[i].written ? GpuSurfaceRead | GpuSurfaceWrite : GpuSurfaceRead)};
        uses = {stackUses, surfaces.size()};
    } else {
        heapUses.reserve(surfaces.size());
        for (const SurfaceUse &use : surfaces)
            heapUses.push_back({.bo = tu_darwin_handle(tu_device_memory_from_handle(use.surface)->bo),
                                .access = uint32_t(use.written ? GpuSurfaceRead | GpuSurfaceWrite : GpuSurfaceRead)});
        uses = heapUses;
    }

    GpuPoint stackWaits[kStackEvents], stackSignals[kStackEvents];
    std::vector<GpuPoint> heapWaits, heapSignals;
    const std::span<const GpuPoint> waited = packPoints(waits, stackWaits, heapWaits);
    const std::span<const GpuPoint> signalled = packPoints(signals, stackSignals, heapSignals);

    vk_command_buffer *stackBuffers[kStackCommands];
    std::vector<vk_command_buffer *> heapBuffers;
    vk_command_buffer **bufferPtr = stackBuffers;
    if (commands.size() <= kStackCommands) {
        for (size_t i = 0; i < commands.size(); i++)
            stackBuffers[i] = vk_command_buffer_from_handle(commands[i]);
    } else {
        heapBuffers.reserve(commands.size());
        for (VkCommandBuffer handle : commands)
            heapBuffers.push_back(vk_command_buffer_from_handle(handle));
        bufferPtr = heapBuffers.data();
    }
    vk_queue_submit job = {.command_buffer_count = uint32_t(commands.size()), .command_buffers = bufferPtr};

    std::lock_guard lock(state(d).submitting);
    for (VkCommandBuffer handle : commands)
        moveToHeap(tu_cmd_buffer_from_handle(handle), heapAddress(d));
    queue->surfaces = uses;
    queue->waits = waited;
    queue->signals = signalled;
    queue->value = 0;
    const bool accepted = queue->tu.vk.driver_submit(&queue->tu.vk, &job) == VK_SUCCESS;
    if (queue->value)                                  // the first jobs of a refused submission may be running
        state(d).jobs.add(queue, queue->value);
    return accepted ? queue->value : 0;
}

uint64_t completed(const Queue *queue) { return kernel::slot(queue->kernel.value_slot); }
uint64_t newestFault(const Queue *queue) { return kernel::slot(queue->kernel.fault_slot); }

static bool wait(GpuPoint point, uint32_t slot, uint64_t deadline) {
    // Base spin is 20 us (480 ticks at 24 MHz). Only during back-to-back short synchronous bursts
    // (previous wait < 500 us and gap < 5 ms), adaptively extend the bounded spin up to 250 us
    // (6000 ticks) so short blits avoid the ~65 us GpuMethodWait/thread_call wake penalty without
    // increasing idle/UI/long-compute CPU usage.
    constexpr uint64_t kBaseSpinTicks = 480;           // 20 us
    constexpr uint64_t kMaxSpinTicks = 6000;           // 250 us
    constexpr uint64_t kShortWaitCapTicks = 12000;     // 500 us
    constexpr uint64_t kBurstGapTicks = 120000;        // 5 ms
    thread_local uint64_t tlLastDone = 0;
    thread_local uint64_t tlLastWaitTicks = 0;

    const uint64_t start = mach_absolute_time();
    uint64_t spinBudget = kBaseSpinTicks;
    if (tlLastDone && start >= tlLastDone && (start - tlLastDone) <= kBurstGapTicks &&
        tlLastWaitTicks > 0 && tlLastWaitTicks <= kShortWaitCapTicks) {
        spinBudget = std::clamp(tlLastWaitTicks + kBaseSpinTicks, kBaseSpinTicks, kMaxSpinTicks);
    }

    const uint64_t spin = std::min(deadline, start + spinBudget);
    do {
        if (kernel::slot(slot) >= point.value) {
            const uint64_t done = mach_absolute_time();
            tlLastDone = done;
            tlLastWaitTicks = done >= start ? (done - start) : 0;
            return true;
        }
#if defined(__aarch64__)
        __builtin_arm_yield();
#endif
    } while (mach_absolute_time() < spin && !kernel::lost());

    struct { GpuWait wait; GpuPoint point; } request = {{.deadline = deadline, .count = 1}, point};
    // A signal to the thread ends the call early.
    while (kernel::call(GpuMethodWait, request) == kIOReturnTimeout && mach_absolute_time() < deadline) {}
    const uint64_t done = mach_absolute_time();
    tlLastDone = done;
    tlLastWaitTicks = done >= start ? (done - start) : 0;
    return kernel::slot(slot) >= point.value;
}

bool wait(Device *, const Queue *queue, uint64_t value, uint64_t deadline) {
    return wait({queue->kernel.handle, value}, queue->kernel.value_slot, deadline);
}

bool wait(Device *, const Event *event, uint64_t value, uint64_t deadline) { return wait({event->handle, value}, event->slot, deadline); }

bool waitAny(Device *, std::span<const EventPoint> events) {
    struct { GpuWait wait; GpuPoint points[mostWaitPoints]; } request;
    static_assert(sizeof request <= GpuMaxInput && sizeof request + sizeof(GpuPoint) > GpuMaxInput);
    assert(events.size() <= mostWaitPoints);
    request.wait = {.deadline = UINT64_MAX, .count = uint32_t(events.size()), .flags = GpuWaitAny};
    std::ranges::transform(events, request.points, [](const EventPoint &one) { return GpuPoint{one.event->handle, one.value}; });
    kern_return_t result;
    do {                                               // a signal to the thread ends the call early
        result = kernel::call(GpuMethodWait, &request, sizeof request.wait + events.size_bytes(), nullptr, 0);
    } while (result == kIOReturnTimeout);
    return result == KERN_SUCCESS;
}

}  // namespace adreno
