// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
// offline tests for the borrowed-character run gate (coop/nrgate.hpp).
// Build and run: psychies\tests\run-tests.bat
#include <cstdint>
#include <cstdio>

#include "coop/nrgate.hpp"
#include "coop/nrunlock-logic.hpp"   // cross-header ids / keys
#include "coop/nrunlock.hpp"         // src/coop/nrunlock.cpp, linked with its game calls stubbed

#include <cstring>
#include <map>

static int g_pass = 0, g_fail = 0;
#define CHECK(cond) do { if (cond) ++g_pass; else { ++g_fail; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define RUN(fn) do { const int f0 = g_fail; fn(); std::printf("%-44s %s\n", #fn, g_fail == f0 ? "PASS" : "FAIL"); } while (0)

using namespace coop::nrgate;

static void CheatKeyOnlyWhenGated()
{
    CHECK(StatValue(kCheatModEverSid, 0, true) == 1);
    CHECK(StatValue(kCheatModEverSid, 0, false) == 0);
    CHECK(StatValue(kCheatModEverSid, 1, false) == 1);                    // a real cheat flag is never cleared
    CHECK(StatValue(0x925B8D868A8E67AEull, 0, true) == 0);                // Ellie's unlock key: untouched
    CHECK(StatValue(0x156C6E6645F702D4ull, 7, true) == 7);                // board stat: untouched
}

static void BorrowedOnlyForLockedRealIds()
{
    for (int ch = 0; ch < kCharacters; ++ch) {
        CHECK(IsBorrowed(ch, false));
        CHECK(!IsBorrowed(ch, true));
    }
    CHECK(!IsBorrowed(-1, false));                                        // unknown / no read
    CHECK(!IsBorrowed(12, false));                                        // the setter rejects >= 12
}

static void CheatWindow()
{
    CHECK(CheatOverride(true, false, true));                              // borrowed run, in the rogue world
    CHECK(CheatOverride(true, false, false));                             // borrowed latch outlives the run
    CHECK(CheatOverride(false, true, false));                             // setup window, menu world
    CHECK(!CheatOverride(false, true, true));                             // real-character run counts natively
    CHECK(!CheatOverride(false, false, true));
    CHECK(!CheatOverride(false, false, false));
}

// pin the hash constants the gate trusts (mutation test: a wrong key or id range passed every test).
// Unlock keys = player-selection-definitions.bin row +32 where row +0 = SID(name); menu ids = ss-player-selection-manager
// lambda 1D58 rogue-menu-set-player-character.
static uint64_t Fnv(const char* s) { uint64_t h = 0xCBF29CE484222325ull; for (; *s; ++s) h = (h ^ static_cast<uint8_t>(*s)) * 0x100000001B3ull; return h; }

static void B483KeysPinned()
{
    using coop::nrunlock::kUnlockStat;
    CHECK(Fnv("rogue-cheat-mod-ever-enabled") == kCheatModEverSid);
    CHECK(kCharacters == coop::nrunlock::kChars);                         // gate and override agree on the id range
    CHECK(IsBorrowed(11, false) && !IsBorrowed(11, true));               // bill (last id) is gated
    CHECK(coop::nrunlock::CharForUnlockStat(kCheatModEverSid) == -1);     // the cheat key is never an unlock key
    struct Row { const char* name; uint64_t unlock; };
    static const Row kRows[coop::nrunlock::kChars] = {                    // index = menu id
        { "ellie", 0x925B8D868A8E67AEull }, { "abby", 0x059C4DFF2F2E7FB7ull }, { "dina", 0x519CC128F7700657ull },
        { "joel", 0xBC31DFD5691EDB5Bull }, { "lev", 0x9EAD283F8073C278ull }, { "tommy", 0xFF4E4EF03747D6BDull },
        { "yara", 0x51F99839890D93D6ull }, { "jesse", 0xCD7447D1769C4975ull }, { "manny", 0x0159262B9B0DF312ull },
        { "mel", 0x97BE0B3F7D0416B5ull }, { "marlene", 0xC0DB7E770A2AC8F1ull }, { "bill", 0x91A3E81BF9C207F0ull },
    };
    for (int i = 0; i < coop::nrunlock::kChars; ++i) {
        CHECK(kUnlockStat[i] == kRows[i].unlock);
        CHECK(kUnlockStat[i] != Fnv(kRows[i].name));                     // the row's unlock stat, not its name id
    }
    CHECK(Fnv("mel") == 0x081D4519177948F1ull);                           // row +0 of the mel row above (file 0x860)
}

