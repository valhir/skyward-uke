// SPDX-License-Identifier: BSD-2-Clause-Patent
// The variants of a pipeline for the sets of coded textures it has met. PIPELINE is a pointer; tests/metal/coded_variants.cpp has its own.
#pragma once
#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <stdint.h>
#include <vector>

template <typename Pipeline> class CodedVariants {
public:
    // MAKE returns a pipeline for TEXTURES, null when the compiler refuses them, or nothing when there is no memory for one now. A refusal
    // is final, and compiling again for each draw is slow; memory comes back, and the code is still in Metal's cache then.
    // Concurrent callers requesting the same TEXTURES mask wait on the first in-flight compile instead of duplicate XPC compiles.
    template <typename Make> std::optional<Pipeline> find(uint64_t textures, Make make) {
        {
            std::unique_lock lock(_lock);
            for (;;) {
                const auto known = std::ranges::find(_variants, textures, &Variant::textures);
                if (known != _variants.end()) return known->pipeline;
                if (std::ranges::find(_inFlight, textures) == _inFlight.end()) break;
                _cv.wait(lock);
            }
            _inFlight.push_back(textures);
        }

        struct InFlightGuard {
            CodedVariants *self;
            uint64_t key;
            ~InFlightGuard() {
                {
                    std::lock_guard lock(self->_lock);
                    std::erase(self->_inFlight, key);
                }
                self->_cv.notify_all();
            }
        } guard{this, textures};

        const std::optional<Pipeline> made = make();
        if (made) {
            std::lock_guard lock(_lock);
            if (std::ranges::find(_variants, textures, &Variant::textures) == _variants.end())
                _variants.push_back({textures, *made});
        }
        return made;
    }

    size_t size() {
        std::lock_guard lock(_lock);
        return _variants.size();
    }

private:
    struct Variant {
        uint64_t textures;
        Pipeline pipeline;
    };
    std::mutex _lock;
    std::condition_variable _cv;
    std::vector<Variant> _variants;
    std::vector<uint64_t> _inFlight;
};
