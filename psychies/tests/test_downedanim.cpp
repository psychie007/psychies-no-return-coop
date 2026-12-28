// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
// Offline tests for: coop/downed-anims.hpp (the downed / revive clips and the rules downed-anim.cpp plays them by).
// Build and run: psychies\tests\run-tests.bat
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <string>

#include "coop/downed-anims.hpp"
#include "coop/downed-rules.hpp"
#include "sid/sid.hpp"

static int g_pass = 0, g_fail = 0;
#define CHECK(cond) do { if (cond) ++g_pass; else { ++g_fail; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define RUN(fn) do { const int f0 = g_fail; fn(); std::printf("%-44s %s\n", #fn, g_fail == f0 ? "PASS" : "FAIL"); } while (0)

using namespace coop::downed::anim;

static bool Near(float a, float b, float e = 1e-4f) { return std::fabs(a - b) <= e; }

static void SidsMatchNames()   // the SIDs come from the retail index: a typo in a name breaks the match
{
    const Clip* all[] = { &kFallStand, &kFallCrouch, &kLying, &kGetUpProne, &kHelpers[0].clip, &kHelpers[1].clip, &kPull };
    for (const Clip* c : all) {
        CHECK(SID(c->name) == c->sid);
        CHECK(c->secs > 0.2f && c->secs < 30.0f);
    }
}

static void SaveRows()   // the game's own rescue: its table and the wait on the held player's PC
{
    for (int i = 0; i < kSaveNum; ++i) {
        const Save& s = kSaves[i];
        for (const Clip* c : { &s.intro, &s.main, &s.held, &s.enemy }) { CHECK(SID(c->name) == c->sid); CHECK(c->secs > 0.2f && c->secs < 5.0f); }
        CHECK(SaveRow(s.loop) == i && s.foe && s.victim && s.foe != s.victim);
        CHECK(s.foeS > 1.0f && s.foeS < s.enemy.secs - 0.05f);      // ended before the pair's last frame: there it strikes his copy
        CHECK(s.intro.secs - 0.2f > 0.0f && s.intro.secs + kSaveSpare + 1.0f < s.loseS && s.main.secs > kSaveEnd + kSaveLook);
        CHECK(Near(SaveWait(s, s.intro.secs, 0), s.intro.secs) && Near(SaveWait(s, 9.0f, 0), s.intro.secs) && Near(SaveWait(s, 0.3f, 100), 0.25f));
        CHECK(SaveWait(s, 0.1f, 400) == 0.0f && SaveWait(s, -3.0f, 0) == 0.0f && SaveWait(s, std::numeric_limits<float>::quiet_NaN(), 50) == 0.0f && Near(SaveWait(s, 0.3f, -5), 0.3f));
    }
    CHECK(kSaveNum == 8 && SaveRow(0) == -1 && SaveRow(kSaves[0].foe) == -1 && kSaveNum < 0x100);
    CHECK(kSaveLead > 0.0f && kSaveLead < 0.2f);
}

static void ClipOkRule()
{
    CHECK(!ClipOk(-1.0f, 1.0f));                              // not in the body's tables
    CHECK(!ClipOk(0.0f, 0.3f) && !ClipOk(0.2f, 0.3f));        // <= 0.2 = not loaded
    CHECK(ClipOk(0.21f, 0.3f) && ClipOk(9.0f, 9.0f));
    CHECK(!ClipOk(30.0f, 9.0f) && !ClipOk(std::numeric_limits<float>::quiet_NaN(), 1.0f) && !ClipOk(std::numeric_limits<float>::infinity(), 1.0f));
    CHECK(!ClipOk(8.8f, 9.0f) && ClipOk(8.9f, 9.0f));         // a skel without --jesse answers < 8.9 for the 9.0 s clip
}

