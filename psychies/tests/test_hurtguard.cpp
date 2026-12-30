// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
// Offline tests for: coop/hurtguard.hpp and coop/wavecopy.hpp.
// Build and run: psychies\tests\run-tests.bat
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "coop/hurtguard.hpp"
#include "coop/wavecopy.hpp"

static int g_pass = 0, g_fail = 0;
#define CHECK(cond) do { if (cond) ++g_pass; else { ++g_fail; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define RUN(fn) do { const int f0 = g_fail; fn(); std::printf("%-44s %s\n", #fn, g_fail == f0 ? "PASS" : "FAIL"); } while (0)

using namespace coop::hurtguard;
using coop::wavecopy::SanitizeSpawnerName;
using coop::wavecopy::HoldoutSpawnTarget;
using coop::wavecopy::HoldoutPoolShown;
using coop::wavecopy::HoldoutPeerNew;

constexpr uint64_t kEnemy = 0xDF4C57FD9ABCCEE5ull;

// the look seed depends only on values both PCs share
static void LookSeedOfWaveCopies()
{
    using coop::wavecopy::WaveLookSeed;
    constexpr uint64_t sp = 0x9A3F0C11FFFFFFFEull;                                       // low half close to the wrap
    CHECK(WaveLookSeed(sp, 3, 0xF14707A4u) == sp + 3 + 0xF14707A4u);
    CHECK(WaveLookSeed(sp, -1, 0) == sp - 1);                                            // a spawner without copies
    bool differ = true;                                                                  // the draw uses the low 32 bits: copies differ there
    for (int a = 0; a < 40; ++a)
        for (int c = 0; c < a; ++c)
            differ &= static_cast<uint32_t>(WaveLookSeed(sp, a, 7)) != static_cast<uint32_t>(WaveLookSeed(sp, c, 7));
    CHECK(differ);
    CHECK(static_cast<uint32_t>(WaveLookSeed(sp, 3, 1)) != static_cast<uint32_t>(WaveLookSeed(sp, 3, 2)));   // the next encounter looks different
}

static void HurtNoReturnClient()
{
    CHECK(DecideHurt(true, false, kEnemy, false, false) == HurtVerdict::IgnoreMissing);   // the phantom hit
    CHECK(DecideHurt(true, false, kEnemy, false, true) == HurtVerdict::IgnoreMissing);    // missing wins over dead
    CHECK(DecideHurt(true, false, kEnemy, true, true) == HurtVerdict::IgnoreDead);
    CHECK(DecideHurt(true, false, kEnemy, true, false) == HurtVerdict::CheckLos);
    CHECK(DecideHurt(true, false, 0, false, false) == HurtVerdict::Apply);                // explosion / unknown
    CHECK(DecideHurt(true, false, 0, true, true) == HurtVerdict::Apply);
}

static void HurtHostUnchanged()
{
    // host, in No Return or not: the old rule
    for (int nr = 0; nr < 2; ++nr) {
        CHECK(DecideHurt(nr != 0, true, kEnemy, true, false) == HurtVerdict::CheckLos);
        CHECK(DecideHurt(nr != 0, true, kEnemy, true, true) == HurtVerdict::CheckLos);      // dead is not looked at
        CHECK(DecideHurt(nr != 0, true, kEnemy, false, false) == HurtVerdict::Apply);
        CHECK(DecideHurt(nr != 0, true, kEnemy, false, true) == HurtVerdict::Apply);
        CHECK(DecideHurt(nr != 0, true, 0, false, false) == HurtVerdict::Apply);
    }
}

static void HurtCampaignUnchanged()
{
    CHECK(DecideHurt(false, false, kEnemy, true, false) == HurtVerdict::CheckLos);
    CHECK(DecideHurt(false, false, kEnemy, true, true) == HurtVerdict::CheckLos);
    CHECK(DecideHurt(false, false, kEnemy, false, false) == HurtVerdict::Apply);          // old behaviour kept
    CHECK(DecideHurt(false, false, 0, false, false) == HurtVerdict::Apply);
}

