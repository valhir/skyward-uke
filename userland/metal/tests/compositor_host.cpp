// SPDX-License-Identifier: MIT
// c++ -std=c++17 -O2 -Wall -Wextra -Werror compositor_host.cpp -o /tmp/compositor && /tmp/compositor
#include "../NativeMetal/EncodeBatch.h"
#include "../NativeMetal/RenderBindings.h"
#include <array>
#include <cassert>
#include <cstdio>
#include <random>

// Model a compositor pass. Compare every transition against the unfiltered
// encoder, including identical numeric offsets after inline data replaced a BO.
struct State {
    const void *buffer = nullptr, *texture = nullptr, *sampler = nullptr;
    uint64_t offset = 0;
    bool bytes = false;
    void bind(unsigned op, const void *object, uint64_t value) {
        switch (op) {
            case 0: buffer = object; offset = value; bytes = false; break;
            case 1: if (buffer) offset = value; else bytes = false; break;
            case 2: buffer = nullptr; offset = 0; bytes = true; break;
            case 3: texture = object; break;
            case 4: sampler = object; break;
        }
    }
};

static void compareBindings() {
    RenderBindings<const void *> cache;
    State all[4][24]{}, filtered[4][24]{};
    int objects[3]{};
    std::mt19937 rng(735);
    unsigned skipped = 0;
    for (unsigned step = 0; step < 100000; ++step) {
        const unsigned stage = rng() % 4, index = rng() % 24, op = rng() % 5;
        const auto value = uint64_t(rng() % 3) << 32;
        const void *object = rng() % 5 ? &objects[rng() % 3] : nullptr;
        if (step % 317 == 0) cache.invalidate();
        bool forward = true;
        switch (op) {
            case 0: forward = cache.bindBuffer(stage, index, object, value); break;
            case 1: forward = cache.setOffset(stage, index, value); break;
            case 2: cache.setBytes(stage, index); break;
            case 3: forward = cache.bindTexture(stage, index, object); break;
            case 4: forward = cache.bindSampler(stage, index, object); break;
        }
        if (!stage || stage > 2 || index >= 16) assert(forward);
        auto &a = all[stage][index], &b = filtered[stage][index];
        a.bind(op, object, value);
        if (forward) b.bind(op, object, value);
        else ++skipped;
        assert(a.buffer == b.buffer && a.texture == b.texture && a.sampler == b.sampler &&
               a.offset == b.offset && a.bytes == b.bytes);
    }
    assert(skipped);
    assert(cache.bindBuffer(1, 15, objects, 0));
    assert(!cache.bindBuffer(1, 15, objects, 0));
    assert(cache.bindBuffer(1, 16, objects, 0));
    assert(cache.bindBuffer(1, 16, objects, 0));
    assert(cache.bindBuffer(1, UINT64_MAX, objects, 0));
    assert(cache.bindBuffer(1, UINT64_MAX, objects, 0));
    cache.invalidate();
    assert(cache.bindBuffer(1, 0, objects, 0));
    assert(!cache.bindBuffer(1, 0, objects, 0));
    cache.setBytes(1, 0);
    assert(cache.setOffset(1, 0, 0));
    assert(cache.bindBuffer(1, 0, objects, 0));
    assert(cache.bindBuffer(2, 0, objects, 0));
    RenderBindings<std::shared_ptr<int>> samplers;
    auto sampler = std::make_shared<int>(42);
    std::weak_ptr<int> live = sampler;
    assert(samplers.bindSampler(2, 0, sampler));
    assert(!samplers.bindSampler(2, 0, sampler));
    sampler.reset();
    assert(!live.expired());
    samplers.invalidate();
    assert(live.expired());
}

static void batchLifetime() {
    EncodeBatch batch;
    std::array<uint8_t,4096> source;
    unsigned ran = 0;
    for (unsigned round = 0; round < 100; ++round) {
        const auto marker = std::make_shared<int>(42);
        for (unsigned i = 0; i < 64; ++i) {
            const size_t lengths[] = {1, 15, 16, 17, 64, 129, 4095, 4096};
            const size_t n = lengths[i % 8];
            const auto seq = round * 64 + i;
            source.fill(uint8_t(seq));
            if (i % 9 == 0) {
                batch.add([&, seq, marker] { assert(*marker == 42 && ran++ == seq); });
            } else {
                batch.addBytes([&, seq, marker, n](const uint8_t *copy) {
                    assert(*marker == 42 && ran++ == seq);
                    assert(reinterpret_cast<uintptr_t>(copy) % 16 == 0);
                    for (size_t k = 0; k < n; ++k) assert(copy[k] == uint8_t(seq));
                },source.data(),n);
            }
            source.fill(0xff);
        }
        assert(batch.count == 64 && marker.use_count() == 65);
        batch.run();
        assert(batch.count == 0 && marker.use_count() == 1);
    }
    assert(ran == 6400);
}

// Fixed synthetic workload, not a measured WindowServer trace.
static void repeatedDraws() {
    int vertex{}, texture[8]{}, sampler{};
    RenderBindings<const void *> cache;
    unsigned forwarded = 0;
    for (unsigned i = 0; i < 512; ++i) {
        forwarded += cache.bindBuffer(1, 0, &vertex, 0);
        forwarded += cache.bindTexture(2, 0, &texture[(i / 4) % 8]);
        forwarded += cache.bindSampler(2, 0, &sampler);
        forwarded += cache.bindBuffer(2, 1, &vertex, 64 * i);
    }
    assert(forwarded == 642);
    std::printf("512 synthetic draws: 2048 setters -> %u forwarded\n", forwarded);
}
int main() {
    compareBindings();
    batchLifetime();
    repeatedDraws();
    std::puts("Compositor state and batch tests passed.");
}