static void Down()   // the fall, the lying swing, the way up
{
    CHECK(kFallS * 30.0f > 43.5f && kFallS * 30.0f < 45.0f);                  // f44: past the body's fall (f39, f40), nearest to the lying pose
    for (const Clip* c : { &kFallStand, &kFallCrouch }) CHECK(kFallS + kLieBlend < c->secs);   // an ended one-shot lets the body stand
    CHECK(Near(kLieS * 30.0f, 30.0f) && Near((kLieS + kLieLive.spanS) * 30.0f, 60.0f));   // flat from f0 to f75
    CHECK(kOnKneesS * 30.0f > 104.0f && kOnKneesS < kHelpers[0].freezeS + kHelpers[0].live.spanS && kOnKneesS < kStandsS);
    CHECK(Near(kStandsS * 30.0f, 170.0f, 0.1f) && kStandsS < kLying.secs);
    CHECK(Phase(kLying, -1.0f) == 0.0f && Phase(kLying, 99.0f) == 0.999f);
}

// One hold from the first press on: held comes as CoopDownState.progress / 100 in packets, downed-anim.cpp TickDown follows it.
static void HoldOnOneClock()
{
    for (const float fps : { 12.0f, 30.0f, 60.0f, 144.0f })
        for (const float from : { 0.13f, 0.6f, 1.07f })
            for (const float at0 : { kLieS, kLieS + kLieLive.spanS }) {
                const float dt = 1.0f / fps;
                float at = at0, sent = 0.0f, held = 0.0f, last = at0;
                for (float t = 0.0f; t < 5.0f; t += dt) {
                    if (t >= sent) { sent += 0.05f; held = static_cast<int>(1 + 99 * t / 5.0f) / 100.0f; }
                    at = Follow(at, HelpedS(from, held * coop::downed::kReviveSeconds), dt);
                    CHECK(std::fabs(at - last) <= kChase * dt + 1e-5f);        // never a jump
                    last = at;
                    if (t > 1.2f) CHECK(std::fabs(at - HelpedS(from, t)) < 0.3f);   // beside the reviver's own half
                    CHECK(at < kHelpers[0].freezeS + 1e-4f);                  // he waits for the pull with him
                }
                CHECK(at >= kOnKneesS);                                       // done: getting up goes on from here
                float s = 0.0f;                                               // let go now: down again, no jump, then the swing
                for (float t = 0.0f; t < 4.0f; t += dt) { at = Follow(at, LiveS(kLieS, kLieLive, t), dt); if (at > 2.5f) s = t; }
                CHECK(s > 0.8f && s < 1.6f && at >= kLieS - 0.01f && at <= kLieS + kLieLive.spanS);
            }
    CHECK(HelpedS(1.0f, 0.0f) == 1.0f && Near(HelpedS(1.0f, 3.4f), 4.4f) && Near(HelpedS(1.0f, 3.4f + 0.9f), 4.2f));   // then both heave
    CHECK(Follow(1.0f, 4.0f, 0.0f) == 1.0f && Near(Follow(1.0f, 4.0f, 0.25f), 1.4f) && Near(Follow(4.0f, 1.0f, 0.25f), 3.6f));
}

static void Helpers()   // the reviver never plays an --ellie (helped-up) half
{
    for (const Helper& h : kHelpers) {
        const std::string n = h.clip.name;
        CHECK(n.find("--ellie") == std::string::npos);
        CHECK(h.freezeS > 0.0f && h.freezeS < h.cutS && h.cutS <= h.clip.secs);
        CHECK(coop::downed::kReviveSeconds - 0.25f > h.freezeS);      // the hold is never complete before the hands are there (one slow frame of 0.25 s)
    }
    CHECK(std::string(kHelpers[0].clip.name) == "t2r-ally-revive-on-stomach--jesse" && kHelpers[0].place == Place::Walk);
    CHECK(kHelpers[0].cutS <= 5.6f);                                  // cut before its walk-off (0.87 m at 5.6 s -> 1.95 m at 6.8 s)
}

