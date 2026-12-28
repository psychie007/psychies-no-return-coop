// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
// Offline tests for: coop/nrlook.hpp (LookAssetList, ActorFilter) and (PartnerLookGate). Build and run: psychies\tests\run-tests.bat
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "coop/nrlook.hpp"
#include "coop/combat-pose-logic.hpp"
#include "coop/backpack-logic.hpp"
#include "coop/aggro-logic.hpp"
#include "coop/world-order.hpp"
#include "coop/lootlist.hpp"
#include "coop/presence-logic.hpp"
#include "coop/coopdiff-logic.hpp"      // solo + co-op difficulty cap-breaking
#include "coop/score-logic.hpp"
#include "coop/victim-hold-logic.hpp"
#include "coop/nrunlock-logic.hpp"
#include <cmath>
#include <limits>
#include <string>

static int g_pass = 0, g_fail = 0;
#define CHECK(cond) do { if (cond) ++g_pass; else { ++g_fail; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define RUN(fn) do { const int f0 = g_fail; fn(); std::printf("%-44s %s\n", #fn, g_fail == f0 ? "PASS" : "FAIL"); } while (0)

using namespace coop::nrlook;

// partner flashlight on the copy -- spawn once, edges only, never 'turn-off a light never spawned
static void B442CopyFlashlight()
{
    using namespace coop::nrlook;
    uint8_t st = 0;
    CHECK(DecideCopyFlashlight(false, st) == 0);                              // off at spawn: nothing sent
    CHECK(DecideCopyFlashlight(false, st) == 0);
    CHECK(DecideCopyFlashlight(true, st) == (kCopyFlashSpawn | kCopyFlashOn)); // first on: spawn + on
    CHECK(DecideCopyFlashlight(true, st) == 0);                               // held on: nothing
    CHECK(DecideCopyFlashlight(false, st) == kCopyFlashOff);                  // off edge
    CHECK(DecideCopyFlashlight(false, st) == 0);
    CHECK(DecideCopyFlashlight(true, st) == kCopyFlashOn);                    // on again: no second spawn
    uint8_t st2 = 0;                                                          // new copy (respawn): spawn again
    CHECK(DecideCopyFlashlight(true, st2) == (kCopyFlashSpawn | kCopyFlashOn));
    float f[3];
    CopyFlashlightDir(0.0f, 0.0f, 0.0f, 1.0f, f);                             // identity camera looks down +Z
    CHECK(f[0] == 0.0f && f[1] == 0.0f && f[2] == 1.0f);
    CopyFlashlightDir(0.0f, 0.70710678f, 0.0f, 0.70710678f, f);               // 90 deg yaw: +X
    CHECK(f[0] > 0.999f && std::fabs(f[2]) < 1e-4f);
}

static void BuddyLookPolling()
{
    BuddyLookGate gate;
    CHECK(gate.Step(1, 100, 100) == BuddyLookPoll::Queue);
    CHECK(gate.Step(1, 100, 116) == BuddyLookPoll::Wait);
    CHECK(gate.Step(1, 100, 150) == BuddyLookPoll::Check);
    CHECK(gate.Step(1, 100, 1100) == BuddyLookPoll::Queue);
    CHECK(gate.Step(2, 100, 1101) == BuddyLookPoll::Queue);
    CHECK(gate.Step(2, 1102, 1102) == BuddyLookPoll::Queue);
    const uint64_t end = 1102 + kPartnerLookTimeoutMs;
    CHECK(gate.Step(2, 1102, end - 10) == BuddyLookPoll::Queue);
    CHECK(gate.Step(2, 1102, end) == BuddyLookPoll::Check);
    CHECK(gate.Step(2, 1102, end + 1) == BuddyLookPoll::Wait);
}

static void AssetListDedupAndCap()
{
    LookAssetList l;
    CHECK(!l.Add(nullptr));
    CHECK(!l.Add(""));
    CHECK(!l.Add("bad space"));
    CHECK(!l.Add("bad\nline"));
    CHECK(l.Add("ellie-skel"));
    CHECK(!l.Add("ellie-skel"));   // duplicate rejected
    CHECK(l.Contains("ellie-skel"));
    CHECK(!l.Contains("abby-skel"));
    CHECK(l.count == 1 && !l.overflow);
    CHECK(l.Complete());
    l.incomplete = true;
    CHECK(!l.Complete());
    l.incomplete = false;

    // Reject name >= kNameCap
    char longName[LookAssetList::kNameCap + 4];
    std::memset(longName, 'a', sizeof(longName) - 1);
    longName[sizeof(longName) - 1] = 0;
    CHECK(!l.Add(longName));

    // Fill to kMaxAssets
    for (int i = 1; i < LookAssetList::kMaxAssets; ++i) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "actor-%02d", i);
        CHECK(l.Add(buf));
    }
    CHECK(l.count == LookAssetList::kMaxAssets && !l.overflow);
    CHECK(!l.Add("one-too-many"));
    CHECK(l.overflow);
    CHECK(!l.Complete());
    l.Clear();
    CHECK(l.count == 0 && !l.overflow && l.skel[0] == 0);
    CHECK(!l.Complete() && !l.incomplete);
}

static void RetailActorFilterParse()
{
    ActorFilter f;
    const char* sample =
        "  ellie-skel  \r\n"
        "\r\n"
        "\tabby-skel\t\n"
        "manny-player-skel\r\n"
        "   \n"
        "joel-player-skel";
    f.ParseText(sample, std::strlen(sample));
    CHECK(f.loaded);
    CHECK(f.valid.size() == 4);
    CHECK(f.Has("ellie-skel"));
    CHECK(f.Has("abby-skel"));
    CHECK(f.Has("manny-player-skel"));
    CHECK(f.Has("joel-player-skel"));
    CHECK(!f.Has("nonexistent"));
    CHECK(!f.Has(""));
    CHECK(!f.Has(nullptr));

    f.ParseText(nullptr, 0);
    CHECK(f.loaded && f.valid.empty());
}

// WI2: the 2-PC partner look gate.
static void PartnerLookGateRules()
{
    constexpr uint64_t kEllie = 0x1111222233334444ull, kAbby = 0x5555666677778888ull;
    using A = PartnerLookAction;
    using S = PartnerLookState;

    // Wait -> Ready: first poll starts Loading, still streaming waits, all resident -> real look
    {
        PartnerLookGate g;
        CHECK(g.state == S::Idle);
        CHECK(g.Step(kEllie, 2, 18, true, 1000) == A::Wait);
        CHECK(g.state == S::Loading && g.sid == kEllie && g.startMs == 1000);
        CHECK(g.Step(kEllie, 10, 18, true, 1250) == A::Wait);
        CHECK(g.Step(kEllie, 17, 18, true, 4999) == A::Wait);     // 3999 ms: still inside 4000
        CHECK(g.state == S::Loading);
        CHECK(g.Step(kEllie, 18, 18, true, 5000) == A::UseRealLook);   // resident wins on the timeout tick
        CHECK(g.state == S::Ready);
    }
    // already resident on the first poll -> real look at once, never Loading
    {
        PartnerLookGate g;
        CHECK(g.Step(kEllie, 18, 18, true, 500) == A::UseRealLook);
        CHECK(g.state == S::Ready);
    }
    // Wait -> timeout Fallback, and Fallback is sticky while still not resident
    {
        PartnerLookGate g;
        CHECK(g.Step(kEllie, 2, 18, true, 1000) == A::Wait);
        CHECK(g.Step(kEllie, 9, 18, true, 4999) == A::Wait);
        CHECK(g.Step(kEllie, 9, 18, true, 5000) == A::FallbackLev);   // exactly kPartnerLookTimeoutMs
        CHECK(g.state == S::Fallback);
        CHECK(g.Step(kEllie, 9, 18, true, 9000) == A::FallbackLev);   // no second wait
        CHECK(g.Step(kEllie, 17, 18, true, 20000) == A::FallbackLev);
        // ...but once it is fully resident later, the next spawn uses it
        CHECK(g.Step(kEllie, 18, 18, true, 30000) == A::UseRealLook);
        CHECK(g.state == S::Ready);
    }
    // custom timeout argument
    {
        PartnerLookGate g;
        CHECK(g.Step(kEllie, 0, 18, true, 0, 100) == A::Wait);
        CHECK(g.Step(kEllie, 0, 18, true, 99, 100) == A::Wait);
        CHECK(g.Step(kEllie, 0, 18, true, 100, 100) == A::FallbackLev);
    }
    // empty actor97 filter / no level manager -> Fallback, even when "resident"
    {
        PartnerLookGate g;
        CHECK(g.Step(kEllie, 18, 18, false, 0) == A::FallbackLev);
        CHECK(g.state == S::Fallback);
        CHECK(g.Step(kEllie, 0, 18, false, 100) == A::FallbackLev);
    }
    // lookSid == 0 -> Fallback
    {
        PartnerLookGate g;
        CHECK(g.Step(0, 18, 18, true, 0) == A::FallbackLev);
        CHECK(g.Step(0, 0, 0, true, 10) == A::FallbackLev);
        CHECK(g.state == S::Fallback && g.sid == 0);
    }
    // total <= 0 (Look2 walk found nothing) -> Fallback
    {
        PartnerLookGate g;
        CHECK(g.Step(kEllie, 0, 0, true, 0) == A::FallbackLev);
        CHECK(g.Step(kEllie, 0, -1, true, 0) == A::FallbackLev);
        CHECK(g.Step(kEllie, 5, 0, true, 0) == A::FallbackLev);
    }
    // look change resets state and timer
    {
        PartnerLookGate g;
        CHECK(g.Step(kEllie, 2, 18, true, 1000) == A::Wait);
        CHECK(g.Step(kEllie, 2, 18, true, 4500) == A::Wait);           // 3500 ms into Ellie
        CHECK(g.Step(kAbby, 1, 20, true, 4600) == A::Wait);            // new look: fresh 4 s
        CHECK(g.sid == kAbby && g.startMs == 4600 && g.state == S::Loading);
        CHECK(g.Step(kAbby, 1, 20, true, 8599) == A::Wait);
        CHECK(g.Step(kAbby, 1, 20, true, 8600) == A::FallbackLev);
        // a timed-out look changing to another look waits again
        CHECK(g.Step(kEllie, 3, 18, true, 9000) == A::Wait);
        CHECK(g.state == S::Loading && g.startMs == 9000);
        // Ready look changing -> the new one is judged on its own
        CHECK(g.Step(kEllie, 18, 18, true, 9100) == A::UseRealLook);
        CHECK(g.Step(kAbby, 20, 20, true, 9200) == A::UseRealLook);
        CHECK(g.sid == kAbby && g.state == S::Ready);
    }
    // Ready stays Ready until unloaded; unloaded -> Loading again with a fresh timer
    {
        PartnerLookGate g;
        CHECK(g.Step(kEllie, 18, 18, true, 0) == A::UseRealLook);
        CHECK(g.Step(kEllie, 18, 18, true, 60000) == A::UseRealLook);
        CHECK(g.Step(kEllie, 18, 18, true, 600000) == A::UseRealLook);
        CHECK(g.state == S::Ready);
        CHECK(g.Step(kEllie, 12, 18, true, 700000) == A::Wait);         // level change unloaded some
        CHECK(g.state == S::Loading && g.startMs == 700000);
        CHECK(g.Step(kEllie, 18, 18, true, 700750) == A::UseRealLook);
    }
    // Reset
    {
        PartnerLookGate g;
        CHECK(g.Step(kEllie, 2, 18, true, 1000) == A::Wait);
        g.Reset();
        CHECK(g.state == S::Idle && g.sid == 0 && g.startMs == 0);
        CHECK(g.Step(kEllie, 2, 18, true, 50000) == A::Wait);
        CHECK(g.startMs == 50000);
        CHECK(g.Step(kEllie, 2, 18, true, 54000) == A::FallbackLev);
        g.Reset();   // hub transition retries the same look after a timeout
        CHECK(g.Step(kEllie, 2, 18, true, 55000) == A::Wait && g.startMs == 55000);
    }
    CHECK(kPartnerLookTimeoutMs == 4000);
    CHECK(std::strcmp(PartnerLookActionName(A::Wait), "still loading") == 0);
    CHECK(std::strcmp(PartnerLookActionName(A::UseRealLook), "shown") == 0);
    CHECK(std::strcmp(PartnerLookActionName(A::FallbackLev), "not loaded in time, the level's own body is shown") == 0);
}

// an actor's "-skel" cloth companion rides along when the retail list has it
static void CompanionSkel()
{
    ActorFilter f;
    const char kList[] = "ellie-jacket-cloth\nellie-jacket-cloth-skel\nellie-strand-hair-cloth\nellie-strand-hair-cloth-skel\n"
                         "abby-braid-cloth\nellie-backpack-zip-cloth-skel\nellie-backpack-zip-cloth-skel-skel\n";
    f.ParseText(kList, sizeof kList - 1);
    LookAssetList l;
    AddActorWithCompanionSkel(f, l, "ellie-jacket-cloth");
    CHECK(l.count == 2 && std::strcmp(l.names[0], "ellie-jacket-cloth") == 0 && std::strcmp(l.names[1], "ellie-jacket-cloth-skel") == 0);
    AddActorWithCompanionSkel(f, l, "ellie-strand-hair-cloth");
    CHECK(l.count == 4 && l.Contains("ellie-strand-hair-cloth-skel"));
    AddActorWithCompanionSkel(f, l, "abby-braid-cloth");                 // no abby-braid-cloth-skel in this list
    CHECK(l.count == 5 && !l.Contains("abby-braid-cloth-skel"));
    AddActorWithCompanionSkel(f, l, "ellie-backpack-zip-cloth-skel");    // already a skel: never "-skel-skel"
    CHECK(l.count == 6 && !l.Contains("ellie-backpack-zip-cloth-skel-skel"));
    AddActorWithCompanionSkel(f, l, "ellie-jacket-cloth");               // dedup: nothing new
    AddActorWithCompanionSkel(f, l, "ellie-jacket-cloth-skel");
    CHECK(l.count == 6);
    AddActorWithCompanionSkel(f, l, "");
    AddActorWithCompanionSkel(f, l, nullptr);
    CHECK(l.count == 6);
    // name cap: a 90-char name gets its 95-char skel, a 91-char name cannot (91 + 5 >= kNameCap = 96)
    const std::string n90(90, 'a'), n91(91, 'b');
    const std::string kCap = n90 + "\n" + n90 + "-skel\n" + n91 + "\n" + n91 + "-skel\n";
    ActorFilter g;
    g.ParseText(kCap.data(), kCap.size());
    CHECK(g.Has((n90 + "-skel").c_str()) && !g.Has((n91 + "-skel").c_str()));   // the parser drops 96+ char lines too
    LookAssetList m;
    AddActorWithCompanionSkel(g, m, n90.c_str());
    CHECK(m.count == 2 && m.Contains((n90 + "-skel").c_str()));
    AddActorWithCompanionSkel(g, m, n91.c_str());
    CHECK(m.count == 3 && m.Contains(n91.c_str()));
    // list cap: the actor takes the last slot, its skel overflows
    LookAssetList full;
    for (int i = 0; i < LookAssetList::kMaxAssets - 1; ++i) full.Add(("x" + std::to_string(i)).c_str());
    AddActorWithCompanionSkel(f, full, "ellie-jacket-cloth");
    CHECK(full.count == LookAssetList::kMaxAssets && full.Contains("ellie-jacket-cloth") && !full.Contains("ellie-jacket-cloth-skel") && full.overflow);
}

// a combat stream drives the locator only after a pose landed; 10 rig skips with none landed = other rig
static void CombatPoseRules()
{
    CHECK(!coop::ShouldDriveCombatLocator(0));
    CHECK(coop::ShouldDriveCombatLocator(1) && coop::ShouldDriveCombatLocator(500));
    CHECK(!coop::ShouldRejectCombatRigMismatch(0, 0));
    CHECK(!coop::ShouldRejectCombatRigMismatch(0, 9));
    CHECK(coop::ShouldRejectCombatRigMismatch(0, 10));
    CHECK(coop::ShouldRejectCombatRigMismatch(0, 1000));
    CHECK(!coop::ShouldRejectCombatRigMismatch(1, 100));
    CHECK(!coop::ShouldRejectCombatRigMismatch(50, 10));
    CHECK(coop::kCombatRigMismatchSkips == 10);
}

// the death / execution victim stream ends once the streamed pose holds still
static void B441DeathPoseStill()
{
    const float h = 0.70710678f;
    float a[2][4] = { { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, h, 0.0f, h } };
    float b[2][4];
    std::memcpy(b, a, sizeof a);
    const float t0[3] = { 0.0f, 1.0f, 0.0f }, p[3] = { 5.0f, 0.0f, 5.0f };
    CHECK(coop::PoseHeldStill(a, b, 2, t0, t0, p, p));
    CHECK(!coop::PoseHeldStill(a, b, 0, t0, t0, p, p));                    // nothing captured
    for (int j = 0; j < 2; ++j) for (int c = 0; c < 4; ++c) b[j][c] = -a[j][c];
    CHECK(coop::PoseHeldStill(a, b, 2, t0, t0, p, p));                     // -q is the same turn
    const float d1 = 0.5f * 3.14159265f / 180.0f, d2 = 1.0f * 3.14159265f / 180.0f;   // half angles of 1 and 2 deg
    float c1[2][4] = { { 0.0f, std::sin(d1), 0.0f, std::cos(d1) }, { 0.0f, h, 0.0f, h } };
    float c2[2][4] = { { 0.0f, std::sin(d2), 0.0f, std::cos(d2) }, { 0.0f, h, 0.0f, h } };
    CHECK(coop::PoseHeldStill(a, c1, 2, t0, t0, p, p));                    // a 1 deg turn is still
    CHECK(!coop::PoseHeldStill(a, c2, 2, t0, t0, p, p));                   // a 2 deg turn moves
    const float t0m[3] = { 0.0f, 1.02f, 0.0f }, pm[3] = { 5.0f, 0.0f, 5.015f };
    CHECK(!coop::PoseHeldStill(a, a, 2, t0, t0m, p, p));                   // root moved 2 cm
    CHECK(!coop::PoseHeldStill(a, a, 2, t0, t0, p, pm));                   // locator moved 1.5 cm
}

// Hideout spawn waits while the partner still reports encounter coordinates
static void HubSpawnDistance()
{
    const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
    const float hub[3] = { 10.0f, 2.0f, -30.0f };
    const float near1[3] = { 40.0f, 2.0f, -30.0f };          // 30 m
    const float edge[3] = { 60.0f, 2.0f, -30.0f };           // exactly 50 m
    const float far1[3] = { 10.0f, 2.0f, -80.5f };           // 50.5 m
    const float enc[3] = { 812.0f, -14.0f, 1240.0f };        // an encounter far away
    const float zero[3] = { 0.0f, 0.0f, 0.0f };
    const float tiny[3] = { 0.0005f, -0.0005f, 0.0f };       // still the sentinel
    const float nanR[3] = { nan, 2.0f, -30.0f };
    const float infR[3] = { 10.0f, inf, -30.0f };
    const float nanL[3] = { nan, nan, nan };
    CHECK(coop::PartnerCoordsNearHub(hub, hub));
    CHECK(coop::PartnerCoordsNearHub(hub, near1));
    CHECK(coop::PartnerCoordsNearHub(hub, edge));
    CHECK(!coop::PartnerCoordsNearHub(hub, far1));
    CHECK(!coop::PartnerCoordsNearHub(hub, enc));
    CHECK(coop::PartnerCoordsNearHub(hub, zero));
    CHECK(coop::PartnerCoordsNearHub(hub, tiny));
    CHECK(coop::PartnerCoordsNearHub(nanL, enc));
    CHECK(!coop::PartnerCoordsNearHub(hub, nanR));
    CHECK(!coop::PartnerCoordsNearHub(hub, infR));
    CHECK(coop::PartnerCoordsNearHub(hub, far1, 60.0f));      // custom radius
    CHECK(coop::kHubSpawnMaxDist == 50.0f);
}

