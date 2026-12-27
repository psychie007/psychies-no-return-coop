// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#pragma once

#include <cstdint>

// every No Return character is selectable while a run is set up from the MULTIPLAYER page.
// No game calls here, so the offline tests can run it (psychies/tests/test_nrlook.cpp B482NrUnlock).
//
// How the game decides "locked" (tlou-ii.exe 1.6.0, dc1/ss-rogue/*.bin):
//   Character rows = 'C95507A8468AB98E (player-selection-definitions.bin), row +32 = the unlock stat.
//   Every lock test on the page (ss-t2r-character-select: confirm 15790, actionAvailable EF00, rows 9360,
//   locked panel A948) is script 1A51DEBC246B434E(row+32) = (stat-value? id) != 0 (script-funcs.bin A20).
//   is-bonus-skin-unlocked? is only asked for skin / tab entries (+8, skin +48), never for a character row.
//   stat-value? body exe+1C5B850 has no direct C++ caller, so an override there reaches scripts only; it is
//   applied in the existing stat-value? hook (coop.cpp BoardStatRead) and only between setup and the run commit.
//   The unlock itself is 48F6C463B4B79871(name) = set-svar(row+32, 1) + the default skin's stat; never called by us.
namespace coop::nrunlock {

    constexpr int kChars = 12;

    // Index = menu id (ss-player-selection-manager 1D58 -> rogue-menu-set-player-character):
    // ellie 0, abby 1, dina 2, joel 3, lev 4, tommy 5, yara 6, jesse 7, manny 8, mel 9, marlene 10, bill 11.
    constexpr uint64_t kUnlockStat[kChars] = {
        0x925B8D868A8E67AEull, 0x059C4DFF2F2E7FB7ull, 0x519CC128F7700657ull, 0xBC31DFD5691EDB5Bull,
        0x9EAD283F8073C278ull, 0xFF4E4EF03747D6BDull, 0x51F99839890D93D6ull, 0xCD7447D1769C4975ull,
        0x0159262B9B0DF312ull, 0x97BE0B3F7D0416B5ull, 0xC0DB7E770A2AC8F1ull, 0x91A3E81BF9C207F0ull,
    };

    inline int CharForUnlockStat(uint64_t sid)
    {
        for (int i = 0; i < kChars; ++i)
            if (kUnlockStat[i] == sid) return i;
        return -1;
    }

    // Ellie and Abby are unlocked by ss-player-selection-manager's initialize every time; never borrowed.
    inline bool Borrowable(int id) { return id >= 2 && id < kChars; }

    // The answer stat-value? gives a script. Only the character rows change, only upward, only while active.
    inline int64_t OverrideStatValue(bool active, uint64_t sid, int64_t real)
    {
        return active && real == 0 && Borrowable(CharForUnlockStat(sid)) ? 1 : real;
    }

    // F3: a run load of a character that is really locked while the override is off (page left open across
    // the flag drop) is refused. pending = RogueRunInfo+0x1C (exe+4162CEC), the id PushNext(9) commits.
    // never a daily run (kind 2): its character is the game's pick (seed % 12 over all 12, no unlock
    // check: ss-player-selection-manager 2070 / C00) and the native page confirms it locked (confirm 15790 / EF00).
    inline bool RefuseLoad(bool active, int32_t pending, bool realUnlocked, bool daily = false)
    {
        return !active && !daily && pending >= 0 && pending < kChars && !realUnlocked;
    }

    // Window state. inFlow = the MULTIPLAYER setup flow (mpmenu g_inCoopFlow), inWorld = the player exists.
    // A run load (PushNext(9)) latches it off until the flow ends.
    // was "until the player exists": the run's later loads (Hideout <-> encounter, run -> menu) then
    // relied on mpmenu's g_flow.reachedInRun alone, and RefreshRole (g_flow = {}) clears that on a role flip
    // (host drops / invite accepted) -> override ON in those loads. Every return to setup ends the flow first.
    struct Window {
        bool loadLatch = false;
        bool active = false;

        // Returns true when active changed.
        // reachedRun latches too. mpmenu passed inFlow = (g_inCoopFlow && !reachedInRun), so entering the run itself
        // cleared the latch and the role flip at the run's end still turned it ON (guest log 19:37:21.042 - 19:37:25.899).
        bool Update(bool inFlow, bool inWorld, bool reachedRun = false)
        {
            if (!inFlow) loadLatch = false;   // was (!inFlow || inWorld)
            else if (reachedRun) loadLatch = true;
            return Set(inFlow && !inWorld && !loadLatch);
        }

        bool OnRunLoad()
        {
            loadLatch = true;
            return Set(false);
        }

        bool Set(bool a)
        {
            if (a == active) return false;
            active = a;
            return true;
        }
    };
}