static void WalkIn()
{
    CHECK(WalkInStartS(3.0f) == 0.0f && WalkInStartS(2.55f) == 0.0f && WalkInStartS(std::numeric_limits<float>::quiet_NaN()) == 0.0f);
    CHECK(Near(WalkInStartS(1.64f), 0.27f) && Near(WalkInStartS(0.97f), 0.53f) && Near(WalkInStartS(0.64f), 0.80f));
    CHECK(Near(WalkInStartS(0.51f), 1.07f) && WalkInStartS(0.1f) == 1.07f && WalkInStartS(0.0f) == 1.07f);
    float prev = -1.0f;                                               // nearer = later in the walk-in, never past the kneel
    for (float d = 3.0f; d >= 0.0f; d -= 0.05f) { const float t = WalkInStartS(d); CHECK(t >= prev && t <= 1.07f); prev = t; }
    CHECK(WalkInStartS(1.0f) < kHelpers[0].freezeS);
}

static void Yaw()
{
    for (float yaw : { -2.5f, -0.7f, 0.0f, 0.4f, 1.9f, 3.0f }) {   // same rotation as the engine-side Quaternion (sid.hpp)
        const Quaternion q(0.0f, std::sin(yaw * 0.5f), 0.0f, std::cos(yaw * 0.5f));
        CHECK(Near(YawOf(q.x, q.y, q.z, q.w), yaw));
        const Vector3 f = q.rotate(Vector3(0.0f, 0.0f, 1.0f));      // forward = (sin yaw, cos yaw): atan2(dx, dz) is the bearing (Face)
        CHECK(Near(std::atan2(f.x, f.z), yaw));
    }
}

static void StartPose()   // the reviver's start pose (ap space <-> world, the decoded clip data, the Walk turn)
{
    const float nan = std::numeric_limits<float>::quiet_NaN();
    CHECK(Near(YawGapDeg(0.1f, -0.1f), 11.459f, 0.01f) && Near(YawGapDeg(3.0f, -3.0f), 16.22f, 0.02f) && YawGapDeg(nan, 0.0f) == 180.0f);
    CHECK(YawGapDeg(3.1415927f, 0.0f) <= 180.0f && YawGapDeg(3.1415927f, 0.0f) > 179.9f && Near(YawGapDeg(12.5663706f, 0.0f), 0.0f, 0.01f));
    // the ap's +z is its forward: yaw 90 deg puts (0, 0, 1) at world +x and (1, 0, 0) at world -z (as Yaw / the engine's Quaternion)
    const Ap ap{ 10.0f, 2.0f, -4.0f, 1.5707963f }, w = ToWorld(ap, Ap{ 0.0f, 0.0f, 1.0f, 0.0f }), w2 = ToWorld(ap, Ap{ 1.0f, 0.0f, 0.0f, 0.0f });
    CHECK(Near(w.x, 11.0f) && Near(w.z, -4.0f) && Near(w.y, 2.0f) && Near(w2.x, 10.0f) && Near(w2.z, -5.0f));
    for (float yaw : { -2.5f, 0.0f, 0.4f, 3.0f }) {
        const Quaternion q(0.0f, std::sin(yaw * 0.5f), 0.0f, std::cos(yaw * 0.5f));
        const Vector3 r = q.rotate(Vector3(0.7f, 0.0f, -1.3f));
        const Ap a{ 1.0f, 0.0f, 2.0f, yaw }, p{ 0.7f, 0.1f, -1.3f, 0.5f }, x = ToWorld(a, p), back = FromWorld(a, x);
        CHECK(Near(x.x, 1.0f + r.x) && Near(x.z, 2.0f + r.z) && Near(x.yaw, yaw + 0.5f));
        CHECK(Near(back.x, p.x) && Near(back.y, p.y) && Near(back.z, p.z) && Near(back.yaw, p.yaw));
    }
    // A (--jesse): the decoded root path; its distances are WalkInStartS's (one clip, two tables)
    for (float s : { 0.0f, 0.27f, 0.53f, 0.80f, 1.07f }) {
        const Ap p = StartInAp(kHelpers[0], s);
        CHECK(Near(WalkInStartS(std::sqrt(p.x * p.x + p.z * p.z)), s, 0.02f) && p.yaw == 0.0f);
    }
    const Ap a8 = StartInAp(kHelpers[0], 0.8f);
    CHECK(Near(a8.x, 0.63f) && Near(a8.z, 0.12f) && Near(StartInAp(kHelpers[0], 0.4f).x, 1.115f, 0.01f) && StartInAp(kHelpers[0], 9.0f).x == 0.49f);
    CHECK(StartInAp(kHelpers[0], nan).x == 1.78f);
    const Ap b1 = StartInAp(kHelpers[1], 0.0f);                              // the drawer: 0.99 m out along the ap, turned to face it
    CHECK(Near(b1.z, 0.99f) && b1.x == 0.0f && Near(b1.yaw, 3.1415927f));
    // the Walk turn (downed-anim.cpp ReviveBegin): the ap turned about the victim's root puts the start on our bearing at our distance
    for (float bearing : { -2.8f, -1.0f, 0.0f, 0.9f, 2.2f })
        for (float d : { 0.8f, 1.4f, 2.1f }) {
            const float t = WalkInStartS(d);
            const Ap p = StartInAp(kHelpers[0], t);
            const Ap vic{ 3.0f, 0.5f, -7.0f, 0.3f }, rv{ 3.0f + d * std::sin(bearing), 0.5f, -7.0f + d * std::cos(bearing), 0.0f };
            const Ap turned{ vic.x, vic.y, vic.z, std::atan2(rv.x - vic.x, rv.z - vic.z) - std::atan2(p.x, p.z) };
            const Ap st = ToWorld(turned, p);
            CHECK(std::sqrt((st.x - rv.x) * (st.x - rv.x) + (st.z - rv.z) * (st.z - rv.z)) < 0.05f);   // the two tables' interpolation
        }
}

