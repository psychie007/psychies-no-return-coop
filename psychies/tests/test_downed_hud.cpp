// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
// Offline tests for src/coop/downed-hud-logic.hpp: the DOWNED text, the groans, the seconds in the menu.
// Build and run: psychies\tests\run-tests.bat (or: cl /nologo /std:c++20 /EHsc /W4 /Isrc psychies\tests\test_downed_hud.cpp)
#include <cmath>
#include <cstdio>
#include <cstring>

#include "coop/downed-hud-logic.hpp"
#include "coop/downed-rules.hpp"

static int g_pass = 0, g_fail = 0;
#define CHECK(c) do { if (c) ++g_pass; else { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

using namespace coop::downed::ui;

static bool Near(float a, float b) { return std::fabs(a - b) < 1e-4f; }

int main()
{
    CHECK(BleedSecs(14.2f) == 15 && BleedSecs(1.0f) == 1 && BleedSecs(0.0f) == 0 && BleedSecs(-2.0f) == 0);

    char t[24] = "x";
    CHECK(!TagText(t, sizeof t, false, 9.3f, 0.5f) && !strcmp(t, "x"));             // up / dead: no line
    CHECK(TagText(t, sizeof t, true, 9.3f, 0.0f) && !strcmp(t, "DOWNED 10s"));
    CHECK(TagText(t, sizeof t, true, 9.3f, 0.6f) && !strcmp(t, "REVIVING 60% (10s)"));    // a hold wins over the timer; the time stands still beside it
    CHECK(TagText(t, sizeof t, true, 9.3f, 1.7f) && !strcmp(t, "REVIVING 100% (10s)"));   // clamped
    CHECK(TagText(t, sizeof t, true, 6553.5f, 1.0f) && !strcmp(t, "REVIVING 100% (6554s)"));   // the longest line fits downed-ui.cpp's 24 B tag
    CHECK(TagText(t, sizeof t, true, 0.0f, 0.0f) && !strcmp(t, "DOWNED 0s"));

    {   // CO-OP OPTIONS > DOWNED prints the first bleed-out as the countdown shows it
        using namespace coop::downed;
        const int want[3][5] = { { 0, 20, 30, 45, 60 }, { 0, 16, 24, 36, 48 }, { 0, 14, 20, 30, 40 } };
        uint8_t s = 0;
        for (int i = 0; i < 5; ++i, s = NextBleed(s))
            for (int d = 0; d < 3; ++d) {
                Victim v;
                v.GoDown(RulesFor(s, static_cast<uint8_t>(d)));
                CHECK(BleedSecs(RulesFor(s, static_cast<uint8_t>(d)).bleed) == want[d][i] && Fill(true, v, {}).secondsLeft == want[d][i]);
            }
        CHECK(s == 0);
    }

    VoxCadence c;
    CHECK(!VoxDue(c, 0.0f, 0) && !VoxDue(c, 2.5f, 0) && VoxDue(c, 2.6f, 0));          // the first line at 2.6 s, whatever number comes later
    VoxAfter(c, false, 2.6f, 4999);
    CHECK(Near(c.next, 2.6f + 6.0f + 4.999f) && !VoxDue(c, 13.5f, 0) && VoxDue(c, 13.6f, 0));   // then every 6-11 s
    VoxAfter(c, true, 13.6f, 4999);
    CHECK(Near(c.next, 14.3f));                                                        // busy: 0.7 s
    c = {};
    CHECK(!VoxDue(c, 9.0f, 1999) && Near(c.next, 9.0f + 2.6f + 1.999f));               // a new down waits again

    using coop::callouts::Hash;
    for (unsigned turn = 0; turn < 2; ++turn) {
        CHECK(VoxLine(Hash("tommy"), turn) == kVoxBreathHurt && VoxLine(Hash("joel"), turn) == kVoxBreathHurt);
        CHECK(VoxLine(Hash("bill"), turn) == kVoxBleedOut && VoxLine(Hash("marlene"), turn) == kVoxBleedOut);
        for (const uint64_t voice : { Hash("ellie"), uint64_t{0} })                    // 0: the voice is not known yet
            CHECK(VoxLine(voice, turn) == (turn ? kVoxBreathHurt : kVoxBleedOut));
    }

    std::printf("downed hud tests: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