// Every input combination: only a No Return client ever ignores a hit, and outside that case the
// verdict equals the old rule (line check when the attacker exists, else apply).
static void HurtExhaustive()
{
    int cases = 0, bad = 0;
    for (int nr = 0; nr < 2; ++nr)
        for (int host = 0; host < 2; ++host)
            for (int att = 0; att < 2; ++att)
                for (int ex = 0; ex < 2; ++ex)
                    for (int dead = 0; dead < 2; ++dead) {
                        ++cases;
                        const uint64_t a = att ? kEnemy : 0;
                        const HurtVerdict v = DecideHurt(nr != 0, host != 0, a, ex != 0, dead != 0);
                        const bool ignored = v == HurtVerdict::IgnoreMissing || v == HurtVerdict::IgnoreDead;
                        const HurtVerdict old = (a && ex) ? HurtVerdict::CheckLos : HurtVerdict::Apply;
                        if (ignored && !(nr && !host)) ++bad;
                        if (!(nr && !host) && v != old) ++bad;
                        if (!a && v != HurtVerdict::Apply) ++bad;
                        if (v == HurtVerdict::CheckLos && !(a && ex)) ++bad;
                    }
    CHECK(cases == 32);
    CHECK(bad == 0);
    CHECK(std::strcmp(VerdictName(HurtVerdict::IgnoreMissing), "missing") == 0);
    CHECK(std::strcmp(VerdictName(HurtVerdict::IgnoreDead), "dead") == 0);
}

static void SpawnerNameSanitize()
{
    char out[65];
    CHECK(SanitizeSpawnerName("npc-wlf-assault-1", out, sizeof out) == 17 && std::strcmp(out, "npc-wlf-assault-1") == 0);
    // control chars, newline, tab, non-ASCII, and single quote become '?'
    CHECK(SanitizeSpawnerName("a'b\nc\td\x01\x7F" "e", out, sizeof out) == 10 && std::strcmp(out, "a?b?c?d??e") == 0);
    // > 64 bytes clamps cleanly to 64 chars + NUL
    const char* longName = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdefEXTRA";
    CHECK(SanitizeSpawnerName(longName, out, sizeof out) == 64 && std::strlen(out) == 64 && out[63] == 'f');
    CHECK(SanitizeSpawnerName("", out, sizeof out) == 0 && out[0] == 0);
    CHECK(SanitizeSpawnerName(nullptr, out, sizeof out) == 0 && out[0] == 0);
    char tiny[2] = { 'x', 'y' };
    CHECK(SanitizeSpawnerName("abc", tiny, 2) == 1 && std::strcmp(tiny, "a") == 0);
    CHECK(SanitizeSpawnerName("abc", tiny, 1) == 0 && tiny[0] == 0);
    CHECK(SanitizeSpawnerName("abc", nullptr, 8) == 0);
    CHECK(SanitizeSpawnerName("abc", out, 0) == 0);
}

