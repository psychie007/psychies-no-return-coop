// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#pragma once

#include <cstdint>

// progression / achievement gate for a run played with a character this PC's save has NOT unlocked
// ("borrowed" through the MULTIPLAYER flow's unlock override, nrunlock).
//  - From the run commit (PushNextPageForNewRunFlow(9)) the run is latched as borrowed until the game restarts:
//    saves are blocked (coop.cpp save block), Steam / PS trophies are not queued (exe+106FF90), and scripts read
//    'rogue-cheat-mod-ever-enabled as 1, the game's own switch that stops trials, unlocks and No Return trophy stats.
//    The run's stats stay in memory only, so the latch never clears in-process (a later poll would award them).
//  - Trophies are also not queued while a guest is in the host's run (coop::SavesBlocked).
//  - While the unlock override is active, mark-no-return-skin-seen does nothing (a "seen" bit in the unlock object).
// No game calls in this header, so the offline tests can run it.
namespace coop::nrgate {

    inline constexpr uint64_t kCheatModEverSid = 0x0717D3E40B3B4981ull;   // 'rogue-cheat-mod-ever-enabled
    inline constexpr int kCharacters = 12;                                // rogue-menu-set-player-character accepts 0..11

    // stat-value? answer. Only the cheat key changes, and only while the override is on.
    inline uint64_t StatValue(uint64_t key, uint64_t value, bool cheatOverride)
    {
        return (cheatOverride && key == kCheatModEverSid) ? 1ull : value;
    }

    // A committed character is borrowed when it is a real character id and this save has not unlocked it.
    inline bool IsBorrowed(int ch, bool reallyUnlocked) { return ch >= 0 && ch < kCharacters && !reallyUnlocked; }

    // Cheat override: the whole borrowed run (latched), and the setup window while the unlock override is on
    // outside the rogue world (no trial may spawn from a condition that only looks true).
    inline bool CheatOverride(bool borrowedRun, bool unlockActive, bool inNoReturn)
    {
        return borrowedRun || (unlockActive && !inNoReturn);
    }

    // What a skipped save tells the player. The last case is a former guest's own run.
    inline const char* SaveSkipText(bool inNoReturn, bool borrowedRun, bool inHostsRun)
    {
        return !inNoReturn ? "Save skipped - restart the game to save again"
            : borrowedRun ? "Save skipped - locked character run, your own save is safe"
            : inHostsRun ? "Save skipped - you are in the host's game, your own save is safe"
            : "Save skipped - saving and trophies stay off until you restart the game";
    }

    void Install();                                  // trophy-queue + skin-seen hooks (game 1.6.0 prologues checked)
    void NoteRunCharacter(int ch, bool daily, const char* where); // game thread: latch when ch is borrowed
    bool BorrowedRun();                              // one-way until the game restarts
    bool HooksOk();                                  // trophy + skin-seen hooks installed (else no borrowed characters)
    bool CheatOverrideOn();                          // read by the stat-value? hook (any thread)
    void Tick(bool inNoReturn);                      // game thread, every frame
}
