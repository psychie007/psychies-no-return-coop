// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
// PNR-only character unlocks. See nrunlock.hpp / nrunlock-logic.hpp.
#include "coop/nrunlock.hpp"
#include "coop/nrunlock-logic.hpp"
#include "coop/nrgate.hpp"   // HooksOk
#include "coop/coop.hpp"     // SaveBlockReady
#include "engine/script.hpp"
#include "log.hpp"

#include <atomic>

namespace coop::nrunlock {

    namespace {
        std::atomic<bool> g_active{ false };   // read by the stat-value? hook (script thread)
        Window g_win;                          // game thread only
        thread_local bool t_real = false;      // RealUnlocked's own read passes through the hook untouched
    }

    void Update(bool inPnrFlow, bool inWorld, bool reachedRun)   // reachedRun
    {
        if (!g_win.Update(inPnrFlow && coop::nrgate::HooksOk() && coop::SaveBlockReady(), inWorld, reachedRun)) return;   // never without the trophy / skin-seen blocks; nor without every save writer blocked
        g_active.store(g_win.active);
        TO1_LOG("[menu] all characters can be picked: %s\n", g_win.active ? "on (MULTIPLAYER only)" : "off");
    }

    void OnRunLoad()
    {
        if (!g_win.OnRunLoad()) return;
        g_active.store(false);
        TO1_LOG("[menu] all characters can be picked: off (the run loads)\n");
    }

    bool Active()
    {
        return g_active.load(std::memory_order_relaxed);
    }

    uint64_t StatValue(uint64_t key, uint64_t value)
    {
        if (t_real || !g_active.load(std::memory_order_relaxed)) return value;
        return static_cast<uint64_t>(OverrideStatValue(true, key, static_cast<int64_t>(value)));
    }

    namespace {
        // 1 unlocked, 0 locked, -1 no answer (bad id or missing native).
        int ReadUnlock(int charId)
        {
            if (charId < 0 || charId >= kChars) return -1;
            t_real = true;
            const uint64_t v = DC::Call<"stat-value?">(kUnlockStat[charId]);
            t_real = false;
            return v == ~0ull ? -1 : (v != 0 ? 1 : 0);
        }
    }

    bool RealUnlocked(int charId)
    {
        return ReadUnlock(charId) == 1;   // no answer reads as locked: fails safe (latches no-save)
    }

    bool RefuseLoad(int32_t pending, bool daily)   // daily
    {
        return !Active() && RefuseLoad(false, pending, ReadUnlock(pending) != 0, daily);   // no answer never blocks a load
    }
}
