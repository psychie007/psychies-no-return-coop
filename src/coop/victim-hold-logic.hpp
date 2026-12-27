// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#pragma once
#include <atomic>
#include <cstdint>

// timing of the victim pose stream (an enemy's death / execution / grab pose streamed to the partner's copy).
// Pure helpers, tested in psychies/tests/test_nrlook.cpp.
namespace coop {
    constexpr float kVictimReleaseSec = 0.5f;     // a grab / melee stream that went quiet: the copy is let go
    constexpr float kVictimDeathHoldSec = 2.0f;   // a death / execution stream that went quiet: its last pose waits for the kill

    // only one victim capture channel. A late melee observation must not
    // send a held death early, reset its deadline, or replace another victim.
    enum class MeleeDeath { KeepDeath, FinishGrab, StartExecution, Normal };
    inline MeleeDeath PlanMeleeDeath(uint64_t target, uint64_t stream, bool grab, bool execution)
    {
        if (stream && stream == target) return grab ? MeleeDeath::FinishGrab : MeleeDeath::KeepDeath;
        if (!stream && execution) return MeleeDeath::StartExecution;
        return MeleeDeath::Normal;
    }

    // a corpse seen for the first time is normally baseline state. A
    // held local death still owes its partner a kill when the stream ends.
    inline bool FirstSightDeathReported(bool dead, bool held) { return dead && !held; }

    // Attacker: a death / execution stream is over once its pose held still for 8 packets, or once the capture stopped:
    // 2 reads in a row found no pose newer than 300 ms (a settled ragdoll is no longer animated, so no hook captures it).
    inline bool VictimStreamSettled(bool grab, float age, int still, int packets, int misses)
    {
        return !grab && age > 0.6f && packets > 0 && (still >= 8 || misses >= 2);
    }

    // attacker: a shot enemy's death stream gives the one victim channel to the next death after this long: the partner's
    // ragdoll finishes the fall. Held to its 4 s cap it made that next death a generic fall there (host 19:16:17.074).
    constexpr float kDeathStreamYieldSec = 1.5f;
    inline bool DeathStreamYields(bool shotDeath, float age) { return shotDeath && age >= kDeathStreamYieldSec; }

    // Partner: keep posing the copy (true) or let it go (false) when the stream's last packet is `quiet` seconds old.
    inline bool HoldVictimPose(bool deathStream, float quiet)
    {
        return quiet <= (deathStream ? kVictimDeathHoldSec : kVictimReleaseSec);
    }

    // partner: the owner's combat stream reached us for a copy we still hold for a punch / grab stream. Once that one went
    // quiet the owner's poses go onto the held copy (our melee stays blocked just as long), and near the end its combat channel takes over.
    enum class OwnerPose { Ignore, Pose, TakeOver };
    inline OwnerPose OwnerPoseOnHeld(bool deathStream, float quiet)
    {
        if (deathStream || !(quiet > 0.05f)) return OwnerPose::Ignore;   // 0.05: over one 30 Hz packet
        return quiet < kVictimReleaseSec - 0.1f ? OwnerPose::Pose : OwnerPose::TakeOver;
    }

    // which enemy copies we placed ourselves until a moment ago (written and read on the engine's worker threads).
    // While we place a copy the engine's own root update does not run for it; the first updates after we let go can still use the
    // place where the engine last moved it, and put the body metres away / on the floor below.
    // Alive (handed back / a grab let go): 0.5 s, its own AI must be able to move it. Dead: 3 s, a death animation can stay locked to an old place.
    constexpr uint64_t kRootHoldMs = 500, kRootHoldDeadMs = 3000;
    class RootHold {
        static constexpr int kSlots = 64;             // above kMaxGuardedEnemies
        std::atomic<uintptr_t> npc_[kSlots]{};
        std::atomic<uint64_t> at_[kSlots]{};
        // signed: another thread may have noted a later tick than ours
        bool Fresh(int i, uint64_t now, uint64_t window) const { return static_cast<int64_t>(now - at_[i].load(std::memory_order_acquire)) <= static_cast<int64_t>(window); }
    public:
        void Note(uintptr_t npc, uint64_t now)
        {
            for (int i = 0; i < kSlots; ++i)
                if (npc_[i].load(std::memory_order_acquire) == npc) { at_[i].store(now, std::memory_order_release); return; }
            for (int i = 0; i < kSlots; ++i) {
                uintptr_t old = npc_[i].load(std::memory_order_acquire);
                if (old && Fresh(i, now, kRootHoldDeadMs)) continue;
                if (!npc_[i].compare_exchange_strong(old, npc, std::memory_order_acq_rel)) continue;
                at_[i].store(now, std::memory_order_release);
                return;
            }
        }
        bool Recent(uintptr_t npc, uint64_t now, bool dead) const
        {
            for (int i = 0; i < kSlots; ++i)
                if (npc_[i].load(std::memory_order_acquire) == npc) return Fresh(i, now, dead ? kRootHoldDeadMs : kRootHoldMs);
            return false;
        }
    };

    // One root update of a just-released copy that moved it this far (squared metres) is not movement: 1 m is 30 m/s at 30 fps.
    // A dead one still in a death animation: 0.35 m (over 10 m/s at 30 fps), so a stale place fading out cannot drag it either.
    inline bool StaleRootStep(float d2, bool deadNotRagdoll) { return !(d2 <= (deadNotRagdoll ? 0.35f * 0.35f : 1.0f)); }   // NaN: put back
}
