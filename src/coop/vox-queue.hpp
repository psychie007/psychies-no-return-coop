// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#pragma once
#include <atomic>
#include <cstdint>

namespace coop::audio {
    struct CopyVoxPlay { uint32_t pid; uint64_t line; uint64_t ms, session; bool absorbed; };
    constexpr int kCopyVoxPlays = 16;
    constexpr uint64_t kCopyDupMs = 1500;               // the replay runs 0.45-0.75 s behind the partner's line
    // true = a double of a play not absorbed yet (that play is marked absorbed)
    inline bool AbsorbCopyVoxDouble(CopyVoxPlay* plays, int n, uint32_t pid, uint64_t line, uint64_t nowMs, uint64_t session)
    {
        for (int i = 0; i < n; ++i) {
            CopyVoxPlay& p = plays[i];
            if (p.session == session && p.pid == pid && p.line == line && !p.absorbed && nowMs - p.ms < kCopyDupMs) { p.absorbed = true; return true; }
        }
        return false;
    }

    // category (0..0x1B) of a line = record+0x2C = PlayVox params+0x50. Efforts, pain, death (the engine's own list,
    // exe+32FAD0) are never refused: most partner-owned enemies' death screams exist only as the owner's line. 0 = breathing.
    inline bool IsSpokenVoxCategory(uint8_t category)
    {
        return category != 0 && category < 0x13 && !(category >= 7 && category <= 9);
    }

    // an enemy the other PC's AI owns says a spoken line twice, 0.5-1.3 s apart: its own body here and the owner's
    // forwarded line. A play drops ONE later play of the same line from the OTHER source, so a real repeat still plays.
    struct EnemyVoxSources {
        CopyVoxPlay asked[kCopyVoxPlays]{};                 // owner lines OnVox requested, not started yet
        CopyVoxPlay played[2][kCopyVoxPlays]{};             // [0] = by the body here itself, [1] = the owner's line
        uint32_t nAsked = 0, nPlayed[2]{};
        void Ask(uint32_t pid, uint64_t line, uint64_t nowMs, uint64_t session) { asked[nAsked++ % kCopyVoxPlays] = { pid, line, nowMs, session, false }; }
        bool TakeAsked(uint32_t pid, uint64_t line, uint64_t nowMs, uint64_t session) { return AbsorbCopyVoxDouble(asked, kCopyVoxPlays, pid, line, nowMs, session); }
        bool IsDouble(bool fromOwner, uint32_t pid, uint64_t line, uint64_t nowMs, uint64_t session) { return AbsorbCopyVoxDouble(played[!fromOwner], kCopyVoxPlays, pid, line, nowMs, session); }
        void Played(bool fromOwner, uint32_t pid, uint64_t line, uint64_t nowMs, uint64_t session) { played[fromOwner][nPlayed[fromOwner]++ % kCopyVoxPlays] = { pid, line, nowMs, session, false }; }
    };

    // CoopVoxEvent.voice of an enemy's breathing line (an enemy's voice was always 0 and never read: no protocol change).
    constexpr uint64_t kVoxBreath = 1;
    // The receiver's body of that enemy: ownBreath = VoxController+0x668, flags = +0x7C1 (0x04 = "may breathe now", set every frame by exe+329630).
    // true = it breathes by itself, so the partner's breath would be a second one.
    inline bool LeaveBreathToBody(uint64_t voice, uint64_t ownBreath, uint8_t flags) { return voice == kVoxBreath && ownBreath && (flags & 0x04); }

    struct VoxRequest {
        uint64_t session, line, voice;
        uint32_t pid;
        bool breath = false;                                // the speaker's own looped breathing line
    };

    // the first spawn can refresh the voice map before the rest of
    // the wave exists. Keep only misses made during the 100 ms cooldown.
    // Game thread only. A batch is consumed once, before new requests.
    struct SpawnVoiceBatch {
        static constexpr int capacity = 16;
        VoxRequest items[capacity]{};
        int count = 0;
        float first = 0.f;
        bool Defer(const VoxRequest& r, float now, float lastScan) {
            if (count == capacity || now < lastScan || now - lastScan >= .1f) return false;
            if (!count) first = now;
            items[count++] = r;
            return true;
        }
        int Take(float now, float lastScan, uint64_t session) {
            if (!count) return 0;
            if (items[0].session != session || now < first || now - first > .5f) {   // r78d: one 50-115 ms frame after the cooldown dropped the batch
                count = 0;
                return 0;
            }
            if (now - lastScan < .1f) return 0;
            const int n = count;
            count = 0;
            return n;
        }
    };

    // Many audio workers, one game-thread reader. A reserved slot is unreadable
    // until its writer publishes the matching ticket. Neither side spins on a
    // preempted worker. A full queue drops new requests, never in-flight writes.
    template<uint64_t N, class Request = VoxRequest>
    class VoxQueue {
        static_assert(N >= 2 && (N & (N - 1)) == 0);
        struct Slot {
            std::atomic<uint64_t> sequence{0};
            Request value{};
        };
        Slot slots_[N];
        std::atomic<uint64_t> head_{0};
        uint64_t tail_ = 0;
    public:
        VoxQueue() noexcept {
            for (uint64_t i = 0; i < N; ++i) slots_[i].sequence.store(i, std::memory_order_relaxed);
        }

        bool Reserve(uint64_t& ticket) noexcept {
            ticket = head_.load(std::memory_order_relaxed);
            for (;;) {
                Slot& s = slots_[ticket & (N - 1)];
                if (s.sequence.load(std::memory_order_acquire) != ticket) {
                    const auto current = head_.load(std::memory_order_relaxed);
                    if (current == ticket) return false;
                    ticket = current;
                    continue;
                }
                if (head_.compare_exchange_weak(ticket, ticket + 1, std::memory_order_relaxed)) return true;
            }
        }

        void Publish(uint64_t ticket, const Request& value) noexcept {
            Slot& s = slots_[ticket & (N - 1)];
            s.value = value;
            s.sequence.store(ticket + 1, std::memory_order_release);
        }

        bool Push(const Request& value) noexcept {
            uint64_t ticket;
            if (!Reserve(ticket)) return false;
            Publish(ticket, value);
            return true;
        }

        // The consumer may discard buffered audio on a transition. Bound the work per
        // frame and never touch an unpublished slot. Late writes carry their old session.
        void Discard() noexcept {
            Request ignored{};
            for (uint64_t i = 0; i < N && Pop(ignored); ++i) {}
        }

        // Reader only. Stop at the first unpublished reservation until next tick.
        bool Pending() const noexcept { return tail_ != head_.load(std::memory_order_relaxed); }
        // Pending includes reservations. Only prepare engine context when the front
        // request is published. A late publication stays queued for the next tick.
        bool Ready() const noexcept {
            return slots_[tail_ & (N - 1)].sequence.load(std::memory_order_acquire) == tail_ + 1;
        }
        bool Pop(Request& out) noexcept {
            Slot& s = slots_[tail_ & (N - 1)];
            if (s.sequence.load(std::memory_order_acquire) != tail_ + 1) return false;
            out = s.value;
            s.sequence.store(tail_ + N, std::memory_order_release);
            ++tail_;
            return true;
        }
    };
}