// client L1 dodge grace for forwarded melee-range hits
static void DodgeGrace()
{
    //                          host   attacker dist   evade
    CHECK(ShouldDodgeGraceHurt(false, true,  1.5f,  0.10f));      // client, melee range, dodged 0.1 s ago
    CHECK(ShouldDodgeGraceHurt(false, true,  0.0f,  0.0f));
    CHECK(ShouldDodgeGraceHurt(false, true, 1.5f, 0.10f, 4.5f, 0.45f, 1) && ShouldDodgeGraceHurt(false, true, 1.5f, 0.10f, 4.5f, 0.45f, 0xFF));
    for (int k = 2; k <= 4; ++k) CHECK(!ShouldDodgeGraceHurt(false, true, 1.5f, 0.10f, 4.5f, 0.45f, static_cast<uint8_t>(k)));   // a dodge does not stop a blast, fire or gas
    {   // where the partner looks, for boss reinforcements
        coop::wavecopy::PartnerView v{ true, { 0, 0, 0 }, { 0, 1.6f, -2 }, { 0, 0, 1 } };
        const float near9[3] = { -9, 0, 0 }, ahead[3] = { 5, 0, 40 }, side[3] = { 40, 0, 5 }, back[3] = { 0, 0, -40 };
        using coop::wavecopy::PartnerSees;
        CHECK(PartnerSees(v, near9) && PartnerSees(v, ahead) && !PartnerSees(v, side) && !PartnerSees(v, back));
        CHECK(!PartnerSees({}, near9));
        coop::wavecopy::PartnerHold h;
        CHECK(!h.Hold(5, false) && h.Hold(1000, true));
        bool held = true;
        for (uint64_t t = 1500; t < 21000; t += 500) held = held && h.Hold(t, true);
        CHECK(held && !h.Hold(21000, true) && !h.Hold(21500, true));    // 20 s at most ...
        CHECK(h.Hold(23000, true));                                     // ... then again after a break
    }
    {   // the group's middle leaves the lone one out
        const auto m = coop::wavecopy::GroupMiddle({ { 0, 0, 0 }, { 100, 0, 0 }, { 104, 0, 0 }, { 102, 0, 6 } });
        CHECK(m[0] == 102.0f && m[2] == 2.0f);
        CHECK(coop::wavecopy::GroupMiddle({})[0] == 0.0f);
    }
    {   // CAPTURE: who opened the safe
        using coop::wavecopy::CaptureFlags;
        using coop::wavecopy::CaptureOpenNow;
        CHECK(CaptureFlags(0, true, false, false, false, -1) == 1);     // by hand
        CHECK(CaptureFlags(0, true, false, false, false, 2) == 1);      // the guest names no safe
        CHECK(CaptureFlags(0, true, true, false, false, -1) == 0 && CaptureFlags(0, true, false, true, false, -1) == 0);   // the game, the partner
        CHECK(CaptureFlags(1, false, false, false, false, -1) == 1);    // told stays told
        CHECK(CaptureFlags(0, true, false, false, true, 2) == 7 && CaptureFlags(6, false, false, false, true, 0) == 2);
        CHECK(CaptureOpenNow(true, false, false, true, false) && CaptureOpenNow(true, false, false, false, true));
        CHECK(!CaptureOpenNow(true, false, false, false, false) && !CaptureOpenNow(true, true, false, true, true) && !CaptureOpenNow(false, false, false, true, true));
    }
    CHECK(ShouldDodgeGraceHurt(false, true,  4.5f,  0.45f));      // both limits inclusive
    CHECK(!ShouldDodgeGraceHurt(false, true, 1.5f,  0.46f));      // dodge too long ago
    CHECK(!ShouldDodgeGraceHurt(false, true, 1.5f,  3.0f));
    CHECK(!ShouldDodgeGraceHurt(false, true, 4.6f,  0.10f));      // beyond melee range (a gunshot)
    CHECK(!ShouldDodgeGraceHurt(false, true, 25.0f, 0.10f));
    CHECK(!ShouldDodgeGraceHurt(true,  true, 1.5f,  0.10f));      // host: never
    CHECK(!ShouldDodgeGraceHurt(false, false, 1.5f, 0.10f));      // no attacker
    CHECK(!ShouldDodgeGraceHurt(false, true, -1.0f, 0.10f));      // attacker position unknown
    CHECK(!ShouldDodgeGraceHurt(false, true, 1.5f,  -1.0f));      // evade time unknown / never dodged
    CHECK(!ShouldDodgeGraceHurt(false, true, -1.0f, -1.0f));
    CHECK(ShouldDodgeGraceHurt(false, true, 6.0f, 0.8f, 6.0f, 0.8f));   // custom limits
    CHECK(!ShouldDodgeGraceHurt(false, true, 6.1f, 0.8f, 6.0f, 0.8f));
    // known gunshots (attackKind == 0) are never dodge-graced, even point-blank; melee (1) & unknown (0xFF) are
    CHECK(!ShouldDodgeGraceHurt(false, true, 1.5f, 0.10f, 4.5f, 0.45f, 0));
    CHECK(ShouldDodgeGraceHurt(false, true,  1.5f, 0.10f, 4.5f, 0.45f, 1));
    CHECK(ShouldDodgeGraceHurt(false, true,  1.5f, 0.10f, 4.5f, 0.45f, 0xFF));
    // No Return split authority: the host is graced against client-owned melee too, gunshots still never
    CHECK(ShouldDodgeGraceHurt(true,  true,  1.5f, 0.10f, 4.5f, 0.45f, 1, true));
    CHECK(ShouldDodgeGraceHurt(true,  true,  1.5f, 0.10f, 4.5f, 0.45f, 0xFF, true));
    CHECK(!ShouldDodgeGraceHurt(true, true,  1.5f, 0.10f, 4.5f, 0.45f, 0, true));
    CHECK(!ShouldDodgeGraceHurt(true, true,  1.5f, 0.60f, 4.5f, 0.45f, 1, true));   // dodge too long ago
    CHECK(!ShouldDodgeGraceHurt(true, true,  1.5f, 0.10f, 4.5f, 0.45f, 1, false));  // outside No Return: host never
    // melee skips bullet-cover LOS raycast and uses 600 ms reaction cooldown (vs 1800 ms for bullets)
    CHECK(ShouldSkipLosRayForHurt(1));
    CHECK(!ShouldSkipLosRayForHurt(0));
    CHECK(!ShouldSkipLosRayForHurt(0xFF));
    // area damage (blast 2 / gas 3 / fire 4 / periodic 6) names the thrower: no thrower-to-us cover ray
    CHECK(ShouldSkipLosRayForHurt(2));
    CHECK(ShouldSkipLosRayForHurt(3));
    CHECK(ShouldSkipLosRayForHurt(4));
    CHECK(ShouldSkipLosRayForHurt(6));
    CHECK(HurtReactCooldownMs(1) == 600);
    CHECK(HurtReactCooldownMs(0) == 1800);
    CHECK(HurtReactCooldownMs(0xFF) == 1800);
}

