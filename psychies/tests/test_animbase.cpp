// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
// Offline tests for: DecideAnimBase (net/anim/anim-base.hpp). Build and run: psychies\tests\run-tests.bat
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "net/anim/anim-base.hpp"

static int g_pass = 0, g_fail = 0;
#define CHECK(cond) do { if (cond) ++g_pass; else { ++g_fail; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define RUN(fn) do { const int f0 = g_fail; fn(); std::printf("%-44s %s\n", #fn, g_fail == f0 ? "PASS" : "FAIL"); } while (0)

using A = AnimBaseAction;

static void AnimBaseBranches()
{
    // replay / execution stream owns the frame
    CHECK(DecideAnimBase(true, false, false, 0, 0, false, 0) == A::Hold);
    CHECK(DecideAnimBase(true, true, true, 100, 9999, false, 50) == A::Hold);
    // co-op enemy copy on its own rig
    CHECK(DecideAnimBase(false, true, false, 0, 0, false, 0) == A::Native);
    CHECK(DecideAnimBase(false, true, false, 100, 10, true, 50) == A::Native);
    // cross-rig copy: lists are refused at the rig gate, so no stamp and no last-good (the old A-pose)
    CHECK(DecideAnimBase(false, false, true, 0, 0, true, 0) == A::Native);
    CHECK(DecideAnimBase(false, false, true, 0, 0, false, 0) == A::Native);
    CHECK(DecideAnimBase(false, false, true, 100, 10, true, 0) == A::Native);
    // cross-rig respawn with a stale list latched on frame 0 before puppetSkel was learned
    CHECK(DecideAnimBase(false, false, true, 100, 10, true, 50) == A::Native);
    CHECK(DecideAnimBase(false, false, true, 100, 10, false, 50) == A::Native);
    // same rig, before the first accepted list (spawn window)
    CHECK(DecideAnimBase(false, false, false, 0, 0, true, 0) == A::Native);
    CHECK(DecideAnimBase(false, false, false, 0, 123456, false, 0) == A::Native);
    // same rig, stream alive but stuttering: hold last-good however long it takes
    CHECK(DecideAnimBase(false, false, false, 100, 200, true, 50) == A::Replay);
    CHECK(DecideAnimBase(false, false, false, 100, 5000, true, 50) == A::Replay);
    CHECK(DecideAnimBase(false, false, false, 100, kAnimStaleMs - 1, false, 50) == A::Replay);
    // dead slot, stale: release to native
    CHECK(DecideAnimBase(false, false, false, 100, kAnimStaleMs, false, 50) == A::Native);
    CHECK(DecideAnimBase(false, false, false, 100, 1501, false, 0) == A::Native);
    // the one fallback: same rig, a list was accepted, nothing ever replayed, not stale
    CHECK(DecideAnimBase(false, false, false, 100, 10, true, 0) == A::Bind);
    CHECK(DecideAnimBase(false, false, false, 100, 10, false, 0) == A::Bind);
}

static void AnimBaseRelease()
{
    CHECK(!IsAnimRelease(0, 99999, false));               // never accepted: not a release
    CHECK(!IsAnimRelease(100, kAnimStaleMs - 1, false));
    CHECK(IsAnimRelease(100, kAnimStaleMs, false));
    CHECK(!IsAnimRelease(100, 99999, true));              // slot alive: hold, do not release
}

// Bind is never returned when the copy is cross-rig, on its own rig, before its first list, or
// released: every case where the engine's own animation is available.
static void AnimBaseNeverBindWhenNativePossible()
{
    const long stamps[] = { 0, 1, 100 };
    const long ages[] = { 0, 10, kAnimStaleMs - 1, kAnimStaleMs, 100000 };
    const size_t lens[] = { 0, 1, 64 };
    int cases = 0, bad = 0;
    for (int rep = 0; rep < 2; ++rep)
        for (int own = 0; own < 2; ++own)
            for (int cross = 0; cross < 2; ++cross)
                for (long st : stamps)
                    for (long age : ages)
                        for (int alive = 0; alive < 2; ++alive)
                            for (size_t len : lens) {
                                const A a = DecideAnimBase(rep != 0, own != 0, cross != 0, st, age, alive != 0, len);
                                const bool nativePossible = own || cross || st == 0 || IsAnimRelease(st, age, alive != 0);
                                ++cases;
                                if (nativePossible && a == A::Bind) ++bad;
                                if (!rep && cross && a != A::Native) ++bad;      // cross-rig never replays stale rxLast
                                if (a == A::Bind && (rep || len > 0)) ++bad;    // a held / replayed frame never binds
                            }
    CHECK(cases == 2 * 2 * 2 * 3 * 5 * 2 * 3);
    CHECK(bad == 0);
}

int main()
{
    RUN(AnimBaseBranches);
    RUN(AnimBaseRelease);
    RUN(AnimBaseNeverBindWhenNativePossible);
    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