static void PullStartRule()   // the hands reach the enemy, the body never goes nearer than kPullReach, from every distance the prompt allows
{
    Ap near8{}, ref{};
    CHECK(Near(PullStart(0.0f, near8), 0.8f) && Near(near8.z, -0.85f) && PullStart(9.0f, ref) == 0.0f && Near(ref.z, 0.38f));
    float last = 1.0f;
    for (float d = 0.0f; d <= coop::downed::kPullRange; d += 0.05f)
        for (float way : { -2.5f, 0.0f, 1.3f }) {
            const float at = PullStart(d, ref);
            CHECK(at >= 0.0f && at <= 0.8f && at <= last + 1e-4f);
            last = at;
            const Ap ap = ToWorld(Ap{ 4.0f, 1.0f, -2.0f, way }, ref);          // as Pull() lays it: we stand at (4, -2) and look at the enemy
            const float yaw = ap.yaw - near8.yaw, s = std::sin(yaw), c = std::cos(yaw);
            const float x = ap.x - (near8.x * c + near8.z * s) - 4.0f, z = ap.z - (near8.z * c - near8.x * s) + 2.0f;   // his root at 0.8 s
            CHECK(Near(x * std::sin(way) + z * std::cos(way), std::clamp(d - kPullReach, 0.0f, 1.23f), 1e-3f));
            CHECK(std::fabs(x * std::cos(way) - z * std::sin(way)) < 0.14f);   // ... and hardly sideways
        }
    CHECK(kPullCut > 0.8f && kPullCut < kPull.secs && coop::downed::kPullAgain >= kPullCut);
}