static void HuntedClockOrdering()
{
    using coop::wavecopy::AcceptHuntedSeconds;
    int last = 0;
    auto accept = [&](bool active, int seconds) {
        if (!AcceptHuntedSeconds(active, seconds, last)) return false;
        last = seconds;
        return true;
    };
    CHECK(!accept(true, -1) && !accept(true, 0) && !accept(true, 3601));
    CHECK(accept(true, 120) && accept(true, 119));
    CHECK(!accept(false, 0) && !accept(true, -1) && last == 119);
    CHECK(!accept(true, 120) && accept(true, 119));
    CHECK(accept(true, 118) && accept(true, 1));
    CHECK(!accept(true, 90));
    last = 0;
    CHECK(accept(true, 90));
}

static void HoldoutGate()
{
    using coop::wavecopy::FollowHoldoutWave;
    using coop::wavecopy::HoldoutWon;
    CHECK(!FollowHoldoutWave(true, false, 2));   // host already active, guest still scaling
    CHECK(!FollowHoldoutWave(true, true, 0));    // inactive host releases the gate
    CHECK(!FollowHoldoutWave(false, true, 2));   // stale snapshot
    CHECK(FollowHoldoutWave(true, true, 2) && FollowHoldoutWave(true, true, 3));
    CHECK(HoldoutWon(3,32,32,0) && HoldoutWon(3,32,33,0));
    CHECK(!HoldoutWon(3,32,31,0) && !HoldoutWon(3,32,32,1));
    CHECK(!HoldoutWon(3,0,0,0) && !HoldoutWon(2,32,32,0));
    CHECK(HoldoutSpawnTarget(0, 0, 0, 7) == 0);
    CHECK(HoldoutSpawnTarget(7, 3, 2, 7) == 6);
    CHECK(HoldoutSpawnTarget(7, 7, 5, 7) == 0);
    CHECK(HoldoutSpawnTarget(31, 10, 6, 7) == 7); // long stall
    CHECK(HoldoutSpawnTarget(31, 10, 7, 7) == 0); // at surge cap
    CHECK(HoldoutSpawnTarget(31, 10, -1, 7) == -1);
    CHECK(HoldoutSpawnTarget(7, 3, 2, 99) == -1);
    for (int cap = 5; cap <= 7; ++cap) {
        for (int alive = 0; alive <= cap; ++alive) {
            for (int deficit = 0; deficit <= 34; ++deficit) {
                const int target = HoldoutSpawnTarget(10 + deficit, 10, alive, cap);
                CHECK(target >= 0 && target <= cap && target <= alive + deficit);
                CHECK((target > alive) == (deficit > 0 && alive < cap));
            }
        }
    }
    coop::wavecopy::PoseOrder order{};
    CHECK(order.Accept(0xfffffffeu));
    CHECK(!order.Accept(0xfffffffeu));
    CHECK(order.Accept(0));
    CHECK(!order.Accept(0xffffffffu));
    CHECK(order.Accept(2));
    CHECK(!order.Accept(1));
    order = {};
    CHECK(order.Accept(1));
    coop::wavecopy::HoldoutGateState gate{};
    CHECK(!gate.Saved() && !gate.Save(10,-1) && !gate.Save(-1,7));
    CHECK(!gate.Save(99,99) && !gate.Save(0,0));
    CHECK(gate.Save(10,7) && gate.Saved());
    CHECK(gate.Save(99,99) && gate.a == 10 && gate.b == 7);
    gate = {};
    CHECK(!gate.Saved() && gate.Save(7,4) && gate.a == 7 && gate.b == 4);
    CHECK(HoldoutSpawnTarget(7, 8, 2, 7) == 0);        // one ahead (overshoot): hold
    CHECK(HoldoutSpawnTarget(-1, 3, 2, 7) == -1);      // missing native / no host count: game rules
    CHECK(HoldoutSpawnTarget(7, -1, 2, 7) == -1);
    // shared buddy pool
    using coop::wavecopy::HoldoutNewer;
    using coop::wavecopy::HoldoutDeduct;
    CHECK(HoldoutPoolShown(4, 6, 0) == 0);
    CHECK(HoldoutPoolShown(120, 0, 0) == 100);
    CHECK(HoldoutDeduct(10, 12) == 0);
    CHECK(HoldoutDeduct(12, 12) == 0);
    CHECK(HoldoutDeduct(13, 12) == 1);
    CHECK(HoldoutDeduct(4, HoldoutPeerNew(6, 0)) == 0);
    CHECK(HoldoutDeduct(4, HoldoutPeerNew(6, 6)) == 4);
    CHECK(!HoldoutNewer(8, 9));
    CHECK(!HoldoutNewer(9, 9));
    CHECK(HoldoutNewer(10, 9));
    CHECK(HoldoutNewer(0, 65535));
    CHECK(!HoldoutNewer(65535, 0));
    CHECK(HoldoutPoolShown(100, 0, 0) == 100);   // nothing taken anywhere
    CHECK(HoldoutPoolShown(80, 10, 0) == 70);    // host took 20 itself, our 10 not applied there yet
    CHECK(HoldoutPoolShown(70, 10, 10) == 70);   // ours applied: the host value as is
    CHECK(HoldoutPoolShown(70, 10, 12) == 70);   // an ack ahead never adds HP
    CHECK(HoldoutPoolShown(5, 65535, 65530) == 0);   // running totals wrap
    CHECK(HoldoutPeerNew(10, 0) == 10 && HoldoutPeerNew(10, 10) == 0 && HoldoutPeerNew(8, 10) == 0);   // late / repeated: nothing
    CHECK(HoldoutPeerNew(3, 65534) == 5);        // wraps
}

