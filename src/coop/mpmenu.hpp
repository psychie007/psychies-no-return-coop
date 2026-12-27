// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#pragma once

#include <cstdint>

// Psychies No Return Co-op: the MULTIPLAYER row on the main menu and the MULTIPLAYER page.
//
// Main menu (menu/page-game-select): one of its unused, hidden buttons becomes MULTIPLAYER and is
// moved right after STORY. Selecting it opens the game's No Return page (menu/page-rogue) the
// way NO RETURN does, dressed as the MULTIPLAYER page: title MULTIPLAYER, rows START / INVITE /
// CREDITS, the lobby (count and names). Opening the page opens our Steam lobby; going back to the
// main menu leaves it. A friend who joins our lobby lands on their own MULTIPLAYER page.
// Presses: the two pages' press handlers are hooked (main menu 0xFE0E90, No Return 0xFD8180);
// everything that is not ours goes to the game unchanged.
namespace coop::mpmenu {
    void Install();                  // once: checks the game build and hooks the press handlers
    void Tick(uint64_t nowMs);       // every frame, on the game thread
    bool PageOpen();                 // our MULTIPLAYER page is up (or under a page it opened)
    // Guest took the host's difficulty START. Stores nothing (the caller latched the seed);
    // applies that difficulty with the page push suppressed and unlocks START.
    // It does not push a page: Tick opens character select once the MULTIPLAYER page can take it.
    // A second START while character select is up updates the run and drops a hold.
    void OnGuestStart(uint32_t startId, uint32_t seed, uint8_t difficulty);
    // initial state of the MULTIPLAYER "SHARED HIDEOUT" toggle (host, default true)
    void SetSharedHideoutDefault(bool on);
    // true while the active No Return run kind global (exe+4144614) is Daily Run (2), so solo CO-OP DIFFICULTY
    // does not alter Daily Run leaderboards.
    bool IsDailyRun();
    bool InCoopFlow();               // this run / setup was started from the MULTIPLAYER menu
    bool OwnRun();                   // it was started from the game's own menu
    void Banner(const char* msg);    // short message at the bottom of any menu page
}