static void SideTurnRule()   // the helper ends at one of his sides, never on his head or legs
{
    const float pi = 3.1415927f, most = 0.61f;
    CHECK(SideTurn(0.0f) == 0.0f && Near(SideTurn(0.5f), 0.5f) && Near(SideTurn(-0.5f), -0.5f) && Near(SideTurn(1.2f), most) && Near(SideTurn(-1.2f), -most));
    CHECK(Near(SideTurn(pi), pi) && Near(SideTurn(2.8f), 2.8f) && Near(SideTurn(1.9f), pi - most) && Near(YawGapDeg(SideTurn(-1.9f), pi + most), 0.0f, 0.01f));
    CHECK(Near(SideTurn(6.2831853f + 0.3f), 0.3f, 1e-3f) && Near(YawGapDeg(SideTurn(-pi), pi), 0.0f, 0.01f));
    const Ap end = StartInAp(kHelpers[0], 9.0f);
    for (float need = -7.0f; need < 7.0f; need += 0.05f) {
        const Ap p = ToWorld(Ap{ 0.0f, 0.0f, 0.0f, SideTurn(need) }, end);
        CHECK(std::fabs(p.x) > 0.3f && std::fabs(p.z) < 0.45f);
    }
}

static void FaceApRule()   // the drawer helper beside the lying body, whichever way he comes from
{
    const Ap his{ 5.0f, 1.0f, -3.0f, 0.8f };
    for (float b = -3.1f; b < 3.2f; b += 0.1f)
        for (float d : { 0.7f, 1.4f, 2.1f }) {
            const Ap at = ToWorld(his, Ap{ d * std::sin(b), 0.0f, d * std::cos(b), 0.0f });
            const Ap ap = FaceAp(his, at.x, at.z), root = FromWorld(his, ToWorld(ap, StartInAp(kHelpers[1], 0.0f)));
            const Ap hands = FromWorld(his, ToWorld(ap, Ap{ 0.0f, 0.0f, 0.99f - 0.55f, 0.0f }));
            const float zr = root.z < -0.2f ? root.z + 0.2f : root.z > 0.4f ? root.z - 0.4f : 0.0f;
            CHECK(Near(std::sqrt(root.x * root.x + zr * zr), 0.59f, 0.01f));   // 0.59 m from the trunk
            CHECK(std::fabs(hands.x) < 0.05f && hands.z > -0.26f && hands.z < 0.46f);   // both hands over it
            CHECK(std::fabs(std::remainder(std::atan2(root.x, root.z - (hands.z < -0.2f ? -0.2f : hands.z > 0.4f ? 0.4f : hands.z)) - (ap.yaw - his.yaw), 6.2831853f)) < 0.15f);
            CHECK(Near(ap.y, his.y));
        }
    const Ap on = FaceAp(his, his.x, his.z);                                  // right on top of him
    CHECK(std::isfinite(on.x) && std::isfinite(on.z) && std::isfinite(on.yaw));
}

static void HoldRule()
{
    CHECK(KeepHold(true, false, 5.0f, 0.0f, 99) == Hold::Keep);          // playing: nothing, whatever else
    CHECK(KeepHold(false, false, 5.0f, 5.0f, 0) == Hold::Wait);          // a fall / water / hanging: never fought
    CHECK(KeepHold(false, true, 0.1f, 5.0f, 0) == Hold::Wait);           // a blend gap, not lost yet
    CHECK(KeepHold(false, true, 0.2f, 5.0f, 0) == Hold::Replay);         // lost on the ground: replay
    CHECK(KeepHold(false, true, 1.0f, 0.4f, 1) == Hold::Wait);           // one replay per 0.5 s
    CHECK(KeepHold(false, true, 1.0f, 0.5f, 5) == Hold::Replay);
    CHECK(KeepHold(false, true, 1.0f, 0.5f, 6) == Hold::Lost);           // 6 replays: the engine's prone, no loop
    CHECK(KeepHold(false, false, 1.0f, 0.5f, 6) == Hold::Wait);          // ... not in the air or in water
}

