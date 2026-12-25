// SPDX-License-Identifier: BSD-2-Clause-Patent
// Bounded strong LRU cache for imported IOSurface GPU memory objects.
// Eliminates repeated GpuMethodClose + SMMU unmap + TLBI + re-import churn when transient
// AdrenoTexture wrappers over the same IOSurfaceID cycle across frames (Safari scroll, tab switch, resize).
// Surfaces with id == 0 (unshared/local IOSurfaces) are NEVER cached or deduplicated here.
#pragma once
#include <chrono>
#include <list>
#include <stddef.h>
#include <stdint.h>
#include <unordered_map>
#include <utility>
#include <vector>

template <typename Value, typename Clock = std::chrono::steady_clock> class SurfaceLruCache {
public:
    using TimePoint = typename Clock::time_point;
    using Duration = typename Clock::duration;

    static constexpr size_t defaultMaxEntries = 128;
    static constexpr uint64_t defaultMaxBytes = 256ull << 20;
    static constexpr std::chrono::seconds defaultIdleTimeout{4};

    explicit SurfaceLruCache(size_t maxEntries = defaultMaxEntries,
                             uint64_t maxBytes = defaultMaxBytes,
                             Duration idleTimeout = std::chrono::duration_cast<Duration>(defaultIdleTimeout))
        : _maxEntries(maxEntries), _maxBytes(maxBytes), _idleTimeout(idleTimeout) {}

    // Returns the cached strong reference if present, refreshing its recency. Never matches id == 0.
    Value lookup(uint32_t id, TimePoint now) {
        if (!id) return Value{};
        auto it = _index.find(id);
        if (it == _index.end()) return Value{};
        it->second->touched = now;
        _lru.splice(_lru.begin(), _lru, it->second);
        return it->second->value;
    }

    // Inserts or refreshes ID with BYTES. Returns evicted values so the caller can release them outside locks.
    // Surfaces with id == 0 or bytes > maxBytes bypass the strong LRU cache.
    std::vector<Value> touch(uint32_t id, Value value, uint64_t bytes, TimePoint now) {
        std::vector<Value> evicted;
        if (!id || !_maxEntries || bytes > _maxBytes) return evicted;
        if (auto it = _index.find(id); it != _index.end()) {
            _totalBytes -= it->second->bytes;
            it->second->value = std::move(value);
            it->second->bytes = bytes;
            it->second->touched = now;
            _totalBytes += bytes;
            _lru.splice(_lru.begin(), _lru, it->second);
        } else {
            _lru.push_front(Entry{id, std::move(value), bytes, now});
            _index.emplace(id, _lru.begin());
            _totalBytes += bytes;
        }
        while (_lru.size() > _maxEntries || _totalBytes > _maxBytes) {
            Entry &oldest = _lru.back();
            _totalBytes -= oldest.bytes;
            evicted.push_back(std::move(oldest.value));
            _index.erase(oldest.id);
            _lru.pop_back();
        }
        return evicted;
    }

    // Evicts entries idle for at least _idleTimeout. Returns evicted values; sets *stillNonEmpty if entries remain.
    std::vector<Value> trim(TimePoint now, bool *stillNonEmpty = nullptr) {
        std::vector<Value> evicted;
        while (!_lru.empty() && now - _lru.back().touched >= _idleTimeout) {
            Entry &oldest = _lru.back();
            _totalBytes -= oldest.bytes;
            evicted.push_back(std::move(oldest.value));
            _index.erase(oldest.id);
            _lru.pop_back();
        }
        if (stillNonEmpty) *stillNonEmpty = !_lru.empty();
        return evicted;
    }

    std::vector<Value> clear() {
        std::vector<Value> evicted;
        evicted.reserve(_lru.size());
        for (Entry &entry : _lru) evicted.push_back(std::move(entry.value));
        _lru.clear();
        _index.clear();
        _totalBytes = 0;
        return evicted;
    }

    size_t size() const { return _lru.size(); }
    bool empty() const { return _lru.empty(); }
    uint64_t totalBytes() const { return _totalBytes; }

private:
    struct Entry {
        uint32_t id;
        Value value;
        uint64_t bytes;
        TimePoint touched;
    };

    size_t _maxEntries;
    uint64_t _maxBytes;
    Duration _idleTimeout;
    uint64_t _totalBytes = 0;
    std::list<Entry> _lru;                             // MRU at front, LRU at back
    std::unordered_map<uint32_t, typename std::list<Entry>::iterator> _index;
};