static void EnemyHealthOrdering()
{
    CHECK(ValidEnemySample(kEnemy, 90.f, 0));
    CHECK(ValidEnemySample(kEnemy, -1.f, 1));
    CHECK(!ValidEnemySample(kEnemy, -1.f, 0));
    CHECK(!ValidEnemySample(kEnemy, NAN, 0));
    CHECK(!ValidEnemySample(kEnemy, INFINITY, 1));
    CHECK(!ValidEnemySample(kEnemy, 0.f, 2));
    CHECK(!ValidEnemySample(~uint64_t{0}, 0.f, 1));
    CHECK(!ConfirmEnemyDeath(~uint64_t{0}) && !ConfirmEnemyDeath(0) && ConfirmEnemyDeath(1));
    CHECK(ApplyPartnerHit(false, 100.f, 60.f));
    CHECK(!ApplyPartnerHit(false, 60.f, 90.f));
    CHECK(!ApplyPartnerHit(false, 60.f, 60.f));
    CHECK(!ApplyPartnerHit(true, 60.f, 40.f));
    CHECK(!ApplyPartnerHit(false, NAN, 40.f));

    // two enemies under the same flamethrower, delayed burn status.
    SmallHitBurst a, b;
    CHECK(!a.HealthOnly(0.f, 2.f, false, true));
    CHECK(!b.HealthOnly(.051f, 3.f, false, true));
    CHECK(a.HealthOnly(.051f, 4.f, false, true));
    CHECK(a.HealthOnly(.072f, 1.f, false, true));
    CHECK(b.HealthOnly(.072f, 2.f, false, true));
    CHECK(a.HealthOnly(.072f, 5.f, false, true));  // coalesced packet
    CHECK(!a.HealthOnly(.08f, 25.f, false, true)); // a real punch still reacts
    for (int i = 1; i <= 30; ++i) CHECK(a.HealthOnly(.072f + i * .033f, 2.f, false, true));
    CHECK(!a.HealthOnly(1.3f, 2.f, false, true)); // new burst
    CHECK(b.HealthOnly(1.3f, 1.f, true, false));  // known burn, even after silence
    CHECK(!a.HealthOnly(.1f, 2.f, false, true)); // clock reset
    CHECK(!a.HealthOnly(.11f, 2.f, false, false)); // rapid low damage without flame
    CHECK(!a.HealthOnly(.12f, 2.f, false, false));
    CHECK(!a.HealthOnly(.13f, 5.f, true, false)); // original burn threshold
    CHECK(a.HealthOnly(.14f, 2.f, true, false));
}