// CoopCombatPose transforms used as follower targets
static void CombatPoseTransform()
{
    const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
    const float pos[3] = { 812.0f, -14.0f, 1240.0f };
    const float unit[4] = { 0.0f, 0.38268343f, 0.0f, 0.92387953f };      // 45 deg yaw
    const float ident[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
    CHECK(coop::CombatPoseHasValidTransform(pos, unit));
    CHECK(coop::CombatPoseHasValidTransform(pos, ident));
    const float nanP[3] = { nan, 0.0f, 0.0f }, infP[3] = { 0.0f, 0.0f, -inf };
    CHECK(!coop::CombatPoseHasValidTransform(nanP, unit));
    CHECK(!coop::CombatPoseHasValidTransform(infP, unit));
    const float nanQ[4] = { 0.0f, nan, 0.0f, 1.0f }, infQ[4] = { 0.0f, 0.0f, 0.0f, inf };
    CHECK(!coop::CombatPoseHasValidTransform(pos, nanQ));
    CHECK(!coop::CombatPoseHasValidTransform(pos, infQ));
    const float zeroQ[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    CHECK(!coop::CombatPoseHasValidTransform(pos, zeroQ));
    const float bigQ[4] = { 1.0f, 1.0f, 0.0f, 0.0f };                    // len^2 = 2
    CHECK(!coop::CombatPoseHasValidTransform(pos, bigQ));
    const float lowEdge[4] = { 0.0f, 0.0f, 0.0f, 0.7072f };              // len^2 ~ 0.5001: kept
    const float lowOut[4] = { 0.0f, 0.0f, 0.0f, 0.7f };                  // len^2 = 0.49: dropped
    const float highEdge[4] = { 0.0f, 0.0f, 0.0f, 1.2247f };             // len^2 ~ 1.4999: kept
    CHECK(coop::CombatPoseHasValidTransform(pos, lowEdge));
    CHECK(!coop::CombatPoseHasValidTransform(pos, lowOut));
    CHECK(coop::CombatPoseHasValidTransform(pos, highEdge));
}

// follower guard, No Return melee stream choice, buddy flag clear
static void B43Rules()
{
    CHECK(!coop::ShouldGuardEnemyFollower(false, false));        // native locomotion: npc-move-to, no guard
    CHECK(coop::ShouldGuardEnemyFollower(true, false));          // combat-replayed
    CHECK(coop::ShouldGuardEnemyFollower(false, true));          // dog
    CHECK(coop::ShouldGuardEnemyFollower(true, true));

    CHECK(coop::ShouldSendLegacyMeleeAnim(false));               // Campaign: raw CoopEnemyAnim as before
    CHECK(!coop::ShouldSendLegacyMeleeAnim(true));               // No Return: combat pose only

    CHECK(coop::ClearBuddyFlagByte(0x00) == 0x00);
    CHECK(coop::ClearBuddyFlagByte(0x02) == 0x00);
    CHECK(coop::ClearBuddyFlagByte(0x0A) == 0x08);
    CHECK(coop::ClearBuddyFlagByte(0xFF) == 0xFD);
    CHECK(coop::ClearBuddyFlagByte(0xFD) == 0xFD);               // already clear: unchanged
    bool onlyBit1 = true;                                        // all 256 bytes: only bit 0x02 ever changes
    for (int b = 0; b < 256; ++b) {
        const uint8_t in = static_cast<uint8_t>(b), out = coop::ClearBuddyFlagByte(in);
        if ((out & 0x02) != 0 || (out | 0x02) != (in | 0x02)) onlyBit1 = false;
    }
    CHECK(onlyBit1);
}

// cross-variant enemy pose map. rig66 = names 0..65; rig69 = the same names with 3 extra joints inserted at
// 10, 30 and 50 (so every joint after an insert sits 1-3 indices later).
static const int kExtra[3] = { 10, 30, 50 };
static void MakeRigs(uint64_t* s66, uint64_t* s69)
{
    for (int i = 0; i < 66; ++i) s66[i] = 1000 + i;
    int d = 0, e = 0;
    for (int i = 0; i < 66; ++i) {
        while (e < 3 && d == kExtra[e]) { s69[d++] = 9000 + e; ++e; }
        s69[d++] = s66[i];
    }
}
static int Shifted(int i) { int d = i; for (int e : kExtra) if (d >= e) ++d; return d; }   // 66-rig joint i on the 69 rig

static void EnemyCrossRigMap()
{
    using coop::CombatPoseMap;
    static uint64_t s66[160], s69[160], other[160];
    MakeRigs(s66, s69);
    for (int i = 0; i < 160; ++i) other[i] = 777000 + i;
    CHECK(Shifted(9) == 9 && Shifted(10) == 11 && Shifted(29) == 31 && Shifted(48) == 51 && Shifted(65) == 68);
    CHECK(s69[Shifted(40)] == s66[40] && s69[10] == 9000 && s69[30] == 9001 && s69[50] == 9002);

    static coop::EnemyRigTable t;
    static CombatPoseMap m;
    // same count: Direct (unchanged fast path), table not needed
    CHECK(coop::PlanCombatPoseMap(t, 66, 0x74EE4562u, 66, s66, 0.9f, m) == CombatPoseMap::Direct);
    CHECK(m.mode == CombatPoseMap::Direct && m.srcCount == 66 && m.dstCount == 66);
    // unknown sender count: Reject, never raw index (66 -> 69 and 69 -> 66 alike)
    CHECK(coop::PlanCombatPoseMap(t, 66, 0x2696D0B4u, 69, s69, 1.0f, m) == CombatPoseMap::Reject);
    CHECK(coop::PlanCombatPoseMap(t, 69, 0x74EE4562u, 66, s66, 0.9f, m) == CombatPoseMap::Reject);
    CHECK(coop::PlanCombatPoseMap(t, 0, 0x74EE4562u, 66, s66, 0.9f, m) == CombatPoseMap::Reject);
    CHECK(coop::PlanCombatPoseMap(t, 161, 0x74EE4562u, 66, s66, 0.9f, m) == CombatPoseMap::Reject);
    // copy's segment table unreadable: the old live-run rule (Direct)
    CHECK(coop::PlanCombatPoseMap(t, 69, 0x74EE4562u, 0, nullptr, 0.0f, m) == CombatPoseMap::Direct);

    // Learn: first valid rig per count wins, version bumps only on an add
    CHECK(!t.Learn(0, 66, s66, 0.9f) && !t.Learn(0x74EE4562u, 0, s66, 0.9f) && !t.Learn(0x74EE4562u, 161, s66, 0.9f)
          && !t.Learn(0x74EE4562u, 66, nullptr, 0.9f));
    CHECK(t.count == 0 && t.version == 0);
    CHECK(t.Learn(0x74EE4562u, 66, s66, 0.90f));
    CHECK(!t.Learn(0x12345678u, 66, other, 0.5f));               // same count again: first wins
    CHECK(t.count == 1 && t.version == 1 && t.Find(66) && t.Find(66)->skelId == 0x74EE4562u && !t.Find(69));

    // 66 -> 69 right after the 66 rig is learned: Mapped, every joint on its shifted bone
    CHECK(coop::PlanCombatPoseMap(t, 66, 0x2696D0B4u, 69, s69, 0.99f, m) == CombatPoseMap::Mapped);
    bool shiftOk = true;
    for (int i = 0; i < 66; ++i) if (m.srcToDst[i] != Shifted(i)) shiftOk = false;
    CHECK(shiftOk);
    CHECK(m.matchedCount == 66 && m.maxDstJoint == 68 && m.dstT0Joint == 0 && m.srcSkelId == 0x74EE4562u && m.dstSkelId == 0x2696D0B4u);
    CHECK(std::fabs(m.rootYScale - 0.99f / 0.90f) < 1e-5f);

    // 69 -> 66: learn the 69 rig; the 3 extra joints have nowhere to go, the rest land unshifted
    CHECK(t.Learn(0x2696D0B4u, 69, s69, 0.99f) && t.version == 2);
    CHECK(coop::PlanCombatPoseMap(t, 69, 0x74EE4562u, 66, s66, 0.90f, m) == CombatPoseMap::Mapped);
    bool backOk = true;
    for (int i = 0; i < 66; ++i) if (m.srcToDst[Shifted(i)] != i) backOk = false;
    CHECK(backOk);
    CHECK(m.srcToDst[10] == -1 && m.srcToDst[30] == -1 && m.srcToDst[50] == -1);
    CHECK(m.matchedCount == 66 && m.maxDstJoint == 65 && m.dstT0Joint == 0 && m.srcCount == 69 && m.dstCount == 66);
    CHECK(std::fabs(m.rootYScale - 0.90f / 0.99f) < 1e-5f);
    // root scale clamps / unknown bind height
    CHECK(coop::PlanCombatPoseMap(t, 69, 0x74EE4562u, 66, s66, 0.0f, m) == CombatPoseMap::Mapped && m.rootYScale == 1.0f);

    // too few shared names (< 16): Reject
    static uint64_t few[66];
    for (int i = 0; i < 66; ++i) few[i] = i < 15 ? s69[i] : 555000 + i;
    CHECK(coop::PlanCombatPoseMap(t, 69, 0x11111111u, 66, few, 0.9f, m) == CombatPoseMap::Reject && m.matchedCount == 15);
    for (int i = 0; i < 66; ++i) few[i] = i < 16 ? s69[i] : 555000 + i;
    CHECK(coop::PlanCombatPoseMap(t, 69, 0x11111111u, 66, few, 0.9f, m) == CombatPoseMap::Mapped && m.matchedCount == 16);
    // a learned count with nothing in common: Reject
    CHECK(coop::PlanCombatPoseMap(t, 69, 0x22222222u, 70, other, 0.9f, m) == CombatPoseMap::Reject && m.matchedCount == 0);

    // the table holds 16 counts
    for (int c = 1; c <= 20; ++c) if (c != 66 && c != 69) t.Learn(0x30000000u + c, c, other, 0.9f);
    CHECK(t.count == coop::EnemyRigTable::kMax && !t.Learn(0x40000000u, 120, other, 0.9f));
    CHECK(std::strcmp(coop::CombatPoseModeName(CombatPoseMap::Direct), "direct") == 0
          && std::strcmp(coop::CombatPoseModeName(CombatPoseMap::Mapped), "mapped") == 0
          && std::strcmp(coop::CombatPoseModeName(CombatPoseMap::Reject), "reject") == 0);
}

// synced backpack take-off -- wire layout, look kind, packet / list validation, timeout, prop follow
static void B48AggroRules()
{
    using namespace coop::aggro;
    const AggroTarget H = AggroTarget::NativeHost, P = AggroTarget::Partner;
    const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
    auto mk = [](float dh, float dp, AggroTarget cur, float since = 10.0f) {
        AggroInput in; in.dHost = dh; in.dPartner = dp; in.partnerAlive = true; in.cur = cur; in.sinceLastSwapSec = since; return in;
    };
    // partner dead / NaN / inf: always the engine's own choice
    { AggroInput in = mk(20.0f, 2.0f, P); in.partnerAlive = false; CHECK(DecideAggroTarget(in) == H); }
    CHECK(DecideAggroTarget(mk(nan, 2.0f, P)) == H);
    CHECK(DecideAggroTarget(mk(20.0f, nan, P)) == H);
    CHECK(DecideAggroTarget(mk(inf, 2.0f, H)) == H);
    CHECK(DecideAggroTarget(mk(20.0f, -inf, H)) == H);
    // melee with the host: never yanked, either way
    { AggroInput in = mk(20.0f, 1.0f, H); in.inMeleeWithHost = true; CHECK(DecideAggroTarget(in) == H); }
    { AggroInput in = mk(1.0f, 20.0f, P); in.inMeleeWithHost = true; CHECK(DecideAggroTarget(in) == P); }
    // range cap: partner further than 32 m
    CHECK(DecideAggroTarget(mk(60.0f, 33.0f, H)) == H);
    CHECK(DecideAggroTarget(mk(60.0f, 33.0f, P)) == H);
    CHECK(DecideAggroTarget(mk(60.0f, 32.0f, P)) == P);
    // urgent peel ignores the cooldown
    CHECK(DecideAggroTarget(mk(10.0f, 4.0f, H, 0.1f)) == P);
    CHECK(DecideAggroTarget(mk(6.0f, 4.0f, H, 0.1f)) == H);      // 4 + 2.5 not < 6
    CHECK(DecideAggroTarget(mk(4.0f, 10.0f, P, 0.1f)) == H);
    CHECK(DecideAggroTarget(mk(4.0f, 6.0f, P, 0.1f)) == P);      // 4 + 2.5 not < 6
    CHECK(DecideAggroTarget(mk(10.0f, 5.0f, H, 0.1f)) == H);     // 5 m is not urgent: the cooldown holds
    // cooldown hold (< 2 s), released at 2 s
    CHECK(DecideAggroTarget(mk(20.0f, 8.0f, H, 1.99f)) == H);
    CHECK(DecideAggroTarget(mk(20.0f, 8.0f, H, 2.0f)) == P);
    CHECK(DecideAggroTarget(mk(8.0f, 20.0f, P, 1.0f)) == P);
    CHECK(DecideAggroTarget(mk(8.0f, 20.0f, P, 2.5f)) == H);
    CHECK(DecideAggroTarget(mk(4.0f, 10.0f, P, 0.5f)) == H);     // the < 4.5 m peel still ignores it
    // 2.5 m hysteresis both ways
    CHECK(DecideAggroTarget(mk(12.0f, 9.6f, H)) == H);           // 9.6 + 2.5 = 12.1
    {   // after a quick swap the big lead waits the settle time too (stalker 19:36:27.711), the peel does not
        AggroInput in = mk(7.7f, 14.8f, P, 2.5f); CHECK(DecideAggroTarget(in) == H);
        in.sinceQuickSwapSec = 2.5f; CHECK(DecideAggroTarget(in) == P);
        in.sinceLastSwapSec = kAggroSettleSec; CHECK(DecideAggroTarget(in) == H);
        in.sinceLastSwapSec = 2.5f; in.sinceQuickSwapSec = kAggroRingSec; CHECK(DecideAggroTarget(in) == H);
        in.sinceQuickSwapSec = 2.5f; in.dHost = 4.0f; CHECK(DecideAggroTarget(in) == H);
        AggroInput p = mk(15.8f, 6.1f, H, 2.0f); CHECK(DecideAggroTarget(p) == P); p.sinceQuickSwapSec = 2.0f; CHECK(DecideAggroTarget(p) == H);
    }
    CHECK(DecideAggroTarget(mk(12.0f, 9.4f, H)) == P);
    CHECK(DecideAggroTarget(mk(9.6f, 12.0f, P)) == P);
    CHECK(DecideAggroTarget(mk(9.4f, 12.0f, P)) == H);
    CHECK(DecideAggroTarget(mk(40.0f, 28.5f, H)) == H);          // swap only within 28 m
    CHECK(GuestMayLackIt(0.0f) && GuestMayLackIt(1.49f) && GuestMayLackIt(nan) && !GuestMayLackIt(kSpawnHoldSec) && !GuestMayLackIt(500.0f));
    CHECK(DecideAggroTarget(mk(40.0f, 27.5f, H)) == P);
    // a recent partner hit pulls 4 m
    { AggroInput in = mk(12.0f, 13.0f, H); CHECK(DecideAggroTarget(in) == H); in.partnerHitRecent = true; CHECK(DecideAggroTarget(in) == P); }
    { AggroInput in = mk(10.0f, 14.0f, P); in.partnerHitRecent = true; CHECK(DecideAggroTarget(in) == P);
      in.partnerHitRecent = false; CHECK(DecideAggroTarget(in) == H); }
    // a recent host hit pulls a client-run enemy back the same 4 m (and keeps a host one)
    { AggroInput in = mk(13.0f, 12.0f, P); CHECK(DecideAggroTarget(in) == P); in.hostHitRecent = true; CHECK(DecideAggroTarget(in) == H); }
    { AggroInput in = mk(14.0f, 10.0f, H); in.hostHitRecent = true; CHECK(DecideAggroTarget(in) == H);
      in.hostHitRecent = false; CHECK(DecideAggroTarget(in) == P); }
    // side by side 50/50 split
    { AggroInput in = mk(10.0f, 11.0f, H); in.hostCount = 4; in.partnerCount = 2; CHECK(DecideAggroTarget(in) == P);
      in.partnerCount = 3; CHECK(DecideAggroTarget(in) == H);
      in.partnerCount = 0; in.hostCount = 1; CHECK(DecideAggroTarget(in) == H);
      in.hostCount = 2; CHECK(DecideAggroTarget(in) == P);
      in.dPartner = 25.0f; in.dHost = 24.5f; CHECK(DecideAggroTarget(in) == H);   // split only within 24 m
      in.dPartner = 11.0f; in.dHost = 10.0f; in.sinceLastSwapSec = 1.0f; CHECK(DecideAggroTarget(in) == H); }
    { AggroInput in = mk(11.0f, 10.0f, P); in.hostCount = 0; in.partnerCount = 5; CHECK(DecideAggroTarget(in) == H); }  // splits back now (was one-way)
    // the split back needs 2+ more on the partner, within 24 m of the host, after the cooldown
    { AggroInput in = mk(11.0f, 10.0f, P); in.hostCount = 1; in.partnerCount = 2; CHECK(DecideAggroTarget(in) == P);
      in.partnerCount = 3; CHECK(DecideAggroTarget(in) == H);
      in.dHost = 25.0f; in.dPartner = 24.5f; CHECK(DecideAggroTarget(in) == P);
      in.dHost = 11.0f; in.dPartner = 10.0f; in.sinceLastSwapSec = 1.0f; CHECK(DecideAggroTarget(in) == P); }
    // the count split re-balances one enemy at most every 8 s, both ways
    { AggroInput in = mk(10.0f, 11.0f, H, 7.9f); in.hostCount = 4; in.partnerCount = 2; CHECK(DecideAggroTarget(in) == H);
      in.sinceLastSwapSec = 8.0f; CHECK(DecideAggroTarget(in) == P); }
    { AggroInput in = mk(11.0f, 10.0f, P, 5.0f); in.hostCount = 0; in.partnerCount = 5; CHECK(DecideAggroTarget(in) == P);
      in.sinceLastSwapSec = 8.0f; CHECK(DecideAggroTarget(in) == H); }
    // an enemy that knows the partner has no partner-only range cap (the host never had one)
    { AggroInput in = mk(60.0f, 33.0f, H); CHECK(DecideAggroTarget(in) == H); in.partnerAware = true; CHECK(DecideAggroTarget(in) == P); }
    { AggroInput in = mk(60.0f, 40.0f, P); CHECK(DecideAggroTarget(in) == H); in.partnerAware = true; CHECK(DecideAggroTarget(in) == P); }
    { AggroInput in = mk(30.0f, 40.0f, P); in.partnerAware = true; CHECK(DecideAggroTarget(in) == H); }   // the host is nearer
    { AggroInput in = mk(40.0f, 38.0f, H); in.partnerAware = true; CHECK(DecideAggroTarget(in) == H); }   // inside the 2.5 m hysteresis
    // no ping-pong. A close call (inside twice the hysteresis) waits 6 s after a swap; a clear one still goes at 2 s
    { const char* w = nullptr;
      AggroInput in = mk(10.0f, 13.0f, P, 2.5f); CHECK(DecideAggroTarget(in, &w) == P); CHECK(std::string(w) == "settling");
      in.sinceLastSwapSec = 5.9f; CHECK(DecideAggroTarget(in) == P);
      in.sinceLastSwapSec = 6.0f; CHECK(DecideAggroTarget(in, &w) == H); CHECK(std::string(w) == "distance");
      in = mk(13.0f, 10.0f, H, 2.5f); CHECK(DecideAggroTarget(in) == H); in.sinceLastSwapSec = 6.0f; CHECK(DecideAggroTarget(in) == P);
      in = mk(8.0f, 20.0f, P, 2.5f); CHECK(DecideAggroTarget(in, &w) == H); CHECK(std::string(w) == "distance");
      in = mk(10.0f, 4.0f, H, 0.1f); CHECK(DecideAggroTarget(in, &w) == P); CHECK(std::string(w) == "peel");
      in = mk(20.0f, 8.0f, H, 1.0f); CHECK(DecideAggroTarget(in, &w) == H); CHECK(std::string(w) == "cooldown"); }
    // the hysteresis grows with distance (15 % of the nearer one, never under 2.5 m)
    { AggroInput in = mk(30.0f, 26.5f, H); in.partnerAware = true; CHECK(DecideAggroTarget(in) == H);   // 26.5 + 3.98 > 30
      in.dPartner = 26.0f; CHECK(DecideAggroTarget(in) == P); }                                           // 26 + 3.9 < 30
    { AggroInput in = mk(26.5f, 30.0f, P); in.partnerAware = true; CHECK(DecideAggroTarget(in) == P);
      in.dHost = 26.0f; CHECK(DecideAggroTarget(in) == H); }
    // a pack split only within 1.25 m and only 6 s after the enemy's last swap
    { const char* w = nullptr;
      AggroInput in = mk(10.0f, 11.5f, H); in.hostCount = 4; in.partnerCount = 2; CHECK(DecideAggroTarget(in) == H);
      in.dPartner = 11.2f; CHECK(DecideAggroTarget(in, &w) == P); CHECK(std::string(w) == "split");
      in.sinceLastSwapSec = 3.0f; CHECK(DecideAggroTarget(in) == H);
      in = mk(11.2f, 10.0f, P); in.hostCount = 0; in.partnerCount = 3; CHECK(DecideAggroTarget(in, &w) == H); CHECK(std::string(w) == "split back");
      in.sinceLastSwapSec = 3.0f; CHECK(DecideAggroTarget(in) == P); }
    // a distance swap that leaves the receiving side 2+ ahead needs twice the hysteresis (host: 6/0 -> 0/6 on 3.5 m leads)
    { const char* w = nullptr;
      AggroInput in = mk(27.1f, 23.5f, H); in.hostCount = 6; in.partnerCount = 0; CHECK(DecideAggroTarget(in, &w) == P); CHECK(std::string(w) == "distance");
      in.hostCount = 3; in.partnerCount = 3; CHECK(DecideAggroTarget(in) == H);         // 3/3 -> 2/4: 23.5 + 2 x 3.5 > 27.1
      in.dPartner = 20.0f; CHECK(DecideAggroTarget(in) == P);                             // a clear lead still goes: 20 + 7 < 27.1
      in = mk(8.9f, 12.5f, P); in.hostCount = 1; in.partnerCount = 1; CHECK(DecideAggroTarget(in) == P);   // 1/1 -> 2/0
      in.hostCount = 0; in.partnerCount = 2; CHECK(DecideAggroTarget(in) == H);           // 0/2 -> 1/1
      in = mk(8.9f, 12.5f, P); CHECK(DecideAggroTarget(in) == H); }                       // no counts: as before
    // the pack split never moves an enemy off a player within the 4.5 m peel range (host 23:52:13.926: 1.4 m)
    { AggroInput in = mk(5.4f, 1.4f, P); in.hostHitRecent = true; in.hostCount = 2; in.partnerCount = 4; CHECK(DecideAggroTarget(in) == P);
      in.dPartner = 4.6f; in.dHost = 8.6f; CHECK(DecideAggroTarget(in) == H);             // 4.6 m: split back as before (8.6 - 4 within 1.25 m)
      in = mk(3.0f, 3.5f, H); in.hostCount = 4; in.partnerCount = 1; CHECK(DecideAggroTarget(in) == H);
      in.dHost = 5.0f; in.dPartner = 5.5f; CHECK(DecideAggroTarget(in) == P); }
    // hit window
    CHECK(PartnerHitIsRecent(10.0f, 7.0f));
    CHECK(PartnerHitIsRecent(10.0f, 6.0f));
    CHECK(!PartnerHitIsRecent(10.0f, 5.9f));
    CHECK(!PartnerHitIsRecent(10.0f, -100.0f));
    CHECK(!PartnerHitIsRecent(10.0f, 0.0f));
    CHECK(PartnerHitIsRecent(10.0f, 9.0f, 1.0f) && !PartnerHitIsRecent(10.0f, 8.9f, 1.0f));
}

static void B47Rules()
{
    // enemy follower snap / park rules
    CHECK(coop::kCombatSnapDist == 6.0f);
    CHECK(coop::kCombatSnapDist < 15.0f);
    CHECK(coop::ShouldSnapInitialFollower(false, 25.0f));          // the other door, 25 m off
    CHECK(coop::ShouldSnapInitialFollower(false, 3.01f));
    CHECK(!coop::ShouldSnapInitialFollower(false, 3.0f));          // threshold itself: no snap
    CHECK(!coop::ShouldSnapInitialFollower(false, 0.5f));
    CHECK(!coop::ShouldSnapInitialFollower(true, 25.0f));          // once only
    CHECK(coop::ShouldSnapInitialFollower(false, 1.5f, 1.0f));
    CHECK(!coop::ShouldSnapInitialFollower(false, std::numeric_limits<float>::quiet_NaN()));
    CHECK(!coop::UnclaimedHideTimedOut(10.0f, 0.0f));
    CHECK(!coop::UnclaimedHideTimedOut(12.0f, 0.0f));              // exactly 12 s: still parked
    CHECK(coop::UnclaimedHideTimedOut(12.01f, 0.0f));
    CHECK(coop::UnclaimedHideTimedOut(105.0f, 90.0f));
    CHECK(!coop::UnclaimedHideTimedOut(101.0f, 90.0f));
    CHECK(coop::UnclaimedHideTimedOut(3.0f, 0.0f, 2.0f));

    // backpack prop height
    using coop::backpack::BackpackGroundOffsetY;
    auto near = [](float a, float b) { return std::fabs(a - b) < 1e-4f; };
    CHECK(near(BackpackGroundOffsetY(0.0f, false), -0.15f));       // still on the back
    CHECK(near(BackpackGroundOffsetY(0.12f, false), -0.15f));
    CHECK(near(BackpackGroundOffsetY(0.26f, false), -0.485f));     // halfway: smoothstep(0.5) = 0.5
    CHECK(near(BackpackGroundOffsetY(0.40f, false), -0.82f));      // on the floor
    CHECK(near(BackpackGroundOffsetY(5.0f, false), -0.82f));       // clamped
    CHECK(near(BackpackGroundOffsetY(-1.0f, false), -0.15f));      // clamped
    CHECK(near(BackpackGroundOffsetY(std::numeric_limits<float>::quiet_NaN(), false), -0.15f));
    CHECK(BackpackGroundOffsetY(0.0f, true) == 0.0f);              // a replayed clip drops it itself
    CHECK(BackpackGroundOffsetY(0.30f, true) == 0.0f);
    CHECK(BackpackGroundOffsetY(9.0f, true) == 0.0f);
    {   // smoothstep: monotonic down, gentle at both ends
        const float a = BackpackGroundOffsetY(0.15f, false), b = BackpackGroundOffsetY(0.20f, false),
                    c = BackpackGroundOffsetY(0.32f, false), d = BackpackGroundOffsetY(0.37f, false);
        CHECK(a < -0.15f && b < a && c < b && d < c && d > -0.82f);
        CHECK((-0.15f - a) < (b - c));                             // slow start, fast middle
    }
}

static void BackpackRules()
{
    using namespace coop::backpack;
    CHECK(kProtocolVersion == 98);
    CHECK(kCoopBackpackHeader == 48 && sizeof(CoopBackpackEvent) == 176 && sizeof(CoopBackpackEvent) <= 200);
    CHECK(offsetof(CoopBackpackEvent, lookKind) == 1 && offsetof(CoopBackpackEvent, cmdCount) == 2 && offsetof(CoopBackpackEvent, bpSkelId) == 8);
    CHECK(offsetof(CoopBackpackEvent, seq) == 4 && sizeof(CoopBackpackEvent::seq) == 2);
    CHECK(offsetof(CoopBackpackEvent, meshSid) == 12 && offsetof(CoopBackpackEvent, pos) == 20 && offsetof(CoopBackpackEvent, rot) == 32);
    CHECK(CoopBackpackWireSize(0) == 48 && CoopBackpackWireSize(10) == 88 && CoopBackpackWireSize(32) == 176);
    CHECK(CoopBackpackWireSize(99) == 176 && CoopBackpackWireSize(-3) == 48);
    // protocol 79 NEVT_COOP_WORKBENCH
    CHECK(sizeof(CoopWorkbenchEvent) == 131 && offsetof(CoopWorkbenchEvent, bench) == 1 && offsetof(CoopWorkbenchEvent, weapon) == 9);
    CHECK(offsetof(CoopWorkbenchEvent, partsLook) == 80 && offsetof(CoopWorkbenchEvent, partsMeshCount) == 120);
    CHECK(offsetof(CoopWorkbenchEvent, pos) == 17 && offsetof(CoopWorkbenchEvent, rot) == 29 && offsetof(CoopWorkbenchEvent, mods) == 53);
    {
        CoopWorkbenchEvent w{};
        CHECK(offsetof(CoopWorkbenchEvent, seq) == 129 && sizeof(w.seq) == 2);
        w.seq = 0xffff;
        CHECK(coop::StatusSeqNewer(0, w.seq) && !coop::StatusSeqNewer(w.seq, 0));
        w.flags = kWbActive | kWbWeaponPose; w.rot[3] = 1.0f;
        CHECK(WorkbenchPacketOk(sizeof w, w) && WorkbenchPacketOk(200, w) && !WorkbenchPacketOk(sizeof w - 1, w) && !WorkbenchPacketOk(0, w));
        w.pos[1] = std::numeric_limits<float>::quiet_NaN(); CHECK(!WorkbenchPacketOk(sizeof w, w));
        w.flags = kWbActive; CHECK(WorkbenchPacketOk(sizeof w, w));               // no pose carried: pos is not read
        w.flags = kWbWeaponPose; w.pos[1] = 0.0f; w.rot[3] = 0.0f; CHECK(!WorkbenchPacketOk(sizeof w, w));   // zero quaternion
        w.rot[3] = std::numeric_limits<float>::infinity(); CHECK(!WorkbenchPacketOk(sizeof w, w));
        // the parts pose
        w.flags = kWbActive; w.rot[3] = 1.0f; CHECK(WorkbenchPacketOk(sizeof w, w));
        w.flags = kWbActive | kWbParts; CHECK(!WorkbenchPacketOk(sizeof w, w));   // zero parts quaternion
        w.partsRot[3] = 1.0f; CHECK(WorkbenchPacketOk(sizeof w, w));
        w.partsPos[0] = std::numeric_limits<float>::infinity(); CHECK(!WorkbenchPacketOk(sizeof w, w));
        w.flags = kWbActive; CHECK(WorkbenchPacketOk(sizeof w, w));                // parts pose not carried: not read
    }

    CHECK(BackpackLookKindFromName("abby-nr-default") == 1 && BackpackLookKindFromName("Player-ABBY") == 1);
    CHECK(BackpackLookKindFromName("ellie-nr") == 0 && BackpackLookKindFromName("") == 0 && BackpackLookKindFromName(nullptr) == 0);
    CHECK(BackpackLookKindFromName("#A4EA1EB122AE8453") == 0);   // unnamed look hash -> Ellie's
    CHECK(std::strcmp(BackpackLookName(1), "backpack-abby") == 0 && std::strcmp(BackpackLookName(0), "backpack-ellie") == 0);
    CHECK(std::strcmp(BackpackLookName(12), "backpack-ellie") == 0);   // 0..11 = kBackpackLooks, past it Ellie's

    CoopBackpackEvent e{};
    e.active = 1; e.cmdCount = 10;
    e.pos[0] = 1.0f; e.pos[1] = 2.0f; e.pos[2] = 3.0f;
    e.rot[1] = -0.09f; e.rot[3] = 1.0f;                            // the retail settle rotation (len2 1.008)
    CHECK(BackpackPacketOk(88, e) && BackpackPacketOk(200, e));
    CHECK(!BackpackPacketOk(87, e) && !BackpackPacketOk(47, e));
    e.cmdCount = 33; CHECK(!BackpackPacketOk(200, e));
    e.cmdCount = 0;  CHECK(BackpackPacketOk(48, e));
    e.rot[1] = 0.0f; e.rot[3] = 0.5f; CHECK(!BackpackPacketOk(48, e));   // len2 0.25
    e.rot[3] = 1.3f; CHECK(!BackpackPacketOk(48, e));                    // len2 1.69
    e.rot[3] = 1.0f; e.pos[1] = std::numeric_limits<float>::quiet_NaN(); CHECK(!BackpackPacketOk(48, e));
    e.active = 0; CHECK(BackpackPacketOk(48, e));                        // worn: the locator is not looked at
    e.active = 1; e.pos[1] = 0.0f; e.rot[0] = std::numeric_limits<float>::infinity(); CHECK(!BackpackPacketOk(48, e));

    CHECK(!BackpackActiveTimedOut(true, 10.0f, 9.0f) && BackpackActiveTimedOut(true, 10.0f, 8.4f));
    CHECK(!BackpackActiveTimedOut(false, 10.0f, 0.0f) && BackpackActiveTimedOut(true, 10.0f, 9.5f, 0.4f));

    // the.1 retail list in wire form: header (1 slot), clip -> slot 0 at phase 4.06 with d1 0x13, terminator
    const uint32_t hdr = (2u << 16) | 3, term = (2u << 16) | 4, clip = (7u << 16) | 7, blend = (6u << 16) | 8, empty = (2u << 16) | 0x0D;
    const float ph = 4.06f, w = 0.5f, nanf = std::numeric_limits<float>::quiet_NaN();
    uint32_t phb, wb, nanb;
    std::memcpy(&phb, &ph, 4); std::memcpy(&wb, &w, 4); std::memcpy(&nanb, &nanf, 4);
    const uint32_t l1[11] = { hdr, 1, clip, 0x1A01B39Eu, 0x11111111u, 0x22222222u, 0, phb, 0x13, term, 0 };
    CHECK(BackpackListShapeOk(l1, 11));
    CHECK(!BackpackListShapeOk(l1, 10) && !BackpackListShapeOk(l1, 0) && !BackpackListShapeOk(nullptr, 11));
    // settling: two clips blended (24 dwords)
    uint32_t l2[24] = { hdr, 2, clip, 1, 5, 6, 0, phb, 0, clip, 1, 7, 8, 1, phb, 0, blend, 0, 1, 0, 1, wb, term, 0 };
    CHECK(BackpackListShapeOk(l2, 24));
    l2[13] = 2; CHECK(!BackpackListShapeOk(l2, 24)); l2[13] = 1;         // clip into slot 2 of 2
    l2[19] = 5; CHECK(!BackpackListShapeOk(l2, 24)); l2[19] = 0;         // blend into slot 5
    l2[21] = nanb; CHECK(!BackpackListShapeOk(l2, 24)); l2[21] = wb;     // NaN blend weight
    l2[14] = nanb; CHECK(!BackpackListShapeOk(l2, 24)); l2[14] = phb;    // NaN phase
    l2[11] = 0; l2[12] = 0; CHECK(!BackpackListShapeOk(l2, 24)); l2[11] = 7; l2[12] = 8;   // no clip name
    CHECK(BackpackListShapeOk(l2, 24));
    uint32_t h0[4] = { hdr, 0, term, 0 }, h9[4] = { hdr, 9, term, 0 }, h8[4] = { hdr, 8, term, 0 };
    CHECK(!BackpackListShapeOk(h0, 4) && !BackpackListShapeOk(h9, 4) && BackpackListShapeOk(h8, 4));
    const uint32_t emptyOk[6] = { hdr, 1, empty, 0, term, 0 }, emptyBad[6] = { hdr, 1, empty, 1, term, 0 };
    CHECK(BackpackListShapeOk(emptyOk, 6) && !BackpackListShapeOk(emptyBad, 6));
    const uint32_t raw6[10] = { hdr, 1, (6u << 16) | 7, 0x13, 0x53393028u, 0x13, 0, phb, term, 0 };   // the ENGINE form (a pointer)
    CHECK(!BackpackListShapeOk(raw6, 10));
    const uint32_t plugin[14] = { hdr, 1, (10u << 16) | 0x19, 0, 1, 2, 3, 4, 5, 6, 7, 8, term, 0 };
    CHECK(!BackpackListShapeOk(plugin, 14));
    const uint32_t early[6] = { hdr, 1, term, 0, empty, 0 }, noHdr[4] = { empty, 0, term, 0 };
    CHECK(!BackpackListShapeOk(early, 6) && !BackpackListShapeOk(noHdr, 4));
    uint32_t big[34] = { hdr, 1 };
    for (int i = 2; i < 32; i += 2) { big[i] = empty; big[i + 1] = 0; }
    big[32] = term; big[33] = 0;
    CHECK(!BackpackListShapeOk(big, 34));                               // over kCoopBackpackCmds
    big[30] = term; big[31] = 0;
    CHECK(BackpackListShapeOk(big, 32));

    // follow: first frame snaps, then glides in; > 2 m snaps; paused holds; the far hemisphere is the same rotation
    float pos[3] = {}, rot[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
    const float tp[3] = { 1.0f, 0.0f, 0.0f }, tr[4] = { 0.0f, 0.70710678f, 0.0f, 0.70710678f };
    CHECK(BackpackFollow(pos, rot, tp, tr, 0.016f, true) && pos[0] == 1.0f && rot[1] == tr[1]);
    pos[0] = 0.0f; rot[1] = 0.0f; rot[3] = 1.0f;
    CHECK(!BackpackFollow(pos, rot, tp, tr, 1.0f / 60.0f, false) && pos[0] > 0.0f && pos[0] < 1.0f);
    CHECK(std::fabs(rot[0] * rot[0] + rot[1] * rot[1] + rot[2] * rot[2] + rot[3] * rot[3] - 1.0f) < 1e-5f);
    const float before = pos[0];
    CHECK(!BackpackFollow(pos, rot, tp, tr, 0.0f, false) && pos[0] == before);
    for (int i = 0; i < 120; ++i) BackpackFollow(pos, rot, tp, tr, 1.0f / 60.0f, false);
    CHECK(std::fabs(pos[0] - 1.0f) < 1e-3f && std::fabs(rot[1] - tr[1]) < 1e-3f && std::fabs(rot[3] - tr[3]) < 1e-3f);
    const float trNeg[4] = { -tr[0], -tr[1], -tr[2], -tr[3] };
    BackpackFollow(pos, rot, tp, trNeg, 1.0f / 60.0f, false);
    CHECK(std::fabs(std::fabs(rot[1] * tr[1] + rot[3] * tr[3]) - 1.0f) < 1e-3f);
    const float far[3] = { 5.0f, 0.0f, 0.0f };
    CHECK(BackpackFollow(pos, rot, far, tr, 1.0f / 60.0f, false) && pos[0] == 5.0f);
}

static void B49Rules()
{
    using namespace coop;
    float p = 0.0f, k = 0.0f;
    CombatStreamRanges(true, p, k);
    CHECK(p == 80.0f && k == 90.0f);
    CombatStreamRanges(false, p, k);
    CHECK(p == 30.0f && k == 38.0f);
    auto near = [](float a, float b) { return std::fabs(a - b) < 1e-4f; };
    CHECK(near(ClampVoteTextScale(1920, 1080), 1.0f));                       // 16:9
    CHECK(near(ClampVoteTextScale(1280, 720), 1.0f));
    CHECK(near(ClampVoteTextScale(3440, 1440), 1.34375f));                   // 21:9
    CHECK(near(ClampVoteTextScale(2560, 1080), 720.0f * (2560.0f / 1080.0f) / 1280.0f));
    CHECK(near(ClampVoteTextScale(5120, 1440), 2.0f));                       // 32:9
    CHECK(near(ClampVoteTextScale(64, 64), 0.5625f));                        // smallest usable rect
    CHECK(near(ClampVoteTextScale(0, 0), 1.0f));                             // invalid / tiny
    CHECK(near(ClampVoteTextScale(63, 1080), 1.0f));
    CHECK(near(ClampVoteTextScale(1920, 63), 1.0f));
    CHECK(near(ClampVoteTextScale(-1920, 1080), 1.0f));
    CHECK(near(ClampVoteTextScale(64, 4000), 0.5f));                         // clamp bounds
    CHECK(near(ClampVoteTextScale(8000, 64), 3.0f));
    // Direct: joints 0 .. srcCount-1
    CHECK(CombatPoseFitsBuffer(false, 69, -1, -1, 69));                      // exact bound
    CHECK(CombatPoseFitsBuffer(false, 66, -1, -1, 69));
    CHECK(!CombatPoseFitsBuffer(false, 70, -1, -1, 69));                     // overflow
    CHECK(!CombatPoseFitsBuffer(false, 0, -1, -1, 69));
    CHECK(!CombatPoseFitsBuffer(false, -5, -1, -1, 69));
    CHECK(!CombatPoseFitsBuffer(false, 69, -1, -1, 0));
    // Mapped: up to maxDstJoint, root translation onto dstT0Joint
    CHECK(CombatPoseFitsBuffer(true, 66, 68, 0, 69));                        // exact bound
    CHECK(!CombatPoseFitsBuffer(true, 66, 69, 0, 69));                       // overflow
    CHECK(CombatPoseFitsBuffer(true, 66, 68, -1, 69));                       // no root joint
    CHECK(CombatPoseFitsBuffer(true, 66, 68, 68, 69));
    CHECK(!CombatPoseFitsBuffer(true, 66, 68, 69, 69));                      // dstT0 out of range
    CHECK(!CombatPoseFitsBuffer(true, 66, -1, 0, 69));                       // nothing mapped
    CHECK(!CombatPoseFitsBuffer(true, 0, 10, 0, 69));
    CHECK(!CombatPoseFitsBuffer(true, 66, 10, 0, 0));
    CHECK(CombatPoseFitsBuffer(true, 120, 10, 0, 11));                       // more source joints than the buffer is fine
}

static void B410BackpackCmds()
{
    using coop::backpack::ShouldApplyRemoteBackpackCmds;
    CHECK(ShouldApplyRemoteBackpackCmds(true, 11));
    CHECK(ShouldApplyRemoteBackpackCmds(true, 1));
    CHECK(ShouldApplyRemoteBackpackCmds(true, static_cast<uint8_t>(kCoopBackpackCmds)));
    CHECK(!ShouldApplyRemoteBackpackCmds(true, 0));                // empty update: keep the last list
    CHECK(!ShouldApplyRemoteBackpackCmds(false, 11));
    CHECK(!ShouldApplyRemoteBackpackCmds(false, 0));
    CHECK(!ShouldApplyRemoteBackpackCmds(true, static_cast<uint8_t>(kCoopBackpackCmds + 1)));
    CHECK(!ShouldApplyRemoteBackpackCmds(true, 255));
}

static void B413FireAndPreKill()
{
    CHECK(coop::HostRosterFresh(1, true, 5.99f, 1.f));
    CHECK(!coop::HostRosterFresh(1, true, 6.f, 1.f));
    CHECK(!coop::HostRosterFresh(0, true, 1.f, 1.f));
    CHECK(!coop::HostRosterFresh(1, false, 1.f, 1.f));
    CHECK(!coop::UnclaimedHideTimedOut(120.f, 1.f, 12.f, true));
    CHECK(coop::UnclaimedHideTimedOut(120.f, 1.f, 12.f, false));
    CHECK(coop::HoldArcadeTimer(true, true, true, 0.1f));
    CHECK(!coop::HoldArcadeTimer(false, true, true, 0.1f));
    CHECK(!coop::HoldArcadeTimer(true, false, true, 0.1f));
    CHECK(!coop::HoldArcadeTimer(true, true, false, 0.1f));
    CHECK(!coop::HoldArcadeTimer(true, true, true, 0.5f));
    CHECK(coop::ArcadeReinforcementBase(0xCFBF4F44303EE55Eull) == 0x5851427A6BF69C53ull);
    CHECK(coop::ArcadeReinforcementBase(0xC5F578EFED502EA4ull) == 0x38FC937F2861D939ull);
    CHECK(coop::ArcadeReinforcementBase(0xD854654435158F60ull) != 0);
    CHECK(coop::ArcadeReinforcementBase(0x4EA9F06BC5518D01ull) == 0xE5027EFF3F3C2724ull);
    CHECK(!coop::ArcadeReinforcementBase(0x1234ull));
    CHECK(coop::FoeTakeSettling(2.49f, 1.f, false));
    CHECK(!coop::FoeTakeSettling(2.5f, 1.f, false));
    CHECK(!coop::FoeTakeSettling(2.f, 1.f, true));
    CHECK(coop::DelegationHeld(false, false, true));
    CHECK(!coop::DelegationHeld(false, false, false));
    float velocity[3] = {};
    CHECK(!coop::EnemyThrowMoving(1, velocity));
    velocity[2] = 2.f;
    CHECK(coop::EnemyThrowMoving(1, velocity));
    CHECK(!coop::EnemyThrowMoving(~0ull, velocity));
    velocity[0] = std::numeric_limits<float>::quiet_NaN();
    CHECK(!coop::EnemyThrowMoving(1, velocity));

    // flamethrower blocked, everything else fires as before
    CHECK(coop::kFlamethrowerSid == 0x4C371CCAC251202FULL);
    CHECK(coop::IsPlayerOnlyNpcFireWeapon(0x4C371CCAC251202FULL));
    CHECK(!coop::IsPlayerOnlyNpcFireWeapon(0));
    CHECK(!coop::IsPlayerOnlyNpcFireWeapon(0x226CDCF298320A8CULL));   // pistol-beretta
    CHECK(!coop::IsPlayerOnlyNpcFireWeapon(0x24F4CD952943496AULL));   // shotgun-pump
    CHECK(!coop::IsPlayerOnlyNpcFireWeapon(0x253E69372B4F0763ULL));   // bow-ellie
    CHECK(!coop::IsPlayerOnlyNpcFireWeapon(0x805BEFA5C99A31B1ULL));   // crossbow
    CHECK(!coop::IsPlayerOnlyNpcFireWeapon(0x14A29FCB8457079CULL));   // machete
    CHECK(!coop::IsPlayerOnlyNpcFireWeapon(0x4C371CCAC251202EULL));   // one bit off
    CHECK(!coop::IsPlayerOnlyNpcFireWeapon(0x4B3BF2C2CB0DD314ULL));   // "flamethrower-abby" (not a held weapon id)

    // a pre-spawn host kill is recorded only on the client, in a No Return encounter, for a dead enemy not here yet
    //                               isHost inNR   inHub  isDead exists puppet
    CHECK(coop::ShouldRecordPreSpawnKill(false, true,  false, true,  false, false));
    CHECK(coop::ShouldRecordPreSpawnKill(true,  true,  false, true,  false, false));   // host
    CHECK(!coop::ShouldRecordPreSpawnKill(false, false, false, true,  false, false));   // campaign
    CHECK(!coop::ShouldRecordPreSpawnKill(false, true,  true,  true,  false, false));   // Hideout
    CHECK(!coop::ShouldRecordPreSpawnKill(false, true,  false, false, false, false));   // a damage entry, not a kill
    CHECK(!coop::ShouldRecordPreSpawnKill(false, true,  false, true,  true,  false));   // exists here: normal ApplyDeath
    CHECK(!coop::ShouldRecordPreSpawnKill(false, true,  false, true,  false, true));    // a puppet
    CHECK(!coop::ShouldRecordPreSpawnKill(true,  false, true,  false, true,  true));

    // it dies here on spawn / while parked / at reconcile, never when the host has it alive or we follow it
    //                               preKilled aliveOnHost follower
    CHECK(coop::ShouldKillPreKilledEnemy(true,  false, false));
    CHECK(!coop::ShouldKillPreKilledEnemy(false, false, false));                         // not a host kill: park as before
    CHECK(!coop::ShouldKillPreKilledEnemy(true,  true,  false));                         // host reports it alive (SID reused)
    CHECK(!coop::ShouldKillPreKilledEnemy(true,  false, true));                          // already a follower
    CHECK(!coop::ShouldKillPreKilledEnemy(true,  true,  true));
    CHECK(!coop::ShouldKillPreKilledEnemy(false, true,  true));

    // the 2-PC stalker: host kill 15:01:54 before the client spawn 15:02:00 -> recorded, then killed on spawn
    const bool recorded = coop::ShouldRecordPreSpawnKill(false, true, false, true, false, false);
    CHECK(recorded && coop::ShouldKillPreKilledEnemy(recorded, false, false));
}

static void B412BackpackWake()
{
    using namespace coop::backpack;
    const uintptr_t kDormantFn = 0x7FF6083809C0ull;
    // awake: no suspend bit, fg mode 2, no custom fn
    CHECK(!ShouldWakeBackpackProp(0, true, 2, 0));
    CHECK(!ShouldWakeBackpackProp(0x3FFFFFFull, true, 2, 0));           // every bit below 26 set: still awake
    CHECK(!ShouldWakeBackpackProp(0x8000000ull, true, 2, 0));           // bit 27 alone is not the suspend bit
    // suspended (bit 26), with or without fg
    CHECK(ShouldWakeBackpackProp(0x4000000ull, true, 2, 0));
    CHECK(ShouldWakeBackpackProp(0x4000000ull, false, 0, 0));
    CHECK(ShouldWakeBackpackProp(0xFFFFFFFFFFFFFFFFull, true, 2, 0));
    // asleep: fg mode 0 (PutAnimToSleep)
    CHECK(ShouldWakeBackpackProp(0, true, 0, 0));
    CHECK(ShouldWakeBackpackProp(0, true, 0, kDormantFn));
    // dormant custom eval fn installed while the mode byte says awake
    CHECK(ShouldWakeBackpackProp(0, true, 2, kDormantFn));
    CHECK(ShouldWakeBackpackProp(0, true, 1, 1));
    // no fg: mode / custom fn are not looked at
    CHECK(!ShouldWakeBackpackProp(0, false, 0, 0));
    CHECK(!ShouldWakeBackpackProp(0, false, 0, kDormantFn));
    // the solo-run states: fresh prop (mode 2), after the engine slept it (mode 0 + dormant fn)
    CHECK(!ShouldWakeBackpackProp(0, true, 2, 0));
    CHECK(ShouldWakeBackpackProp(0, true, 0, kDormantFn));

    const uint32_t pids[8] = { 0, 0, 0, 0, 0, 0, 0, 0x2AE8 };
    CHECK(ShouldBlockBackpackSleep(0x2AE8, pids, 8));                  // the shown prop (slot 7)
    CHECK(!ShouldBlockBackpackSleep(0x076A, pids, 8));                 // our own bag / anything else
    CHECK(!ShouldBlockBackpackSleep(0, pids, 8));                      // pid 0 never matches the empty slots
    CHECK(!ShouldBlockBackpackSleep(0x2AE8, pids, 7));                 // count limits the search
    CHECK(!ShouldBlockBackpackSleep(0x2AE8, nullptr, 8));
    CHECK(!ShouldBlockBackpackSleep(0x2AE8, pids, 0));
    const uint32_t cleared[8] = {};
    CHECK(!ShouldBlockBackpackSleep(0x2AE8, cleared, 8));              // prop hidden: slot cleared -> sleeps normally
    const uint32_t two[2] = { 0x1111, 0x2222 };
    CHECK(ShouldBlockBackpackSleep(0x1111, two, 2) && ShouldBlockBackpackSleep(0x2222, two, 2));
    CHECK(!ShouldBlockBackpackSleep(0x3333, two, 2));
}

static void B411BackpackClassAndLook()
{
    using namespace coop::backpack;
    CHECK(kProcessBackpackClassSid == 0x7811FFD978BCA914ull);
    CHECK(BackpackPropClassSid(true) == 0x7811FFD978BCA914ull);
    CHECK(BackpackPropClassSid(false) == 0ull);
    CHECK(kAbbyBackpackSkelId == 0x345C7EA2u && kEllieBackpackSkelId == 0x1A01B39Eu);
    CHECK(BackpackLookKind(0x345C7EA2u, "#550CDEBFE56C8265") == 1);   // Abby / Jesse in No Return (hashed look)
    CHECK(BackpackLookKind(0x1A01B39Eu, "#C7B0F9AD15CF8832") == 0);   // Ellie
    CHECK(BackpackLookKind(0x1A01B39Eu, "abby-nr-default") == 0);     // the skeleton wins over the name
    CHECK(BackpackLookKind(0u, "abby-nr-default") == 1);              // unknown / no skeleton: by name
    CHECK(BackpackLookKind(0xDEADBEEFu, "#550CDEBFE56C8265") == 0);
    CHECK(BackpackLookKind(0u, nullptr) == 0);
}

static void B414BackpackPose()
{
    using namespace coop::backpack;
    const uint32_t skel = 0x345C7EA2u;
    // the exact list replayed -> the pose stream is not written
    CHECK(!ShouldApplyBackpackPose(true, 10, skel, skel, 40, 40));
    // declined, fresh, same skeleton -> pose
    CHECK(ShouldApplyBackpackPose(false, 0, skel, skel, 40, 40));
    CHECK(ShouldApplyBackpackPose(false, 499, skel, skel, 160, 238));
    // stale / clock went back / skeleton mismatch / unknown skeleton / no joints on either side
    CHECK(!ShouldApplyBackpackPose(false, 500, skel, skel, 40, 40));
    CHECK(!ShouldApplyBackpackPose(false, -1, skel, skel, 40, 40));
    CHECK(!ShouldApplyBackpackPose(false, 10, skel, 0x1A01B39Eu, 40, 40));
    CHECK(!ShouldApplyBackpackPose(false, 10, 0, 0, 40, 40));
    CHECK(!ShouldApplyBackpackPose(false, 10, skel, skel, 0, 40));
    CHECK(!ShouldApplyBackpackPose(false, 10, skel, skel, 40, 0));
    // header: seg 0 / 1 and 1..240 joints only (was 160)
    CHECK(IsValidBackpackPoseHeader(0, 1) && IsValidBackpackPoseHeader(1, 160) && IsValidBackpackPoseHeader(0, 238));
    CHECK(IsValidBackpackPoseHeader(0, 240) && IsValidBackpackPoseHeader(1, 240));
    CHECK(!IsValidBackpackPoseHeader(0, 0) && !IsValidBackpackPoseHeader(2, 10) && !IsValidBackpackPoseHeader(-1, 10));
    CHECK(!IsValidBackpackPoseHeader(0, 241) && !IsValidBackpackPoseHeader(1, 255));
    // wire framing
    CHECK(kBpPoseSegs == 2);
    CHECK(offsetof(CoopBackpackPosePayload, seq) == 8 && offsetof(CoopBackpackPosePayload, seg) == 10 && offsetof(CoopBackpackPosePayload, count) == 11);
    CHECK(offsetof(CoopBackpackPosePayload, t0) == 12 && offsetof(CoopBackpackPosePayload, q) == 24);
    CHECK(CoopBackpackPoseWireSize(0) == 24 && CoopBackpackPoseWireSize(1) == 28 && CoopBackpackPoseWireSize(160) == 664);
    CHECK(kBpPoseJoints == 240 && CoopBackpackPoseWireSize(240) == 984 && CoopBackpackPoseWireSize(240) == sizeof(CoopBackpackPosePayload));
    CHECK(CoopBackpackPoseWireSize(238) == 976 && CoopBackpackPoseWireSize(182) == 752);   // Ellie's / Abby's bag
    CHECK(CoopBackpackPoseWireSize(-5) == 24);
    CHECK(sizeof(NetPacketHeader) + CoopBackpackPoseWireSize(kBpPoseJoints) <= kPathMtuPayload);
    CHECK(kCoopPoseJoints == 160);                                                          // CoopPose unchanged
    CHECK(static_cast<int>(NetPacketType::CoopBackpackPose) == 18 && kProtocolVersion == 98);
    // a joint survives the smallest-three packing well enough to write it (unit after unpacking)
    const float in[4] = { 0.1f, -0.7f, 0.2f, 0.6782f };
    const float len = std::sqrt(in[0] * in[0] + in[1] * in[1] + in[2] * in[2] + in[3] * in[3]);
    float qn[4], out[4];
    for (int i = 0; i < 4; ++i) qn[i] = in[i] / len;
    UnpackPoseQuat(PackPoseQuat(qn), out);
    const float dot = std::fabs(qn[0] * out[0] + qn[1] * out[1] + qn[2] * out[2] + qn[3] * out[3]);
    const float olen = out[0] * out[0] + out[1] * out[1] + out[2] * out[2] + out[3] * out[3];
    CHECK(dot > 0.9995f && std::fabs(olen - 1.0f) < 1e-4f);
}

// a partner's gunshot hit gets a bullet hit reaction on the host, at most once per enemy every 0.6 s
static void B415BulletReact()
{
    const float cd = 0.6f;
    //                          host   follower now    last   cooldown
    CHECK(coop::ShouldBulletReact(true,  false, 10.0f, -1.0f, cd));     // never reacted
    CHECK(coop::ShouldBulletReact(true,  false, 0.0f,  -1.0f, cd));     // first frame of the clock
    CHECK(!coop::ShouldBulletReact(true, false, 10.3f, 10.0f, cd));     // inside the cooldown
    CHECK(!coop::ShouldBulletReact(true, false, 10.59f, 10.0f, cd));
    CHECK(coop::ShouldBulletReact(true,  false, 10.6f, 10.0f, cd));     // cooldown over
    CHECK(coop::ShouldBulletReact(true,  false, 12.0f, 10.0f, cd));
    CHECK(!coop::ShouldBulletReact(false, false, 10.0f, -1.0f, cd));    // client: never
    CHECK(!coop::ShouldBulletReact(false, false, 12.0f, 10.0f, cd));
    CHECK(!coop::ShouldBulletReact(true,  true, 10.0f, -1.0f, cd));     // script-mode follower: never
    CHECK(!coop::ShouldBulletReact(true,  true, 12.0f, 10.0f, cd));
    CHECK(coop::ShouldBulletReact(true,  false, 5.0f,  10.0f, cd));     // clock went back: allowed
    // a 10-round burst over 1 s at 0.1 s spacing reacts at 0.0 and 0.6 only
    float last = -1.0f;
    int reacts = 0;
    for (int i = 0; i < 10; ++i) {
        const float now = 0.1f * static_cast<float>(i);
        if (coop::ShouldBulletReact(true, false, now, last, cd)) { last = now; ++reacts; }
    }
    CHECK(reacts == 2);
}

// only played lines (result 0 / 1) from a known speaker, with a line, while capturing
static void B416VoxCapture()
{
    const uint64_t line = 0x14C273D6959141D9ull;
    CHECK(coop::ShouldCaptureVoxPlay(true, 0, 1234, line));
    CHECK(coop::ShouldCaptureVoxPlay(true, 1, 1234, line));
    CHECK(!coop::ShouldCaptureVoxPlay(false, 0, 1234, line));      // capture off (client / not connected)
    CHECK(!coop::ShouldCaptureVoxPlay(false, 1, 1234, line));
    CHECK(!coop::ShouldCaptureVoxPlay(true, 2, 1234, line));       // refused / busy / error results
    CHECK(!coop::ShouldCaptureVoxPlay(true, 3, 1234, line));
    CHECK(!coop::ShouldCaptureVoxPlay(true, 0x1e, 1234, line));
    CHECK(!coop::ShouldCaptureVoxPlay(true, 0x10, 1234, line));
    CHECK(!coop::ShouldCaptureVoxPlay(true, 0xFFFFFFFFu, 1234, line));
    CHECK(!coop::ShouldCaptureVoxPlay(true, 0, 0, line));          // no speaker process
    CHECK(!coop::ShouldCaptureVoxPlay(true, 0, 1234, 0));          // no line
    CHECK(!coop::ShouldCaptureVoxPlay(true, 1, 0, 0));
}

// attached one-shot sound sync -- which sounds, who sends them, the per-second cap, the wire
static void B417SfxSync()
{
    const uint64_t snd = 0x4237A4EA3C7DF3BCull;            // a footstep from the solo run
    // one-shot (flag 2) at a joint (mode 3) only
    CHECK(coop::IsOneShotAttachedSfx(2u, 3, snd));
    CHECK(coop::IsOneShotAttachedSfx(2u | 0x10u, 3, snd));        // other bits do not matter
    CHECK(!coop::IsOneShotAttachedSfx(1u, 3, snd));               // looping / streamed
    CHECK(!coop::IsOneShotAttachedSfx(3u, 3, snd));               // both bits: treated as a loop
    CHECK(!coop::IsOneShotAttachedSfx(0u, 3, snd));               // neither: unknown
    CHECK(!coop::IsOneShotAttachedSfx(2u, 2, snd));               // attached without a joint (mode 2)
    CHECK(!coop::IsOneShotAttachedSfx(2u, 0, snd));
    CHECK(!coop::IsOneShotAttachedSfx(2u, 3, 0));                 // no sound
    // wire
    CHECK(kProtocolVersion == 98);
    CHECK(sizeof(CoopSfxEntry) == 25 && kCoopSfxPerEvent == 7);   // unk4
    CHECK(offsetof(CoopSfxList, items) == 1 && sizeof(CoopSfxList) == 176 && sizeof(CoopSfxList) <= 200);
    CHECK(offsetof(CoopSfxEntry, sound) == 8 && offsetof(CoopSfxEntry, joint) == 16 && offsetof(CoopSfxEntry, unk4) == 24);
    CHECK(CoopSfxListWireSize(1) == 26 && CoopSfxListWireSize(7) == 176 && CoopSfxListWireSize(8) == 176);
    CHECK(CoopSfxListWireSize(0) == 1 && CoopSfxListWireSize(-3) == 1);
    {   // through the wire bytes
        CoopSfxList l{};
        l.count = 2;
        l.items[1] = CoopSfxEntry{ 0x1122334455667788ull, snd, 0x3FB3D54AC76797AFull, 4 };
        uint8_t w[sizeof l];
        std::memcpy(w, &l, sizeof w);
        uint64_t npc = 0, s = 0, j = 0;
        std::memcpy(&npc, w + 1 + 25, 8); std::memcpy(&s, w + 1 + 25 + 8, 8); std::memcpy(&j, w + 1 + 25 + 16, 8);
        CHECK(w[0] == 2 && npc == 0x1122334455667788ull && s == snd && j == 0x3FB3D54AC76797AFull && w[1 + 25 + 24] == 4);
    }
}

// split local / enemy sound budgets, the 45 m enemy filter, and the 0.4 s bullet-react cooldown
static void B418SfxSplitAndCombat()
{
    const float maxD2 = 45.0f * 45.0f;
    //                                host   local  enemy  lSent lMax eSent eMax  distSq  maxD2
    // our player: its own budget, whatever the enemy budget / distance say
    CHECK(coop::ShouldSendCoopSfxSplit(true,  true,  false, 0,  48, 128, 128, -1.0f, maxD2));   // enemy budget full
    CHECK(coop::ShouldSendCoopSfxSplit(false, true,  false, 47, 48, 0,   128, -1.0f, maxD2));   // client too
    CHECK(coop::ShouldSendCoopSfxSplit(true,  true,  false, 0,  48, 0,   128, 1e9f,  maxD2));   // distance not used
    CHECK(!coop::ShouldSendCoopSfxSplit(true, true,  false, 48, 48, 0,   128, -1.0f, maxD2));   // own budget full
    // host enemies: their own budget, whatever the local budget says
    CHECK(coop::ShouldSendCoopSfxSplit(true,  false, true,  48, 48, 0,   128, -1.0f, maxD2));   // local budget full
    CHECK(coop::ShouldSendCoopSfxSplit(true,  false, true,  0,  48, 127, 128, 100.0f, maxD2));
    CHECK(!coop::ShouldSendCoopSfxSplit(true, false, true,  0,  48, 128, 128, 100.0f, maxD2));  // enemy budget full
    // 45 m from the partner's copy
    CHECK(coop::ShouldSendCoopSfxSplit(true,  false, true,  0,  48, 0,   128, 44.9f * 44.9f, maxD2));
    CHECK(coop::ShouldSendCoopSfxSplit(true,  false, true,  0,  48, 0,   128, maxD2, maxD2));   // exactly 45 m
    CHECK(!coop::ShouldSendCoopSfxSplit(true, false, true,  0,  48, 0,   128, 45.1f * 45.1f, maxD2));
    CHECK(!coop::ShouldSendCoopSfxSplit(true, false, true,  0,  48, 0,   128, 200.0f * 200.0f, maxD2));
    CHECK(coop::ShouldSendCoopSfxSplit(true,  false, true,  0,  48, 0,   128, -1.0f, maxD2));   // partner unknown: allowed
    // the client never sends enemy sounds; "other" never goes
    CHECK(!coop::ShouldSendCoopSfxSplit(false, false, true, 0,  48, 0,   128, 0.0f,  maxD2));
    CHECK(!coop::ShouldSendCoopSfxSplit(false, false, true, 0,  48, 0,   128, -1.0f, maxD2));
    CHECK(!coop::ShouldSendCoopSfxSplit(true,  false, false, 0, 48, 0,   128, 0.0f,  maxD2));
    CHECK(!coop::ShouldSendCoopSfxSplit(false, false, false, 0, 48, 0,   128, -1.0f, maxD2));
    // a busy second (peak: ~26 local + ~108 enemy a second): neither starves the other
    int l = 0, e = 0;
    for (int i = 0; i < 300; ++i) {
        const bool isLocal = i % 5 == 0;                    // 60 local + 240 enemy
        if (coop::ShouldSendCoopSfxSplit(true, isLocal, !isLocal, l, 48, e, 128, 10.0f, maxD2)) ++(isLocal ? l : e);
    }
    CHECK(l == 48 && e == 128);
    // bullet reactions: 0.4 s cooldown
    const float cd = 0.4f;
    CHECK(coop::ShouldBulletReact(true,  false, 10.0f, -1.0f, cd));
    CHECK(!coop::ShouldBulletReact(true, false, 10.39f, 10.0f, cd));
    CHECK(coop::ShouldBulletReact(true,  false, 10.41f, 10.0f, cd));
    CHECK(!coop::ShouldBulletReact(false, false, 10.41f, 10.0f, cd));   // client: never
    CHECK(!coop::ShouldBulletReact(true,  true, 10.41f, 10.0f, cd));    // follower: never
    // 10 shots 0.15 s apart: reacts at 0.00, 0.45, 0.90, 1.35
    float last = -1.0f;
    int reacts = 0;
    for (int i = 0; i < 10; ++i) {
        const float now = 0.15f * static_cast<float>(i);
        if (coop::ShouldBulletReact(true, false, now, last, cd)) { last = now; ++reacts; }
    }
    CHECK(reacts == 4);
}

static void B419aNativeSfxGate()
{
    const uint64_t foot = 0x9235C0B22295B632ull;      // a foot joint from the log
    // body / footstep sounds: skipped while the copy replays the partner's lists (it plays them itself)
    CHECK(!coop::ShouldPlayRemoteLocalSfx(foot, true));
    // cross-rig copy (lists dropped -> native base) or no recent replay: the synced sound is the only one
    CHECK(coop::ShouldPlayRemoteLocalSfx(foot, false));
    // weapon / backpack (joint 0): always played
    CHECK(coop::ShouldPlayRemoteLocalSfx(0, true));
    CHECK(coop::ShouldPlayRemoteLocalSfx(0, false));
    // the replay window
    CHECK(!coop::ReplayedWithin(1000, 0, 500));       // never replayed
    CHECK(coop::ReplayedWithin(1000, 1000, 500));
    CHECK(coop::ReplayedWithin(1500, 1000, 500));     // exactly 500 ms
    CHECK(!coop::ReplayedWithin(1501, 1000, 500));
    CHECK(!coop::ReplayedWithin(999, 1000, 500));     // stamp ahead of the clock: not trusted
    // replaying now -> footstep skipped; lists dropped 600 ms ago (cross-rig fallback) -> played again
    CHECK(!coop::ShouldPlayRemoteLocalSfx(foot, coop::ReplayedWithin(75056562, 75056400, 500)));
    CHECK(coop::ShouldPlayRemoteLocalSfx(foot, coop::ReplayedWithin(75057000, 75056400, 500)));
}

static void B421EventDrivenPolish()
{
    using coop::nrlook::ShouldStripUnarmedBow;
    // Unarmed in No Return with live bow object within 3 s window -> strip
    CHECK(ShouldStripUnarmedBow(true, 0, 0, true, 1000, 1000, 0, 0));
    // Retry rate limit: blocked before 350 ms, allowed at 350 ms
    CHECK(!ShouldStripUnarmedBow(true, 0, 0, true, 1349, 1000, 1000, 1));
    CHECK(ShouldStripUnarmedBow(true, 0, 0, true, 1350, 1000, 1000, 1));
    // Max tries cap (5) and window cap (3000 ms)
    CHECK(!ShouldStripUnarmedBow(true, 0, 0, true, 2500, 1000, 2000, 5));
    CHECK(!ShouldStripUnarmedBow(true, 0, 0, true, 4001, 1000, 2000, 1));
    // Not in No Return, armed, weapon already given, or copy has no weapon object -> false
    CHECK(!ShouldStripUnarmedBow(false, 0, 0, true, 1000, 1000, 0, 0));
    CHECK(!ShouldStripUnarmedBow(true, 0x1234, 0, true, 1000, 1000, 0, 0));
    CHECK(!ShouldStripUnarmedBow(true, 0, 0x1234, true, 1000, 1000, 0, 0));
    CHECK(!ShouldStripUnarmedBow(true, 0, 0, false, 1000, 1000, 0, 0));

    // Cross-rig worn backpack mesh fallback table
    CHECK(coop::backpack::IsKnownBackpackMeshSid(0xA4EA1EB122AE8453ull));   // Ellie
    CHECK(coop::backpack::IsKnownBackpackMeshSid(0xD24CFD4AC60E8854ull));   // Abby
    CHECK(coop::backpack::IsKnownBackpackMeshSid(0x3CFD6B0AAA5178F5ull));   // Joel
    CHECK(coop::backpack::IsKnownBackpackMeshSid(0xB34EF38B0E26C7D2ull));   // Jesse
    CHECK(!coop::backpack::IsKnownBackpackMeshSid(0));
    CHECK(!coop::backpack::IsKnownBackpackMeshSid(0x123456789ABCDEF0ull));
}

static void B423KillDamage()
{
    CHECK(coop::KillAttackDamage(50.0f) == 150.0f);       // floor 150 (never 1e6 ragdoll launch)
    CHECK(coop::KillAttackDamage(100.0f) == 150.0f);
    CHECK(coop::KillAttackDamage(101.0f) == 151.0f);
    CHECK(coop::KillAttackDamage(400.0f) == 450.0f);      // Bloater / Shambler
    CHECK(coop::KillAttackDamage(0.0f) == 250.0f);        // unknown / 0 health fallback
    CHECK(coop::KillAttackDamage(-10.0f) == 250.0f);
    CHECK(coop::KillAttackDamage(99999.0f) == 250.0f);    // absurd health clamped to safe fallback
}

static void B424HitZoneAndClientGrab()
{
    // Protocol 72: CoopEnemyHitEvent layout
    CHECK(kProtocolVersion == 98);
    CHECK(sizeof(CoopEnemyHitEvent) == 66);

    // Non-lethal reaction damage preserves real bullet damage for knee-drop / stagger thresholds
    // without accidentally killing the host enemy before NEVT_COOP_ENEMY arrives.
    CHECK(coop::ReactionHitDamage(5.0f) == 5.0f);
    CHECK(coop::ReactionHitDamage(34.0f) == 34.0f);             // a pistol hit keeps the 34 a strong reaction needs, whatever the health
    CHECK(coop::ReactionHitDamage(120.0f) == 120.0f);
    CHECK(coop::ReactionHitDamage(0.0f) == 10.0f);              // invalid / 0 reported damage -> 10.0f fallback
    CHECK(coop::ReactionHitDamage(std::numeric_limits<float>::quiet_NaN()) == 10.0f);
    CHECK(coop::ReactionHitDamage(99999.0f) == 10.0f);          // absurd damage -> 10.0f fallback
    CHECK(coop::ReactionOnlyDamage(100.0f, 5.0f) == 5.0f);
    for (float hp = 1.0f; hp <= 400.0f; hp += 1.0f)             // never lethal, with the No Return modifiers' 2x and a zone multiplier behind it
        CHECK(coop::ReactionOnlyDamage(hp, 5000.0f) >= 0.0f && 4.0f * coop::ReactionOnlyDamage(hp, 5000.0f) < hp);
    CHECK(coop::ReactionOnlyDamage(2.0f, 30.0f) > 0.0f && coop::ReactionOnlyDamage(0.0f, 30.0f) == 0.0f);
    {   // the flinch of the partner copy's own 0-damage bullet (0-42 ms before the relayed hit) makes room, nothing else does
        constexpr int64_t ms = 1288490200LL, t = 900000 * ms;
        CHECK(coop::FlinchOfSameShot(t + 42 * ms, t, 1) && coop::FlinchOfSameShot(t, t, 4));
        CHECK(!coop::FlinchOfSameShot(t + 42 * ms, t, 0));      // a stumble / knee drop that plays stays
        CHECK(!coop::FlinchOfSameShot(t + 100 * ms, t, 1));     // the shot before: the game's own pause
        CHECK(!coop::FlinchOfSameShot(t, t + ms, 1));
        CHECK(!coop::FlinchOfSameShot(t, static_cast<int64_t>(0xC000000000000000ull), 1));   // already reset / never
    }
    {   // a stunned enemy keeps its owner until it is over, under steady fire 6 s at most
        coop::ReactHold h;
        CHECK(!h.Held(false, 0.0f) && h.Held(true, 0.0f) && h.Held(true, 5.5f) && !h.Held(true, 6.0f) && !h.Held(true, 9.0f));
        CHECK(!h.Held(false, 9.5f) && h.Held(true, 10.0f));
    }
    {   // an enemy that changes sides while it runs keeps its velocity
        const float east[3] = { 0.2f, 0.02f, 0 }, west[3] = { -0.2f, 0, 0 }, up[3] = { 0.2f, 0.2f, 0 }, none[3] = {};
        const float yawEast = 1.5707963f;
        float x = 9, z = 9;
        const auto no = [&](const float* step, float speed, float yaw) { x = z = 9; return coop::RunOnVelocity(step, speed, yaw, x, z) != nullptr && x == 0 && z == 0; };
        CHECK(!coop::RunOnVelocity(east, 5.0f, yawEast, x, z) && std::fabs(x - 5) < 1e-4f && std::fabs(z) < 1e-4f);
        CHECK(!coop::RunOnVelocity(west, 2.0f, -yawEast - 0.7f, x, z) && std::fabs(x + 2) < 1e-4f);   // 40 degrees off
        CHECK(no(east, 1.9f, yawEast) && no(east, 7.1f, yawEast) && no(none, 5, yawEast) && no(up, 5, yawEast));
        CHECK(no(east, 5, 0) && no(east, 5, -yawEast) && no(east, 5, yawEast + 0.8f));
        CHECK(no(east, NAN, yawEast) && no(east, 5, NAN));
    }
    {   // one stun request per own throw, only for the enemy it hit
        const uint64_t note = (77ull << 32) | 0xFFFFFFF0u;       // GetTickCount wraps in between
        CHECK(coop::ThrowHitFresh(note, 77, 0xFFFFFFF0u) && coop::ThrowHitFresh(note, 77, 100u));
        CHECK(!coop::ThrowHitFresh(note, 78, 0xFFFFFFF5u) && !coop::ThrowHitFresh(note, 77, 1000u));
        CHECK(!coop::ThrowHitFresh(0, 77, 10u) && !coop::ThrowHitFresh(5, 0, 10u));   // nothing thrown; no process
    }
    CHECK((kCoopHitRecord & kCoopHitPellets) == 0);

    {   // a replayed hit travels from the partner to the enemy, whatever the world axes
        const float enemy[3] = { 10.0f, 2.4f, -5.0f };
        float d[3] = { 9.0f, 9.0f, 9.0f };
        const float north[3] = { 10.0f, 1.0f, 5.0f }, west[3] = { 0.0f, 1.0f, -5.0f }, above[3] = { 10.0f, 11.0f, -15.0f };
        CHECK(coop::HitTravelDir(north, enemy, d) && std::fabs(d[0]) < 1e-5f && std::fabs(d[1]) < 1e-5f && std::fabs(d[2] + 1.0f) < 1e-5f);
        CHECK(coop::HitTravelDir(west, enemy, d) && std::fabs(d[0] - 1.0f) < 1e-5f && std::fabs(d[2]) < 1e-5f);
        CHECK(coop::HitTravelDir(above, enemy, d) && std::fabs(d[1] + d[2]) < 1e-5f && std::fabs(d[0] * d[0] + d[1] * d[1] + d[2] * d[2] - 1.0f) < 1e-5f);
        const float same[3] = { 10.0f, 1.0f, -5.0f }, bad[3] = { NAN, 1.0f, 5.0f };
        d[0] = 9.0f;
        CHECK(!coop::HitTravelDir(same, enemy, d) && !coop::HitTravelDir(bad, enemy, d) && d[0] == 9.0f);
    }

    {
        using namespace coop::aggro;
        CHECK(!coop::LocalMeleeActive(~0ull, ~0ull));
        CHECK(coop::LocalMeleeActive(0, 123));
        CHECK(coop::LocalMeleeActive(1, 0));
        CHECK(!coop::PairedWithPlayer(0, 0));
        CHECK(!coop::PairedWithPlayer(~0ull, ~0ull));
        CHECK(coop::PairedWithPlayer(1, 0));
        CHECK(coop::PairedWithPlayer(0, 1));
        const auto guest = AggroTarget::Partner, host = AggroTarget::NativeHost;
        CHECK(PairedTarget(false, true, false, guest) == host);
        CHECK(PairedTarget(false, false, true, guest) == host);
        CHECK(PairedTarget(true, true, false, host) == guest);
        CHECK(PairedTarget(false, false, false, guest) == guest);
        CHECK(PairedTarget(false, false, false, host) == host);
        CHECK(EffectiveTarget(guest, false, false) == host);
        CHECK(coop::HostAlertLevel(0, EffectiveTarget(guest, false, false) == guest) == 0);
        CHECK(EffectiveTarget(guest, true, false) == guest);
        CHECK(EffectiveTarget(guest, false, true) == guest);
        CHECK(EffectiveTarget(host, true, false) == host);
        int h = 1, p = 7;
        CountTransfer(guest, host, h, p);
        CHECK(h == 2 && p == 6);
        CountTransfer(host, guest, h, p);
        CHECK(h == 1 && p == 7);
        CountTransfer(host, host, h, p);
        CHECK(h == 1 && p == 7);
    }
    // Client live-grab yield: only yields on client while local player is in melee with a living NPC
    CHECK(coop::ShouldStreamLocalGrab(true, true, false));
    CHECK(!coop::ShouldStreamLocalGrab(false, true, false));  // player not in melee
    CHECK(!coop::ShouldStreamLocalGrab(true, false, false));  // npc not in melee with player
    CHECK(!coop::ShouldStreamLocalGrab(true, true, true));    // dead npc hands off to execution
}

// host alert level on the partner's copy rides CoopEnemyState.flags bit2-4; the partner raises its copy
static void B425FootstepAndGrabGuard()
{
    CHECK(coop::HostAlertLevel(0, false) == 0);
    CHECK(coop::HostAlertLevel(0, true) == 1);            // targets the copy: at least aware
    CHECK(coop::HostAlertLevel(-1, true) == 1);
    CHECK(coop::HostAlertLevel(3, false) == 3);
    CHECK(coop::HostAlertLevel(99, true) == 7);           // clamped to 3 bits
    for (uint8_t base : { uint8_t(0), uint8_t(1), uint8_t(2), uint8_t(3) })
        for (uint8_t lvl = 0; lvl < 8; ++lvl) {
            const uint8_t f = coop::PackHostAlert(base, lvl);
            CHECK((f & 3) == base && coop::HostAlertFromFlags(f) == lvl);   // dead / gun bits kept
        }
    CHECK(coop::PackHostAlert(0xFF, 0) == 0xE3);
    CHECK(coop::HostAlertFromFlags(0x02) == 0);           // a host never sets the bits
    CHECK(coop::PackHostAlert(coop::kEnemyFlagHostStunned, 3) == (coop::kEnemyFlagHostStunned | (3 << 2)));   // bit5 kept
    CHECK(sizeof(CoopEnemyState) == 25);
}

// grab block (alerted, unstunned, close, facing) and the death-fling threshold
static void B426GrabBlockAndFling()
{
    CHECK(coop::ShouldBlockGrab(1, false, 1.0f, 1.0f));
    CHECK(coop::ShouldBlockGrab(3, false, 2.4f, 0.5f));
    CHECK(!coop::ShouldBlockGrab(0, false, 1.0f, 1.0f));     // not alerted: stealth grab stays
    CHECK(!coop::ShouldBlockGrab(3, true, 1.0f, 1.0f));      // stunned on the host: grab allowed
    CHECK(!coop::ShouldBlockGrab(3, false, 2.5f, 1.0f));     // too far
    CHECK(!coop::ShouldBlockGrab(3, false, 1.0f, 0.0f));     // side-on
    CHECK(!coop::ShouldBlockGrab(3, false, 1.0f, -1.0f));    // from behind
    const float nan = std::numeric_limits<float>::quiet_NaN();
    CHECK(!coop::ShouldBlockGrab(3, false, nan, 1.0f) && !coop::ShouldBlockGrab(3, false, 1.0f, nan));
}

// split-authority enemy AI ownership, bidirectional combat-pose gating, and melee weapon draw
static void B427SplitAuthorityAndMeleeDraw()
{
    CHECK(kProtocolVersion == 98);
    CHECK(coop::kEnemyFlagClientOwned == 0x40);
    // Client takes AI only in a No Return encounter for living enemies with bit 6 set
    CHECK(coop::ShouldClientOwnEnemy(false, true, false, coop::kEnemyFlagClientOwned));
    CHECK(!coop::ShouldClientOwnEnemy(true, true, false, coop::kEnemyFlagClientOwned));               // host never takes client-own
    CHECK(!coop::ShouldClientOwnEnemy(false, false, false, coop::kEnemyFlagClientOwned));             // campaign unchanged
    CHECK(!coop::ShouldClientOwnEnemy(false, true, true, coop::kEnemyFlagClientOwned));               // hub unchanged
    CHECK(!coop::ShouldClientOwnEnemy(false, true, false, coop::kEnemyFlagClientOwned | 1u));         // dead enemy never owned
    CHECK(!coop::ShouldClientOwnEnemy(false, true, false, coop::kEnemyFlagHostStunned));              // bit6 unset -> follower
    // Bidirectional combat-pose gating: host accepts only client-owned; client accepts only host-owned
    CHECK(coop::ShouldAcceptCombatPose(true, true, false));
    CHECK(!coop::ShouldAcceptCombatPose(true, false, false));
    CHECK(coop::ShouldAcceptCombatPose(false, false, false));
    CHECK(!coop::ShouldAcceptCombatPose(false, false, true));
}

// No Return friendly AI companion sync & paired-melee look-lock protection
static void B428CompanionSyncAndMeleeGuard()
{
    CHECK(kProtocolVersion == 98);
    CHECK(sizeof(CoopBuddyEvent) == 25);
    // protocol 82 companion-copy hit relay + HOLDOUT shared buddy pool, appended after the holster event
    CHECK(sizeof(CoopBuddyHurtEvent) == 25 && offsetof(CoopBuddyHurtEvent, attacker) == 4 && offsetof(CoopBuddyHurtEvent, attackKind) == 24);
    CHECK(sizeof(CoopHoldoutDmgEvent) == 6 && sizeof(CoopHoldoutEvent) == 19 && offsetof(CoopHoldoutEvent, buddyHp) == 13);
    CHECK(static_cast<int>(NEVT_COOP_BUDDY_HURT) == static_cast<int>(NEVT_COOP_HOLSTER) + 1);
    CHECK(static_cast<int>(NEVT_COOP_HOLDOUT_DMG) == static_cast<int>(NEVT_COOP_BUDDY_HURT) + 1);
    // CAPTURE safe-open event, appended after SHARED LOOT
    CHECK(sizeof(CoopCaptureEvent) == 5);
    CHECK(static_cast<int>(NEVT_COOP_CAPTURE) == static_cast<int>(NEVT_COOP_BOSS_IGC) + 1);   // merge: after event
    CHECK(static_cast<int>(NEVT_COOP_WORKBENCH) == static_cast<int>(NEVT_COOP_CAPTURE) + 1);
    // protocol 80 enemy throw replay, appended after the workbench event
    CHECK(static_cast<int>(NEVT_COOP_ENEMY_THROW) == static_cast<int>(NEVT_COOP_ENEMY_STATUS) + 1);
    CHECK(sizeof(CoopEnemyThrowEvent) == 64 && offsetof(CoopEnemyThrowEvent, npc) == 4 && offsetof(CoopEnemyThrowEvent, kind) == 20);
    // protocol 81 interactable object animation (drawer / cabinet / locker / safe)
    CHECK(static_cast<int>(NEVT_COOP_WORLDOBJ) == static_cast<int>(NEVT_COOP_AUDIOSTATE) + 1);
    CHECK(sizeof(CoopWorldObjAnim) == 25 && offsetof(CoopWorldObjAnim, anim) == 8 && offsetof(CoopWorldObjAnim, phase) == 16);
    CHECK(offsetof(CoopWorldObjAnim, seq) == 20 && offsetof(CoopWorldObjAnim, flags) == 22 && kCoopWorldObjFinal != kCoopWorldObjList);
    CHECK(offsetof(CoopWorldObjList, items) == 5 && sizeof(CoopWorldObjList) == 180 && sizeof(CoopWorldObjList) <= 200);
    CHECK(CoopWorldObjWireSize(1) == 30 && CoopWorldObjWireSize(7) == 180 && CoopWorldObjWireSize(8) == 180 && CoopWorldObjWireSize(-1) == 5);
    CHECK(offsetof(CoopEnemyThrowEvent, from) == 28 && offsetof(CoopEnemyThrowEvent, to) == 40 && offsetof(CoopEnemyThrowEvent, vel) == 52);
    {
        CoopEnemyThrowEvent t{};
        t.kind = kProjKindGrenade; t.vel[1] = 5.0f; t.to[0] = 3.4e38f;             // the death drop's FLT_MAX target
        CHECK(CoopEnemyThrowSanitize(t) && t.to[0] == 0.0f && t.to[1] == 2.5f);     // -> from + vel * 0.5 s
        t.to[0] = 4.0f;
        CHECK(CoopEnemyThrowSanitize(t) && t.to[0] == 4.0f && t.to[1] == 2.5f);     // a real target is kept
        t.kind = kProjKindThrowable; CHECK(CoopEnemyThrowSanitize(t));
        t.kind = kProjKindPustule;   CHECK(CoopEnemyThrowSanitize(t));
        t.kind = 0x0EA7F058A9B8074Dull; CHECK(!CoopEnemyThrowSanitize(t));         // AttachedGrenade / anything else: never from the wire
        t.kind = kProjKindGrenade; t.vel[0] = std::numeric_limits<float>::quiet_NaN();
        CHECK(!CoopEnemyThrowSanitize(t));                                          // EmitThrownProjectile int3s on it
        t.vel[0] = 150.0f; CHECK(!CoopEnemyThrowSanitize(t));
    }
    CHECK(static_cast<int>(NEVT_COOP_FLAME) == static_cast<int>(NEVT_COOP_ENEMY_THROW) + 1);
    CHECK(static_cast<int>(NEVT_COOP_OBJSFX) == static_cast<int>(NEVT_COOP_FLAME) + 1);
    // anim sound layers appended after the footstep event, 3 per event, wire size clamps
    CHECK(static_cast<int>(NEVT_COOP_ANIMSFX) == static_cast<int>(NEVT_COOP_FOOTSTEP) + 1);
    CHECK(CoopAnimSfxWireSize(0) == 1 && CoopAnimSfxWireSize(1) == 54 && CoopAnimSfxWireSize(3) == 160 && CoopAnimSfxWireSize(9) == 160);
    CHECK(offsetof(CoopAnimSfxEntry, rel) == 16 && offsetof(CoopAnimSfxEntry, flags) == 52);
    // Abort local melee before partner kill whenever local player is engaged with that enemy
    CHECK(coop::ShouldAbortLocalMeleeOnEnemyDeath(true, false, false));
    CHECK(coop::ShouldAbortLocalMeleeOnEnemyDeath(false, true, true));
    CHECK(!coop::ShouldAbortLocalMeleeOnEnemyDeath(false, true, false));
    CHECK(!coop::ShouldAbortLocalMeleeOnEnemyDeath(false, false, true));
    // Disable paired melee on partner's execution victim or non-locally-owned enemy grappling partner's buddy
    CHECK(coop::ShouldDisableMeleeOnPartnerGrabbedEnemy(true, false, true));
    CHECK(coop::ShouldDisableMeleeOnPartnerGrabbedEnemy(false, true, false));
    CHECK(!coop::ShouldDisableMeleeOnPartnerGrabbedEnemy(false, true, true));     // locally owned: don't block
    CHECK(!coop::ShouldDisableMeleeOnPartnerGrabbedEnemy(false, false, false));
    // Spawn remote buddy visual copy in No Return (both Hideout -- e.g. Yara's Lev -- and encounters)
    CHECK(coop::ShouldSpawnRemoteBuddyCopy(true, false, true, 0x1234ull, false, false));
    CHECK(!coop::ShouldSpawnRemoteBuddyCopy(true, false, true, 0x1234ull, true, true)); // already spawned
    CHECK(coop::ShouldSpawnRemoteBuddyCopy(true, true, true, 0x1234ull, false, true));  // hideout allowed (Yara+Lev)
    CHECK(!coop::ShouldSpawnRemoteBuddyCopy(true, true, true, 0x1234ull, false, false));  // partner still in the encounter: no statue
    CHECK(!coop::ShouldSpawnRemoteBuddyCopy(false, false, true, 0x1234ull, false, true)); // campaign
    CHECK(!coop::ShouldSpawnRemoteBuddyCopy(true, false, false, 0x1234ull, false, true)); // dead
    // same companion on both PCs -> one, the host's (no copy on the host, the client's own mirrors it)
    CHECK(coop::PlanRemoteBuddy(true, false) == coop::RemoteBuddyPlan::SpawnCopy);
    CHECK(coop::PlanRemoteBuddy(false, false) == coop::RemoteBuddyPlan::SpawnCopy);
    CHECK(coop::PlanRemoteBuddy(true, true) == coop::RemoteBuddyPlan::NoCopy);
    CHECK(coop::PlanRemoteBuddy(false, true) == coop::RemoteBuddyPlan::AdoptOwnAsMirror);
    // Buddy update trigger: any state change or 2 s heartbeat while alive
    CHECK(!coop::ShouldSendBuddyUpdate(1, 2, 3, coop::kBuddyFlagAlive, 1, 2, 3, coop::kBuddyFlagAlive, 0.5f));
    CHECK(coop::ShouldSendBuddyUpdate(1, 2, 3, coop::kBuddyFlagAlive, 1, 2, 3, coop::kBuddyFlagAlive, 2.0f));
    CHECK(coop::ShouldSendBuddyUpdate(1, 2, 3, coop::kBuddyFlagAlive, 1, 2, 3, coop::kBuddyFlagAlive | coop::kBuddyFlagInMelee, 0.1f));
    CHECK(!coop::ShouldSendBuddyUpdate(0, 0, 0, 0, 0, 0, 0, 0, 10.0f));           // no companion -> no heartbeat spam
    CHECK(coop::ShouldSendBuddyUpdate(1, 2, 3, coop::kBuddyFlagAlive, 0, 0, 0, 0, 0.1f));   // the kept record -> "gone" is sent in the Hideout
}

// SoundInitAtPosition footstep capture & 3D world-space replay rules
// our c-lev-1 copy is renamed only when the spawn made a new process
// SHARED LOOT full list in chunks. tagged only the first / last chunk, so the guest pruned
// every middle chunk's pickups on each 10 s list.
static void B438aLootFullList()
{
    using coop::lootlist::ChunkFlags;
    using coop::lootlist::FullListTracker;
    constexpr size_t kPer = kCoopLootPerEvent;
    // 60 pickups = 15 chunks: every key survives the prune
    FullListTracker t;
    const size_t total = 60;
    int prunes = 0;
    for (size_t i = 0; i < total; i += kPer) {
        const size_t cnt = (total - i) < kPer ? (total - i) : kPer;
        const uint8_t f = ChunkFlags(true, i, cnt, total);
        CHECK((f & kLootListFull) != 0);
        CHECK(((f & kLootListFirst) != 0) == (i == 0));
        CHECK(((f & kLootListLast) != 0) == (i + cnt >= total));
        t.Begin(f, 7);
        for (size_t k = i; k < i + cnt; ++k) t.Item(f, 7, static_cast<uint32_t>(1000 + k));
        if (i == 8) t.Item(ChunkFlags(false, 0, 1, 1), 7, 5555);   // an incremental add mid-list
        if (t.End(f, 7)) ++prunes;
    }
    CHECK(prunes == 1 && !t.active);
    CHECK(t.keys.size() == total + 1 && t.keys.count(1000) && t.keys.count(1030) && t.keys.count(1059) && t.keys.count(5555));
    CHECK(ChunkFlags(false, 0, 4, 9) == 0);                          // incremental adds stay 0
    CHECK(ChunkFlags(true, 0, 0, 0) == (kLootListFull | kLootListFirst | kLootListLast));   // empty full list: one chunk

    // a Last with no First before it never prunes
    FullListTracker n;
    const uint8_t last = ChunkFlags(true, 56, 4, 60);
    n.Begin(last, 3);
    n.Item(last, 3, 1);
    CHECK(!n.End(last, 3) && n.keys.empty());

    // a Last from another list (seq mismatch, First lost) does not prune the active one
    FullListTracker m;
    m.Begin(ChunkFlags(true, 0, 4, 12), 4);
    m.Item(ChunkFlags(true, 0, 4, 12), 4, 10);
    m.Item(ChunkFlags(true, 4, 4, 12), 5, 11);                       // chunk of list 5: not ours
    CHECK(!m.End(ChunkFlags(true, 8, 4, 12), 5) && m.active);
    CHECK(m.keys.count(10) && !m.keys.count(11));
    CHECK(m.End(ChunkFlags(true, 8, 4, 12), 4) && !m.active);
}

static void SharedLootReconciliation()
{
    using namespace coop::lootlist;
    PendingAmounts amountsBeforeAdd;
    amountsBeforeAdd.Note(7, 2);
    amountsBeforeAdd.Note(7, 5);
    CHECK(amountsBeforeAdd.Consume(7, 8) == 2 && amountsBeforeAdd.counts.empty());
    amountsBeforeAdd.Note(7, 4);
    CHECK(amountsBeforeAdd.Consume(7, 1) == 1);
    amountsBeforeAdd.Note(7, 4);
    amountsBeforeAdd.Note(7, 0);
    CHECK(amountsBeforeAdd.counts.empty());
    FullListTracker tracker;
    tracker.seq = 65535;
    CHECK(!tracker.Prune(7) && !tracker.Prune(7)); // duplicate Last
    tracker.Item(kLootListFull, 65535, 7); // delayed middle chunk
    tracker.seq = 0;
    CHECK(!tracker.Prune(7));
    tracker.seq = 1;
    CHECK(tracker.Prune(7));
    CHECK(!tracker.Prune(9));
    tracker.Reset();
    CHECK(tracker.missing.empty());
    CHECK(SamePickup(10, 10, 77, 77));
    CHECK(!SamePickup(10, 11, 77, 77)); // delayed amount for a name now bound to another process
    CHECK(!SamePickup(10, 10, 78, 77)); // unrelated object
    CHECK(!SamePickup(0, 0, 77, 77));
    CHECK(PartialPickup(6, 2, false));
    CHECK(!PartialPickup(2, 2, false)); // echo from host
    CHECK(!PartialPickup(2, 6, false)); // stale full list
    CHECK(!PartialPickup(6, 0, false)); // disappearance handled separately
    CHECK(!PartialPickup(6, -1, false));
    CHECK(!PartialPickup(6, 2, true));  // substitute ammo uses different units

    TakenKeys taken;
    taken.Mark(41, 2.0f);
    taken.Mark(42, 5.0f);
    taken.Expire(12.0f); // next 10 s host snapshot
    CHECK(taken.Contains(41) && !taken.Contains(43));
    taken.Expire(17.0f);
    CHECK(!taken.Contains(41) && taken.Contains(42));
    taken.Expire(20.0f);
    CHECK(!taken.Contains(42));

    ContainerOpens opens;
    CHECK(!opens.Near(0, 0, 0, 0));
    opens.Note(0.1f, 1, 2, 3); // before first list
    opens.Note(1, 10, 2, 3);
    CHECK(opens.Near(1, 1, 2, 4));
    CHECK(opens.Near(2, 10, 2, 3));
    CHECK(!opens.Near(2, 1, 2, 6));
    CHECK(!opens.Near(6, 1, 2, 3));
    opens = {};
    CHECK(!opens.Near(2, 10, 2, 3));

    OwnDrops own;
    CHECK(!own.Held(5, 1.0f));
    own.rolled[5] = 1.0f;
    CHECK(own.Held(5, 8.9f) && !own.Held(5, 9.0f) && !own.Held(6, 2.0f));
    own.taken.push_back({ 5, 2.0f, 1, 2, 3 });
    CHECK(!own.Consume(6, 3.0f, 1, 2, 3));                 // another item
    CHECK(!own.Consume(5, 3.0f, 3, 2, 3));                 // too far
    CHECK(!own.Consume(5, 10.0f, 1, 2, 3));                // too late
    CHECK(own.Consume(5, 9.9f, 1, 3, 3) && !own.Consume(5, 9.9f, 1, 3, 3)); // once

    CHECK(KeepForBinding(1.49f, false));
    CHECK(!KeepForBinding(1.5f, false));
    CHECK(KeepForBinding(4.99f, true));
    CHECK(!KeepForBinding(5.0f, true));

    CoopSupplyDropEvent pending[4]{};
    for (int i = 0; i < 4; ++i) {
        pending[i].encEpoch = i == 0 ? 6 : 7;
        pending[i].seq = static_cast<uint16_t>(i + 1);
    }
    coop::world::ConsumeSupplyDrops(pending, 7, 3);
    CHECK(pending[0].encEpoch == 6);
    CHECK(!pending[1].encEpoch && !pending[2].encEpoch);
    CHECK(pending[3].encEpoch == 7 && pending[3].seq == 4);
}

static void B432SpawnHandle()
{
    CHECK(coop::SpawnHandleMoved(0x1000, 7, 0x2000, 9));     // real Lev -> new copy
    CHECK(coop::SpawnHandleMoved(0, 0, 0x2000, 9));          // no spawn before -> new copy
    CHECK(coop::SpawnHandleMoved(0x1000, 7, 0x1000, 9));     // same slot reused by a new process
    CHECK(!coop::SpawnHandleMoved(0x1000, 7, 0x1000, 7));    // the level's own spawn moved: not ours
    CHECK(!coop::SpawnHandleMoved(0x1000, 7, 0, 0));         // spawn failed
    CHECK(ToStringId64("lev") == 0x127282191DCC5414ull);     // the shared name in the logs
    CHECK(ToStringId64("pnr-copy-1") != ToStringId64("pnr-copy-2"));
    // kill-entity redirect
    CHECK(coop::KillNeedsRedirect(0x00, 0x1000, 0x2000));      // spawner points at the real Lev, we kill our copy
    CHECK(!coop::KillNeedsRedirect(0x00, 0x2000, 0x2000));     // killing the live spawn itself: native path
    CHECK(!coop::KillNeedsRedirect(0x10, 0x1000, 0x2000));     // multi-spawn already kills the named process
    CHECK(!coop::KillNeedsRedirect(0x00, 0, 0x2000));          // no live spawn: native falls back to the direct kill
}

static void B429WorldPosFootsteps()
{
    CHECK(coop::IsOneShotPosSfx(2u, 0x1234ull));
    CHECK(!coop::IsOneShotPosSfx(1u, 0x1234ull));                                 // looping skipped
    CHECK(!coop::IsOneShotPosSfx(3u, 0x1234ull));                                 // looping + one-shot skipped
    CHECK(!coop::IsOneShotPosSfx(2u, 0ull));                                      // null sound skipped
    // Owner match vs owner=0 foot-proximity match
    CHECK(coop::IsPosSfxNearPlayerFeet(42, 42, 100.0f, 100.0f, 100.0f, 0.0f, 0.0f, 0.0f));
    CHECK(!coop::IsPosSfxNearPlayerFeet(99, 42, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f));
    CHECK(coop::IsPosSfxNearPlayerFeet(0, 42, 0.4f, 0.1f, -0.3f, 0.0f, 0.0f, 0.0f));
    CHECK(!coop::IsPosSfxNearPlayerFeet(0, 42, 1.5f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f));   // too far horizontally
    CHECK(!coop::IsPosSfxNearPlayerFeet(0, 42, 0.1f, 0.9f, 0.1f, 0.0f, 0.0f, 0.0f));   // too high vertically
    const float nan = std::numeric_limits<float>::quiet_NaN();
    CHECK(!coop::IsPosSfxNearPlayerFeet(0, 42, nan, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f));
    // World-space replay: partner pos sounds and unk4==4 footsteps/foley use world space; enemies/weapons stay attached
    CHECK(coop::ShouldReplaySfxAtWorldPos(0, coop::kCoopSfxPosJoint, 0));
    CHECK(coop::ShouldReplaySfxAtWorldPos(0, 0xABCDull, 4));
    CHECK(!coop::ShouldReplaySfxAtWorldPos(0, 0xABCDull, 0));                     // weapon/bag/other attached
    CHECK(!coop::ShouldReplaySfxAtWorldPos(0x9999ull, coop::kCoopSfxPosJoint, 4)); // enemy sounds stay attached
}

// an enemy's sounds / lines come only from its AI owner : host-owned from the host, delegated from the client
// encounter end sync (protocol 80 NEVT_COOP_ENC_END) -- end-state test and the client's step schedule
static void B442EncounterEnd()
{
    CHECK(sizeof(CoopEncEndEvent) == 5);
    CHECK(static_cast<int>(NEVT_COOP_ENC_END) == static_cast<int>(NEVT_COOP_WORKBENCH) + 1);
    CHECK(coop::EncStateComplete(0xC3FD98C31DBE1BCEull, false));     // encounter-success-continue
    CHECK(coop::EncStateComplete(0x0DE675B82BA7A936ull, false));     // encounter-success-reset
    CHECK(coop::EncStateComplete(0x74B71A560CD7320Aull, false));     // wait-for-post-flow-encounter-complete
    CHECK(coop::EncStateComplete(0x860726577DC9B85Aull, true));      // wait-for-post-flow-run-complete after a win
    CHECK(!coop::EncStateComplete(0x860726577DC9B85Aull, false));    // ... after a fail
    CHECK(!coop::EncStateComplete(0x7CE3A5D28BE64F9Aull, true));     // still 'encounter
    CHECK(!coop::EncStateComplete(0x96D87EA8EC544E00ull, true));     // encounter-success can still go to encounter-fail (Death)
    CHECK(!coop::EncStateComplete(0, true));
    CHECK(coop::EncEndStepDue(-1.0f) == coop::EncEndStep::Wait);
    CHECK(coop::EncEndStepDue(std::numeric_limits<float>::quiet_NaN()) == coop::EncEndStep::Wait);
    CHECK(coop::EncEndStepDue(5.99f) == coop::EncEndStep::Wait);
    CHECK(coop::EncEndStepDue(6.0f) == coop::EncEndStep::KillLeftovers);
    CHECK(coop::EncEndStepDue(9.0f) == coop::EncEndStep::ForceMode);
    CHECK(coop::EncEndStepDue(19.9f) == coop::EncEndStep::ForceMode);
    CHECK(coop::EncEndStepDue(20.0f) == coop::EncEndStep::ForceEncounter);
    CHECK(coop::EncEndStepDue(500.0f) == coop::EncEndStep::ForceEncounter);
}

// HUNTED timer follow + wire
static void B443HuntedTimer()
{
    CHECK(sizeof(CoopHuntedEvent) == 7);
    CHECK(static_cast<int>(NEVT_COOP_HUNTED) == static_cast<int>(NEVT_COOP_OBJSFX) + 1);
    CHECK(coop::HuntedFollowSecs(120, 119) == -1);        // barrier head start: left alone
    CHECK(coop::HuntedFollowSecs(120, 121) == -1);
    CHECK(coop::HuntedFollowSecs(100, 130) == 101);       // the host paused 30 s: we follow
    CHECK(coop::HuntedFollowSecs(130, 100) == 129);       // we paused: back up to the host
    CHECK(coop::HuntedFollowSecs(40, 38) == 39);
    CHECK(coop::HuntedFollowSecs(15, 40) == -1);          // never into the last 15 s (== 13 / 10 / 5 / 0 one-shots)
    CHECK(coop::HuntedFollowSecs(40, 15) == -1);
    CHECK(coop::HuntedFollowSecs(-1, 60) == -1);          // unreadable
    CHECK(coop::HuntedFollowSecs(32000, 60) == -1);       // garbage
    // the host spawned an enemy we have not
    CHECK(coop::HuntedSpawnNow(false, 5));
    CHECK(coop::HuntedSpawnNow(false, 2));
    CHECK(coop::HuntedSpawnNow(false, 1));                // the script's next tick is up to 1 s away
    CHECK(!coop::HuntedSpawnNow(true, 5));                // already due: a second go would put us one ahead
    CHECK(!coop::HuntedSpawnNow(false, 0));
    CHECK(!coop::HuntedSpawnNow(false, -1));
    CHECK(!coop::HuntedSpawnNow(false, 100000));          // garbage
}

// card modifiers slow-time-on-headshot / time-limit + run digest (protocol 82)
static void B444RunState2()
{
    CHECK(sizeof(CoopSlowTimeEvent) == 10 && sizeof(CoopTimeLimitEvent) == 8 && sizeof(CoopRunDigest) == 34);
    CHECK(static_cast<int>(NEVT_COOP_SLOWTIME) == static_cast<int>(NEVT_COOP_HOLSTER_MODS) + 1);
    CHECK(static_cast<int>(NEVT_COOP_RUNDIGEST) == static_cast<int>(NEVT_COOP_SLOWTIME) + 2);
    CHECK(coop::SlowTimeStarted(false, 0.0f, true, 0.9f));        // the bool rose
    CHECK(!coop::SlowTimeStarted(true, 0.9f, true, 0.88f));       // counting down
    CHECK(coop::SlowTimeStarted(true, 0.3f, true, 0.9f));         // a new headshot restarted it
    CHECK(!coop::SlowTimeStarted(true, 0.9f, false, 0.0f));       // ended
    CHECK(!coop::SlowTimeStarted(false, 0.0f, true, 1000.0f));    // garbage
    CHECK(coop::SlowTimeShouldApply(0.9f, false, 0.0f));          // ours is off: start it
    CHECK(!coop::SlowTimeShouldApply(0.9f, true, 0.85f));         // ours already runs (our own coming back): no echo
    CHECK(coop::SlowTimeShouldApply(0.9f, true, 0.2f));           // the partner's restart: extend ours
    CHECK(!coop::SlowTimeShouldApply(0.0f, false, 0.0f));
    CHECK(coop::TimeLimitFollowSecs(100.0f, 99.5f) < 0.0f);       // close enough
    CHECK(coop::TimeLimitFollowSecs(100.0f, 130.0f) == 100.0f);   // our wave ended later: back to the host's
    CHECK(coop::TimeLimitFollowSecs(130.0f, 100.0f) == 130.0f);   // we paused
    CHECK(coop::TimeLimitFollowSecs(120.0f, 0.0f) == 120.0f);     // ours not started yet
    CHECK(coop::TimeLimitFollowSecs(1.5f, 40.0f) < 0.0f);         // never into the last 2 s
    CHECK(coop::TimeLimitFollowSecs(0.0f, 40.0f) < 0.0f);         // the host's not started
    CHECK(coop::TrapRngCatchUp(0x1234, 3, 0x1234, 5) == 2);
    CHECK(coop::TrapRngCatchUp(0x1234, 5, 0x1234, 3) == 0);       // we are ahead: the partner catches up
    CHECK(coop::TrapRngCatchUp(0x1234, 3, 0x9999, 5) == 0);       // other seed = other run
    CHECK(coop::TrapRngCatchUp(0, 3, 0, 5) == 0);
    CHECK(coop::TrapRngCatchUp(0x1234, 0, 0x1234, 200) == 0);     // too far apart
}

static void B441EnemySoundOwner()
{
    CHECK(coop::IsFromEnemyAiOwner(false, 0, false));      // client: the host's own enemy, from the host
    CHECK(!coop::IsFromEnemyAiOwner(false, 0, true));      // client: our client-owned enemy speaks here, the host's echo is dropped
    CHECK(!coop::IsFromEnemyAiOwner(false, 1, false));     // client: never from another client
    CHECK(coop::IsFromEnemyAiOwner(true, 1, true));        // host: a delegated enemy, from its client
    CHECK(!coop::IsFromEnemyAiOwner(true, 1, false));      // host: our own enemy, a client's copy of it is not the owner
    CHECK(sizeof(CoopVoxEvent) == 24 && sizeof(CoopVoxEvent) <= 200);
}

// PlayerNetState.healthPct (protocol 80) -- the partner health bar's fraction, 0 only when dead
static void B442PartnerHealthByte()
{
    CHECK(offsetof(PlayerNetState, healthPct) == 38 && offsetof(PlayerNetState, eventBuf) == 182 && sizeof(PlayerNetState) == 1206);
    CHECK(CoopHealthByte(0.0f, 0.5f) == 0 && CoopHealthByte(-5.0f, 1.0f) == 0);
    CHECK(CoopHealthByte(std::numeric_limits<float>::quiet_NaN(), 1.0f) == 0);
    CHECK(CoopHealthByte(100.0f, 1.0f) == 255 && CoopHealthByte(150.0f, 1.7f) == 255);
    CHECK(CoopHealthByte(50.0f, 0.5f) == 128 && CoopHealthByte(30.0f, 0.24f) == 61);
    CHECK(CoopHealthByte(1.0f, 0.0f) == 1 && CoopHealthByte(1.0f, 0.001f) == 1);           // alive never reads as dead
    CHECK(CoopHealthByte(1.0f, std::numeric_limits<float>::quiet_NaN()) == 1);
}

// enemy status effects (NEVT_COOP_ENEMY_STATUS) and the copy hazard-tick filter
static void B442EnemyStatus()
{
    CHECK(sizeof(CoopEnemyStatusEvent) == 23 && sizeof(CoopEnemyStatusEvent) <= 200);
    CHECK(static_cast<int>(NEVT_COOP_ENEMY_STATUS) == static_cast<int>(NEVT_COOP_ENC_END) + 1);
    CHECK(coop::StatusSeqNewer(2, 1) && !coop::StatusSeqNewer(1, 2) && !coop::StatusSeqNewer(5, 5));
    CHECK(coop::StatusSeqNewer(0, 0xFFFF) && coop::StatusSeqNewer(3, 0xFFF0) && !coop::StatusSeqNewer(0xFFF0, 3));   // wrap
    {   // 4.074 s owner stun, one application, dropped confirmations and transfer.
        CHECK(coop::HandoffStatus(coop::kCoopStatusBurning,0) == coop::kCoopStatusBurning);
        CHECK(coop::HandoffStatus(0,coop::kCoopStatusStunned) == 0);
        CHECK(coop::HandoffStatus(0xff,coop::kCoopStatusStunned) == coop::kCoopStatusStunned);
        coop::EnemyStatusTx tx;
        constexpr int64_t second = 1288490200000LL;
        int64_t end = 3 * second, until = 0;
        CHECK(tx.Due(coop::kCoopStatusStunned, 0, 0));
        CHECK(!tx.Due(coop::kCoopStatusStunned, 0, .1f));
        for (int i=1; i<=8; ++i) {
            CHECK(tx.Due(coop::kCoopStatusStunned, 0, .5f*i));
            if (i != 3 && coop::RenewMirrorStun(end,end,i*second/2,until)) end = until;
        }
        CHECK(end > 4*second + second/10 && end <= 6*second);
        CHECK(tx.Due(0, 0, 4.074f) && !tx.Due(0, 0, 5));
        CHECK(!coop::RenewMirrorStun(0,end,4*second,until));
        CHECK(!coop::RenewMirrorStun(end,end+1,4*second,until));
        CHECK(!coop::RenewMirrorStun(end,end,end,until));
        CHECK(!coop::RenewMirrorStun(0x7000000000000000LL,0x7000000000000000LL,0,until));
        CHECK(tx.Due(coop::kCoopStatusStunned, 3.f, 6.f));
        CHECK(!tx.Due(coop::kCoopStatusStunned, 2.f, 7.f));
        tx = {0xff,0};
        CHECK(tx.Due(0,0,8.f));
    }
    CHECK(coop::StunCopySecs(6263193.5f) == coop::kStunCopyUntimedSecs);       // owner's stun has no timer (0x7000.. end tick)
    CHECK(coop::StunCopySecs(std::numeric_limits<float>::quiet_NaN()) == coop::kStunCopyUntimedSecs);
    CHECK(coop::StunCopySecs(7.1f) == 7.1f && coop::StunCopySecs(30.0f) == 10.0f && coop::StunCopySecs(0.0f) == 3.0f && coop::StunCopySecs(-2.0f) == 3.0f);
    CHECK(coop::IsCopyHazardTick(3, 0));                                        // spore cloud
    CHECK(coop::IsCopyHazardTick(4, 0x2A3164CB4A1C95D9ull));                    // burning / standing in fire ('molotov)
    CHECK(!coop::IsCopyHazardTick(4, 0x4C371CCAC251202Full));                   // a flamethrower hit stays a hit
    CHECK(!coop::IsCopyHazardTick(1, 0x2A3164CB4A1C95D9ull));                   // melee
    CHECK((coop::kCoopStatusRequest & (coop::kCoopStatusBurning | coop::kCoopStatusStunned)) == 0);
    CHECK((coop::kCoopStatusPull & (coop::kCoopStatusBurning | coop::kCoopStatusStunned | coop::kCoopStatusFlashlight | coop::kCoopStatusArmed | coop::kCoopStatusReacting | coop::kCoopStatusRequest)) == 0);
    CHECK((coop::kCoopStatusReacting & (coop::kCoopStatusBurning | coop::kCoopStatusStunned | coop::kCoopStatusFlashlight | coop::kCoopStatusArmed | coop::kCoopStatusRequest)) == 0);
}

// enemy flashlight status bit + copy decision, Infected acid bursts on NEVT_COOP_ENEMY_THROW
static void B443EnemyGaps()
{
    CHECK((coop::kCoopStatusFlashlight & (coop::kCoopStatusBurning | coop::kCoopStatusStunned | coop::kCoopStatusRequest)) == 0);
    CHECK(coop::DecideEnemyLight(false, -1, false) == 0);                     // no light, none wanted
    CHECK(coop::DecideEnemyLight(true, -1, false) == (coop::kEnemyLightSpawn | coop::kEnemyLightOn));
    CHECK(coop::DecideEnemyLight(true, -1, true) == 0);                       // spawned once already: never again
    CHECK(coop::DecideEnemyLight(true, 0, false) == coop::kEnemyLightOn);
    CHECK(coop::DecideEnemyLight(false, 1, true) == coop::kEnemyLightOff);
    CHECK(coop::DecideEnemyLight(true, 1, false) == 0 && coop::DecideEnemyLight(false, 0, false) == 0);
    CHECK(CoopEnemyThrowKindOk(kInfBurstAttack) && CoopEnemyThrowKindOk(kInfBurstDeath));
    CHECK(kInfBurstAttack != kProjKindPustule && kInfBurstDeath != kProjKindThrowable && kInfBurstDeath != kProjKindGrenade);
    CoopEnemyThrowEvent t{};
    t.kind = kInfBurstDeath;                                                    // item / from / to / vel all 0 on the wire
    CHECK(CoopEnemyThrowSanitize(t) && t.to[0] == 0.0f && t.to[2] == 0.0f);
    t.kind = kInfBurstAttack; CHECK(CoopEnemyThrowSanitize(t));
}

// NEVT_COOP_FLAME wire format (partner flamethrower)
static void B442FlameWire()
{
    CHECK(sizeof(CoopFlameEvent) == 140 && sizeof(CoopFlameEvent) <= 200 && sizeof(CoopFlameBall) == 10);
    CHECK(offsetof(CoopFlameEvent, alive) == 4 && offsetof(CoopFlameEvent, origin) == 8 && offsetof(CoopFlameEvent, balls) == 20);
    CHECK(offsetof(CoopFlameBall, pos) == 1 && offsetof(CoopFlameBall, vel) == 7);
    CHECK(CoopFlameWireSize(0) == 20 && CoopFlameWireSize(2) == 40 && CoopFlameWireSize(12) == 140);
    CHECK(CoopFlameWireSize(99) == 140 && CoopFlameWireSize(-1) == 20);
    // alive mask: bit i = ball (newest - i); wraps at 256; 32-ball window
    CHECK(CoopFlameBallAlive(10, 0x1u, 10) && !CoopFlameBallAlive(10, 0x1u, 9));
    CHECK(CoopFlameBallAlive(10, 0x4u, 8) && !CoopFlameBallAlive(10, 0x4u, 11));          // 11 is "newer" = age 255 -> dead
    CHECK(CoopFlameBallAlive(2, 0x8u, 255));                                               // 2 - 255 wraps to age 3
    CHECK(!CoopFlameBallAlive(40, 0xFFFFFFFFu, 8) && CoopFlameBallAlive(40, 0x80000000u, 9));
    CHECK(!CoopFlameBallAlive(0, 0u, 0));                                                  // the stop event ends every ball
    // quantization clamps and drops NaN (the receiver validates floats again before any bound frame)
    CHECK(CoopFlameCm(1.234f) == 123 && CoopFlameCm(-0.5f) == -50 && CoopFlameCm(1000.0f) == 32767 && CoopFlameCm(-1000.0f) == -32767);
    CHECK(CoopFlameCm(std::numeric_limits<float>::quiet_NaN()) == 0 && CoopFlameCm(std::numeric_limits<float>::infinity()) == 32767);
    CHECK(CoopFlameMps(50.4f) == 50 && CoopFlameMps(-300.0f) == -127 && CoopFlameMps(std::numeric_limits<float>::quiet_NaN()) == 0);
    CHECK(coop::IsPlayerOnlyNpcFireWeapon(coop::kFlamethrowerSid));                        // per-shot skip stays
}

static void B444CapSwap()
{
    const float d[4] = { 3.0f, 22.0f, NAN, 9.0f };
    CHECK(coop::aggro::PickCapSwap(d, 4, 10.0f, coop::aggro::kCapSwapMargin) == 1);   // 22 m > 10 + 5
    CHECK(coop::aggro::PickCapSwap(d, 4, 17.5f, coop::aggro::kCapSwapMargin) == -1);  // 22 m is not 5 m farther
    CHECK(coop::aggro::PickCapSwap(d, 4, NAN, coop::aggro::kCapSwapMargin) == -1);
    CHECK(coop::aggro::PickCapSwap(nullptr, 0, 1.0f, coop::aggro::kCapSwapMargin) == -1);
    const float nan2[2] = { NAN, NAN };
    CHECK(coop::aggro::PickCapSwap(nan2, 2, 0.0f, coop::aggro::kCapSwapMargin) == -1);
}

static void B443CopyStance()
{
    CHECK(coop::CopyStanceBits(false, false, true) == 0);
    CHECK(coop::CopyStanceBits(true, false, true) == 1);
    CHECK(coop::CopyStanceBits(false, true, true) == 2);
    CHECK(coop::CopyStanceBits(true, true, true) == 3);
    CHECK(coop::CopyStanceBits(false, true, false) == 1);    // no crawl demeanor on this NPC: crouched, never prone
    CHECK(coop::CopyStanceBits(true, true, false) == 1);
    CHECK(coop::CopyStanceBits(true, false, false) == 1);    // crouched is native without a demeanor (cover)
}

// music level packing / merge (exe+3549D90 levels 0, 1, 2, 5) and the audio state event layout
static void B443AudioState()
{
    CHECK(coop::PackMusicLevels(0, 0) == coop::kMusicLevelValid);
    CHECK(coop::PackMusicLevels(5, 2) == (coop::kMusicLevelValid | 0x205u));
    CHECK(coop::PackMusicLevels(-3, 99) == (coop::kMusicLevelValid | 0x500u));             // wire values clamped to 0..5
    int32_t w[2];
    coop::MergeMusicLevels(0, 0, coop::PackMusicLevels(5, 5), w);                           // partner in combat, we are not
    CHECK(w[0] == 5 && w[1] == 5);
    coop::MergeMusicLevels(5, 1, coop::PackMusicLevels(2, 2), w);                           // per field, the higher wins
    CHECK(w[0] == 5 && w[1] == 2);
    coop::MergeMusicLevels(1, 2, coop::kMusicLevelValid, w);                                // partner calm: ours stays
    CHECK(w[0] == 1 && w[1] == 2);
    CHECK(sizeof(CoopAudioStateEvent) == 6 && sizeof(CoopAudioStateEvent) <= 200);
    CHECK(offsetof(CoopAudioStateEvent, level0) == 2 && offsetof(CoopAudioStateEvent, spotSlot) == 5);
    CHECK(static_cast<int>(NEVT_COOP_AUDIOSTATE) == static_cast<int>(NEVT_COOP_HUNTED) + 1);
    CHECK(coop::StatusSeqNewer(1, 0) && coop::StatusSeqNewer(0, 65535) && !coop::StatusSeqNewer(7, 7) && !coop::StatusSeqNewer(6, 7));
}

// every holstered weapon on the copy -- wire layout and the prop carry-over by weapon id
static void B443HolsterList()
{
    using coop::backpack::MatchHolsterProps;
    using namespace coop::backpack;
    CHECK(offsetof(CoopHolsterEvent, mount) == 80 && sizeof(CoopBackMount) == 12);
    // Shotgun in secondary slot, pistol first. A half-turn is preserved, not hardcoded.
    CoopHolsterEvent e{};
    e.count = 2;
    e.weapon[0] = 0x70BA08B56A9B22DDull;
    e.weapon[1] = 0x6B18F8F12B2690B2ull;
    e.slot[1] = 1;
    float xf[8] = {0.0123f,-0.1452f,0.091f,0,0,1,0,0}, decoded[8]{};
    e.mount[1] = EncodeBackMount(kBackPoint2, xf);
    uint64_t list[2] = {e.weapon[0],e.weapon[1]};
    const int index = HolsterIndex(list,e.count,e.weapon[1]);
    CHECK(index == 1 && e.slot[index] == 1);
    CHECK(HolsterIndex(list,2,0) == -1 && HolsterIndex(list,1,e.weapon[1]) == -1);
    CHECK(DecodeBackMount(e.mount[1],decoded) == kBackPoint2);
    CHECK(std::fabs(decoded[5]) > 0.999f && std::fabs(decoded[7]) < 0.002f);
    CHECK(std::fabs(decoded[0]-xf[0]) < .00051f && std::fabs(decoded[1]-xf[1]) < .00051f);
    CHECK(DecodeBackMount(e.mount[0],decoded) == 0);
    xf[5] = 0; xf[7] = 1;
    CHECK(DecodeBackMount(EncodeBackMount(kBackPoint1,xf),decoded) == kBackPoint1 && decoded[7] > 0.999f);
    for (uint64_t p : { 0xD759D160824B4341ull, 0x0AA4FA955366785Cull, 0x182DF3111B872B0Bull, 0x102FE183E38DFF94ull })   // hip, both second pistol points, melee
        CHECK(DecodeBackMount(EncodeBackMount(p,xf),decoded) == p && decoded[7] > 0.999f);
    CHECK(!EncodeBackMount(0x784A7089A57078E0ull,xf).point);              // rightHand is no holster
    e.mount[1].mm[0] = -1001;
    CHECK(!DecodeBackMount(e.mount[1],decoded));
    e.mount[1].mm[0] = 0; e.mount[1].point = 7;
    CHECK(!DecodeBackMount(e.mount[1],decoded));
    xf[0] = std::numeric_limits<float>::infinity();
    CHECK(!EncodeBackMount(kBackPoint1,xf).point);
    xf[0] = 0; xf[5] = std::numeric_limits<float>::quiet_NaN();
    CHECK(!EncodeBackMount(kBackPoint2,xf).point);
    xf[5] = xf[7] = 0;
    CHECK(!EncodeBackMount(kBackPoint2,xf).point);
    CHECK(sizeof(CoopHolsterEvent) == 176 && offsetof(CoopHolsterEvent, slot) == 2 && offsetof(CoopHolsterEvent, weapon) == 16);
    CHECK(static_cast<int>(NEVT_COOP_HOLSTER) == static_cast<int>(NEVT_COOP_WORLDOBJ) + 1);
    const uint64_t A = 0xA1, B = 0xB2, C = 0xC3, D = 0xD4;
    int f[kCoopHolsterMax];
    const uint64_t o1[] = { A, B, C }, n1[] = { B, A, D };
    MatchHolsterProps(o1, 3, n1, 3, f);
    CHECK(f[0] == 1 && f[1] == 0 && f[2] == -1);                       // kept by id whatever the order; D is new
    const uint64_t o2[] = { A }, n2[] = { A, A };
    MatchHolsterProps(o2, 1, n2, 2, f);
    CHECK(f[0] == 0 && f[1] == -1);                                    // one old prop serves one entry
    const uint64_t o3[] = { 0, B }, n3[] = { 0, B };
    MatchHolsterProps(o3, 2, n3, 2, f);
    CHECK(f[0] == -1 && f[1] == 1);                                    // id 0 never matches
    MatchHolsterProps(o1, 0, n1, 3, f);
    CHECK(f[0] == -1 && f[1] == -1 && f[2] == -1);                     // nothing before: all spawn
}

// gore piece union, wire layout, corpse rest gate
static void B444GoreSync()
{
    CHECK(static_cast<int>(NEVT_COOP_GORE) == static_cast<int>(NEVT_COOP_HOLDOUT_DMG) + 1);
    CHECK(sizeof(CoopGoreEvent) == 171 && offsetof(CoopGoreEvent, npc) == 4 && offsetof(CoopGoreEvent, level) == 15);   // severe
    CHECK(offsetof(CoopGoreEvent, rest) == 29 && offsetof(CoopGoreEvent, severe) == 41 && offsetof(CoopGoreEvent, piece) == 43);
    CHECK(CoopGoreWireSize(0) == 43 && CoopGoreWireSize(16) == 171 && CoopGoreWireSize(17) == 171 && CoopGoreWireSize(-3) == 43);
    uint64_t known[coop::kGoreKnownMax] = {};
    uint8_t n = 0;
    const uint64_t a[] = { 0xA, 0, 0xB, 0xA };
    CHECK(coop::GoreLearn(known, n, a, 4) == 2 && n == 2);              // zero and repeats skipped
    CHECK(coop::GoreLearn(known, n, a, 4) == 0 && n == 2);              // nothing new: nothing to send
    const uint64_t b[] = { 0xB, 0xC };
    CHECK(coop::GoreLearn(known, n, b, 2) == 1 && coop::GoreKnows(known, n, 0xC) && !coop::GoreKnows(known, n, 0xD));
    uint64_t many[40];
    for (int i = 0; i < 40; ++i) many[i] = 0x100 + i;
    CHECK(coop::GoreLearn(known, n, many, 40) == coop::kGoreKnownMax - 3 && n == coop::kGoreKnownMax);
    CHECK(coop::GoreLearn(known, n, many, 40) == 0);                     // full: no resend storm
    CHECK(!coop::GoreRestMoveOk(0.01f, 0.0f) && coop::GoreRestMoveOk(1.0f, 0.5f) && !coop::GoreRestMoveOk(1.0f, 1.5f));
    CHECK(coop::GoreRestMoveOk(16.0f, -1.0f) && !coop::GoreRestMoveOk(16.5f, 0.0f));
}

// severed pieces: state slots at level 3, severed known-keys, spawn gate
static void B445GoreSevere()
{
    uint8_t areas[0x38] = {};
    areas[0] = 0x01; areas[2] = 3;                                      // area 0 (head) severed, piece slot 0
    areas[4] = 0x06; areas[6] = 2;                                      // area 1 at level 2: slots 1, 2
    areas[13 * 4 + 1] = 0x80; areas[13 * 4 + 2] = 3;                    // area 13 severed: slot 15
    CHECK(coop::GoreSevereSlots(areas) == 0x8001);
    areas[2] = 1;
    CHECK(coop::GoreSevereSlots(areas) == 0x8000);
    const uint64_t sid[] = { 0xA, 0, 0xB };
    uint64_t keys[6] = {};
    CHECK(coop::GoreKeys(sid, 3, 0x0004, keys) == 3 && keys[0] == 0xA && keys[1] == 0xB && keys[2] == ~0xBull);
    uint64_t known[coop::kGoreKnownMax] = {};
    uint8_t n = 0;
    CHECK(coop::GoreLearn(known, n, keys, coop::GoreKeys(sid, 3, 0, keys)) == 2);          // head piece known at level 2
    CHECK(coop::GoreLearn(known, n, keys, coop::GoreKeys(sid, 3, 0x0001, keys)) == 1);     // later severed: new again, sent
    CHECK(coop::GoreLearn(known, n, keys, coop::GoreKeys(sid, 3, 0x0001, keys)) == 0);     // then quiet
    uint8_t snd[14] = {}, ours[14] = {};
    snd[0] = 3; ours[0] = 2;
    CHECK(coop::GoreSevereNeeded(snd, ours));
    ours[0] = 3;
    CHECK(!coop::GoreSevereNeeded(snd, ours));                         // severed here already: no second head
    CHECK(kCoopGorePlayer != kCoopGoreRest && kProtocolVersion == 98);
}

// traps + hazards wire event
static void B444HazardWire()
{
    CHECK(sizeof(CoopHazardEvent) == 34 && offsetof(CoopHazardEvent, obj) == 6 && offsetof(CoopHazardEvent, pos) == 22);
    CHECK(static_cast<int>(NEVT_COOP_HAZARD) == static_cast<int>(NEVT_COOP_GORE) + 1);
    CoopHazardEvent e{};
    e.kind = kCoopHazardTripwire; e.obj = 0x11; e.def = 0x22; e.pos[0] = 1.0f;
    CHECK(CoopHazardOk(e));
    e.obj = 0; CHECK(!CoopHazardOk(e));                                // a tripwire / barrel needs its name
    e.kind = kCoopHazardFx; CHECK(CoopHazardOk(e));                    // an ownerless blast has none
    e.def = 0; CHECK(!CoopHazardOk(e));                                // nothing to play without a definition
    e.def = 0x22; e.kind = 4; CHECK(!CoopHazardOk(e));
    e.kind = kCoopHazardBarrel; e.obj = 0x11; e.pos[2] = std::numeric_limits<float>::quiet_NaN(); CHECK(!CoopHazardOk(e));
    e.pos[2] = 2.0e5f; CHECK(!CoopHazardOk(e));
}

// a replayed enemy throw's attacks: the blast stays dropped, fire / gas only where the victim is not ours
static void B445LingeringTicks()
{
    const uint64_t molotov = 0x2A3164CB4A1C95D9ull, flamethrower = 0x4C371CCAC251202Full;
    CHECK(coop::ReplayThrowAttackDropped(2, 0, true, true));           // blast: the owner relays it
    CHECK(coop::ReplayThrowAttackDropped(2, 0, true, false));
    CHECK(!coop::ReplayThrowAttackDropped(4, molotov, true, true));    // fire on our player / our enemies: real here
    CHECK(!coop::ReplayThrowAttackDropped(3, 0, true, true));          // gas too
    CHECK(coop::ReplayThrowAttackDropped(4, molotov, true, false));    // on a follower copy / the puppet: the owner's world
    CHECK(coop::ReplayThrowAttackDropped(3, 0, true, false));
    CHECK(coop::ReplayThrowAttackDropped(4, flamethrower, true, true)); // other fire hits: dropped as before
    CHECK(!coop::ReplayThrowAttackDropped(4, molotov, false, false));  // not a replay: untouched
    CHECK(!coop::ReplayThrowAttackDropped(1, 0, true, false));         // melee / bullets never
    CHECK(!coop::ReplayThrowAttackDropped(0, 0, true, false));
}

// flamethrower ground flames (NEVT_COOP_FLAME_GROUND) + ball world hits (vel 0) + partner fire on our player
static void B446GroundFlame()
{
    CHECK(static_cast<int>(NEVT_COOP_FLAME_GROUND) == static_cast<int>(NEVT_COOP_SUPPLYDROP) + 1);
    CHECK(offsetof(CoopGroundFlameEvent, encEpoch) == 0 && offsetof(CoopGroundFlameEvent, flame) == 5);
    CHECK(sizeof(CoopGroundFlame) == 26 && sizeof(CoopGroundFlameEvent) == 187 && sizeof(CoopGroundFlameEvent) <= 200);
    CHECK(offsetof(CoopGroundFlame, def) == 12 && offsetof(CoopGroundFlame, arg) == 20 && offsetof(CoopGroundFlame, lifeCs) == 24);
    CHECK(CoopGroundFlameWireSize(0) == 5 && CoopGroundFlameWireSize(1) == 31 && CoopGroundFlameWireSize(7) == 187);
    CHECK(CoopGroundFlameWireSize(99) == 187 && CoopGroundFlameWireSize(-3) == 5);
    CoopGroundFlame f{};
    f.pos[0] = 10.0f; f.pos[1] = -2.0f; f.pos[2] = 300.0f; f.def = 0xD6FF00028922B08Bull; f.lifeCs = 1400;
    CHECK(CoopGroundFlameOk(f));
    f.lifeCs = 0; CHECK(!CoopGroundFlameOk(f));
    f.lifeCs = 1501; CHECK(!CoopGroundFlameOk(f));                                       // the sender never sends > 14.5 s
    f.lifeCs = 1400; f.def = 0; CHECK(!CoopGroundFlameOk(f));                             // add-flame int3s on an unknown def
    f.def = 1; f.pos[1] = std::numeric_limits<float>::quiet_NaN(); CHECK(!CoopGroundFlameOk(f));
    f.pos[1] = 2.0e5f; CHECK(!CoopGroundFlameOk(f));
    // which flames our PC sends: 14 s ss-fx-funcs flames of our player / weapon; never a copy's; molotov durations never
    CHECK(coop::GroundFlameSendable(13.95f, 1, false) && coop::GroundFlameSendable(14.0f, 2, true));
    CHECK(coop::GroundFlameSendable(11.0f, 0, false) && !coop::GroundFlameSendable(11.0f, 0, true));   // ownerless: not while the partner fires
    CHECK(!coop::GroundFlameSendable(13.9f, 3, false));                                   // a copy's flame (the partner's, added by us): no echo
    CHECK(!coop::GroundFlameSendable(6.0f, 1, false) && !coop::GroundFlameSendable(5.0f, 1, false) && !coop::GroundFlameSendable(1.0f, 1, false));
    CHECK(!coop::GroundFlameSendable(9999.0f, 1, false) && !coop::GroundFlameSendable(14.6f, 1, false) && !coop::GroundFlameSendable(10.0f, 1, false));
    CHECK(!coop::GroundFlameSendable(std::numeric_limits<float>::quiet_NaN(), 1, false));
    // a ball entry with vel 0 = that ball hit the world
    CoopFlameBall b{}; CHECK(CoopFlameBallStopped(b));
    b.vel[1] = -1; CHECK(!CoopFlameBallStopped(b));
    // the partner's fire on our player: friendly fire decides; never touches other victims / kinds / weapons
    const uint64_t molotov = 0x2A3164CB4A1C95D9ull;
    CHECK(coop::PartnerFireOnUsDropped(4, molotov, true, true, false));
    CHECK(!coop::PartnerFireOnUsDropped(4, molotov, true, true, true));
    CHECK(!coop::PartnerFireOnUsDropped(4, molotov, false, true, false) && !coop::PartnerFireOnUsDropped(4, molotov, true, false, false));
    CHECK(!coop::PartnerFireOnUsDropped(3, molotov, true, true, false) && !coop::PartnerFireOnUsDropped(4, 0x4C371CCAC251202Full, true, true, false));
}

// player trap mine wire event
static void B445TrapMineWire()
{
    CHECK(sizeof(CoopTrapMineEvent) == 52 && offsetof(CoopTrapMineEvent, mineId) == 6 && offsetof(CoopTrapMineEvent, bullet) == 8
        && offsetof(CoopTrapMineEvent, pos) == 24 && offsetof(CoopTrapMineEvent, rot) == 36);
    CHECK(static_cast<int>(NEVT_COOP_TRAPMINE) == static_cast<int>(NEVT_COOP_WAVECLOCK) + 1);
    CoopTrapMineEvent e{};
    e.op = kCoopTrapMinePlant; e.mineId = 1; e.bullet = 0x33; e.rot[3] = 1.0f;
    CHECK(CoopTrapMineOk(e));
    e.bullet = 0; CHECK(!CoopTrapMineOk(e));                           // a proxy needs the mine's def
    e.op = kCoopTrapMineBoom; CHECK(CoopTrapMineOk(e));                // went off: no def needed
    e.op = kCoopTrapMineTrigger; e.rot[3] = 0.0f; CHECK(CoopTrapMineOk(e));   // no rotation needed either
    e.mineId = 0; CHECK(!CoopTrapMineOk(e));                           // 0 is never a mine
    e.mineId = 2; e.op = kCoopTrapMineTaken; CHECK(CoopTrapMineOk(e));
    e.op = 6; CHECK(!CoopTrapMineOk(e));
    e.op = kCoopTrapMinePlant; e.bullet = 0x33; CHECK(!CoopTrapMineOk(e));   // planted without a rotation
    e.rot[3] = 1.0f; e.pos[1] = std::numeric_limits<float>::infinity(); CHECK(!CoopTrapMineOk(e));
    e.pos[1] = 0.0f; e.rot[0] = std::numeric_limits<float>::quiet_NaN(); CHECK(!CoopTrapMineOk(e));
}

// upgrades of the holstered weapons -- wire layout and the per-weapon store
static void B444HolsterMods()
{
    using coop::backpack::HolsterModsIndex;
    CHECK(sizeof(CoopHolsterModsEvent) == 53 && offsetof(CoopHolsterModsEvent, weaponId) == 2 && offsetof(CoopHolsterModsEvent, mods) == 18);
    CHECK(static_cast<int>(NEVT_COOP_HOLSTER_MODS) == static_cast<int>(NEVT_COOP_HAZARD) + 1);
    uint64_t ids[4] = { 0, 0xB2, 0, 0xD4 };
    CHECK(HolsterModsIndex(ids, 4, 0xB2, 0) == 1);                     // its own entry
    CHECK(HolsterModsIndex(ids, 4, 0xC3, 3) == 0);                     // first free one
    CHECK(HolsterModsIndex(ids, 4, 0, 0) == -1);                       // id 0 is never stored
    const uint64_t full[3] = { 0xA1, 0xB2, 0xC3 };
    CHECK(HolsterModsIndex(full, 3, 0xD4, 4) == 1);                    // full: the round robin slot
    CHECK(HolsterModsIndex(full, 3, 0xD4, -1) == 2);                   // never out of range
    CHECK(HolsterModsIndex(full, 0, 0xD4, 0) == -1);
}

// an enemy fighting the other side's character through a copy is run by that side; the player's one-shot AI noises
static void B445FoeSideAndNoise()
{
    using coop::aggro::FoeSide;
    CHECK(sizeof(CoopBuddyFoeEvent) == 14 && offsetof(CoopBuddyFoeEvent, npc) == 4 && offsetof(CoopBuddyFoeEvent, who) == 13);
    CHECK(sizeof(CoopNoiseEntry) == 28 && sizeof(CoopPlayerNoiseEvent) == 169 && offsetof(CoopPlayerNoiseEvent, e) == 1);
    CHECK(static_cast<int>(NEVT_COOP_BUDDY_FOE) == static_cast<int>(NEVT_COOP_TRAPMINE) + 1);
    CHECK(static_cast<int>(NEVT_COOP_PLAYER_NOISE) == static_cast<int>(NEVT_COOP_BUDDY_FOE) + 1);
    CHECK(coop::kBuddyFlagAiHidden == 0x10 && (coop::kBuddyFlagAiHidden & (coop::kBuddyFlagAlive | coop::kBuddyFlagArmed | coop::kBuddyFlagInMelee)) == 0);
    const float far = 1.0e9f, nan = std::numeric_limits<float>::quiet_NaN();
    CHECK(FoeSide(false, true, false, far, false, far) == 1);      // grabbing the partner's companion copy: the partner runs it
    CHECK(FoeSide(true, false, false, far, true, 1.0f) == -1);     // paired with our side: a target of the other side does not move it
    CHECK(FoeSide(true, true, false, far, false, far) == 0);       // both (cannot be): no rule
    CHECK(FoeSide(false, false, false, far, true, 3.9f) == 1);     // closing in on the copy
    CHECK(FoeSide(false, false, false, far, true, 4.0f) == 0);     // shooting from range: the hit relay does it
    CHECK(FoeSide(false, false, true, 2.0f, false, far) == -1);    // our own companion from close: stays ours
    CHECK(FoeSide(false, false, true, 2.0f, true, 2.0f) == 0);     // both close: the distance split decides
    CHECK(FoeSide(false, false, false, far, true, nan) == 0);      // NaN never moves an enemy
    CHECK(FoeSide(false, false, false, far, false, 1.0f) == 0);    // not its target
    CHECK(coop::aggro::kFoeHoldSec > 0.5f);
    CHECK(!CoopIsForwardedNoise(0) && !CoopIsForwardedNoise(0xB1AD73909357F21CULL) && !CoopIsForwardedNoise(0x3F4D6C8ACAE0D628ULL));
    CHECK(!CoopIsForwardedNoise(0x0AFB7CD9DFBC4B3EULL) && !CoopIsForwardedNoise(0x603671B8787C6F33ULL) && !CoopIsForwardedNoise(0x77E7756CD557B406ULL));
    CHECK(CoopIsForwardedNoise(0x18A03DF4144E5BD6ULL) && CoopIsForwardedNoise(0x202C6A8A1DC0C164ULL) && CoopIsForwardedNoise(0xA0B44F049D876268ULL));
    CoopNoiseEntry n{ 0x18A03DF4144E5BD6ULL, { 1.0f, 2.0f, 3.0f }, 1.0f, 0 };
    CHECK(CoopNoiseOk(n));
    n.loud = nan; CHECK(!CoopNoiseOk(n));
    n.loud = -1.0f; CHECK(!CoopNoiseOk(n));
    n.loud = 1.0f; n.pos[1] = std::numeric_limits<float>::infinity(); CHECK(!CoopNoiseOk(n));
    n.pos[1] = 2.0e5f; CHECK(!CoopNoiseOk(n));
    n.pos[1] = 2.0f; n.type = 0xB1AD73909357F21CULL; CHECK(!CoopNoiseOk(n));
}

// wave clock follow (ASSAULT / CAPTURE / HUNTED countdown) + wire
static void B444WaveClock()
{
    using coop::WaveClockFollow;
    using coop::kWaveClockKeep;
    CHECK(sizeof(CoopWaveClockEvent) == 12 && offsetof(CoopWaveClockEvent, secs) == 8 && offsetof(CoopWaveClockEvent, budget) == 11);
    CHECK(static_cast<int>(NEVT_COOP_WAVECLOCK) == static_cast<int>(NEVT_COOP_RUNDIGEST) + 1);
    CHECK(WaveClockFollow(1, 1, 15, 1, 1, 14) == kWaveClockKeep);   // 1 s apart: left alone
    CHECK(WaveClockFollow(1, 1, 15, 1, 1, 5) == 15);                // we ran on while the host sat at its bench
    CHECK(WaveClockFollow(1, 1, 15, 1, 1, 16) == kWaveClockKeep && WaveClockFollow(1, 1, 15, 1, 1, 16, true) == 15);   // 1 s behind: late in ASSAULT / CAPTURE
    CHECK(WaveClockFollow(1, 1, 0, 1, 1, 1, true) == 0 && WaveClockFollow(1, 1, 15, 1, 1, 13, true) == 14);
    CHECK(WaveClockFollow(1, 1, 15, 1, 1, 15, true) == kWaveClockKeep && WaveClockFollow(1, 1, 15, 1, 1, 14, true) == kWaveClockKeep);
    // two 1 Hz counts of any phase, both PCs look 4 times a second, 0.1 s on the way: when our wave comes against the host's (1/100 s)
    for (const bool killEnded : { false, true }) {
        int first = 1000, last = -1000, writes = 0;
        for (int phase = 0; phase < 100; ++phase) for (int start = 11; start <= 13; ++start) {
            int host = 12, mine = start, sent = 12, seen = 12, hostEnd = 0, myEnd = 0, n = 0;
            for (int t = 1; !hostEnd || !myEnd; ++t) {
                if (t % 100 == 0 && --host < 0 && !hostEnd) hostEnd = t;
                if (t % 100 == phase && --mine < 0 && !myEnd) myEnd = t;
                if (t % 25 == 7) sent = host;
                if (t % 25 == 17) seen = sent;
                const int to = myEnd || t % 25 != phase * 7 % 25 ? kWaveClockKeep : WaveClockFollow(1, 1, seen, 1, 1, mine, killEnded);
                if (to != kWaveClockKeep) { mine = to; ++n; }
            }
            first = (std::min)(first, myEnd - hostEnd); last = (std::max)(last, myEnd - hostEnd); writes = (std::max)(writes, n);
        }
        std::printf("  our wave against the host's, %-20s %+.2f .. %+.2f s, at most %d corrections\n", killEnded ? "ASSAULT / CAPTURE:" : "clock-ended modes:", first / 100.0, last / 100.0, writes);
        if (killEnded) CHECK(last <= 40 && first >= -115 && writes <= 3);
    }
    CHECK(WaveClockFollow(1, 1, 3, 1, 1, 18) == 3);                 // we paused: down to the host's
    CHECK(WaveClockFollow(2, 2, -1, 1, 1, 12) == -1);               // the host already spawned wave 2: ours now
    CHECK(WaveClockFollow(1, 3, 10, 1, 1, 12) == -1);               // two behind: go (the next round follows)
    CHECK(WaveClockFollow(2, 1, -1, 1, 1, 12) == kWaveClockKeep);   // host in the wave we just left: no change
    CHECK(WaveClockFollow(1, 0, 20, 1, 1, 12) == kWaveClockKeep);   // we are ahead: never backwards
    CHECK(WaveClockFollow(1, 1, 15, 2, 1, -1) == kWaveClockKeep);   // not counting here
    CHECK(WaveClockFollow(1, 1, 15, 1, 1, -1) == kWaveClockKeep);   // countdown before its init / at its end
    CHECK(WaveClockFollow(1, 1, 4000, 1, 1, 5) == kWaveClockKeep);  // garbage
    CHECK(coop::WaveClockStale(1, 2, 2, 2));                        // host counts down after wave 2, we are still in it
    CHECK(coop::WaveClockStale(2, 3, 2, 2));                        // host already in wave 3
    CHECK(!coop::WaveClockStale(2, 2, 2, 2));                       // same wave on both
    CHECK(!coop::WaveClockStale(1, 1, 2, 2));                       // host behind (we spawned early): not stale
    CHECK(!coop::WaveClockStale(1, 3, 1, 2));                       // we count down: the follow handles it
    // we finished wave 1, the host is still in it: our countdown never reaches 0 alone
    CHECK(coop::WaveClockHold(2, 1, 1, 1, 1) && coop::WaveClockHold(2, 1, 1, 1, 0));
    CHECK(!coop::WaveClockHold(2, 1, 1, 1, 2) && !coop::WaveClockHold(2, 1, 1, 1, -1));   // above the hold / not counting
    CHECK(!coop::WaveClockHold(1, 1, 1, 1, 1) && !coop::WaveClockHold(2, 2, 1, 1, 1) && !coop::WaveClockHold(2, 1, 2, 1, 1));   // host counts / host ahead / we are in a wave
    CHECK(coop::WaveClockSeqNewer(1, 0) && coop::WaveClockSeqNewer(0, 255) && !coop::WaveClockSeqNewer(7, 7) && !coop::WaveClockSeqNewer(6, 7));
}

// the 12 bag looks of the engine's bag spawn (exe+AFD7F0 + dc1/sp-bonuses.bin swap maps)
static void B445BagLooks()
{
    using namespace coop::backpack;
    auto fnv = [](const char* s) { uint64_t h = 0xCBF29CE484222325ull; for (; *s; ++s) h = (h ^ static_cast<uint8_t>(*s)) * 0x100000001B3ull; return h; };
    CHECK(kBackpackLookCount == 12);
    for (uint8_t i = 0; i < kBackpackLookCount; ++i) {
        CHECK(fnv(kBackpackLooks[i].name) == kBackpackLooks[i].sid);          // the name spawn-attachable hashes = the engine's look id
        CHECK(BackpackLookKindFromSid(kBackpackLooks[i].sid, 0) == i);
        CHECK(std::strcmp(BackpackLookName(i), kBackpackLooks[i].name) == 0);
    }
    CHECK(BackpackLookKindFromSid(0, 1) == 1 && BackpackLookKindFromSid(0xA4EA1EB122AE8453ull, 0) == 0);   // no / unknown look: the old rule
    CHECK(BackpackLookBaseKind(0) == 0 && BackpackLookBaseKind(1) == 1 && BackpackLookBaseKind(2) == 0 && BackpackLookBaseKind(4) == 1);
    CHECK(BackpackLookBaseKind(6) == 1 && BackpackLookBaseKind(8) == 0 && BackpackLookBaseKind(11) == 1 && BackpackLookBaseKind(200) == 0);
    CHECK(std::strcmp(BackpackLookName(2), "backpack-rogue-ellie-base") == 0);
}

// the client's workbench / player menu pauses the shared countdown too (host folds the client's want in)
static void B445WaveClockPause()
{
    using coop::WaveClockHostPause;
    using coop::WaveClockClientPause;
    CHECK(WaveClockHostPause(true, false, false, false, 1, 12, 20) == 1);    // client at its bench: pause both
    CHECK(WaveClockHostPause(true, false, true, true, 1, 12, 19) == 0);      // already paused: leave it
    CHECK(WaveClockHostPause(true, true, true, false, 1, 12, 20) == 0);      // our own bench paused it: leave it
    CHECK(WaveClockHostPause(true, false, false, true, 1, 12, 20) == 1);     // our player left (its handler resumed), client still there
    CHECK(WaveClockHostPause(true, false, false, false, 1, 12, 0) == 0);     // budget spent: the count runs (engine rule)
    CHECK(WaveClockHostPause(true, false, false, false, 2, -1, 20) == 0);    // wave active: no countdown to pause
    CHECK(WaveClockHostPause(true, false, false, false, 1, -1, 20) == 0);    // countdown at its end
    CHECK(WaveClockHostPause(false, false, true, true, 1, 12, 15) == -1);    // client left, we held it: resume
    CHECK(WaveClockHostPause(false, true, true, true, 1, 12, 15) == 0);      // client left but our player is at the bench: stays
    CHECK(WaveClockHostPause(false, false, true, false, 1, 12, 15) == 0);    // not ours (our handler's): never cleared by us
    CHECK(WaveClockHostPause(false, false, false, true, 1, 12, 15) == 0);    // nothing to clear
    CHECK(WaveClockClientPause(true, false, false, 20, 99.0f));              // our bench: pause at once
    CHECK(!WaveClockClientPause(true, false, false, 0, 99.0f));              // shared budget spent: no pause
    CHECK(WaveClockClientPause(false, true, true, 10, 0.5f));                // host's own bench
    CHECK(!WaveClockClientPause(false, true, false, 10, 0.5f));              // host paused only for us, we just left
    CHECK(WaveClockClientPause(false, true, false, 10, 3.0f));               // host still paused 3 s after: follow it
    CHECK(!WaveClockClientPause(false, false, false, 10, 99.0f));            // nobody: run
    CHECK(!WaveClockClientPause(false, true, true, 0, 99.0f));               // host still flagged but the budget is spent: run
    CHECK((2 & 1) == 0);                                                     // flags bit1 (want) never reads as bit0 (paused)
}

// shared pause + the partner's noisemaker-map bottle (protocol 83)
static void B445SharedPause()
{
    CHECK(sizeof(CoopPauseEvent) == 4 && sizeof(CoopNoisemakerEvent) == 40 && offsetof(CoopNoisemakerEvent, vel) == 28);
    CHECK(static_cast<int>(NEVT_COOP_PAUSE) == static_cast<int>(NEVT_COOP_PLAYER_NOISE) + 1);
    CHECK(static_cast<int>(NEVT_COOP_NOISEMAKER) == static_cast<int>(NEVT_COOP_PAUSE) + 1);
    CHECK(coop::LocalPauseSignal(true, false, false));             // our pause menu stopped the clock
    CHECK(!coop::LocalPauseSignal(true, false, true));             // we stopped it (barrier / partner's pause): never sent back
    CHECK(coop::LocalPauseSignal(false, true, true));              // the program pause flag counts even then
    CHECK(!coop::LocalPauseSignal(false, false, false));
    using coop::PartnerPauseHolds;
    coop::LocalPause host, guest;
    constexpr auto root = coop::kPauseRootPath;
    CHECK(host.Update(10, root, false, false, false, false)); // clock still running
    CHECK(!guest.Update(20, 0, false, true, false, true));   // no echo
    CHECK(guest.Update(25, root, false, true, false, true)); // both pause
    CHECK(host.Update(35, 123, false, true, false, true));   // options
    CHECK(!host.Update(45, 0, false, true, false, true));
    CHECK(coop::HoldSharedClock(false, host.menu, guest.menu));
    CHECK(!guest.Update(55, 0, false, true, false, true));
    CHECK(!coop::HoldSharedClock(false, host.menu, guest.menu));
    CHECK(coop::HoldSharedClock(true, false, false));
    CHECK(coop::HoldSharedClock(false, true, false));
    CHECK(coop::HoldSharedClock(false, false, true) && !coop::HoldSharedClock(false, false, true, true));   // our tutorial card must run on
    CHECK(coop::HoldSharedClock(true, false, true, true) && coop::HoldSharedClock(false, true, true, true));
    CHECK(!host.Update(70, 123, false, false, false, false));
    CHECK(host.Update(80, 123, true, false, false, false));
    CHECK(!host.Update(90, ~0ull, true, false, false, true));
    CHECK(!host.Update(100, 0, false, true, false, false));
    CHECK(host.Update(400, 0, false, true, false, false));
    CHECK(!host.Update(410, 0, false, false, false, false));
    CHECK(PartnerPauseHolds(true, 200000, 199500, 70000, true));
    CHECK(!PartnerPauseHolds(true, 200000, 197500, 70000, true));
    CHECK(PartnerPauseHolds(true, 10000, 9000, 5000));              // fresh heartbeat
    CHECK(!PartnerPauseHolds(false, 10000, 9000, 5000));            // resumed
    CHECK(!PartnerPauseHolds(true, 10000, 7000, 5000));             // no update for 3 s: released
    CHECK(!PartnerPauseHolds(true, 200000, 199500, 70000));         // held 130 s: released
    CHECK(PartnerPauseHolds(true, 120000, 119500, 1000));           // 119 s: still held
    CHECK(!PartnerPauseHolds(true, 1000, 2000, 500));               // clock garbage
    CoopNoisemakerEvent n{};
    n.encEpoch = 3; n.from[1] = 1.0f; n.to[0] = 2.0f; n.vel[2] = 9.0f;
    CHECK(CoopNoisemakerOk(n));
    n.vel[0] = std::numeric_limits<float>::quiet_NaN(); CHECK(!CoopNoisemakerOk(n));
    n.vel[0] = 150.0f; CHECK(!CoopNoisemakerOk(n));
    n.vel[0] = 0.0f; n.to[2] = 2.0e5f; CHECK(!CoopNoisemakerOk(n));
}

// partner gun skins (protocol 84): the weapon process look rides on the weapon / holster / workbench events
static void B446WeaponSkins()
{
    CHECK(kProtocolVersion == 98);
    CHECK(sizeof(CoopWeaponModsEvent) == 51 && offsetof(CoopWeaponModsEvent, look) == 43);
    CHECK(sizeof(CoopHolsterModsEvent) == 53 && offsetof(CoopHolsterModsEvent, look) == 45);
    CHECK(sizeof(CoopWorkbenchEvent) == 131 && offsetof(CoopWorkbenchEvent, look) == 121 && sizeof(CoopWorkbenchEvent) <= 200);
    WeaponLookCache cache;
    CHECK(cache.Due(0));
    cache.Record(LookMatch::Unavailable, 123);
    CHECK(!cache.resolved && !cache.Due(1122) && cache.Due(1123));
    cache.Record(LookMatch::Same, 1123);
    CHECK(cache.resolved && !cache.Due(99999));
    cache = {};
    CHECK(cache.Due(1124));
    cache.Record(LookMatch::Different, 1124);
    CHECK(cache.resolved && !cache.Due(99999));
    using coop::backpack::WeaponSkinSpawnLook;
    coop::backpack::HolsterPreflight preflight;
    CHECK(preflight.Due(0));
    preflight.Miss(0);
    CHECK(!preflight.Due(.99f) && preflight.Due(1));
    preflight.Miss(1); preflight.Miss(2); preflight.Miss(3);
    CHECK(!preflight.Due(100));
    preflight = {};
    CHECK(preflight.Due(100));
    auto fnv = [](const char* s) { uint64_t h = 0xCBF29CE484222325ull; for (; *s; ++s) h = (h ^ static_cast<uint8_t>(*s)) * 0x100000001B3ull; return h; };
    const uint64_t art = fnv("pistol-glock"), wlf = fnv("pistol-glock-wlf");
    CHECK(WeaponSkinSpawnLook(wlf, art, true) == wlf);   // same skeleton + meshes, other materials: the partner's skin
    CHECK(WeaponSkinSpawnLook(wlf, art, false) == art);  // not the same meshes here (or no such look): the art look
    CHECK(WeaponSkinSpawnLook(art, art, true) == art);   // the partner has no skin on it
    CHECK(WeaponSkinSpawnLook(0, art, true) == art);     // nothing heard yet
    CHECK(WeaponSkinSpawnLook(wlf, 0, true) == 0);       // our art def unknown, or its model is not loaded
}

// supply drop -- the client's box goes to the host's spawner (protocol 84)
static void B446SupplyDrop()
{
    CHECK(sizeof(CoopSupplyDropEvent) == 24 && offsetof(CoopSupplyDropEvent, spawner) == 8 && offsetof(CoopSupplyDropEvent, look) == 16);
    CHECK(static_cast<int>(NEVT_COOP_SUPPLYDROP) == static_cast<int>(NEVT_COOP_NOISEMAKER) + 1);
    CoopSupplyDropEvent e{};
    e.encEpoch = 2; e.seq = 1; e.spawner = 0x170; e.look = 0x4A;
    CHECK(CoopSupplyDropOk(e));
    e.alt = 2; CHECK(!CoopSupplyDropOk(e)); e.alt = 1; CHECK(CoopSupplyDropOk(e));
    e.seq = 0; CHECK(!CoopSupplyDropOk(e)); e.seq = 1;
    e.encEpoch = 0; CHECK(!CoopSupplyDropOk(e)); e.encEpoch = 2;
    e.spawner = 0; CHECK(!CoopSupplyDropOk(e)); e.spawner = ~0ull; CHECK(!CoopSupplyDropOk(e));
    using coop::SupplyDropPlan;
    CHECK(SupplyDropPlan(5, 5, 1, 1) == coop::kSupplyDropKeep);       // same spawner, same look
    CHECK(SupplyDropPlan(5, 6, 1, 1) == coop::kSupplyDropMove);       // other spawner: move ours there
    CHECK(SupplyDropPlan(5, 6, 1, 2) == coop::kSupplyDropRespawn);    // other look: the host's box
    CHECK(SupplyDropPlan(5, 5, 1, 2) == coop::kSupplyDropRespawn);    // same spot, sticky look differs
    CHECK(SupplyDropPlan(5, 6, 1, 0) == coop::kSupplyDropMove);       // host look unknown: never respawn
    CHECK(SupplyDropPlan(5, 0, 1, 2) == coop::kSupplyDropKeep);       // no host spawner: keep ours
}

// breakable glass wire + body index (protocol 84)
static void B446GlassWire()
{
    CHECK(sizeof(CoopGlassEvent) == 92 && offsetof(CoopGlassEvent, obj) == 8 && offsetof(CoopGlassEvent, hit) == 28);
    CHECK(static_cast<int>(NEVT_COOP_GLASS) == static_cast<int>(NEVT_COOP_FLAME_GROUND) + 1);
    CHECK(CoopGlassBodyIndex(0x1000, 0x1000, 3) == 0);
    CHECK(CoopGlassBodyIndex(0x1000 + 2 * 0x110, 0x1000, 3) == 2);
    CHECK(CoopGlassBodyIndex(0x1000 + 3 * 0x110, 0x1000, 3) == -1);     // past the list
    CHECK(CoopGlassBodyIndex(0x1000 + 0x111, 0x1000, 3) == -1);         // not on a body boundary
    CHECK(CoopGlassBodyIndex(0x0F00, 0x1000, 3) == -1);                 // before the list
    CHECK(CoopGlassBodyIndex(0x1000, 0, 3) == -1);                      // no list
    CHECK(CoopGlassBodyIndex(0x1000, 0x1000, 5000) == -1);              // garbage count
    CoopGlassEvent e{};
    e.obj = 0x11; e.body = 2; e.objPos[0] = 3.0f;
    const float pos[3] = { 1.0f, 2.0f, 3.0f }, dir[3] = { 0.0f, 0.0f, 1.0f };
    memcpy(e.hit, pos, sizeof pos); memcpy(e.hit + 16, dir, sizeof dir);
    const uint32_t flags = 0x20; memcpy(e.hit + 0x24, &flags, 4);      // raw int fields pass untouched
    CHECK(CoopGlassOk(e));
    e.obj = 0; CHECK(!CoopGlassOk(e));                                  // the owner needs its name
    e.obj = 0x11; e.body = 4096; CHECK(!CoopGlassOk(e));
    e.body = 2; const float nan = std::numeric_limits<float>::quiet_NaN(); memcpy(e.hit + 4, &nan, 4); CHECK(!CoopGlassOk(e));
    memcpy(e.hit + 4, &pos[1], 4); e.objPos[2] = 2.0e5f; CHECK(!CoopGlassOk(e));
    e.objPos[2] = 0.0f; CHECK(CoopGlassOk(e));
}

// the exact shot ray in FireShotEvent.ori / .org (no protocol change)
static void B454ShotRay()
{
    CHECK(sizeof(FireShotEvent) == 44);
    FireShotEvent e{};
    float o[3], d[3];
    CHECK(!FireShotGetRay(e, o, d));                                    // zeroed (blocked shot): no ray
    e.org[3] = 0.7f; e.org[2] = 0.7f; CHECK(!FireShotGetRay(e, o, d)); // an older sender's weapon +0xF20 rotation
    const float po[3] = { 10.0f, 1.5f, -3.0f }, pd[3] = { 0.0f, 0.0f, 1.5f };
    FireShotSetRay(e, po, pd);
    CHECK(e.org[3] == kFireShotRayMark && e.ori[3] == 0.0f);
    CHECK(FireShotGetRay(e, o, d) && o[0] == 10.0f && o[2] == -3.0f && std::fabs(d[2] - 1.0f) < 1e-6f && d[0] == 0.0f);   // normalized
    e.org[2] = 0.1f; CHECK(!FireShotGetRay(e, o, d));                  // too short to be a direction
    e.org[2] = 2.0f; CHECK(!FireShotGetRay(e, o, d));                  // too long (a velocity, not a direction)
    e.org[2] = 1.0f; e.ori[1] = std::numeric_limits<float>::quiet_NaN(); CHECK(!FireShotGetRay(e, o, d));
    e.ori[1] = 2.0e5f; CHECK(!FireShotGetRay(e, o, d));                // off the map
    e.ori[1] = 1.5f; CHECK(FireShotGetRay(e, o, d));
    const float near[3] = { 11.0f, 1.0f, -2.0f }, far[3] = { 15.0f, 1.5f, -3.0f };
    CHECK(FireShotUseRayOrigin(po, near));                              // 1.5 m: the sender's exact origin
    CHECK(!FireShotUseRayOrigin(po, far));                              // 5 m (snap / lag): the copy's own origin
    const float bad[3] = { std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f };
    CHECK(!FireShotUseRayOrigin(po, bad));
}

// start beside the host (protocol 84)
static void B446StartSpot()
{
    CHECK(sizeof(CoopStartSpotEvent) == 20 && offsetof(CoopStartSpotEvent, spawner) == 4 && offsetof(CoopStartSpotEvent, manager) == 12);
    CHECK(static_cast<int>(NEVT_COOP_STARTSPOT) == static_cast<int>(NEVT_COOP_GLASS) + 1);
    CHECK(kProtocolVersion == 98);
    CoopStartSpotEvent e{ 2, 0x1234ull, 0x4360F62C7057591Dull };
    CHECK(CoopStartSpotOk(e));
    e.spawner = ~0ull; CHECK(!CoopStartSpotOk(e));
    e.spawner = 0x1234ull; e.encEpoch = 0; CHECK(!CoopStartSpotOk(e));
    e.encEpoch = 2; e.manager = 0; CHECK(!CoopStartSpotOk(e));
    float o[3] = {};
    const float id[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
    CHECK(coop::StartSpotOffset(id, 0, o) && std::fabs(o[0] - 0.9f) < 1e-5f && o[1] == 0.0f && std::fabs(o[2]) < 1e-5f);   // right
    CHECK(coop::StartSpotOffset(id, 2, o) && std::fabs(o[0]) < 1e-5f && std::fabs(o[2] + 0.9f) < 1e-5f);                  // behind
    const float s = std::sqrt(0.5f);
    const float yaw90[4] = { 0.0f, s, 0.0f, s };             // +90 deg about up: local right (+x) -> world -z
    CHECK(coop::StartSpotOffset(yaw90, 0, o) && std::fabs(o[0]) < 1e-5f && std::fabs(o[2] + 0.9f) < 1e-5f);
    const float pitch90[4] = { s, 0.0f, 0.0f, s };           // pitched: right stays flat 0.9 m, forward points down -> none
    CHECK(coop::StartSpotOffset(pitch90, 0, o) && std::fabs(std::sqrt(o[0] * o[0] + o[2] * o[2]) - 0.9f) < 1e-5f && o[1] == 0.0f);
    CHECK(!coop::StartSpotOffset(pitch90, 3, o));
    const float nan4[4] = { std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f, 1.0f };
    CHECK(!coop::StartSpotOffset(nan4, 0, o) && !coop::StartSpotOffset(id, 4, o) && !coop::StartSpotOffset(id, -1, o));
    CHECK(!coop::StartSpotEncounter(true, 0));
    CHECK(!coop::StartSpotEncounter(true, 1)); // stale encounter epoch during hub entry
    CHECK(!coop::StartSpotEncounter(false, 0));
    CHECK(coop::StartSpotEncounter(false, 1));
    CHECK(!coop::DifferentStartSpawners(42, 42));
    CHECK(!coop::DifferentStartSpawners(0, 42));
    CHECK(!coop::DifferentStartSpawners(42, ~0ull));
    CHECK(coop::DifferentStartSpawners(42, 43));
}

static void B454ZoneAndDogScent()
{
    using namespace coop::aggro;
    CHECK(coop::aggro::MirrorAware(2, 0) == 2 && coop::aggro::MirrorAware(4, 1) == 4 && coop::aggro::MirrorAware(9, 0) == 4);
    CHECK(coop::aggro::MirrorAware(3, 2) == 0 && coop::aggro::MirrorAware(4, 2) == 0 && coop::aggro::MirrorAware(4, 3) == 0);   // never certain -> missing / lost
    CHECK(coop::aggro::MirrorAware(0, 0) == 0 && coop::aggro::MirrorAware(1, 1) == 0 && coop::aggro::MirrorAware(-1, 0) == 0);
    CHECK(coop::aggro::TakeAware(4, 2) == 2 && coop::aggro::TakeAware(3, 2) == 2 && coop::aggro::TakeAware(1, 2) == 2 && coop::aggro::TakeAware(0, 2) == 2);   // certain here stays certain
    CHECK(coop::aggro::TakeAware(2, 4) == 2 && coop::aggro::TakeAware(2, 0) == 2 && coop::aggro::TakeAware(4, 3) == 3 && coop::aggro::TakeAware(3, 4) == 3 && coop::aggro::TakeAware(4, 1) == 4 && coop::aggro::TakeAware(1, 4) == 4);
    CHECK(coop::aggro::TakeAware(4, -1) == 4 && coop::aggro::TakeAware(0, 0) == 4 && coop::aggro::TakeAware(1, 9) == 1 && coop::aggro::TakeAware(7, 2) == 7);
    CHECK(!ZoneOnPartner(false, 10.0f, 8.0f, false, false));   // 2 m nearer: inside the margin, stays on the host
    CHECK(ZoneOnPartner(false, 20.0f, 8.0f, false, false));    // 12 m nearer: follows the partner
    CHECK(ZoneOnPartner(true, 10.0f, 12.0f, false, false));    // on the partner, host only 2 m nearer: stays
    CHECK(!ZoneOnPartner(true, 5.0f, 12.0f, false, false));    // host 7 m nearer: back
    CHECK(!ZoneOnPartner(false, 30.0f, 2.0f, true, false));    // knows only the host: the solo zone
    CHECK(ZoneOnPartner(false, 2.0f, 30.0f, false, true));     // knows only the partner
    CHECK(!ZoneOnPartner(true, 2.0f, 30.0f, true, false));
    CHECK(ZoneOnPartner(false, 20.0f, 8.0f, true, true));      // knows both: distance
    const float nan = std::numeric_limits<float>::quiet_NaN();
    CHECK(!ZoneOnPartner(true, nan, 1.0f, false, false) && !ZoneOnPartner(false, 1.0f, nan, false, true));
    const float trail[6] = { 0.0f, 0.0f, 0.0f, 10.0f, 0.0f, 0.0f };
    const float dogAtTrail[3] = { 11.5f, 0.5f, 1.0f }, copyFar[3] = { 50.0f, 0.0f, 0.0f }, dogFar[3] = { 30.0f, 0.0f, 0.0f }, copyNear[3] = { 34.0f, 0.0f, 2.0f };
    CHECK(DogSmellsPartner(trail, 2, dogAtTrail, copyFar));    // 1.9 m from a trail point
    CHECK(!DogSmellsPartner(trail, 2, dogFar, copyFar));
    CHECK(DogSmellsPartner(trail, 2, dogFar, copyNear));       // 4.5 m from the copy
    CHECK(!DogSmellsPartner(trail, 0, dogAtTrail, copyFar));   // no trail yet
    CHECK(!DogSmellsPartner(nullptr, 2, dogFar, nullptr));
    const float dogNan[3] = { nan, 0.0f, 0.0f };
    CHECK(!DogSmellsPartner(trail, 2, dogNan, copyNear));
}

// partner pointer pin + grab timing
static void B454PartnerPresence()
{
    using namespace coop::presence;
    CHECK(ForwardLift(30.0f, 40.0f) == 0.0f);                          // in front: unchanged
    CHECK(ForwardLift(-10.0f, 40.0f) == 20.0f);                        // behind: mirrored to +10
    CHECK(ForwardLift(0.0f, 40.0f) == 4.0f);                           // beside: lifted to 10 % of the distance
    EdgePin p = PinToEdge(-2000.0f, 360.0f, false);                    // far left
    CHECK(p.arrow == '<' && std::fabs(p.x - 40.0f) < 0.01f && std::fabs(p.y - 360.0f) < 0.01f);
    p = PinToEdge(1900.0f, 400.0f, false);
    CHECK(p.arrow == '>' && std::fabs(p.x - 1240.0f) < 0.01f && p.y > 360.0f && p.y < 680.0f);
    p = PinToEdge(700.0f, -5000.0f, false);                            // above
    CHECK(p.arrow == '^' && std::fabs(p.y - 40.0f) < 0.01f);
    p = PinToEdge(640.0f, 360.0f, false);                              // straight behind -> bottom
    CHECK(p.arrow == 'v' && std::fabs(p.y - 680.0f) < 0.01f && std::fabs(p.x - 640.0f) < 0.01f);
    p = PinToEdge(300.0f, 200.0f, true);                               // on screen past the tag range: where it is
    CHECK(p.arrow == 0 && p.x == 300.0f && p.y == 200.0f);
    float since = 0.0f;
    CHECK(!GrabHeldStep(since, true, 10.0f));                          // starts
    CHECK(!GrabHeldStep(since, true, 10.9f));                          // a punch is shorter
    CHECK(GrabHeldStep(since, true, 11.0f));                           // 1 s held = grabbed
    CHECK(!GrabHeldStep(since, false, 11.1f) && since == 0.0f);        // released
    CHECK(!GrabHeldStep(since, true, 0.0f) && since > 0.0f);           // clock 0 still starts
}

// exactly one of us is down: every enemy goes for the other one, at once and wherever it is
static void StandingSideWins()
{
    using namespace coop::aggro;
    const AggroTarget H = AggroTarget::NativeHost, P = AggroTarget::Partner;
    const float nan = std::numeric_limits<float>::quiet_NaN();
    CHECK(StandingSide(true, false) == 1 && StandingSide(false, true) == -1 && StandingSide(false, false) == 0 && StandingSide(true, true) == 0);
    for (AggroTarget cur : { H, P }) for (float dh : { 1.0f, 60.0f, nan }) for (float dp : { 1.0f, 60.0f, nan }) for (float since : { 0.0f, 100.0f })
        for (int bits = 0; bits < 16; ++bits) {
            AggroInput in; in.dHost = dh; in.dPartner = dp; in.partnerAlive = true; in.cur = cur; in.sinceLastSwapSec = since; in.sinceQuickSwapSec = since;
            in.inMeleeWithHost = bits & 1; in.hostHitRecent = bits & 2; in.partnerHitRecent = bits & 4; in.partnerAware = bits & 8;
            in.side = 1;  CHECK(DecideAggroTarget(in) == P);
            in.side = -1; CHECK(DecideAggroTarget(in) == H);
            in.partnerAlive = false; in.side = 1; CHECK(DecideAggroTarget(in) == H);   // nobody there to hunt
        }
    { AggroInput in; in.dHost = 2.0f; in.dPartner = 60.0f; in.partnerAlive = true; in.sinceLastSwapSec = 100.0f; const char* why = "";
      CHECK(DecideAggroTarget(in, &why) == H);                         // both stand: the ordinary rules
      in.side = 1;  CHECK(DecideAggroTarget(in, &why) == P && std::strcmp(why, "we are down") == 0);
      in.side = -1; CHECK(DecideAggroTarget(in, &why) == H && std::strcmp(why, "the partner is down") == 0); }
    // a fight with a companion: only the downed one's no longer holds an enemy on his side
    CHECK(FoeHoldCounts(1, 0) && FoeHoldCounts(-1, 0) && FoeHoldCounts(1, 1) && FoeHoldCounts(-1, -1) && !FoeHoldCounts(-1, 1) && !FoeHoldCounts(1, -1));
    // in the fight with him (certain, missing, lost): certain of the other one, once. Calm (0) and curious (1) stay so
    for (int64_t downed : { 2, 3, 4 }) CHECK(AwareOfStanding(downed, 0) == 2 && AwareOfStanding(downed, 1) == 2);
    for (int64_t downed : { -1, 0, 1 }) for (int64_t standing : { 0, 1, 2, 3, 4 }) CHECK(AwareOfStanding(downed, standing) == standing);
    for (int64_t standing : { 2, 3, 4 }) CHECK(AwareOfStanding(4, standing) == standing);   // knows him already, or lost him again
    // the infected's zone goes with the one who stands, whoever is nearer or known
    for (bool on : { false, true }) for (bool kh : { false, true }) for (bool kp : { false, true }) for (float dh : { 1.0f, 60.0f, nan })
        CHECK(ZoneOnPartner(on, dh, 20.0f, kh, kp, 1) && !ZoneOnPartner(on, dh, 20.0f, kh, kp, -1)
              && ZoneOnPartner(on, dh, 20.0f, kh, kp, 0) == ZoneOnPartner(on, dh, 20.0f, kh, kp));
}

// a relayed hit lands as the native player path would take the same AttackInfo damage
static void B476RelayHurtScale()
{
    using coop::RelayHurtNative; using coop::RelayHurtFireAmount;
    const float nan = std::numeric_limits<float>::quiet_NaN();
    CHECK(RelayHurtNative(20.0f, 0, 1.5f, 2.0f, 1.0f) == 30.0f && RelayHurtFireAmount(20.0f, 0, 1.5f, 2.0f) == 20.0f);   // bullet: engine scales
    CHECK(RelayHurtNative(20.0f, 0xFF, 1.5f, 2.0f, 1.0f) == 30.0f && RelayHurtFireAmount(20.0f, 0xFF, 1.5f, 2.0f) == 20.0f);   // unknown = bullet
    CHECK(RelayHurtNative(10.0f, 1, 1.5f, 2.0f, 1.0f) == 20.0f && std::fabs(RelayHurtFireAmount(10.0f, 1, 1.5f, 2.0f) - 13.3333f) < 1e-3f);
    for (uint8_t k : { uint8_t{ 2 }, uint8_t{ 3 }, uint8_t{ 4 } })                                                             // blast / gas / fire unscaled
        CHECK(RelayHurtNative(40.0f, k, 2.0f, 3.0f, 1.0f) == 40.0f && RelayHurtFireAmount(40.0f, k, 2.0f, 3.0f) == 20.0f);
    CHECK(RelayHurtNative(20.0f, 0, 0.5f, 0.5f, 1.0f) == 10.0f && RelayHurtNative(20.0f, 0, 1.0f, 1.0f, 0.5f) == 10.0f);     // easy / health scale
    CHECK(RelayHurtNative(20.0f, 0, nan, nan, nan) == 20.0f && RelayHurtNative(20.0f, 1, 0.0f, -1.0f, 1.0e9f) == 20.0f);   // unreadable -> 1
    CHECK(RelayHurtFireAmount(40.0f, 2, 0.0f, nan) == 40.0f && RelayHurtFireAmount(75.0f, 0, nan, nan) == 75.0f);          // = before the fix
}

// CO-OP DIFFICULTY cap-breaking logic (engagers, ASSAULT 4th wave, CAPTURE defenders, HOLDOUT, HUNTED, HARDEST HP/speed)
static void B461CoopDifficulty()
{
    using namespace coop::coopdiff;
    // Engagers: NORMAL off, HARDER +1 cap 4, HARDEST +2 cap 5 (Hard and above one more; never below base)
    CHECK(EngagerTarget(3, 0, 2) == 0);
    CHECK(EngagerTarget(1, 1, 2) == 2 && EngagerTarget(2, 1, 2) == 3 && EngagerTarget(3, 1, 2) == 4 && EngagerTarget(4, 1, 2) == 4);
    CHECK(EngagerTarget(1, 2, 2) == 3 && EngagerTarget(2, 2, 2) == 4 && EngagerTarget(3, 2, 2) == 5 && EngagerTarget(5, 2, 2) == 5);
    CHECK(EngagerTarget(0, 2, 2) == 5 && EngagerTarget(-1, 1, 2) == 4);   // invalid base defaults to 3
    CHECK(EngagerTarget(3, 1, 3) == 5 && EngagerTarget(3, 2, 5) == 6 && EngagerTarget(6, 1, 0) == 6);

    // ASSAULT: HARDEST 4th wave unless Time Limit is active
    CHECK(AssaultWaves(0, false) == 0 && AssaultWaves(1, false) == 0);
    CHECK(AssaultWaves(2, false) == 4 && AssaultWaves(2, true) == 0);

    // A late widget can still show the first 9 after 5 additional defenders spawned.
    CHECK(PlanCaptureHud(14, 9, 9, -1).send);
    CHECK(!PlanCaptureHud(14, 14, 14, 9).send);
    CHECK(!PlanCaptureHud(10, 10, 14, 11).resetPeak);
    // Native death handler has already cached 9 but the peak is 14. Force pip repaint.
    const auto crossing = PlanCaptureHud(9, 9, 14, 10);
    CHECK(crossing.send && crossing.resetPeak && crossing.invalidate);
    CHECK(!PlanCaptureHud(9, 9, 9, 10).send);
    CHECK(!PlanCaptureHud(6, 6, 9, 9).send);
    CHECK(PlanCaptureHud(7, 12, 12, 12).resetPeak && !PlanCaptureHud(7, 12, 12, 12).invalidate);
    CHECK(PlanCaptureHud(8, 8, -1, 11).resetPeak);
    CHECK(PlanCaptureHud(0, 1, 9, 1).send);
    CHECK(!PlanCaptureHud(-1, 3, 14, 3).send && !PlanCaptureHud(100, 3, 14, 3).send);
    for (int initial = 10; initial <= 14; ++initial) {
        int peak = initial;
        for (int n = initial; n >= 0; --n) {
            const auto plan = PlanCaptureHud(n, n, peak, n + 1);
            if (plan.resetPeak) peak = n;
            CHECK(n >= 10 || (peak <= 9 && peak >= n));
            CHECK(!PlanCaptureHud(n, n, peak, n).send);
        }
    }

    // CAPTURE: extra defenders index (HARDER +5 on Survivor / Grounded)
    CHECK(CaptureExtraIntensityIdx(0) == -1 && CaptureExtraIntensityIdx(1) == 0 && CaptureExtraIntensityIdx(2) == 1);
    CHECK(CaptureExtraIntensityIdx(1, 4) == 1 && CaptureExtraIntensityIdx(2, 5) == 1 && CaptureExtraIntensityIdx(0, 5) == -1);

    // HOLDOUT = max(manager, stage's retail quota + add). log: HARDER Moderate stage 2 raised to 3 read 25.
    const auto observed = HoldoutScale(25,4,7,1,2,3,2);
    CHECK(observed.total == 25 && observed.norm == 5 && observed.surge == 8);
    CHECK(HoldoutScale(40,4,7,2,3,6,4).total == 40 && HoldoutScale(40,4,7,2,3,6,4).norm == 6 && HoldoutScale(40,4,7,2,3,6,4).surge == 9);
    CHECK(HoldoutScale(40,4,7,1,5,6,6).total == 46 && HoldoutScale(40,4,7,1,5,6,6).norm == 6 && HoldoutScale(40,4,7,1,5,6,6).surge == 8);
    CHECK(CaptureExtraFor(1,2,4) == 0 && CaptureExtraFor(1,5,3) == 1 && CaptureExtraFor(1,5,4) == 0 && CaptureExtraFor(1,2,9) == -1);
    CHECK(HoldoutScale(40,4,7,2,255,6,0).total == 46);   // unknown stage / tier: no lift, Moderate add
    CHECK(HoldoutScale(37,3,5,2,0,6,6).total == 41 && HoldoutScale(37,3,5,2,0,6,6).surge == 7);
    CHECK(HoldoutScale(40,4,7,0,5,6,4).total == 40 && HoldoutScale(40,4,7,0,5,6,4).surge == 7);   // NORMAL untouched
    CHECK(HoldoutEngagers(5,1,3) == 4 && HoldoutEngagers(3,1,3) == 3 && HoldoutEngagers(6,2,3) == 5 && HoldoutEngagers(0,2,3) == 0);

    // HUNTED: normal vs small maps, per-alive >= 1, unified fill6 base delay
    CHECK(HuntedMaxAlive(6, 0, 5) == 6 && HuntedMaxAlive(4, 0, 5) == 4);
    CHECK(HuntedMaxAlive(6, 1, 2) == 7 && HuntedMaxAlive(4, 1, 2) == 6 && HuntedMaxAlive(3, 1, 0) == 5);
    CHECK(HuntedMaxAlive(6, 2, 2) == 8 && HuntedMaxAlive(4, 2, 2) == 7 && HuntedMaxAlive(3, 2, 0) == 6);
    CHECK(HuntedMaxAlive(6, 1, 4) == 8 && HuntedMaxAlive(6, 2, 4) == 9 && HuntedMaxAlive(4, 1, 5) == 6 && HuntedMaxAlive(4, 2, 5) == 7);
    CHECK(HuntedPerAliveDelay(2, 0) == 2 && HuntedPerAliveDelay(2, 1) == 1 && HuntedPerAliveDelay(2, 2) == 1 && HuntedPerAliveDelay(1, 2) == 1);
    CHECK(HuntedBaseDelay(6, true, 1, 2, 5, false) == 2 && HuntedBaseDelay(6, true, 2, 2, 3, false) == 1);    // I6: 6-3=3 -> 2 / 1 (no double-subtract)
    CHECK(HuntedBaseDelay(5, false, 1, 2, 2, false) == 4 && HuntedBaseDelay(5, false, 2, 2, 0, false) == 3);
    CHECK(HuntedBaseDelay(3, false, 2, 2, 4, false) == 1 && HuntedBaseDelay(0, true, 2, 2, 4, false) == 0);   // floor 1, invalid 0 untouched
    CHECK(HuntedBaseDelay(5, false, 1, 2, 2, true) == 2 && HuntedBaseDelay(5, false, 1, 4, 2, false) == 3);   // infected keeps -4; Survivor trims 2

    // Only actual wave copies receive HARDEST speed. Level enemies retain native stats.
    CHECK(!WaveSpeedEligible(0, false, false) && !WaveSpeedEligible(1, false, false));
    CHECK(WaveSpeedEligible(2, false, false) && !WaveSpeedEligible(2, true, false));
    CHECK(!WaveSpeedEligible(2, false, true) && !WaveSpeedEligible(3, false, false));
    CHECK(EnemySpeedScale(0, false, 1.0f) == 0.0f && EnemySpeedScale(1, false, 1.0f) == 0.0f);
    CHECK(std::fabs(EnemySpeedScale(2, false, 1.0f) - 1.08f) < 0.001f);
    CHECK(EnemySpeedScale(2, true, 1.1f) >= 1.155f && EnemySpeedScale(2, true, 1.1f) <= 1.161f);
}

// full curve, every mode x level x native tier x stage against a model of the retail scripts.
// HARDER > NORMAL (or equal where retail is already at a floor / cap), HARDEST >= HARDER, and a higher tier never gentler.
static void B481CoopDiffCurve()
{
    using namespace coop::coopdiff;
    const auto rQuota = [](int i, int t) { return 15 + 5 * (i - 1) - (t == 0 ? 3 : t == 1 ? 2 : 0); };   // 9DBE153C / EFC1B797
    const auto rDelay = [](int i, bool inf) { return HuntedRetailDelay(i, inf); };
    for (int t = 0; t <= 5; ++t) {
        const int rNorm = t <= 1 ? 3 : 4, rSurge = t <= 1 ? 5 : 7;
        for (int s = 1; s <= 6; ++s) {
            int prevI = s, prevQ = rQuota(s, t), prevN = rNorm, prevS = rSurge;
            for (int lvl = 0; lvl <= 2; ++lvl) {
                // intensity: +1/+2 HARDER, +3 HARDEST, capped at 6, never below the stage
                const int w = ToWrite(s, 0, lvl, t), i = w ? w : s;
                CHECK(i >= prevI && i <= 6 && (lvl == 0 ? i == s : (s == 6 || i > s)));
                if (t) { const int w0 = ToWrite(s, 0, lvl, t - 1); CHECK(i >= (w0 ? w0 : s)); }
                CHECK(ToWrite(i, w, lvl, t) == 0);                               // our own value is never raised twice
                // HOLDOUT: the manager computed the quota from `i`
                const auto h = HoldoutScale(rQuota(i, t), rNorm, rSurge, lvl, t, i, s);
                if (lvl) CHECK(h.total > rQuota(s, t) && h.norm > rNorm && h.surge > rSurge);
                else CHECK(h.total == rQuota(s, t) && h.norm == rNorm && h.surge == rSurge);
                CHECK(h.total >= prevQ && h.norm >= prevN && h.surge >= prevS);
                CHECK(h.total >= rQuota(i, t) && h.norm >= rNorm && h.surge >= rSurge);   // never below the manager
                CHECK(h.total <= (rQuota(i, t) > rQuota(s, t) + 12 ? rQuota(i, t) : rQuota(s, t) + 12));
                CHECK(lvl == 0 || (h.norm <= AliveCap(lvl, t) && h.surge <= AliveCap(lvl, t)));   // 8 / 10
                if (t && lvl) {
                    const int i0 = ToWrite(s, 0, lvl, t - 1) ? ToWrite(s, 0, lvl, t - 1) : s;
                    const auto h0 = HoldoutScale(rQuota(i0, t - 1), t - 1 <= 1 ? 3 : 4, t - 1 <= 1 ? 5 : 7, lvl, t - 1, i0, s);
                    CHECK(h.total >= h0.total && h.norm >= h0.norm && h.surge >= h0.surge);
                }
                prevI = i; prevQ = h.total; prevN = h.norm; prevS = h.surge;
            }
            // HUNTED base delay (read after [6940]): HARDER <= retail, HARDEST <= HARDER, >= 1
            for (int inf = 0; inf <= 1; ++inf) {
                int prev = rDelay(s, inf);
                for (int lvl = 1; lvl <= 2; ++lvl) {
                    const int w = ToWrite(s, 0, lvl, t), i = w ? w : s;
                    const int d = HuntedBaseDelay(rDelay(i, inf), i == 6, lvl, t, s, inf != 0);
                    CHECK(d >= 1 && d <= prev && d <= rDelay(s, inf));
                    CHECK(d < rDelay(s, inf) || d == (lvl >= 2 ? 1 : 2));         // strictly faster unless at the floor
                    prev = d;
                }
            }
        }
        for (int base = 1; base <= 5; ++base) {                                  // engagers
            const int e1 = EngagerTarget(base, 1, t), e2 = EngagerTarget(base, 2, t);
            CHECK(e1 >= base && e2 >= e1 && e2 <= (t >= 3 ? 6 : 5) && (base >= 4 || e1 > base));
            CHECK(HoldoutEngagers(e1, 1, base) >= base && HoldoutEngagers(e2, 2, base) >= HoldoutEngagers(e1, 1, base));
            if (t) CHECK(e1 >= EngagerTarget(base, 1, t - 1) && e2 >= EngagerTarget(base, 2, t - 1));
        }
        for (const int small : { 0, 1 }) {                                       // HUNTED max alive
            const int m = (small ? 4 : 6) - (t <= 1);
            const int m1 = HuntedMaxAlive(m, 1, t), m2 = HuntedMaxAlive(m, 2, t);
            CHECK(m1 > m && m2 > m1 && m2 <= (small ? 7 : 9) && m1 <= AliveCap(1, t) && m2 <= AliveCap(2, t));
            if (t) CHECK(m1 >= HuntedMaxAlive((small ? 4 : 6) - (t - 1 <= 1), 1, t - 1));
        }
        CHECK(CaptureExtraIntensityIdx(1, t) >= 0 && CaptureExtraIntensityIdx(2, t) >= CaptureExtraIntensityIdx(1, t));
        CHECK(AliveCap(1, t) == 8 && AliveCap(2, t) <= 10 && AliveCap(2, t) > AliveCap(1, t));
        for (int lvl = 1; lvl <= 2; ++lvl)
            for (int alive = 0; alive <= 12; ++alive) {
                const int x = CaptureExtraFor(lvl, t, alive);
                CHECK(x <= CaptureExtraIntensityIdx(lvl, t) && (x < 0 || alive + (x == 0 ? 4 : 5) <= AliveCap(lvl, t)));
                CHECK(x >= 0 || alive + 4 > AliveCap(lvl, t));                   // skipped only when even +4 would not fit
            }
        CHECK(HuntedPerAliveDelay(t == 1 ? 1 : 2, 1) <= (t == 1 ? 1 : 2) && HuntedPerAliveDelay(2, 2) <= HuntedPerAliveDelay(2, 1));
    }
}

// a death stream ends when its capture stops; the partner holds a quiet death pose for the kill
static void B476FollowPlayback()   // streamed enemy copy root playback (enemysync.cpp FollowGoal / SetFollowTarget)
{
    CHECK(coop::FollowLerpU(0.0f, 1.0f / 30.0f) == 0.0f);
    CHECK(std::fabs(coop::FollowLerpU(1.0f / 60.0f, 1.0f / 30.0f) - 0.5f) < 1e-5f);
    CHECK(coop::FollowLerpU(0.2f, 1.0f / 30.0f) == 1.0f);           // late packet: holds at the newest position
    CHECK(coop::FollowLerpU(-0.1f, 1.0f / 30.0f) == 0.0f);
    CHECK(coop::FollowLerpU(0.01f, 0.0f) == 1.0f);                  // no interval: straight to the target
    float s = 1.0f / 30.0f;
    for (int i = 0; i < 50; ++i) s = coop::FollowStepSecs(s, 0.025f);   // a 40 Hz sender
    CHECK(std::fabs(s - 0.025f) < 1e-3f);
    CHECK(coop::FollowStepSecs(s, 0.001f) == s && coop::FollowStepSecs(s, 0.5f) == s);   // bursts / gaps ignored
    float lo = 1.0f / 30.0f;
    for (int i = 0; i < 50; ++i) lo = coop::FollowStepSecs(lo, 0.006f);
    CHECK(lo >= 1.0f / 60.0f - 1e-6f);
    // steady 30 Hz stream drawn at 40 fps: per-frame steps stay even (old a = dt*22 easing: 0.55 then 0.2 of a step)
    float from = 0.0f, target = 0.0f, at = 0.0f, prevDrawn = 0.0f, minStep = 1e9f, maxStep = 0.0f;
    const float step = 1.0f / 30.0f;
    float nextPkt = 0.0f;
    for (int f = 0; f < 120; ++f) {
        const float now = f * 0.025f;
        while (nextPkt <= now) {
            const float drawn = from + (target - from) * coop::FollowLerpU(nextPkt - at, step);
            from = drawn; target += 0.1f; at = nextPkt; nextPkt += step;
        }
        const float drawn = from + (target - from) * coop::FollowLerpU(now - at, step);
        if (f > 10) { const float d = drawn - prevDrawn; minStep = d < minStep ? d : minStep; maxStep = d > maxStep ? d : maxStep; }
        prevDrawn = drawn;
    }
    CHECK(minStep > 0.04f && maxStep < 0.12f);   // 3 m/s = 0.075 m per 25 ms frame
}

static void B476VictimHold()
{
    // same target dying before the melee observer runs (both roles).
    using coop::MeleeDeath;
    using coop::PlanMeleeDeath;
    constexpr uint64_t a = 0xB8AE3924AD8BC54Eull, b = 0x74D7B267D7CE6922ull;
    CHECK(PlanMeleeDeath(a, a, false, false) == MeleeDeath::KeepDeath);
    CHECK(PlanMeleeDeath(b, b, false, true) == MeleeDeath::KeepDeath);
    CHECK(PlanMeleeDeath(a, a, true, true) == MeleeDeath::FinishGrab);
    CHECK(PlanMeleeDeath(a, a, true, false) == MeleeDeath::FinishGrab);
    CHECK(PlanMeleeDeath(b, a, false, true) == MeleeDeath::Normal);
    CHECK(PlanMeleeDeath(b, a, true, true) == MeleeDeath::Normal);
    CHECK(PlanMeleeDeath(b, 0, false, true) == MeleeDeath::StartExecution);
    CHECK(PlanMeleeDeath(b, 0, false, false) == MeleeDeath::Normal);
    CHECK(!coop::FirstSightDeathReported(true, true));  // SendKillNow still owes this held kill
    CHECK(coop::FirstSightDeathReported(true, false));  // existing corpse, never echo it
    CHECK(!coop::FirstSightDeathReported(false, true));
    CHECK(!coop::FirstSightDeathReported(false, false));
    CHECK(!coop::VictimStreamSettled(false, 1.0f, 8, 0, 2));
    CHECK(coop::VictimStreamSettled(false, 1.0f, 8, 30, 0));      // went still
    CHECK(coop::VictimStreamSettled(false, 1.0f, 0, 30, 2));      // capture stopped (settled ragdoll)
    CHECK(!coop::VictimStreamSettled(false, 1.0f, 0, 30, 1));     // one missed read (lock contention): not yet
    CHECK(!coop::VictimStreamSettled(false, 1.0f, 0, 0, 9));      // never captured: runs to the time cap as before
    CHECK(!coop::VictimStreamSettled(false, 0.5f, 0, 10, 2));     // too early in the death
    CHECK(!coop::VictimStreamSettled(true, 3.0f, 9, 90, 5));      // a live grab never ends on stillness / misses
    CHECK(!coop::DeathStreamYields(true, 1.49f));                 // still falling: the next death waits
    CHECK(coop::DeathStreamYields(true, 1.5f));                   // down: the next death gets the channel
    CHECK(!coop::DeathStreamYields(false, 3.9f));                 // a grab / execution is never cut by a death
    CHECK(coop::HoldVictimPose(false, 0.5f));
    CHECK(!coop::HoldVictimPose(false, 0.51f));                   // grab / melee stream: let go after 0.5 s (unchanged)
    CHECK(coop::HoldVictimPose(true, 1.7f));                      // kills landed up to 1.72 s after the last packet
    using coop::OwnerPose;                                        // the owner streams a punched enemy again
    CHECK(coop::OwnerPoseOnHeld(false, 0.03f) == OwnerPose::Ignore);    // the punch stream is live: it wins
    CHECK(coop::OwnerPoseOnHeld(false, 0.1f) == OwnerPose::Pose);       // quiet: the owner's pose goes on, the hold stays
    CHECK(coop::OwnerPoseOnHeld(false, 0.45f) == OwnerPose::TakeOver);  // before the hold runs out: no frame without a pose
    CHECK(coop::OwnerPoseOnHeld(true, 0.45f) == OwnerPose::Ignore);     // dying: its last pose waits for the kill
    CHECK(coop::OwnerPoseOnHeld(false, std::numeric_limits<float>::quiet_NaN()) == OwnerPose::Ignore);
    CHECK(!coop::HoldVictimPose(true, 2.01f));                    // bounded: a lost kill still releases (client heal follows)

    // a copy we placed until a moment ago is put back when one engine root update throws it metres away
    static coop::RootHold h;
    CHECK(!h.Recent(0x1000, 100, false));                                // never placed by us (a locally run enemy): never touched
    h.Note(0x1000, 100);
    CHECK(h.Recent(0x1000, 600, false));
    CHECK(h.Recent(0x1000, 90, false));                                  // noted by a thread with a later tick
    CHECK(!h.Recent(0x1000, 601, false));                                // over after 0.5 s
    CHECK(h.Recent(0x1000, 3100, true) && !h.Recent(0x1000, 3101, true));   // dead: 3 s
    for (uintptr_t n = 0; n < 63; ++n) h.Note(0x2000 + n, 5000);  // full: only the expired slot is reused
    h.Note(0x3000, 5000);
    CHECK(h.Recent(0x3000, 5000, false) && !h.Recent(0x1000, 5000, false) && h.Recent(0x2000, 5000, false) && h.Recent(0x203E, 5000, false));
    h.Note(0x4000, 5100);                                         // no room: dropped, nobody live loses its slot
    CHECK(!h.Recent(0x4000, 5100, false) && h.Recent(0x2000, 5100, false));
    // the logged jumps (0.99, 2.57, 2.95, 3.40, 3.96, 5.01, 5.40 m) and the living 11.5 m pop
    for (float d : { 0.99f, 2.57f, 2.95f, 3.40f, 3.96f, 5.01f, 5.40f }) CHECK(coop::StaleRootStep(d * d, true));
    for (float d : { 2.57f, 2.95f, 3.40f, 3.96f, 5.01f, 5.40f, 11.5f }) CHECK(coop::StaleRootStep(d * d, false));
    CHECK(!coop::StaleRootStep(0.27f * 0.27f, true));             // 8 m/s at 30 fps: a running enemy's death slides on
    CHECK(coop::StaleRootStep(std::sqrt(-1.0f), false));          // a broken position is never kept
    CHECK(!coop::StaleRootStep(0.9f * 0.9f, false));              // alive / ragdoll: normal movement
}

// ASSAULT wave plan (coopdiff::PlanAssault). Tables = wave-manager-definitions.bin, the ASSAULT
// compositions' template sizes per intensity group (faction 0, 1, 2 and 3 = infected).
static const coop::coopdiff::AssaultTable kAssaultTables[5] = {
    {{5, 5, 5, 5, 5, 5}, {{3, 3, 3, 3, 3}, {4, 4, 4, 4, 3}, {5, 5, 5, 5, 5}, {6, 6, 5, 5, 5}, {6, 6, 7, 6, 6}, {6, 6, 7, 7, 7}}},
    {{5, 5, 5, 5, 5, 5}, {{3, 3, 3, 3, 3}, {4, 4, 4, 4, 4}, {5, 5, 5, 5, 5}, {6, 5, 5, 5, 5}, {5, 6, 5, 6, 5}, {6, 6, 6, 6, 6}}},
    {{5, 5, 5, 5, 5, 5}, {{3, 3, 3, 3, 3}, {4, 4, 4, 4, 4}, {4, 4, 4, 4, 4}, {5, 5, 5, 5, 5}, {6, 6, 6, 6, 6}, {7, 7, 7, 7, 7}}},
    {{4, 5, 4, 4, 4, 4}, {{3, 3, 3, 3}, {4, 4, 7, 4, 2}, {5, 7, 6, 4}, {4, 6, 7, 4}, {8, 8, 5, 9}, {7, 9, 7, 6}}},
    // infected as it really spawns (entries passing the spawn tags, enemies difficulty >= 2, no invisible-enemies)
    {{4, 5, 4, 4, 4, 4}, {{3, 3, 3, 3}, {4, 4, 4, 4, 2}, {5, 5, 5, 4}, {4, 5, 6, 4}, {5, 6, 5, 5}, {6, 6, 3, 6}}},
};

static void B481AssaultWaves()
{
    namespace cd = coop::coopdiff;
    using cd::AssaultPick;
    const auto& inf = kAssaultTables[3];
    // Retail shrinks: b476 Capitol Hill, infected i4 (4,6,7,4) played 4 / 6 / 4 = draws 0, 0, 1.
    {
        const int avail[4] = {0, 1, 2, 3};
        const unsigned rnd[4] = {0, 0, 1, 0};
        int pick[4] = {};
        cd::AssaultRetail(avail, 4, rnd, 3, pick);
        CHECK(inf.count[3][pick[0]] == 4 && inf.count[3][pick[1]] == 6 && inf.count[3][pick[2]] == 4);
        AssaultPick out[4] = {};
        CHECK(cd::PlanAssault(inf, 3, 3, avail, 4, rnd, 3, 0, 2, false, out) == 3);   // NORMAL: same templates, smallest first
        CHECK(out[0].count == 4 && out[1].count == 4 && out[2].count == 6 && out[0].index == 0 && out[1].index == 3 && out[2].index == 1);
    }
    // Bad input leaves retail alone.
    {
        const int avail[4] = {0, 1, 2, 3}, badAvail[1] = {4};
        const unsigned rnd[4] = {};
        AssaultPick out[4] = {};
        CHECK(cd::PlanAssault(inf, 6, 3, avail, 4, rnd, 3, 1, 2, true, out) == 0);
        CHECK(cd::PlanAssault(inf, 3, 3, avail, 4, rnd, 5, 1, 2, true, out) == 0);
        CHECK(cd::PlanAssault(inf, 3, 3, badAvail, 1, rnd, 3, 1, 2, true, out) == 0);
        cd::AssaultTable zero = inf;
        zero.count[5][2] = 0;
        CHECK(cd::PlanAssault(zero, 3, 3, avail, 4, rnd, 3, 1, 2, true, out) == 0);
    }
    // Dog blacklist: the game's own group only, its largest templates, growing.
    {
        const int avail[3] = {0, 2, 3};
        const unsigned rnd[4] = {5, 6, 7, 8};
        AssaultPick out[4] = {};
        CHECK(cd::PlanAssault(inf, 2, 3, avail, 3, rnd, 3, 1, 2, false, out) == 3);
        CHECK(out[0].group == 3 && out[1].group == 3 && out[2].group == 3 && out[0].count == 4 && out[1].count == 4 && out[2].count == 7);
    }
    // Every table, retail group, level, tier, Time Limit and draw set.
    int bad = 0;
    for (int tb = 0; tb < 5; ++tb) {   // the real infected sizes
        const auto& t = kAssaultTables[tb];
        int minN = 8;
        for (int g = 0; g < 6; ++g) if (t.n[g] < minN) minN = t.n[g];
        for (int b = 0; b < 6; ++b) {
            int avail[8] = {}, sorted[8] = {};
            for (int i = 0; i < t.n[b]; ++i) avail[i] = i, sorted[i] = t.count[b][i];
            for (int i = 1; i < t.n[b]; ++i) for (int j = i; j > 0 && sorted[j - 1] > sorted[j]; --j) { const int x = sorted[j]; sorted[j] = sorted[j - 1]; sorted[j - 1] = x; }
            for (int seed = 0; seed < 64; ++seed) {
                unsigned rnd[4] = {};
                for (int w = 0; w < 4; ++w) rnd[w] = static_cast<unsigned>(seed * 2654435761u + w * 40503u + (seed >> 3));
                int prevTotal1 = 0, prevTotal2 = 0;
                for (int tier = 0; tier < 6; ++tier) {
                    for (int tl = 0; tl < 2; ++tl) {
                        AssaultPick p0[4] = {}, p1[4] = {}, p2[4] = {};
                        const int k2 = tl ? 3 : 4;
                        const int n0 = cd::PlanAssault(t, b, b, avail, t.n[b], rnd, 3, 0, tier, false, p0);
                        const int n1 = cd::PlanAssault(t, b, b, avail, t.n[b], rnd, 3, 1, tier, true, p1);
                        const int n2 = cd::PlanAssault(t, b, b, avail, t.n[b], rnd, k2, 2, tier, true, p2);
                        bad += n0 != 3 || n1 != 3 || n2 != k2;
                        int retail[4] = {};
                        cd::AssaultRetail(avail, t.n[b], rnd, 3, retail);
                        int s0 = 0, sr = 0, s1 = 0, s2 = 0;
                        for (int w = 0; w < 3; ++w) { s0 += p0[w].count; sr += t.count[b][retail[w]]; s1 += p1[w].count; }
                        for (int w = 0; w < k2; ++w) s2 += p2[w].count;
                        bad += s0 != sr;   // NORMAL = retail's templates
                        for (int w = 0; w < k2; ++w) {
                            const AssaultPick* ps[3] = {p0, p1, p2};
                            for (int l = 0; l < 3; ++l) {
                                if (w >= (l == 2 ? k2 : 3)) continue;
                                const AssaultPick& q = ps[l][w];
                                bad += q.group < (l ? 0 : b) || q.group > 5 || q.index < 0 || q.index >= (l ? minN : t.n[b]) || q.count != t.count[q.group][q.index];
                                if (w) bad += q.count < ps[l][w - 1].count;   // never shrinks
                            }
                        }
                        const int best3 = 3 <= t.n[b] ? t.n[b] - 3 : 0;
                        for (int w = 0; w < 3; ++w) {
                            const int rb = sorted[best3 + w] < 8 ? sorted[best3 + w] : 8;
                            bad += p1[w].count < rb;              // HARDER >= retail's best case (inside the alive cap)
                            bad += p1[w].count > 8;               // <= 8 alive on HARDER
                            bad += p2[w].count < p1[w].count;     // HARDEST >= HARDER
                        }
                        for (int w = 0; w < k2; ++w) bad += p2[w].count > 10 || (tier < 3 && p2[w].count > 9);
                        bad += s2 < s1 || (!tl && s2 <= s1);   // a 4th wave on top; Time Limit at the table's top may tie
                        if (!tl) { bad += s1 < prevTotal1 || s2 < prevTotal2; prevTotal1 = s1; prevTotal2 = s2; }   // higher tier, never fewer
                    }
                }
            }
        }
    }
    CHECK(bad == 0);
    if (bad) std::printf("  B481AssaultWaves: %d violations\n", bad);
    // Strict growth where the table allows: faction 0, retail i1, Moderate.
    {
        const int avail[5] = {0, 1, 2, 3, 4};
        const unsigned rnd[4] = {1, 2, 3, 4};
        AssaultPick h[4] = {}, x[4] = {};
        CHECK(cd::PlanAssault(kAssaultTables[0], 0, 0, avail, 5, rnd, 3, 1, 2, true, h) == 3);
        CHECK(h[0].count == 5 && h[1].count == 6 && h[2].count == 7);
        CHECK(cd::PlanAssault(kAssaultTables[0], 0, 0, avail, 5, rnd, 4, 2, 2, true, x) == 4);
        CHECK(x[0].count == 6 && x[1].count == 7 && x[2].count == 7 && x[3].count == 7);
    }
    // real sizes = entries passing wave-manager-npc-safe-to-spawn?. log, Moderate, no modifier: the plan
    // i3 #0, i4 #1, i4 #2 (list lengths 5/6/7) played 5/5/6. Tags of the infected (BADC..) entries, wave-manager-definitions.bin.
    {
        const int none[1] = {}, t103[3] = {1, 0, 3}, t107[3] = {1, 0, 7}, t5[1] = {5}, t4[1] = {4};
        const auto size = [](const int* const* tg, const int* nt, int n, int diff, bool inv) {
            int c = 0; for (int i = 0; i < n; ++i) c += cd::WaveNpcSpawns(tg[i], nt[i], diff, inv); return c; };
        const int* i3t0[5] = {none, none, none, none, none};                  const int i3n0[5] = {};
        const int* i4t1[6] = {none, none, none, none, t103, t107};            const int i4n1[6] = {0, 0, 0, 0, 3, 3};
        const int* i4t2[7] = {none, none, none, none, none, t103, t107};      const int i4n2[7] = {0, 0, 0, 0, 0, 3, 3};
        const int* i2t2[7] = {none, none, none, t103, t5, t4, t107};          const int i2n2[7] = {0, 0, 0, 3, 1, 1, 3};
        CHECK(size(i3t0, i3n0, 5, 2, false) == 5 && size(i4t1, i4n1, 6, 2, false) == 5 && size(i4t2, i4n2, 7, 2, false) == 6);
        CHECK(size(i4t1, i4n1, 6, 2, true) == 5 && size(i4t1, i4n1, 6, 0, false) == 4 && size(i4t1, i4n1, 6, 5, false) == 5);
        CHECK(size(i2t2, i2n2, 7, 0, false) == 4 && size(i2t2, i2n2, 7, 1, false) == 4 && size(i2t2, i2n2, 7, 3, true) == 4);   // i2 #2 lists 7, spawns 4
        CHECK(!cd::WaveNpcSpawns(t107, 3, 2, false) && cd::WaveNpcSpawns(t107, 3, 2, true) && !cd::WaveNpcSpawns(t107, 3, 3, true));
        CHECK(cd::WaveNpcSpawns(t103, 3, 3, true) && !cd::WaveNpcSpawns(t103, 3, 2, true) && !cd::WaveNpcSpawns(t103, 3, 1, false));
        // The planner on the real infected sizes (Moderate, no modifier), retail i1, HARDER native 2: 5 / 6 / 6, never shrinks.
        const auto& real = kAssaultTables[4];
        const int avail[4] = {0, 1, 2, 3};
        const unsigned rnd[4] = {};
        AssaultPick h[4] = {}, x[4] = {};
        CHECK(cd::PlanAssault(real, 0, 0, avail, 4, rnd, 3, 1, 2, true, h) == 3);
        CHECK(h[0].count == 5 && h[1].count == 6 && h[2].count == 6 && h[0].count == real.count[h[0].group][h[0].index]);
        CHECK(cd::PlanAssault(real, 0, 0, avail, 4, rnd, 4, 2, 2, true, x) == 4);
        CHECK(x[0].count == 6 && x[3].count == 6);
    }
}

// PNR-only character unlocks (stat-value? override, run-load refusal, window, trial kill list)
// one encounter result for both players (protocol 93)
static void SharedScore()
{
    using namespace coop::score;
    CHECK(sizeof(CoopScoreEvent::n) == sizeof(Values::n) && sizeof(CoopScoreEvent::who) == sizeof(Values::who));
    const auto at = [](const char* name) { return At(name); };
    Values a, b;
    a.seconds = 90; b.seconds = 200;                       // the slow PC loaded longer
    a.n[at("dead")] = b.n[at("dead")] = 23;               // the same enemies on both PCs: not 46
    a.n[at("used")] = 40; b.n[at("used")] = 60;
    a.n[at("damage")] = 30; b.n[at("damage")] = 12;
    a.n[at("headshots")] = 9; b.n[at("headshots")] = 5;
    a.n[at("melee")] = 20; b.n[at("melee")] = 6;          // both hit the same enemies at once: never more kills than dead
    a.n[at("molotovs")] = b.n[at("molotovs")] = 3;        // one thrown by a, two by b, each seen by both
    a.n[at("molotov-hits")] = 1; b.n[at("molotov-hits")] = 1;
    a.n[at("bombs")] = 1; b.n[at("bombs")] = 1;           // each threw one and the other PC could not show it: two hits
    a.n[at("bomb-hits")] = b.n[at("bomb-hits")] = 1;
    a.n[at("mines")] = 1; a.n[at("mines-blown")] = b.n[at("mines-blown")] = 2;   // one was the enemy's
    a.n[at("stealth")] = 4; b.n[at("stealth")] = 6;       // each counts the other one's kills too
    b.n[at("spotted")] = 1;
    a.n[at("companion-damage")] = 20; b.n[at("companion-damage")] = 33;   // one health pool: the last hit reached only b
    a.n[at("stuns")] = a.stunned = 3; a.who[0] = 11; a.who[1] = 12; a.who[2] = 13;
    b.n[at("stuns")] = b.stunned = 2; b.who[0] = 13; b.who[1] = 14;
    const Values m = Merge(a, b);
    CHECK(m.seconds == 90 && m.n[at("dead")] == 23 && m.n[at("used")] == 100 && m.n[at("damage")] == 42 && m.n[at("spotted")] == 1 && m.n[at("companion-damage")] == 33);
    CHECK(m.n[at("headshots")] == 14 && m.n[at("melee")] == 23 && m.n[at("stealth")] == 6 && m.n[at("stuns")] == 4);
    CHECK(m.n[at("molotovs")] - m.n[at("molotov-hits")] == 1 && m.n[at("bombs")] - m.n[at("bomb-hits")] == 0 && m.n[at("mines")] - m.n[at("mines-blown")] == 0);
    CHECK(Merge(b, a).SameCounts(m) && Merge(b, a).seconds == m.seconds);
    Values c = a; c.seconds = 88;
    CHECK(Merge(a, c).seconds == 90 && Merge(c, a).seconds == 88);   // the partner's clock is his last report, a moment old
    CHECK(Short(0x20ABB2A71207F801) != Short(0x20ABB1A71207F64E) && Short(0xF752B8947F9F6A5D) != Short(0xF752B7947F9F68AA));   // two enemies of one spawner

    for (int first = 0; first < 2; ++first) {              // either PC finishes first
        Shared pc[2];
        const Values own[2] = { a, b };
        bool tell = false;
        pc[0].Enter(3); pc[1].Enter(3);
        CHECK(!Shared(pc[0]).Score(a, tell) && !tell);     // nothing from the partner: our own numbers stand
        pc[0].Receive(3, 1, false, b); pc[1].Receive(3, 1, false, a);
        CHECK(pc[first].Score(own[first], tell) && tell && pc[first].mine && !pc[1 - first].mine);
        pc[1 - first].Receive(3, 2, true, pc[first].result);
        Values late = own[1 - first];
        late.n[at("used")] += 5;                           // shot between the two results: both keep the first one
        CHECK(pc[1 - first].Score(late, tell) && !tell && !pc[1 - first].mine);
        CHECK(pc[0].result.SameCounts(pc[1].result) && pc[0].result.SameCounts(m) && pc[0].result.seconds == pc[1].result.seconds);
        pc[first].Receive(3, 9, true, a);                  // both scored at the same moment: what is on the screen stays
        CHECK(pc[first].Score(pc[first].result, tell) && !tell && pc[first].result.SameCounts(m));   // the script scores a run's last encounter again: not added twice
        pc[0].Enter(4);
        CHECK(!pc[0].haveTheirs && !pc[0].scored && !pc[0].haveResult && !pc[0].mine);
    }

    Shared s;
    s.Receive(0, 1, false, b);
    CHECK(!s.haveTheirs);                                  // no encounter
    s.Enter(2);
    s.Receive(1, 1, false, b);
    CHECK(!s.haveTheirs);                                  // the last encounter's
    s.Receive(2, 65535, false, a);
    s.Receive(2, 0, false, b);                             // newer over the wrap
    s.Receive(2, 65534, false, a);                         // a late one
    CHECK(s.theirs.SameCounts(b));
    Values bad = b;
    bad.n[0] = 0x7FFFFFFF;
    s.Receive(2, 1, false, bad);
    s.Receive(2, 2, true, bad);
    CHECK(s.theirs.SameCounts(b) && !s.haveResult);
    bad = b;
    bad.seconds = std::nanf("");
    CHECK(!Valid(bad));
    bad = b;
    bad.stunned = kMaxStunned + 1;
    CHECK(!Valid(bad));
}

static void B482NrUnlock()
{
    using namespace coop::nrunlock;
    for (int i = 0; i < kChars; ++i) {
        CHECK(CharForUnlockStat(kUnlockStat[i]) == i);                      // ids unique, round trip
    }
    CHECK(CharForUnlockStat(0) == -1);
    CHECK(CharForUnlockStat(0x3DF484F898B2C350ull) == -1);                  // dina's TRIAL stat (+48) is never touched
    CHECK(CharForUnlockStat(0x254E7BC5A5608A20ull) == -1);                  // dina's default skin stat is never touched
    CHECK(!Borrowable(0) && !Borrowable(1) && Borrowable(2) && Borrowable(11) && !Borrowable(12) && !Borrowable(-1));
    for (int i = 0; i < kChars; ++i) {
        const uint64_t sid = kUnlockStat[i];
        CHECK(OverrideStatValue(false, sid, 0) == 0);                       // off: the save's answer
        CHECK(OverrideStatValue(true, sid, 0) == (Borrowable(i) ? 1 : 0));  // on: locked rows read unlocked
        CHECK(OverrideStatValue(true, sid, 1) == 1);                        // never lowered
        CHECK(OverrideStatValue(true, sid, 7) == 7);
    }
    CHECK(OverrideStatValue(true, 0x1234ull, 0) == 0);                      // any other stat: untouched
    CHECK(OverrideStatValue(true, 0x3DF484F898B2C350ull, 0) == 0);
    // F3
    CHECK(RefuseLoad(false, 9, false));                                     // off + really locked mel: refused
    CHECK(!RefuseLoad(true, 9, false));                                     // in the flow: allowed
    CHECK(!RefuseLoad(false, 9, true));                                     // really unlocked: allowed
    CHECK(!RefuseLoad(false, -1, false) && !RefuseLoad(false, 12, false));  // unknown id: never blocks
    CHECK(!RefuseLoad(false, 9, false, true));                              // native daily run, locked daily character: allowed
    CHECK(RefuseLoad(false, 9, false, false));                              // the same load outside a daily run: refused
    // window
    Window w;
    CHECK(!w.Update(false, false) && !w.active);
    CHECK(w.Update(true, false) && w.active);                               // setup pages
    CHECK(!w.Update(true, false) && w.active);
    CHECK(w.OnRunLoad() && !w.active);                                      // PushNext(9)
    CHECK(!w.Update(true, false) && !w.active);                             // loading: stays off
    CHECK(!w.Update(true, true) && !w.active);                              // in the run: off
    CHECK(!w.Update(true, false) && !w.active && w.loadLatch);              // a load inside the run (g_flow reset by a role flip): stays off
    CHECK(!w.Update(false, false) && !w.active && !w.loadLatch);            // flow ended (return to MULTIPLAYER / main menu)
    CHECK(w.Update(true, false) && w.active);                               // next setup
    CHECK(w.Update(false, false) && !w.active);                             // flow ended
    CHECK(!w.OnRunLoad() && !w.active);                                     // native flow load
    CHECK(!w.Update(false, false) && !w.loadLatch);                         // latch cleared outside the flow
    CHECK(w.Update(true, false) && w.active);
}

int main()
{
    RUN(BuddyLookPolling);
    RUN(AssetListDedupAndCap);
    RUN(RetailActorFilterParse);
    RUN(PartnerLookGateRules);
    RUN(CompanionSkel);
    RUN(CombatPoseRules);
    RUN(B441DeathPoseStill);
    RUN(HubSpawnDistance);
    RUN(CombatPoseTransform);
    RUN(B43Rules);
    RUN(EnemyCrossRigMap);
    RUN(BackpackRules);
    RUN(B47Rules);
    RUN(B48AggroRules);
    RUN(B49Rules);
    RUN(B410BackpackCmds);
    RUN(B411BackpackClassAndLook);
    RUN(B412BackpackWake);
    RUN(B413FireAndPreKill);
    RUN(B414BackpackPose);
    RUN(B415BulletReact);
    RUN(B416VoxCapture);
    RUN(B417SfxSync);
    RUN(B418SfxSplitAndCombat);
    RUN(B419aNativeSfxGate);
    RUN(B421EventDrivenPolish);
    RUN(B423KillDamage);
    RUN(B424HitZoneAndClientGrab);
    RUN(B425FootstepAndGrabGuard);
    RUN(B426GrabBlockAndFling);
    RUN(B427SplitAuthorityAndMeleeDraw);
    RUN(B428CompanionSyncAndMeleeGuard);
    RUN(B429WorldPosFootsteps);
    RUN(B432SpawnHandle);
    RUN(B438aLootFullList);
    RUN(SharedLootReconciliation);
    RUN(B441EnemySoundOwner);
    RUN(B442PartnerHealthByte);
    RUN(B442EncounterEnd);
    RUN(B442CopyFlashlight);
    RUN(B442EnemyStatus);
    RUN(B442FlameWire);
    RUN(B443CopyStance);
    RUN(B443HuntedTimer);
    RUN(B444RunState2);
    RUN(B443AudioState);
    RUN(B443HolsterList);
    RUN(B443EnemyGaps);
    RUN(B444CapSwap);
    RUN(B444GoreSync);
    RUN(B445GoreSevere);
    RUN(B444HazardWire);
    RUN(B444HolsterMods);
    RUN(B444WaveClock);
    RUN(B445LingeringTicks);
    RUN(B445TrapMineWire);
    RUN(B445FoeSideAndNoise);
    RUN(B445SharedPause);
    RUN(B445WaveClockPause);
    RUN(B445BagLooks);
    RUN(B446WeaponSkins);
    RUN(B446SupplyDrop);
    RUN(B446GroundFlame);
    RUN(B446GlassWire);
    RUN(B446StartSpot);
    RUN(B454ZoneAndDogScent);
    RUN(B454ShotRay);
    RUN(B454PartnerPresence);
    RUN(StandingSideWins);
    RUN(B476RelayHurtScale);
    RUN(B461CoopDifficulty);
    RUN(B481CoopDiffCurve);
    RUN(B476VictimHold);
    RUN(B476FollowPlayback);
    RUN(B481AssaultWaves);
    RUN(B482NrUnlock);
    RUN(SharedScore);
    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