// src/coop/nrunlock.cpp itself (mutation test: none of these was caught by any test before; each mutant
// below now fails). Stubs: psychies/tests/nrunlock-stubs (DC::Call -> StubDcCall = the hooked stat-value? native).
static bool g_stubHooks = true, g_stubSaveReady = true, g_stubMissing = false;
static std::map<uint64_t, uint64_t> g_stubSave;                           // the save's real stat values
namespace coop {
    bool SaveBlockReady() { return g_stubSaveReady; }
    namespace nrgate { bool HooksOk() { return g_stubHooks; } }
}
uint64_t StubDcCall(const char* name, uint64_t key)
{
    if (std::strcmp(name, "stat-value?") != 0 || g_stubMissing) return ~0ull;   // DC::Call answer for a missing native
    return coop::nrunlock::StatValue(key, g_stubSave[key]);              // coop.cpp BoardStatRead applies it the same way
}

static void B486NrUnlockCpp()
{
    namespace nu = coop::nrunlock;
    for (int i = 0; i < nu::kChars; ++i) g_stubSave[nu::kUnlockStat[i]] = i < 2 ? 1 : 0;   // ellie + abby
    g_stubSave[nu::kUnlockStat[5]] = 1;                                   // + tommy
    // fails closed: no override without the trophy / skin-seen hooks or every save writer
    g_stubHooks = false; nu::Update(true, false); CHECK(!nu::Active()); nu::Update(false, false);
    g_stubHooks = true; g_stubSaveReady = false; nu::Update(true, false); CHECK(!nu::Active()); nu::Update(false, false);
    g_stubSaveReady = true;
    // setup window: scripts see borrowable rows unlocked; RealUnlocked still reads the save (t_real)
    nu::Update(true, false); CHECK(nu::Active());
    CHECK(StubDcCall("stat-value?", nu::kUnlockStat[9]) == 1);
    CHECK(!nu::RealUnlocked(9) && nu::RealUnlocked(5) && nu::RealUnlocked(0));
    CHECK(nu::StatValue(0x1234ull, 0) == 0 && nu::StatValue(nu::kUnlockStat[0], 0) == 0);
    CHECK(!nu::RefuseLoad(9, false));                                     // in the window: never refused
    // run commit: off (atomic too) and latched until the player exists
    nu::OnRunLoad(); CHECK(!nu::Active());
    nu::Update(true, false); CHECK(!nu::Active());
    CHECK(StubDcCall("stat-value?", nu::kUnlockStat[9]) == 0);
    CHECK(nu::RefuseLoad(9, false) && !nu::RefuseLoad(9, true) && !nu::RefuseLoad(5, false) && !nu::RefuseLoad(-1, false));
    nu::Update(true, true); CHECK(!nu::Active());
    nu::Update(false, false); CHECK(!nu::Active());
    // guest log 19:08:44 commit, run, 19:37:21 the host leaves the lobby (g_flow reset: reachedInRun false) while
    // the menu loads: mpmenu passes the flow as open the whole time, the window stays off until the return to MULTIPLAYER
    nu::Update(true, false); CHECK(nu::Active());
    nu::OnRunLoad();
    nu::Update(true, true, true); CHECK(!nu::Active());
    nu::Update(true, false, true); CHECK(!nu::Active());
    nu::Update(true, false, false); CHECK(!nu::Active());
    nu::Update(false, false); nu::Update(true, false); CHECK(nu::Active());   // next setup
    nu::Update(true, false, true); CHECK(!nu::Active());                    // a run reached without our own commit latches as well
    nu::Update(true, false, false); CHECK(!nu::Active());
    nu::Update(false, false); CHECK(!nu::Active());
    // stat-value? missing: reads locked for the borrowed latch (saves off), never refuses a load
    g_stubMissing = true;
    CHECK(!nu::RealUnlocked(5) && !nu::RealUnlocked(9));
    CHECK(!nu::RefuseLoad(9, false));
    g_stubMissing = false;
}

static void SaveSkipReasons()
{
    const auto says = [](const char* text, const char* part) { return std::strstr(text, part) != nullptr; };
    CHECK(says(SaveSkipText(true, false, true), "host's game"));
    CHECK(says(SaveSkipText(true, false, false), "restart the game"));    // a former guest's own run
    CHECK(!says(SaveSkipText(true, false, false), "host's game"));
    CHECK(says(SaveSkipText(true, true, true), "locked character"));
    for (int i = 0; i < 4; ++i) {                                         // outside No Return progress is lost: never "safe"
        CHECK(says(SaveSkipText(false, i & 1, i & 2), "restart the game"));
        CHECK(!says(SaveSkipText(false, i & 1, i & 2), "safe"));
    }
}

int main()
{
    RUN(CheatKeyOnlyWhenGated);
    RUN(BorrowedOnlyForLockedRealIds);
    RUN(CheatWindow);
    RUN(B483KeysPinned);
    RUN(B486NrUnlockCpp);
    RUN(SaveSkipReasons);
    std::printf("nrgate: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