static void TickRosterScope()
{
    unsigned reads = 0;
    auto read = [&]() { ++reads; return std::vector<uint64_t>{ kEnemy, kEnemy + reads }; };
    coop::wavecopy::TickRoster<uint64_t> tick;
    CHECK(reads == 0);
    for (int i = 0; i < 5; ++i) CHECK(tick.Get(read)[1] == kEnemy + 1);
    CHECK(reads == 1);
    coop::wavecopy::TickRoster<uint64_t> next;
    CHECK(next.Get(read)[1] == kEnemy + 2 && reads == 2);
    tick = {};
    CHECK(tick.Get([&]() { ++reads; return std::vector<uint64_t>{}; }).empty());
    CHECK(tick.Get(read).empty() && reads == 3);
}

static void EnemyDamageOrdering()
{
    const float missing = EnemyHealthSample(~uint64_t{0});
    CHECK(!std::isfinite(missing) && !(missing <= 0.f));
    CHECK(EnemyHealthSample(0) == 0.f);
    CHECK(EnemyHealthSample(std::bit_cast<uint32_t>(97.5f)) == 97.5f);
    CHECK(!std::isfinite(EnemyHealthSample(std::bit_cast<uint32_t>(INFINITY))));
    EnemyDamageTotals overflow;
    const float maximum = (std::numeric_limits<float>::max)();
    CHECK(overflow.Capture(maximum, 0.f));
    CHECK(!overflow.Capture(maximum, 0.f) && overflow.sent == maximum);
    EnemyDamageTotals host, guest;
    CHECK(!host.Capture(100.f, missing) && host.sent == 0.f);
    float hpH = 80.f, hpG = 65.f;
    CHECK(host.Capture(100.f, hpH));
    CHECK(guest.Capture(100.f, hpG));
    CHECK(host.Merge(guest.sent, 65.f, hpH, hpH) && hpH == 45.f);
    CHECK(guest.Merge(host.sent, 80.f, hpG, hpG) && hpG == 45.f);
    CHECK(!host.Capture(hpH, hpH)); // mirrored HP baseline
    CHECK(!guest.Capture(hpG, hpG));
    CHECK(!guest.Merge(host.sent, 80.f, hpG, hpG) && hpG == 45.f);
    CHECK(host.Capture(45.f, 40.f) && host.Capture(40.f, 30.f));
    CHECK(guest.Merge(host.sent, 30.f, hpG, hpG) && hpG == 30.f);
    CHECK(!guest.Merge(25.f, 40.f, hpG, hpG) && hpG == 30.f); // late intermediate packet
    CHECK(!guest.Merge(NAN, 0.f, hpG, hpG));
    CHECK(!guest.Merge(INFINITY, 0.f, hpG, hpG));
    CHECK(!guest.Merge(60.f, 5.f, NAN, hpG));
    CHECK(!guest.Merge(60.f, NAN, hpG, hpG));
    CHECK(guest.received == 35.f && guest.sent == 35.f);
    // Simultaneous nonlethal hits can kill together, even before the local 60 Hz sample.
    float target = 0.f;
    CHECK(guest.Merge(60.f, 5.f, 20.f, target) && target == 0.f);
    CHECK(guest.Capture(30.f, 20.f) && guest.sent == 45.f);
    CHECK(host.Merge(guest.sent, 20.f, 5.f, target) && target == 0.f);
    CHECK(!host.Merge(guest.sent, 20.f, 5.f, target));
    CHECK(!host.Capture(-1.f, 100.f));
    CHECK(!host.Capture(100.f, 105.f));
    CHECK(!host.Capture(100.f, NAN));
    EnemyDamageTotals nextEpoch;
    CHECK(nextEpoch.Merge(5.f, 95.f, 100.f, target) && target == 95.f);
}