static void Blend()
{
    CHECK(StartBlend(0.1f, 10.0f) == 0.3f && Near(StartBlend(0.9f, 0.0f), 0.6f) && StartBlend(3.0f, 0.0f) == 1.0f);
    CHECK(StartBlend(0.30f, 25.0f) == 0.3f && Near(StartBlend(0.60f, 45.0f), 0.4f));
}

// a swing span [fromS, fromS + spanS] (30 fps frames) holds no clip effect frame other than the hold frame itself
// (already played through), and stays inside the clip (> 0.1 s from either end: an ended one-shot leaves the layer)
static bool SpanFree(const Clip& c, float fromS, const Live& l, std::initializer_list<int> effects)
{
    const float a = fromS * 30.0f, b = (fromS + l.spanS) * 30.0f, lo = a < b ? a : b, hi = a < b ? b : a;
    if (lo < 3.0f || hi > (c.secs - 0.1f) * 30.0f) return false;
    for (int e : effects)
        if (std::fabs(e - a) > 0.01f && e >= lo - 0.01f && e <= hi + 0.01f) return false;
    return true;
}

static void LivingHolds()
{
    const Live heave{ -0.133f, 2.8f };
    CHECK(LiveS(1.0f, heave, 0.0f) == 1.0f);                                  // starts at the hold frame
    CHECK(Near(LiveS(1.0f, heave, 1.4f), 0.867f) && Near(LiveS(1.0f, heave, 2.8f), 1.0f) && Near(LiveS(1.0f, heave, 4.2f), 0.867f));
    CHECK(Near(LiveS(1.0f, heave, 0.7f), 0.9335f));                           // half way at a quarter period
    CHECK(LiveS(1.0f, Live{ 0.0f, 0.0f }, 3.0f) == 1.0f && LiveS(1.0f, Live{ 0.2f, 0.0f }, 3.0f) == 1.0f);   // still
    CHECK(LiveS(1.0f, heave, -1.0f) == 1.0f && LiveS(1.0f, heave, std::numeric_limits<float>::quiet_NaN()) == 1.0f);
    for (float t = 0.0f; t < 30.0f; t += 0.0137f) {                          // never leaves the span, no step bigger than the slope allows
        const float v = LiveS(1.0f, heave, t);
        CHECK(v <= 1.0f + 1e-5f && v >= 0.867f - 1e-5f);
        CHECK(std::fabs(v - LiveS(1.0f, heave, t + 0.0167f)) <= 0.133f * 3.1416f / 2.8f * 0.0167f + 1e-4f);
    }
    // the decoded clips' effect frames
    CHECK(SpanFree(kLying, kLieS, kLieLive, {}) && SpanFree(kHelpers[0].clip, kHelpers[0].freezeS, kHelpers[0].live, {}));   // neither half has any
    const std::initializer_list<int> drawer = { 1, 6, 12, 19, 26 };
    CHECK(SpanFree(kHelpers[1].clip, kHelpers[1].freezeS, kHelpers[1].live, drawer) && kHelpers[1].freezeS * 30.0f > 26.5f);
    CHECK(!SpanFree(kHelpers[1].clip, kHelpers[1].freezeS, Live{ -0.1f, 1.6f }, drawer));   // mutation: the other way hits f26
    for (const Helper& h : kHelpers)                                          // the pull from anywhere in the swing ends before the clip does
        CHECK(h.freezeS + (h.live.spanS > 0.0f ? h.live.spanS : 0.0f) + (h.cutS - h.freezeS) <= h.clip.secs - 0.05f);
}

int main()
{
    RUN(SidsMatchNames);
    RUN(SaveRows);
    RUN(ClipOkRule);
    RUN(Down);
    RUN(HoldOnOneClock);
    RUN(Helpers);
    RUN(WalkIn);
    RUN(Yaw);
    RUN(StartPose);
    RUN(PullStartRule);
    RUN(SideTurnRule);
    RUN(FaceApRule);
    RUN(HoldRule);
    RUN(Blend);
    RUN(LivingHolds);
    std::printf("\ntest_downedanim: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
