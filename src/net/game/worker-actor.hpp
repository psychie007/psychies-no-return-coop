// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
// worker-actor.hpp -- is this game object the one the game thread published? For hooks on the engine's worker threads.
#pragma once
#include <atomic>
#include "safe-mem.hpp"

// Matched by ProcessId (obj + 0x94) only. The engine moves its objects in memory at the end of a frame (heap compaction, exe+14476D0),
// after our tick published them: matching the address too lost the copy for one frame after every move.
// The id alone is enough: it comes from one global counter that only goes up (exe+133ED1C, 32 bits), so a later object never gets it,
// and the engine writes 0 there as soon as an object is killed (exe+13419E2), before it is freed: 0 never matches.
struct WorkerActor {
    std::atomic<uint32_t> pid{ 0 };
    void Publish(uintptr_t obj) { pid.store(Rd<uint32_t>(obj + 0x94), std::memory_order_release); }   // 0 or unreadable = nobody
    bool Matches(uintptr_t obj) const
    {
        const uint32_t id = pid.load(std::memory_order_acquire);
        return id && Rd<uint32_t>(obj + 0x94) == id;
    }
};