static void CombatCaptureReplacement()
{
    using coop::wavecopy::RebindCapture;
    CHECK(!RebindCapture(100, 7, 100, 7));
    CHECK(RebindCapture(100, 7, 100, 8));
    CHECK(!RebindCapture(100, 7, 100, 0));
    CHECK(RebindCapture(100, 0, 100, 8));
    CHECK(RebindCapture(100, 7, 200, 7));
    CHECK(RebindCapture(100, 7, 200, 0));
    CHECK(!RebindCapture(100, 7, 0, 0));
}

static void ClockReconnect()
{
    coop::wavecopy::ClockRoute route;
    CHECK(route.Changed(71));
    CHECK(!route.Changed(71)); // first receive before consumer
    CHECK(route.Changed(72));  // same slot, no disconnected tick
    CHECK(!route.Changed(72));
    CHECK(route.Changed(0));
    CHECK(!route.Changed(0));
    CHECK(route.Changed(73));
    coop::wavecopy::PartnerShot shot;
    CHECK(!shot.Recent(0, 0.f, 0.75f));
    shot = {73, 0.f};
    CHECK(shot.Recent(73, 0.f, 0.75f));
    CHECK(!shot.Recent(74, 0.1f, 0.75f));
    CHECK(!shot.Recent(73, 0.75f, 0.75f));
    shot = {};
    CHECK(!shot.Recent(73, 0.1f, 0.75f));
}

