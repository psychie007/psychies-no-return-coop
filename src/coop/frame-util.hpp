// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#pragma once
#include <atomic>
#include <cstdint>
#include <cmath>
#include <cstring>

namespace coop::frame {
    inline float NextSend(float due, float now, float interval) {
        return due + interval > now ? due + interval : now + interval;
    }
    inline bool PoseRootOk(float x, float y, float z, float norm2) {
        return std::isfinite(x) && std::isfinite(y) && std::isfinite(z) && norm2 > .8f && norm2 < 1.2f;
    }
    inline bool Stall(float dt) { return dt >= 1.f; }
    inline bool BackpackHello(bool valid, bool active, bool edge, float now, float next) {
        return valid && !active && !edge && now >= next;
    }
    // Only verified executable entry points are permanent. Retry transient misses.
    template<class Resolve>
    uintptr_t Native(std::atomic<uintptr_t>& slot, Resolve resolve) {
        if (const auto hit = slot.load(std::memory_order_relaxed)) return hit;
        const uintptr_t fn = resolve();
        if (fn) slot.store(fn, std::memory_order_relaxed);
        return fn;
    }
    struct Regions {
        struct Region { uintptr_t lo, hi; bool writable; };
        Region entries[8]{};
        unsigned next = 0;
        uint64_t until = 0;
        bool Has(uintptr_t addr, uintptr_t end, bool write, uint64_t now) {
            if (now >= until) {
                for (auto& e : entries) e = {};
                until = now + 250;
                next = 0;
            }
            if (!addr || end <= addr) return false;
            for (const auto& e : entries)
                if (addr >= e.lo && end <= e.hi && (!write || e.writable)) return true;
            return false;
        }
        void Add(uintptr_t lo, uintptr_t hi, bool writable) {
            entries[next++ % 8] = {lo, hi, writable};
        }
    };

    // the game's frame job migrates between OS threads. The tick
    // borrows one region table without waiting. A concurrent/nested tick
    // uses its own thread's fallback. Never share writes or game pointers.
    class TickReadCache {
        std::atomic_flag busy = ATOMIC_FLAG_INIT;
        Regions regions;
    public:
        class Lease {
            TickReadCache* owner;
        public:
            explicit Lease(TickReadCache& cache)
                : owner(cache.busy.test_and_set(std::memory_order_acquire) ? nullptr : &cache) {}
            Lease(const Lease&) = delete;
            Lease& operator=(const Lease&) = delete;
            ~Lease() { if (owner) owner->busy.clear(std::memory_order_release); }
            Regions& Reads(Regions& fallback) { return owner ? owner->regions : fallback; }
        };
    };
}
