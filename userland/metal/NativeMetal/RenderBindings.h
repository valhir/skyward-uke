// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

// One render encoder, no cross-pass reuse. The command buffer owns each buffer
// and texture after the first bind. Keep samplers strongly here as their
// encoding closures can finish before the next bind on the caller thread.
template<class Sampler> class RenderBindings {
    struct Slot {
        const void *buffer = nullptr;
        uint64_t offset = 0;
        const void *texture = nullptr;
        Sampler sampler{};
    };
    static constexpr unsigned kSlots = 16;
    Slot slots[2][kSlots]{};

    Slot *find(uint32_t stage, uint64_t index) {
        return stage >= 1 && stage <= 2 && index < kSlots ? &slots[stage - 1][index] : nullptr;
    }

public:
    // Unbinds and unfamiliar indices always reach the runtime for validation.
    bool bindBuffer(uint32_t stage, uint64_t index, const void *buffer, uint64_t offset) {
        Slot *s = find(stage, index);
        if (!s) return true;
        if (buffer && s->buffer == buffer && s->offset == offset) return false;
        s->buffer = buffer;
        s->offset = offset;
        return true;
    }

    bool setOffset(uint32_t stage, uint64_t index, uint64_t offset) {
        Slot *s = find(stage, index);
        if (!s || !s->buffer) return true;
        if (s->offset == offset) return false;
        s->offset = offset;
        return true;
    }

    void setBytes(uint32_t stage, uint64_t index) {
        if (Slot *s = find(stage, index)) s->buffer = nullptr;
    }

    bool bindTexture(uint32_t stage, uint64_t index, const void *texture) {
        Slot *s = find(stage, index);
        if (!s) return true;
        if (texture && s->texture == texture) return false;
        s->texture = texture;
        return true;
    }

    bool bindSampler(uint32_t stage, uint64_t index, const Sampler &sampler) {
        Slot *s = find(stage, index);
        if (!s) return true;
        if (sampler && s->sampler == sampler) return false;
        s->sampler = sampler;
        return true;
    }

    void invalidate() {
        for (auto &stage : slots)
            for (auto &slot : stage) slot = {};
    }
};