// The wave manager keeps its spawn places away from one player; with a partner they are kept away from both.
static void WaveSpawnPlaces()
{
    using namespace coop::wavecopy;
    using Ids = std::vector<uint64_t>;
    // regions 1, 2, 4 with two places each: { name, region, hidden from (1 us, 2 the partner), metres to the nearer player }
    const std::vector<SpawnSpot> map = { { 11, 1, 3, 2.f }, { 12, 1, 3, 9.f }, { 21, 2, 3, 20.f }, { 22, 2, 3, 24.f }, { 41, 4, 3, 30.f }, { 42, 4, 3, 33.f } };
    CHECK(WavePlaces(map, 2, 7, 1, 0) == Ids({ 21, 22 }) && WavePlace(21, map, { 12, 21, 22 }) == 21);     // fine for both: the game's pick stays
    CHECK(WavePlaces(map, 0, 6, 1, 0) == Ids({ 21, 22, 41, 42 }));                                          // a wave from several regions

    // the partner stands on the place the game took: the whole wave comes in at ONE other region, another one next time
    CHECK(WavePlaces(map, 1, 7, 1, 0) == Ids({ 21, 22 }) && WavePlaces(map, 1, 7, 1, 1) == Ids({ 41, 42 }));
    CHECK(WavePlace(11, map, { 41, 42 }) == 41 && WavePlace(12, map, { 41, 42 }) == 42);                     // two picks, two places
    CHECK(WavePlaces(map, 1, 3, 1, 1) == Ids({ 21, 22 }));                                                  // regions the game may use now come first
    CHECK(WavePlaces(map, 1, 1, 1, 1) == Ids({ 41, 42 }));                                                  // then any of the map

    // a player stands just outside the game's region: another region with places 10 m off, also when the near one has more of them
    CHECK(WavePlaces(map, 1, 7, 0, 0) == Ids({ 21, 22 }) && WavePlaces(map, 1, 1, 0, 1) == Ids({ 41, 42 }));
    CHECK(WavePlaces({ { 1, 1, 3, 2.f }, { 2, 1, 3, 3.f }, { 3, 1, 3, 15.f }, { 4, 2, 3, 12.f } }, 1, 3, 0, 0) == Ids({ 4 }));
    CHECK(WavePlaces({ { 1, 1, 3, 2.f }, { 2, 1, 3, 9.f } }, 1, 1, 0, 0) == Ids({ 1, 2 }));                     // nothing farther off anywhere: as the game has it

    // both players at opposite ends (regions 1 and 4): the middle one
    CHECK(WavePlaces(map, 4, 7, 5, 0) == Ids({ 21, 22 }) && WavePlaces(map, 1, 7, 5, 9) == Ids({ 21, 22 }));

    // the partner sees one of its places: the other one; he sees both: another region
    auto seen = map;
    seen[2].hidden = 1;
    CHECK(WavePlaces(seen, 2, 7, 1, 0) == Ids({ 22 }) && WavePlace(21, seen, { 22 }) == 22);
    seen[3].hidden = 1;
    CHECK(WavePlaces(seen, 2, 7, 1, 0) == Ids({ 41, 42 }));

    // no region left (a player in each): out of both views, the farther half of the farthest region - never nothing
    CHECK(WavePlaces(map, 1, 7, 7, 0) == Ids({ 42 }) && WavePlace(11, map, { 42 }) == 42);
    seen[4].hidden = seen[5].hidden = 0;
    CHECK(WavePlaces(seen, 1, 7, 7, 0) == Ids({ 12 }));
    // the partner sees them all: far away and out of our view, as the game has it; all of them seen by us too: the game's own pick
    for (SpawnSpot& s : seen) s.hidden = 1;
    CHECK(WavePlaces(seen, 1, 7, 1, 0) == Ids({ 42 }));
    for (SpawnSpot& s : seen) s.hidden = 0;                                                                // also: no ray answered yet
    CHECK(WavePlaces(seen, 1, 7, 1, 0).empty() && WavePlace(11, seen, {}) == 11);

    CHECK(WavePlace(0, map, { 41, 42 }) == 0 && WavePlace(99, map, { 41, 42 }) == 99);                       // no place, or not a wave's: untouched
    CHECK(WavePlaces({}, 1, 7, 1, 0).empty() && WavePlace(11, {}, {}) == 11);                                // no partner: no list

    // any map, any players: never nothing while the game itself has a place, one region for the wave, and out of the partner's way whenever that is possible
    uint32_t x = 1;
    const auto rnd = [&x](uint32_t n) { x = x * 1664525u + 1013904223u; return (x >> 8) % n; };
    int bad = 0;
    for (int n = 0; n < 20000; ++n) {
        std::vector<SpawnSpot> spots;
        const uint32_t regions = 1 + rnd(6), all = (1u << regions) - 1;
        for (uint32_t i = 0, c = 1 + rnd(12); i < c; ++i) spots.push_back({ 100 + i, 1u << rnd(regions), static_cast<uint8_t>(rnd(4)), static_cast<float>(rnd(60)) });
        const uint32_t taken = rnd(all + 1), chosen = 1u << rnd(regions), open = rnd(all + 1) | chosen;
        const auto places = WavePlaces(spots, chosen, open, taken, rnd(1000));
        bool native = false, clean = false, allClean = true;
        uint32_t shared = ~0u;
        for (const SpawnSpot& s : spots) {
            const bool ok = s.hidden == 3 && !(s.regions & taken);
            native |= (s.hidden & 1) != 0;
            clean |= ok;
            if (std::find(places.begin(), places.end(), s.sid) != places.end()) { allClean &= ok; shared &= s.regions; }
        }
        if (places.empty() == native || (!places.empty() && !shared) || (clean && !allClean)) ++bad;
        for (const SpawnSpot& s : spots) if (const uint64_t to = WavePlace(s.sid, spots, places); to != s.sid && std::find(places.begin(), places.end(), to) == places.end()) ++bad;
    }
    CHECK(bad == 0);
}

int main()
{
    RUN(WaveSpawnPlaces);
    RUN(CombatCaptureReplacement);
    RUN(ClockReconnect);
    RUN(EnemyDamageOrdering);
    RUN(TickRosterScope);
    RUN(EnemyHealthOrdering);
    RUN(LookSeedOfWaveCopies);
    RUN(HurtNoReturnClient);
    RUN(HurtHostUnchanged);
    RUN(HurtCampaignUnchanged);
    RUN(HurtExhaustive);
    RUN(SpawnerNameSanitize);
    RUN(DodgeGrace);
    RUN(HuntedClockOrdering);
    RUN(HoldoutGate);
    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
