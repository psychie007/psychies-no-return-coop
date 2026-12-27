// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
// ============================================================================
//  actor-key.hpp -- which character does this engine worker call belong to?
//
//  Our tick stores a character's AnimControl; the anim jobs of the NEXT frame look for it. The heap may have moved the
//  character in between, so never compare the address: store an ActorKey, compare with Owns(LiveActor(ac)).
//  pid = u32[[AnimControl+0x18]+0x1C0], the ProcessId the engine keeps beside its own owner handle in FgAnimData; it is
//  [object+0x94] (exe+17B87A4..17B87C9 compares the two before it uses the owner). FgAnimData itself is never moved.
// ============================================================================
#pragma once
#include <atomic>
#include "safe-mem.hpp"
#include "coop/pidtrack.hpp"

// The AnimControl of the call a worker is in: two guarded reads, a few ns.
struct LiveActor : coop::pidtrack::Ident {
    explicit LiveActor(uintptr_t a)
    {
        ac = San(a) ? a : 0;
        fg = Rd<uintptr_t>(ac + 0x18);
        pid = San(fg) ? Rd<uint32_t>(fg + 0x1C0) : 0;
    }
};

class ActorKey {                                             // game thread writes, any thread reads
    std::atomic<uintptr_t> ac_{ 0 }, fg_{ 0 };
    std::atomic<uint32_t> pid_{ 0 };
public:
    // true = another character than before (or none); a mere move is not a change
    bool Set(uintptr_t a)
    {
        const uintptr_t was = Id();
        const LiveActor now(a);
        fg_.store(now.fg, std::memory_order_relaxed);
        pid_.store(now.pid, std::memory_order_relaxed);
        ac_.store(now.ac, std::memory_order_release);
        return Id() != was;
    }
    ActorKey& operator=(uintptr_t a) { Set(a); return *this; }
    operator uintptr_t() const { return ac_.load(std::memory_order_acquire); }   // game thread: the address at our last tick
    uintptr_t Fg() const { return ac_.load(std::memory_order_acquire) ? fg_.load(std::memory_order_relaxed) : 0; }
    // one value that names the character and survives a move (0 = no character)
    uintptr_t Id() const
    {
        const uintptr_t a = ac_.load(std::memory_order_acquire);
        const uint32_t p = pid_.load(std::memory_order_relaxed);
        return a && p ? p : a;
    }
    coop::pidtrack::Hit Match(const LiveActor& live) const
    {
        if (pid_.load(std::memory_order_relaxed) != live.pid) return coop::pidtrack::Hit::No;   // almost every call: a character that is none of ours
        return coop::pidtrack::Match({ ac_.load(std::memory_order_acquire), fg_.load(std::memory_order_relaxed), pid_.load(std::memory_order_relaxed) }, live);
    }
    bool Owns(const LiveActor& live) const
    {
        const auto h = Match(live);
        return h == coop::pidtrack::Hit::Same || h == coop::pidtrack::Hit::Moved;
    }
};
