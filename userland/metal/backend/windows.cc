// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "adreno.h"
#include "kernel.h"

namespace adreno {

namespace {

// Wire structs matching Track 1 frozen gpu_abi.h (GpuWindow = 16 B, GpuWindowImage = 24 B)
// on frozen wire selectors 16u / 17u (never colliding with 10/14/15).
struct WireWindow {
    uint32_t id, mode, width, height;
};
struct WireWindowImage {
    uint32_t id, index, width, height, surface, zero;
};
static_assert(sizeof(WireWindow) == 16 && sizeof(WireWindowImage) == 24);
static_assert(kernel::wireWindowSelector == 16u && kernel::wireWindowImageSelector == 17u);

}  // namespace

bool findWindow(Device *, uint32_t id, Window *out) {
    WireWindow window = {.id = id};
    if (kernel::callRaw(kernel::wireWindowSelector, window, &window) != KERN_SUCCESS)
        return false;
    *out = {window.id, window.mode, window.width, window.height};
    return true;
}

bool windowImage(Device *, const Window &window, uint32_t index, uint32_t surfaceID, uint32_t *held) {
    WireWindowImage image = {.id = window.id, .index = index, .width = window.width, .height = window.height, .surface = surfaceID, .zero = 0};
    if (kernel::callRaw(kernel::wireWindowImageSelector, image, &image) != KERN_SUCCESS)
        return false;
    *held = image.surface;
    return true;
}

}  // namespace adreno
