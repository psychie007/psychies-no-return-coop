// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
// Offline tests for: joint-name selection / remap, pose blending + packing, the compaction ProcessId
// tracker, and the CoopPose / CoopPoseMap wire framing.  Build and run: psychies\tests\run-tests.bat
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "net/anim/pose-map.hpp"
#include "net/anim/gun-pose.hpp"
#include "net/anim/enemy-pose.hpp"
#include "coop/combat-pose-logic.hpp"
#include "coop/pidtrack.hpp"
#include "coop/nrdeath.hpp"
#include "coop/enemyweapon.hpp"
#include "retail-rig-names.hpp"

static int g_pass = 0, g_fail = 0;
#define CHECK(cond) do { if (cond) ++g_pass; else { ++g_fail; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define RUN(fn) do { const int f0 = g_fail; fn(); std::printf("%-44s %s\n", #fn, g_fail == f0 ? "PASS" : "FAIL"); } while (0)

using namespace posemap;

static std::vector<const char*> Ptrs(const std::vector<std::string>& v)
{
    std::vector<const char*> p;
    for (auto& s : v) p.push_back(s.empty() ? nullptr : s.c_str());
    return p;
}

// a retail-like rig: body first, then a lot of face / cloth / helper joints
static std::vector<std::string> BigRig(bool pelvisFirst)
{
    std::vector<std::string> n;
    if (pelvisFirst) n.push_back("pelvis"); else n.push_back("root");
    const char* body[] = { "spinea", "spineb", "spinec", "neck", "head", "l_clavicle", "l_shoulder", "l_elbow", "l_wrist", "l_hand",
                           "r_clavicle", "r_shoulder", "r_elbow", "r_wrist", "r_hand", "l_thigh", "l_knee", "l_ankle", "l_foot", "l_toe",
                           "r_thigh", "r_knee", "r_ankle", "r_foot", "r_toe", "l_forearm", "r_forearm", "l_upperarm", "r_upperarm" };
    for (const char* b : body) n.push_back(b);
    if (!pelvisFirst) n.push_back("pelvis");
    for (int i = 0; i < 150; ++i) n.push_back("l_eyelid_upper_" + std::to_string(i));       // noise
    for (int i = 0; i < 100; ++i) n.push_back("coat_" + std::to_string(i));                // noise
    for (int i = 0; i < 80; ++i) n.push_back("l_finger_" + std::to_string(i));             // core (fingers)
    for (int i = 0; i < 100; ++i) n.push_back("helper_" + std::to_string(i));              // plain
    return n;
}

static void Classify()
{
    CHECK(IsNoise("l_ear"));
    CHECK(IsNoise("L_EAR_01"));
    CHECK(!IsNoise("l_forearm"));                    // "ear" inside a word is not an ear
    CHECK(!IsNoise("l_upperarm"));
    CHECK(IsNoise("l_eyelid_upper"));
    CHECK(IsNoise("hair01_b"));
    CHECK(IsNoise("hairband"));
    CHECK(!IsNoise("chair_prop"));
    CHECK(IsNoise("r_lip_corner"));
    CHECK(!IsNoise("clip_attach"));
    CHECK(IsNoise("jaw"));
    CHECK(IsNoise("coat_tail_03"));
    CHECK(!IsNoise("pelvis"));
    CHECK(!IsNoise("l_toe") && !IsNoise("r_hip") && !IsNoise("l_leg") && !IsNoise("cog"));   // 3-letter tokens are not all ear / lip / jaw
    CHECK(IsNoise("l_ears") && IsNoise("lips") && !IsNoise("lipstick_prop"));
    CHECK(IsCore("pelvis") && IsCore("SPINEA") && IsCore("l_hand") && IsCore("r_forearm") && IsCore("weapon_attach"));
    CHECK(!IsCore("helper_12") && !IsCore("l_eyelid_upper") && !IsCore(nullptr));
}

static void SelectionPriority()
{
    const auto names = BigRig(true);
    const auto p = Ptrs(names);
    Selection s;
    BuildSelection(p.data(), static_cast<int>(p.size()), 0xABCD, s);
    CHECK(s.srcSkelId == 0xABCD);
    CHECK(s.srcTotalJoints == names.size());
    CHECK(s.selectedCount == kCoopPoseJoints);
    // 30 body joints + 80 fingers are core = 110; the next 50 are plain helpers, never a face / cloth joint
    int core = 0, plain = 0, noise = 0;
    for (int i = 0; i < s.selectedCount; ++i) {
        const std::string& n = names[s.srcJointIdx[i]];
        if (IsNoise(n.c_str())) ++noise; else if (IsCore(n.c_str())) ++core; else ++plain;
        CHECK(s.srcJointSid[i] == ToStringId64(n.c_str()));
    }
    CHECK(core == 110 && plain == 50 && noise == 0);
    // pass 1 is in ascending index order
    for (int i = 1; i < core; ++i) CHECK(s.srcJointIdx[i] > s.srcJointIdx[i - 1]);
    // no joint twice
    std::vector<int> seen(names.size(), 0);
    for (int i = 0; i < s.selectedCount; ++i) CHECK(++seen[s.srcJointIdx[i]] == 1);
}

static void SelectionFillsWithNoiseLast()
{
    std::vector<std::string> n = { "pelvis", "spinea", "head" };
    for (int i = 0; i < 40; ++i) n.push_back("l_lip_" + std::to_string(i));
    n.push_back("");                                  // unnamed
    const auto p = Ptrs(n);
    Selection s;
    BuildSelection(p.data(), static_cast<int>(p.size()), 7, s);
    CHECK(s.selectedCount == 3 + 40 + 1);             // fewer joints than slots: everything goes, the unnamed one last
    CHECK(s.srcJointIdx[0] == 0 && s.srcJointIdx[1] == 1 && s.srcJointIdx[2] == 2);
    CHECK(s.srcJointIdx[3] == 3);                     // noise after the core
    CHECK(s.srcJointSid[s.selectedCount - 1] == 0);   // the unnamed joint carries no hash
    Selection e;
    BuildSelection(nullptr, 0, 9, e);
    CHECK(e.selectedCount == 0 && e.srcTotalJoints == 0);
    std::vector<const char*> unnamed(3000, nullptr);
    BuildSelection(unnamed.data(), 100000, 9, e);    // sanity clamp: never reads past the ceiling
    CHECK(e.srcTotalJoints == kMaxJoints && e.selectedCount == kCoopPoseJoints);
}

static void T0Resolution()
{
    // "root" carries the height on retail rigs (pelvis is (0,0,0)), so it wins; then joint 0; then pelvis
    auto t0Name = [](const std::vector<std::string>& n) {
        const auto p = Ptrs(n);
        Selection s; BuildSelection(p.data(), static_cast<int>(p.size()), 1, s);
        return std::make_pair(static_cast<int>(s.srcJointIdx[s.t0SelectedPos]), n[s.srcJointIdx[s.t0SelectedPos]]);
    };
    {   // retail-like: root at joint 0, pelvis later -> root (was pelvis before this)
        const auto n = BigRig(false);
        const auto r = t0Name(n);
        CHECK(r.second == "root" && r.first == 0);
    }
    {   // root wins over pelvis even when root is not joint 0 and pelvis is
        const auto r = t0Name({ "pelvis", "spinea", "root", "head" });
        CHECK(r.second == "root" && r.first == 2);
    }
    {   // case-insensitive "Root", beats a different joint 0
        const auto r = t0Name({ "spinea", "Root" });
        CHECK(r.second == "Root" && r.first == 1);
    }
    {   // only an EXACT "root": "root_helper" / "l_root" do not count -> joint 0
        const auto r = t0Name({ "spinea", "root_helper", "l_root", "pelvis" });
        CHECK(r.first == 0);
    }
    {   // no root: joint 0, even when a pelvis exists later
        const auto r = t0Name({ "spinea", "pelvis", "head" });
        CHECK(r.first == 0 && r.second == "spinea");
        const auto r2 = t0Name({ "Pelvis", "spinea" });
        CHECK(r2.first == 0);
    }
    {   // no root and joint 0 not on the wire (a noise joint pushed out by 170 core joints) -> pelvis
        std::vector<std::string> n = { "l_ear", "pelvis" };
        for (int i = 0; i < 170; ++i) n.push_back("l_finger_" + std::to_string(i));
        const auto r = t0Name(n);
        CHECK(r.second == "pelvis" && r.first == 1);
    }
}

static void JointMapping()
{
    // sender: 4 wire joints; puppet rig: different order, one missing, one extra, a duplicate name
    const uint64_t src[4] = { ToStringId64("pelvis"), ToStringId64("spinea"), ToStringId64("l_hand"), ToStringId64("weapon") };
    const uint64_t dst[7] = { ToStringId64("root"), ToStringId64("spinea"), ToStringId64("pelvis"), 0, ToStringId64("l_hand"),
                              ToStringId64("l_hand"), ToStringId64("face") };
    JointMap m;
    BuildJointMap(src, 4, 0, dst, 7, 11, 22, m);
    CHECK(m.remoteSkelId == 11 && m.puppetSkelId == 22 && m.srcCount == 4 && m.puppetTotalJoints == 7);
    CHECK(m.srcToDst[0] == 2 && m.srcToDst[1] == 1);
    CHECK(m.srcToDst[2] == 4);                        // duplicate name: the lowest index wins
    CHECK(m.srcToDst[3] == -1);                       // the puppet has no weapon joint
    CHECK(m.matchedCount == 3);
    CHECK(m.dstT0Joint == 2);                         // t0 follows the pelvis
    for (int i = 4; i < kSel; ++i) CHECK(m.srcToDst[i] == -1);
    // every mapped index is inside the puppet
    for (int i = 0; i < kSel; ++i) CHECK(m.srcToDst[i] < m.puppetTotalJoints);
    // t0 joint missing on the puppet / out of range
    JointMap m2;
    BuildJointMap(src, 4, 3, dst, 7, 1, 2, m2);
    CHECK(m2.dstT0Joint == -1);
    BuildJointMap(src, 4, 9, dst, 7, 1, 2, m2);
    CHECK(m2.dstT0Joint == -1);
    // nothing in common / empty
    const uint64_t other[2] = { ToStringId64("a"), ToStringId64("b") };
    BuildJointMap(src, 4, 0, other, 2, 1, 2, m2);
    CHECK(m2.matchedCount == 0);
    BuildJointMap(src, 0, 0, dst, 7, 1, 2, m2);
    CHECK(m2.srcCount == 0 && m2.matchedCount == 0);
    // unnamed (hash 0) wire joints never match unnamed puppet joints
    const uint64_t zero[2] = { 0, ToStringId64("pelvis") };
    const uint64_t dz[2] = { 0, ToStringId64("pelvis") };
    BuildJointMap(zero, 2, 1, dz, 2, 1, 2, m2);
    CHECK(m2.srcToDst[0] == -1 && m2.srcToDst[1] == 1 && m2.matchedCount == 1);
    // a puppet rig with more joints than the ceiling is clamped, never indexed past it
    std::vector<uint64_t> big(kMaxJoints + 50, ToStringId64("pelvis"));
    BuildJointMap(src, 4, 0, big.data(), static_cast<int>(big.size()), 1, 2, m2);
    CHECK(m2.puppetTotalJoints == kMaxJoints && m2.srcToDst[0] == 0);
    // the full rig end to end: select on a big rig, map onto a smaller one with a different order
    const auto bigNames = BigRig(true);
    const auto bp = Ptrs(bigNames);
    Selection s; BuildSelection(bp.data(), static_cast<int>(bp.size()), 5, s);
    std::vector<uint64_t> small;
    for (int j = 0; j < 200; ++j) small.push_back(ToStringId64(bigNames[199 - j].c_str()));   // reversed prefix of the rig
    JointMap m3;
    BuildJointMap(s.srcJointSid, s.selectedCount, s.t0SelectedPos, small.data(), static_cast<int>(small.size()), 5, 6, m3);
    CHECK(m3.matchedCount > 0 && m3.matchedCount < m3.srcCount);
    for (int i = 0; i < m3.srcCount; ++i) if (m3.srcToDst[i] >= 0) CHECK(small[m3.srcToDst[i]] == s.srcJointSid[i]);
    CHECK(m3.dstT0Joint == m3.srcToDst[s.t0SelectedPos]);
    // end to end: a retail-like sender (root at 0, pelvis later) puts t0 on the puppet's ROOT, wherever it is
    const auto rig = BigRig(false);
    const auto rp = Ptrs(rig);
    Selection rs; BuildSelection(rp.data(), static_cast<int>(rp.size()), 7, rs);
    const uint64_t pup[4] = { ToStringId64("spinea"), ToStringId64("pelvis"), ToStringId64("root"), ToStringId64("head") };
    JointMap m4;
    BuildJointMap(rs.srcJointSid, rs.selectedCount, rs.t0SelectedPos, pup, 4, 7, 8, m4);
    CHECK(rs.srcJointSid[rs.t0SelectedPos] == ToStringId64("root"));
    CHECK(m4.dstT0Joint == 2 && m4.dstT0Joint == m4.srcToDst[rs.t0SelectedPos]);
}

static void MapAndPacketRules()
{
    JointMap m;
    m.remoteSkelId = 5; m.puppetSkelId = 9; m.matchedCount = 3;
    CHECK(MapAccepts(m, 5, 9));
    CHECK(!MapAccepts(m, 6, 9));                      // pose from another skeleton than the map names: rejected
    CHECK(!MapAccepts(m, 5, 8));                      // puppet changed rig since the map was built
    m.matchedCount = 0;
    CHECK(!MapAccepts(m, 5, 9));                      // nothing would be written
    CHECK(PoseMapPacketOk(CoopPoseMapWireSize(160), 1, 160, 159));
    CHECK(PoseMapPacketOk(CoopPoseMapWireSize(10), 1, 10, 0));
    CHECK(!PoseMapPacketOk(CoopPoseMapWireSize(10) - 1, 1, 10, 0));    // truncated
    CHECK(!PoseMapPacketOk(CoopPoseMapWireSize(10), 0, 10, 0));        // no skeleton
    CHECK(!PoseMapPacketOk(CoopPoseMapWireSize(10), 1, 10, 10));       // t0 slot outside the names
    CHECK(!PoseMapPacketOk(CoopPoseMapWireSize(10), 1, 0, 0));
    CHECK(!PoseMapPacketOk(1 << 20, 1, 161, 0));                       // more names than slots
    CHECK(!PoseMapPacketOk(1 << 20, 1, 10, -1));
}

static void Blend()
{
    const float a[4] = { 0, 0, 0, 1 };
    const float c[4] = { 0, std::sin(0.5f), 0, std::cos(0.5f) };          // 57.3 deg about y
    float o[4];
    NlerpShortest(a, c, 0.0f, o);
    CHECK(std::fabs(o[3] - 1.0f) < 1e-5f);
    NlerpShortest(a, c, 1.0f, o);
    CHECK(std::fabs(o[1] - c[1]) < 1e-5f && std::fabs(o[3] - c[3]) < 1e-5f);
    NlerpShortest(a, c, 0.5f, o);
    CHECK(std::fabs(o[0] * o[0] + o[1] * o[1] + o[2] * o[2] + o[3] * o[3] - 1.0f) < 1e-5f);
    CHECK(o[1] > 0.0f && o[1] < c[1]);
    // the opposite hemisphere (-c is the same rotation) takes the SHORT way, not through identity-opposite
    const float nc[4] = { -c[0], -c[1], -c[2], -c[3] };
    float o2[4];
    NlerpShortest(a, nc, 0.5f, o2);
    CHECK(std::fabs(o2[1] - o[1]) < 1e-5f && std::fabs(o2[3] - o[3]) < 1e-5f);
    // zero quaternion does not produce NaN
    const float z[4] = { 0, 0, 0, 0 };
    NlerpShortest(z, z, 0.5f, o);
    CHECK(std::isfinite(o[0]) && std::isfinite(o[3]));
    // blend clock
    CHECK(BlendAlpha(1000, 1000, 900, true) == 0.0f);
    CHECK(BlendAlpha(990, 1000, 900, true) == 0.0f);           // clock behind the newest stamp: clamped, no extrapolation
    CHECK(std::fabs(BlendAlpha(1050, 1000, 900, true) - 0.5f) < 1e-5f);
    CHECK(BlendAlpha(5000, 1000, 900, true) == 1.0f);          // clamped: hold the newest
    CHECK(BlendAlpha(1000, 1000, 900, false) == 1.0f);         // no previous pose: the newest as is
    CHECK(std::fabs(BlendAlpha(1008, 1000, 999, true) - 0.5f) < 1e-5f);   // span is at least 16 ms
    // how long a received pose drives the copy
    CHECK(RxPoseDrives(1499, false, false) && !RxPoseDrives(1500, false, false));   // a live stream: 1.5 s, as before
    CHECK(RxPoseDrives(4500, false, true));                    // the same copy holds it through a 4.5 s pause (13:40:20-25)
    CHECK(RxPoseDrives(249, true, false) && !RxPoseDrives(250, true, false));       // an execution pose: 250 ms
    CHECK(!RxPoseDrives(4500, true, true));                    // ... never held
    CHECK(!PoseNewer(2000,5000) && !PoseNewer(5000,5000));
    CHECK(PoseNewer(5016,5000) && PoseNewer(12,0xfffffff0u));
    CHECK(!PoseNewer(0xfffffff0u,12));
    PoseQueue<4> pending;
    int samples[4]{};
    for (int i=1; i<=13; ++i) samples[pending.Append()]=i;
    CHECK(pending.n==4);
    for (int i=10; i<=13; ++i) {
        CHECK(samples[pending.first]==i);
        pending.Pop();
    }
    CHECK(pending.n==0);
    samples[pending.Append()]=14;
    CHECK(samples[pending.first]==14);
    // a unit quaternion after joint 69 is outside the live segment.
    CHECK(PoseSegmentLimit(69, 469) == 69); // 2696D0B4 in the paired log
    CHECK(PoseSegmentLimit(70, 69) == 0);
    CHECK(PoseSegmentLimit(0, 69) == 0);
    CHECK(PoseSegmentLimit(1024, 1024) == kCoopPoseJoints);
    CHECK(PoseSegmentLimit(1024, 1024, 512) == 512);
    CHECK(PoseSegmentLimit(69, 0xffff) == 0);
    PoseQueue<kPosePending> burst;
    for (int i = 0; i < 16; ++i) CHECK(burst.Append() == i);
    CHECK(burst.n == 16 && burst.first == 0);
    CHECK(burst.Append() == 0 && burst.first == 1);
    CHECK(PoseDelayMs(1000.0/144) == 50);
    CHECK(PoseDelayMs(1000.0/22) > 90 && PoseDelayMs(1000.0/22) < 94);
    CHECK(PoseDelayMs(120) == 120);
    CHECK(PoseFrameMs(0, 44) == 44 && PoseFrameMs(44, 440) == 44);
    CHECK(PoseFrameMs(40, 50) == 41);
    CHECK(PoseStepMs(499) == 250 && PoseStepMs(-1) == 0);
    CHECK(PoseRootLive(42, 42, 434, 0));
    CHECK(!PoseRootLive(42, 43, 10, 0) && !PoseRootLive(0, 0, 0, 0));
    CHECK(!PoseRootLive(42, 42, 1501, 1) && !PoseRootLive(42, 42, 10, 1501));
    CHECK(RigKnown(true, 5, 5) && !RigKnown(true, 5, 6) && !RigKnown(false, 5, 5));
    RootHandoff handoff;
    CHECK(handoff.Weight(4, false, false, 0, 100) == 1);
    CHECK(handoff.Weight(4, true, true, 0.4f, 120) == 0);
    CHECK(handoff.Weight(4, true, true, 0.4f, 170) == 0.5f);
    CHECK(handoff.Weight(4, true, true, 0.4f, 220) == 1);
    CHECK(handoff.Weight(4, true, false, 0.4f, 230) == 0);
    CHECK(handoff.Weight(4, true, true, 12, 240) == 1);
    CHECK(handoff.Weight(5, true, false, 0.4f, 260) == 1);
    CHECK(handoff.Weight(5, false, true, 0.4f, 280) == 1);
    // the partner-pose playout clock
    CHECK(std::fabs(ChasePlayClock(0.0, 1000.0, 50.0, 10.0) - 950.0) < 1e-9);     // far off (stream start / gap): newest - delay
    CHECK(std::fabs(ChasePlayClock(940.0, 1000.0, 50.0, 10.0) - 950.0) < 1e-9);   // on target: the frame time
    CHECK(std::fabs(ChasePlayClock(900.0, 1000.0, 50.0, 10.0) - 910.4) < 1e-9);   // behind: 1 % of the lag faster
    CHECK(std::fabs(ChasePlayClock(760.0, 1000.0, 50.0, 10.0) - 771.0) < 1e-9);   // far behind: at most 10 % faster
    CHECK(std::fabs(ChasePlayClock(960.0, 1000.0, 50.0, 10.0) - 969.0) < 1e-9);   // ahead: rebuild cushion faster
    CHECK(ChasePlayClock(990.0, 1000.0, 50.0, 10.0) == 998.5); // no more than a 15% slowdown
    CHECK(ChasePlayClock(995.0, 1000.0, 50.0, 10.0) == 1000.0);                    // never past the newest sample
    double newest = 1000.0, play = newest - 92.5;
    for (int i = 0; i < 100; ++i) {
        newest += 45.0;
        play = ChasePlayClock(play, newest, 92.5, 45.0);
    }
    CHECK(std::fabs(newest - play - 92.5) < 1e-9);
    // root pair teleport rule (squared distance, send-time span)
    CHECK(RootPairIsTeleport(0.81f, 33.0));        // 0.9 m step-aside in one 30 Hz pair (27 m/s): snap
    CHECK(RootPairIsTeleport(0.36f, 33.0));        // 0.6 m in 33 ms (18 m/s): snap
    CHECK(!RootPairIsTeleport(0.04f, 33.0));       // 0.2 m in 33 ms (6 m/s sprint): glide
    CHECK(!RootPairIsTeleport(0.16f, 10.0));       // under 0.5 m: always glide, even in a short pair
    CHECK(!RootPairIsTeleport(1.0f, 200.0));       // 1 m over 200 ms (5 m/s, a lost packet or two): glide
    CHECK(!RootPairIsTeleport(4.0f, 200.0));       // 2 m over 200 ms (10 m/s, a drop): glide
    CHECK(RootPairIsTeleport(9.5f, 2000.0));       // > 3 m always snaps (rule kept)
    // an enemy walking 3 m/s, sent every 33-46 ms (30 Hz on whole frames) across the 16-bit wrap, arriving 9-24 ms later, drawn at 100 fps
    StreamClock clock;
    StreamPair pair;
    struct Wire { uint32_t at; uint16_t low; float x; };
    std::vector<Wire> wire;
    uint32_t rnd = 7, sent = 65000;
    for (int i = 0; i < 100; ++i) {
        rnd = rnd * 1103515245u + 12345u;
        wire.push_back({ sent + 400000u + 9u + (rnd >> 16) % 16u, static_cast<uint16_t>(sent), static_cast<float>(sent) * 0.003f });   // the receiver's clock is 400 s ahead
        sent += 33u + (rnd >> 24) % 14u;
    }
    struct Queued { uint32_t ms; float x; };
    PoseQueue<8> waiting;
    Queued queue[8];
    const float still[4] = { 0, 0, 0, 1 };
    size_t next = 0;
    float drawn = 0, slow = 1e9f, fast = 0, lateMin = 1e9f, lateMax = 0;
    for (uint32_t t = 465000u; next < wire.size(); t += 10u) {
        for (; next < wire.size() && wire[next].at <= t; ++next) queue[waiting.Append()] = { clock.Receive(wire[next].low, t), wire[next].x };
        const double playing = clock.Advance(t, 0.01f);
        const bool first = !pair.shown;
        for (; waiting.n > 0 && pair.Due(playing); waiting.Pop()) {
            const float p[3] = { queue[waiting.first].x, 0, 0 };
            pair.Take(queue[waiting.first].ms, p, still);
        }
        if (!pair.shown) continue;
        const float x = pair.pos[0][0] + (pair.pos[1][0] - pair.pos[0][0]) * pair.Alpha(playing);
        if (first) CHECK(x == wire[0].x);                                   // a stream start is shown at once
        else if (t > 466000u) {
            slow = (std::min)(slow, (x - drawn) * 100.0f); fast = (std::max)(fast, (x - drawn) * 100.0f);
            const float late = (static_cast<float>(t - 400000u) * 0.003f - x) / 3.0f;
            lateMin = (std::min)(lateMin, late); lateMax = (std::max)(lateMax, late);
        }
        drawn = x;
    }
    CHECK(slow > 2.4f && fast < 3.4f);                                      // m/s: even steps (arrival time: 0 to 10)
    CHECK(lateMin > 0.05f && lateMax < 0.1f);
    CHECK(pair.upperMs - pair.lowerMs < 47u && std::fabs(pair.Speed() - 3.0f) < 0.1f);
    StreamClock slowMo;                                                     // slow motion at 30 %: the packets still carry real time
    for (uint32_t t = 0; t < 4000u; t += 10u) {
        if (t % 40u == 0) slowMo.Receive(static_cast<uint16_t>(t + 5000u), t + 90000u);
        slowMo.Advance(t + 90000u, 0.003f);
    }
    CHECK(slowMo.newestMs - slowMo.playMs > 20.0 && slowMo.newestMs - slowMo.playMs < 90.0);
    const uint32_t newestSeen = clock.newestMs;
    const uint32_t back = clock.Receive(static_cast<uint16_t>(sent + 20000u), clock.rxMs + 20000u);   // 20 s of silence: still the same time line
    CHECK(back - newestSeen > 19900u && back - newestSeen < 20100u && !clock.on);
    const float far3[3] = { 500, 0, 0 };
    pair.Take(back, far3, still);
    CHECK(pair.Alpha(clock.Advance(clock.tickMs + 20000u, 0.01f)) == 1.0f && pair.lowerMs == pair.upperMs);   // no walk across the gap
    const float jump[3] = { 502, 0, 0 };
    pair.Take(back + 33u, jump, still);
    CHECK(pair.teleport && pair.Alpha(back + 1.0) == 1.0f);                 // the owner's own relocation: no walk either
    CHECK(RootPairIsTeleport(0.36f, 0.0));         // no span: anything over 0.5 m snaps
    CHECK(RootPairIsTeleport(0.36f, -5.0));
    // the player body used to advance on unreconciled wall time
    // with a 16 ms minimum span, even when the streamed root did not.
    CHECK(PlayerPairAlpha(1005.0, 1000, 1010, false) == 0.5f);
    CHECK(PlayerPairAlpha(1008.5, 1000, 1034, false) == 0.25f);
    CHECK(PlayerPairAlpha(999.0, 1000, 1034, false) == 0.0f);
    CHECK(PlayerPairAlpha(1040.0, 1000, 1034, false) == 1.0f);
    CHECK(PlayerPairAlpha(1000.0, 1000, 1000, false) == 1.0f);
    CHECK(PlayerPairAlpha(5.0, 0xfffffff0u, 10, false) == 1.0f);
    CHECK(PlayerPairAlpha(1001.0, 1000, 1034, RootPairIsTeleport(17.35f*17.35f, 34)) == 1.0f);
    const auto corrected = ChasePlayClock(1000.0, 1034.0, 50.0, 10.0);
    CHECK(std::fabs(PlayerPairAlpha(corrected, 1000, 1034, false) - 8.7f / 34.f) < 1e-6f);
    // per-frame root pop rule of the 10 s [pose-playout] motion line
    CHECK(!RootStepIsPop(0.024f, 1.5f, 16));      // walking at 60 fps
    CHECK(!RootStepIsPop(0.28f, 6.0f, 46));       // sprinting through a 46 ms host frame
    CHECK(!RootStepIsPop(0.04f, 0.0f, 16));       // standing: under 5 cm of settle is not a pop
    CHECK(RootStepIsPop(0.30f, 1.5f, 16));        // 30 cm in one frame while walking: pop
    CHECK(RootStepIsPop(0.10f, 0.0f, 16));        // 10 cm while the pair stands still: pop
    CHECK(RootStepIsPop(0.06f, 6.0f, -3));        // no elapsed time: anything past 5 cm
}

static void PackRoundTrip()
{
    unsigned seed = 12345;
    auto rnd = [&]() { seed = seed * 1664525u + 1013904223u; return (static_cast<float>(seed >> 8) / 8388608.0f) - 1.0f; };
    float worstDeg = 0.0f;
    for (int i = 0; i < 2000; ++i) {
        float q[4] = { rnd(), rnd(), rnd(), rnd() };
        const float len = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
        if (len < 0.1f) continue;
        for (float& v : q) v /= len;
        float r[4];
        UnpackPoseQuat(PackPoseQuat(q), r);
        float dot = std::fabs(q[0] * r[0] + q[1] * r[1] + q[2] * r[2] + q[3] * r[3]);     // q and -q are one rotation
        if (dot > 1.0f) dot = 1.0f;
        const float deg = 2.0f * std::acos(dot) * 57.29578f;
        if (deg > worstDeg) worstDeg = deg;
    }
    std::printf("    pack round-trip worst error %.4f deg\n", worstDeg);
    CHECK(worstDeg < 0.5f);
    float id[4] = { 0, 0, 0, 1 }, r[4];
    UnpackPoseQuat(PackPoseQuat(id), r);
    CHECK(std::fabs(r[3] - 1.0f) < 1e-3f);
    const float bad[4] = { 0, 0, 0, 0 };                                // not a rotation: becomes identity
    UnpackPoseQuat(PackPoseQuat(bad), r);
    CHECK(std::fabs(r[3] - 1.0f) < 1e-3f);
}

static void PidTracking()
{
    using coop::pidtrack::Classify;
    using coop::pidtrack::Verdict;
    CHECK(Classify(0x1000, 77, 0x1000, 77) == Verdict::Same);
    CHECK(Classify(0x1000, 77, 0x2000, 77) == Verdict::Relocated);   // heap compaction: same ProcessId, new address
    CHECK(Classify(0x1000, 77, 0x2000, 78) == Verdict::Replaced);    // a real respawn / checkpoint reload
    CHECK(Classify(0x1000, 0, 0x2000, 77) == Verdict::Unknown);      // an id could not be read: caller decides
    CHECK(Classify(0x1000, 77, 0x2000, 0) == Verdict::Unknown);
    CHECK(Classify(0, 0, 0x2000, 77) == Verdict::Same);              // nothing tracked yet
    CHECK(Classify(0x1000, 77, 0, 0) == Verdict::Same);              // lookup failed this frame: keep everything
    // a follower across 100 compactions never resets; one reload does
    uintptr_t proc = 0x1000; uint32_t pid = 5; int resets = 0;
    for (int i = 0; i < 100; ++i) {
        const uintptr_t np = 0x1000 + 0x100 * (i + 1);
        const Verdict v = Classify(proc, pid, np, 5);
        if (v == Verdict::Replaced) ++resets;
        proc = np;
    }
    CHECK(resets == 0);
    if (Classify(proc, pid, proc + 0x40, 6) == Verdict::Replaced) ++resets;
    CHECK(resets == 1);
}

static void WireFraming()
{
    CHECK(kProtocolVersion == 98);
    CHECK(sizeof(CoopHurtEvent) == 25 && sizeof(CoopWeaponModsEvent) == 51);
    CHECK(static_cast<int>(NetPacketType::CoopPoseMap) == 17);
    CHECK(static_cast<int>(NetPacketType::CoopBackpackPose) == 18);
    CHECK(static_cast<int>(NetPacketType::CoopGunPose) == 19);





    CHECK(kBpPoseJoints == 240 && sizeof(CoopBackpackPosePayload) == 984);
    CHECK(sizeof(NetPacketHeader) + sizeof(CoopBackpackPosePayload) <= kPathMtuPayload);
    CHECK(sizeof(NetPacketHeader) == 20);
    CHECK(sizeof(CoopPoseMapPayload) == 1292);
    CHECK(sizeof(CoopPoseMapPayload) == 12 + 160 * 8);
    CHECK(sizeof(NetPacketHeader) + sizeof(CoopPoseMapPayload) == 1312);
    CHECK(sizeof(NetPacketHeader) + sizeof(CoopPoseMapPayload) <= kPathMtuPayload);
    CHECK(kPathMtuPayload == 1472);
    CHECK(sizeof(CoopPosePayload) == 44 + 160 * 4);   // sendMs, rootPos, rootRot
    CHECK(sizeof(NetPacketHeader) + sizeof(CoopPosePayload) <= kPathMtuPayload);
    CHECK(offsetof(CoopPosePayload, skelId) == 4 && offsetof(CoopPosePayload, count) == 8 && offsetof(CoopPosePayload, flags) == 10);
    CHECK(offsetof(CoopPosePayload, t0) == 12 && offsetof(CoopPosePayload, sendMs) == 24 && offsetof(CoopPosePayload, rootPos) == 28);
    CHECK(offsetof(CoopPosePayload, rootRot) == 40 && offsetof(CoopPosePayload, q) == 44);
    CHECK(offsetof(CoopPoseMapPayload, count) == 4 && offsetof(CoopPoseMapPayload, t0Pos) == 6);
    CHECK(offsetof(CoopPoseMapPayload, bindRootY) == 8 && kCoopPoseMapHeader == 12);
    CHECK(CoopPoseMapWireSize(160) == sizeof(CoopPoseMapPayload) && CoopPoseMapWireSize(1) == 20);
    // protocol 66 events: leading epoch, packed, inside the 200 B event cap, appended to the enum
    CHECK(sizeof(CoopHostDiedEvent) == 5 && offsetof(CoopHostDiedEvent, encEpoch) == 0 && offsetof(CoopHostDiedEvent, abandoned) == 4);
    CHECK(sizeof(CoopEnemyWeaponEvent) == 20 && offsetof(CoopEnemyWeaponEvent, encEpoch) == 0);
    CHECK(offsetof(CoopEnemyWeaponEvent, npc) == 4 && offsetof(CoopEnemyWeaponEvent, weapon) == 12);
    CHECK(sizeof(CoopEnemyWeaponEvent) <= 200 && sizeof(CoopHostDiedEvent) <= 200);   // kMaxEventPayload (net-events.hpp)
    CHECK(static_cast<int>(NEVT_COOP_HOST_DIED) == static_cast<int>(NEVT_COOP_VOX) + 1);
    CHECK(static_cast<int>(NEVT_COOP_ENEMY_WEAPON) == static_cast<int>(NEVT_COOP_VOX) + 2);
    CHECK(static_cast<int>(NEVT_COOP_BACKPACK) == static_cast<int>(NEVT_COOP_VOX) + 3);   // protocol 67, appended
    CHECK(static_cast<int>(NEVT_COOP_SFX) == static_cast<int>(NEVT_COOP_VOX) + 4);        // protocol 70, appended
    CHECK(sizeof(CoopSfxList) == 176 && sizeof(CoopSfxList) <= 200);   // 7 x 25 B
    // protocol 79 : boss cinematic event, leading epoch, appended to the enum
    CHECK(sizeof(CoopBossIgcEvent) == 20 && offsetof(CoopBossIgcEvent, encEpoch) == 0);
    CHECK(offsetof(CoopBossIgcEvent, proc) == 4 && offsetof(CoopBossIgcEvent, state) == 12);
    CHECK(static_cast<int>(NEVT_COOP_BOSS_IGC) == static_cast<int>(NEVT_COOP_LOOT_ROLL) + 1);
    {   // CoopEnemyWeaponEvent / CoopPoseMap.bindRootY through the wire bytes
        const CoopEnemyWeaponEvent e{ 7u, 0x1122334455667788ull, 0x99AABBCCDDEEFF00ull };
        uint8_t w[sizeof e];
        std::memcpy(w, &e, sizeof w);
        uint32_t ep = 0; uint64_t npc = 0, weapon = 0;
        std::memcpy(&ep, w, 4); std::memcpy(&npc, w + 4, 8); std::memcpy(&weapon, w + 12, 8);
        CHECK(ep == 7u && npc == 0x1122334455667788ull && weapon == 0x99AABBCCDDEEFF00ull);
        CoopPoseMapPayload mp{};
        mp.skelId = 0xABCD; mp.count = 2; mp.t0Pos = 1; mp.bindRootY = 0.966f;
        uint8_t mw[sizeof mp];
        std::memcpy(mw, &mp, sizeof mw);
        float by = 0.0f;
        std::memcpy(&by, mw + 8, 4);
        CHECK(by == 0.966f);
        CHECK(PoseMapPacketOk(CoopPoseMapWireSize(2), 0xABCD, 2, 1) && !PoseMapPacketOk(CoopPoseMapWireSize(2) - 1, 0xABCD, 2, 1));
    }
    CHECK(kCoopPoseFlagExecution == 0x01 && kCoopPoseFlagMapped == 0x02);
    // a CoopPose round trip through the wire layout
    CoopPosePayload p{};
    p.seq = 9; p.skelId = 0xCAFE; p.count = 3; p.flags = kCoopPoseFlagMapped | kCoopPoseFlagExecution;
    const float q[4] = { 0.5f, 0.5f, 0.5f, 0.5f };
    for (int i = 0; i < 3; ++i) p.q[i] = PackPoseQuat(q);
    uint8_t wire[sizeof(p)];
    std::memcpy(wire, &p, sizeof wire);
    CoopPosePayload r{};
    std::memcpy(&r, wire, sizeof r);
    CHECK(r.skelId == 0xCAFE && r.count == 3 && (r.flags & kCoopPoseFlagMapped) && (r.flags & kCoopPoseFlagExecution));
    float u[4]; UnpackPoseQuat(r.q[2], u);
    CHECK(std::fabs(u[0] - 0.5f) < 0.01f && std::fabs(u[3] - 0.5f) < 0.01f);
}

// the root height scale between two rigs' bind poses
static void RootYScale()
{
    CHECK(std::fabs(ComputeRootYScale(0.966f, 0.854f) - 0.884f) < 0.001f);   // Abby -> Lev
    CHECK(std::fabs(ComputeRootYScale(0.854f, 0.966f) - 1.131f) < 0.001f);   // Lev -> Abby
    CHECK(ComputeRootYScale(0.9f, 0.9f) == 1.0f);                             // identical rigs
    CHECK(ComputeRootYScale(0.40f, 0.40f) == 1.0f && ComputeRootYScale(1.40f, 1.40f) == 1.0f);
    // unknown / implausible on either side: t0 stays as sent
    const float bad[] = { 0.0f, -0.9f, 0.39f, 1.41f, 100.0f, std::nanf(""), INFINITY, -INFINITY };
    for (float b : bad) {
        CHECK(ComputeRootYScale(b, 0.9f) == 1.0f);
        CHECK(ComputeRootYScale(0.9f, b) == 1.0f);
        CHECK(!BindRootYOk(b));
    }
    CHECK(BindRootYOk(0.40f) && BindRootYOk(1.40f) && BindRootYOk(0.966f));
    // clamp bounds
    CHECK(ComputeRootYScale(1.40f, 0.40f) == 0.70f);                          // 0.286 -> 0.70
    CHECK(ComputeRootYScale(0.40f, 1.40f) == 1.35f);                          // 3.5 -> 1.35
    CHECK(ComputeRootYScale(1.00f, 0.70f) == 0.70f && ComputeRootYScale(1.00f, 1.35f) == 1.35f);
    CHECK(std::fabs(ComputeRootYScale(1.00f, 0.71f) - 0.71f) < 1e-6f && std::fabs(ComputeRootYScale(1.00f, 1.34f) - 1.34f) < 1e-6f);
    // defaults, and BuildJointMap starting from them (the caller sets the bind fields after it)
    CHECK(Selection{}.srcBindRootY == 0.0f);
    JointMap m;
    CHECK(m.rootYScale == 1.0f && m.srcBindRootY == 0.0f && m.dstBindRootY == 0.0f);
    m.rootYScale = 0.5f;
    const uint64_t src[2] = { 1, 2 }, dst[2] = { 2, 1 };
    BuildJointMap(src, 2, 0, dst, 2, 5, 6, m);
    CHECK(m.rootYScale == 1.0f && m.matchedCount == 2);
    // what ApplyRxPose writes: t0.y * scale (x / z untouched)
    float t0[3] = { 0.1f, 0.966f, -0.2f };
    t0[1] *= ComputeRootYScale(0.966f, 0.854f);
    CHECK(std::fabs(t0[1] - 0.854f) < 0.001f && t0[0] == 0.1f && t0[2] == -0.2f);
}

// host death -> client kill-player
static void HostDeathLatch()
{
    using coop::nrdeath::HostLatch;
    using coop::nrdeath::Active;
    CHECK(Active(false,false,true,false) && Active(false,false,false,true));
    CHECK(!Active(true,true,true,true) && !Active(false,false,false,false));
    coop::nrdeath::KillRetry retry;
    retry.Arm();
    for (int i=1; i<=95; ++i) {                // 60 frames for 'player-died to end the run, then six tries
        CHECK(!retry.Poll(false,false));
        CHECK(retry.Poll(true,false) == (i>60 && i<=90 && i%5==0));
    }
    retry.Arm();
    CHECK(!retry.Poll(true,true) && !retry.remaining);
    HostLatch h;
    CHECK(!h.Update(false, 3, true));          // not in an encounter (or not host / not connected)
    CHECK(!h.Update(true, 0, true));           // no epoch yet
    CHECK(!h.Update(true, 3, false));          // alive
    CHECK(h.Update(true, 3, true));            // dies: send
    for (int i = 0; i < 100; ++i) CHECK(!h.Update(true, 3, true));   // once per epoch
    CHECK(!h.Update(true, 3, false));          // revived (a restart) in the same epoch: still sent
    CHECK(!h.Update(true, 3, true));
    CHECK(h.Update(true, 4, true));            // a new encounter epoch re-arms
    CHECK(!h.Update(true, 4, true));
    CHECK(!h.Update(false, 4, true));          // left the encounter: re-armed
    CHECK(h.Update(true, 4, true));
    h.Reset();                                 // session reset
    CHECK(h.sentEpoch == 0);
    CHECK(h.Update(true, 4, true));
}

static void ClientDeathGuard()
{
    using namespace coop::nrdeath;
    ClientView ok;
    ok.inNoReturn = ok.playerExists = ok.playerObject = ok.inEncounter = true;
    ok.alreadyDead = false;
    CHECK(ClientCheck(5, 5, 0, ok) == Verdict::Kill);
    CHECK(ClientCheck(5, 5, 4, ok) == Verdict::Kill);              // an older epoch was applied
    CHECK(ClientCheck(5, 5, 5, ok) == Verdict::AlreadyApplied);
    CHECK(ClientCheck(5, 6, 0, ok) == Verdict::WrongEpoch);
    CHECK(ClientCheck(0, 0, 0, ok) == Verdict::WrongEpoch);        // epoch 0 is never a match
    ClientView v = ok; v.inNoReturn = false;   CHECK(ClientCheck(5, 5, 0, v) == Verdict::NotInNoReturn);
    v = ok; v.playerExists = false;            CHECK(ClientCheck(5, 5, 0, v) == Verdict::NoPlayer);
    v = ok; v.playerObject = false;            CHECK(ClientCheck(5, 5, 0, v) == Verdict::NoPlayer);
    v = ok; v.inEncounter = false;             CHECK(ClientCheck(5, 5, 0, v) == Verdict::NotInEncounter);
    v = ok; v.alreadyDead = true;              CHECK(ClientCheck(5, 5, 0, v) == Verdict::AlreadyDead);
    CHECK(ClientCheck(5, 5, 0, ClientView{}) == Verdict::NotInNoReturn);
    CHECK(Transient(Verdict::NoPlayer) && Transient(Verdict::NotInEncounter));
    CHECK(!Transient(Verdict::Kill) && !Transient(Verdict::WrongEpoch) && !Transient(Verdict::AlreadyApplied)
        && !Transient(Verdict::NotInNoReturn) && !Transient(Verdict::AlreadyDead));
    for (int i = 0; i <= static_cast<int>(Verdict::AlreadyDead); ++i)
        CHECK(VerdictName(static_cast<Verdict>(i)) && std::strcmp(VerdictName(static_cast<Verdict>(i)), "?") != 0);
    CHECK(kClientRetrySeconds > 0.0f && kClientRetrySeconds <= 5.0f);
    // the coop.cpp flow: a player not there for two frames, then the kill, then a duplicate event
    uint32_t pending = 5, applied = 0; int kills = 0;
    for (int frame = 0; frame < 4 && pending; ++frame) {
        ClientView f = ok; f.playerObject = frame >= 2;
        const Verdict r = ClientCheck(pending, 5, applied, f);
        if (r == Verdict::Kill) { applied = pending; pending = 0; ++kills; }
        else CHECK(Transient(r));
    }
    CHECK(kills == 1 && applied == 5 && pending == 0);
    CHECK(ClientCheck(5, 5, applied, ok) == Verdict::AlreadyApplied);   // the host's duplicate does nothing

    // he died just after our win: nothing while the pages and the load last, then once in the Hideout, or in the next fight if one began
    for (int i = 0; i < 4; ++i) CHECK(LostRun(true, i & 1, i & 2) == LostStep::Wait);
    CHECK(LostRun(false, false, false) == LostStep::Wait);
    CHECK(LostRun(false, false, true) == LostStep::LeaveHub);
    CHECK(LostRun(false, true, false) == LostStep::FailHere);
}

// segment-aware joint indices
static void SegmentInterpolation()
{
    JointMap m{};
    m.puppetTotalJoints = 110;
    m.puppetSeg1Count = 38;
    m.srcCount = 5;
    m.srcToDst[0] = 109; m.srcToDst[1] = 110; m.srcToDst[2] = -1;
    m.srcToDst[3] = 148; m.srcToDst[4] = 147;
    float old[6][4]{}, fresh[6][4]{}, body[6][4]{}, fingers[6][4]{}, raw[6][4]{};
    for (int i = 0; i < 6; ++i) { old[i][3] = 1; fresh[i][1] = .6f; fresh[i][3] = -.8f; }
    for (float alpha : {0.f, .25f, 1.f}) {
        BlendPoseSegment(&m, false, 6, 2, old, fresh, alpha, body);
        BlendPoseSegment(&m, true, 6, 2, old, fresh, alpha, fingers);
        BlendPoseSegment(nullptr, false, 6, 2, old, fresh, alpha, raw);
        for (int i = 0; i < 6; ++i) {
            float q[4], zero[4]{};
            NlerpShortest(i < 2 ? old[i] : fresh[i], fresh[i], alpha, q);
            auto same = [](const float* a, const float* b) {
                for (int k = 0; k < 4; ++k) if (!(std::fabs(a[k] - b[k]) < 1.e-6f)) return false;
                return true;
            };
            CHECK(same(raw[i], q));
            CHECK(same(body[i], i == 0 ? q : zero));
            CHECK(same(fingers[i], i == 1 || i == 4 ? q : zero));
        }
    }
}

// the partner's pose follows a curve through the received poses: no corner in the speed where two pairs meet
static void PoseCurveHasNoCorners()
{
    auto near1 = [](float a, float b, float eps) { return std::fabs(a - b) < eps; };
    const long none[3] = { 0, 33, 0 }, even[3] = { 33, 33, 33 }, odd[3] = { 34, 33, 66 }, broken[3] = { 33, 0, 33 };
    for (float a : { 0.f, .2f, .5f, 1.f }) {
        const PoseCurve l = CurveWeights(a, none), l2 = CurveWeights(a, broken);           // no neighbour: the straight blend
        CHECK(l.w[0] == 0 && near1(l.w[1], 1 - a, 1e-6f) && near1(l.w[2], a, 1e-6f) && l.w[3] == 0);
        CHECK(l2.w[0] == 0 && near1(l2.w[1], 1 - a, 1e-6f) && near1(l2.w[2], a, 1e-6f) && l2.w[3] == 0);
        for (const long* s : { even, odd }) {
            const PoseCurve c = CurveWeights(a, s);
            CHECK(near1(c.w[0] + c.w[1] + c.w[2] + c.w[3], 1, 1e-6f));
            CHECK(near1(-c.w[0] * s[0] + c.w[2] * s[1] + c.w[3] * (s[1] + s[2]), a * s[1], 1e-3f));   // steady motion stays exact, uneven sends too
        }
    }
    const PoseCurve end0 = CurveWeights(0, odd), end1 = CurveWeights(1, odd);                   // the received poses themselves are met
    CHECK(end0.w[1] == 1 && end0.w[2] == 0 && near1(end1.w[2], 1, 1e-6f) && near1(end1.w[1], 0, 1e-6f));

    // a joint swinging about one axis (+-1 rad, 1 Hz), poses every 33 ms with random signs, shown every 7 ms
    float pose[8][1][4]{};
    auto angle = [](float ms) { return std::sin(ms * .00628f); };
    for (int i = 0; i < 8; ++i) {
        const float s = i % 3 == 1 ? -1.f : 1.f;
        pose[i][0][1] = s * std::sin(angle(i * 33.f) / 2);
        pose[i][0][3] = s * std::cos(angle(i * 33.f) / 2);
    }
    auto worst = [&](bool curved, float& err) {
        float last = 0, lastSpeed = 0, step = 0; int n = 0; err = 0;
        for (float ms = 34; ms < 197; ms += 7, ++n) {
            const int i = static_cast<int>(ms / 33);
            const float a = ms / 33 - i;
            const PoseCurve c = CurveWeights(a, even);
            float q[1][4];
            BlendPoseSegment(nullptr, false, 1, 1, pose[i], pose[i + 1], a, q, curved ? &c : nullptr, pose[i - 1], pose[i + 2]);
            CHECK(near1(q[0][1] * q[0][1] + q[0][3] * q[0][3], 1, 1e-5f));
            float now = 2 * std::atan2(q[0][1], q[0][3]);
            if (now > 3.1416f) now -= 6.2832f;
            if (now < -3.1416f) now += 6.2832f;
            const float speed = (now - last) / 7;
            err = (std::max)(err, std::fabs(now - angle(ms)));
            if (n > 1) step = (std::max)(step, std::fabs(speed - lastSpeed));
            last = now; lastSpeed = speed;
        }
        return step;
    };
    float errLine = 0, errCurve = 0;
    const float line = worst(false, errLine), curve = worst(true, errCurve);
    CHECK(curve < line * .5f && errCurve < errLine * .25f);
}

static void SegJointDecode()
{
    int seg = -1, loc = -1;
    CHECK(DecodeSegJoint(0, 143, 38, seg, loc) && seg == 0 && loc == 0);
    CHECK(DecodeSegJoint(142, 143, 38, seg, loc) && seg == 0 && loc == 142);
    CHECK(DecodeSegJoint(143, 143, 38, seg, loc) && seg == 1 && loc == 0);
    CHECK(DecodeSegJoint(180, 143, 38, seg, loc) && seg == 1 && loc == 37);
    CHECK(!DecodeSegJoint(181, 143, 38, seg, loc));
    CHECK(!DecodeSegJoint(-1, 143, 38, seg, loc));
    CHECK(!DecodeSegJoint(304, 304, 0, seg, loc));            // no segment 1 on this puppet
    CHECK(DecodeSegJoint(303, 304, 0, seg, loc) && seg == 0 && loc == 303);
}

// palms are body, retail Ellie clutter is noise
static void RetailClutterAndPalm()
{
    CHECK(IsCore("l_palm") && IsCore("r_palm") && !IsNoise("l_palm"));
    for (const char* n : { "suture_grp", "up_suture_1", "baby_carrier_front_01_01", "l_jacket_01_mover_offset",
                           "shirt_collider_offset", "mover_offset_jnts", "l_twist_02_mover_offset" })
        CHECK(IsNoise(n));
    for (const char* n : { "l_thumba", "r_index_meta", "l_pinkyc", "l_wrist", "pelvis", "l_upper_leg" })
        CHECK(!IsNoise(n) && IsCore(n));
}

// retail Ellie (143 live segment-0 joints + 38 segment-1 fingers) onto retail Abby (304 + 38): every finger
// goes on the wire inside kCoopPoseJoints and lands on the same finger in the puppet's segment 1
static void EllieToAbbyFingers()
{
    const int kE0 = 143, kA0 = 304, kF = 38;
    const char* src[kE0 + kF];
    for (int j = 0; j < kE0; ++j) src[j] = kEllieSeg0[j];
    for (int j = 0; j < kF; ++j) src[kE0 + j] = kFingerSeg1[j];
    Selection sel;
    BuildSelection(src, kE0 + kF, 0xAA644C88u, sel);
    sel.seg0Count = kE0;
    CHECK(sel.selectedCount <= kCoopPoseJoints);
    int fingersSel = 0, palms = 0;
    bool root = false, pelvis = false;
    for (int i = 0; i < sel.selectedCount; ++i) {
        const int j = sel.srcJointIdx[i];
        fingersSel += j >= kE0 ? 1 : 0;
        palms += (j < kE0 && std::strstr(src[j], "palm")) ? 1 : 0;
        root = root || std::strcmp(src[j], "root") == 0;
        pelvis = pelvis || std::strcmp(src[j], "pelvis") == 0;
    }
    CHECK(fingersSel == kF && palms == 2 && root && pelvis);
    CHECK(sel.t0SelectedPos < sel.selectedCount && sel.srcJointIdx[sel.t0SelectedPos] == 0);   // t0 = root

    uint64_t dst[kA0 + kF];
    for (int j = 0; j < kA0; ++j) dst[j] = ToStringId64(kAbbySeg0[j]);
    for (int j = 0; j < kF; ++j) dst[kA0 + j] = ToStringId64(kFingerSeg1[j]);
    JointMap m;
    BuildJointMap(sel.srcJointSid, sel.selectedCount, sel.t0SelectedPos, dst, kA0 + kF, 0xAA644C88u, 0x4F0CC758u, m);
    m.puppetTotalJoints = kA0; m.puppetSeg1Base = kA0; m.puppetSeg1Count = kF;
    bool seen[kF] = {};
    int fingerHits = 0, seg0IntoSeg1 = 0;
    for (int i = 0; i < sel.selectedCount; ++i) {
        int sSeg = -1, sLoc = -1, dSeg = -1, dLoc = -1;
        CHECK(DecodeSegJoint(sel.srcJointIdx[i], sel.seg0Count, 64, sSeg, sLoc));
        const bool mapped = DecodeSegJoint(m.srcToDst[i], m.puppetTotalJoints, m.puppetSeg1Count, dSeg, dLoc);
        if (sSeg == 1) {
            CHECK(mapped && dSeg == 1 && dLoc == sLoc);
            if (mapped && dSeg == 1 && dLoc >= 0 && dLoc < kF && !seen[dLoc]) { seen[dLoc] = true; ++fingerHits; }
        } else if (mapped && dSeg == 1) {
            ++seg0IntoSeg1;
        }
    }
    CHECK(fingerHits == kF && seg0IntoSeg1 == 0);
    CHECK(m.dstT0Joint == 0);
    // other rig -> its own slot / flashlight / backpack tuning stays, every other joint is still mapped; same rig -> all mapped
    const char* names[kA0 + kF];
    for (int j = 0; j < kA0; ++j) names[j] = kAbbySeg0[j];
    for (int j = 0; j < kF; ++j) names[kA0 + j] = kFingerSeg1[j];
    CHECK(IsRigTuningJoint("slot1_attach_offset") && IsRigTuningJoint("flashlight_attach_offset") && IsRigTuningJoint("backpack_r_up_01_mover_offset"));
    CHECK(!IsRigTuningJoint("r_hand_prop_attachment") && !IsRigTuningJoint("l_twist_01_mover_offset") && !IsRigTuningJoint(nullptr));
    JointMap same = m, own = m;
    same.remoteSkelId = same.puppetSkelId;
    KeepRigTuning(same, names);
    CHECK(same.matchedCount == m.matchedCount && std::memcmp(same.srcToDst, m.srcToDst, sizeof m.srcToDst) == 0);
    KeepRigTuning(own, names);
    int dropped = 0;
    for (int i = 0; i < own.srcCount; ++i) {
        if (own.srcToDst[i] == m.srcToDst[i]) { CHECK(m.srcToDst[i] < 0 || !IsRigTuningJoint(names[m.srcToDst[i]])); continue; }
        CHECK(own.srcToDst[i] == -1 && IsRigTuningJoint(names[m.srcToDst[i]]));
        ++dropped;
    }
    CHECK(dropped > 0 && own.matchedCount == m.matchedCount - dropped && own.dstT0Joint == m.dstT0Joint);
}

// symmetric mutual wipe -- who may send, and no echo after being killed by the partner
static void PeerDeathSenderAndEcho()
{
    using namespace coop::nrdeath;
    CHECK(!AcceptPeerDeathSender(true, 0));                    // host: its own slot is never a peer
    for (uint8_t s = 1; s <= 7; ++s) CHECK(AcceptPeerDeathSender(true, s));
    CHECK(AcceptPeerDeathSender(false, 0));                    // client: only the host
    for (uint8_t s = 1; s <= 7; ++s) CHECK(!AcceptPeerDeathSender(false, s));

    HostLatch h;
    h.MarkApplied(7);                                          // killed by the partner's epoch-7 event
    for (int i = 0; i < 50; ++i) CHECK(!h.Update(true, 7, true));   // no echo for epoch 7
    CHECK(h.sentEpoch == 7);
    CHECK(h.Update(true, 8, true));                            // a new epoch re-arms cleanly
    CHECK(!h.Update(true, 8, true));
    h.MarkApplied(9);
    CHECK(!h.Update(true, 9, false) && !h.Update(true, 9, true));
    CHECK(h.Update(true, 10, true));

    // the coop.cpp flow on both sides: A dies -> sends; B applies (MarkApplied + kill) -> B dead, no echo
    HostLatch a, b; uint32_t bApplied = 0; int sentA = 0, sentB = 0, killsB = 0;
    if (a.Update(true, 3, true)) ++sentA;
    ClientView ok; ok.inNoReturn = ok.playerExists = ok.playerObject = ok.inEncounter = true;
    if (AcceptPeerDeathSender(false, 0) && ClientCheck(3, 3, bApplied, ok) == Verdict::Kill) {
        bApplied = 3; b.MarkApplied(3); ++killsB;
    }
    for (int frame = 0; frame < 10; ++frame)
        if (bApplied != 3 && b.Update(true, 3, true)) ++sentB;     // coop.cpp also skips on bApplied == epoch
    for (int frame = 0; frame < 10; ++frame)
        if (b.Update(true, 3, true)) ++sentB;                      // and the latch alone holds too
    CHECK(sentA == 1 && killsB == 1 && sentB == 0);
    ok.alreadyDead = true;                                     // both died at once: each other's event does nothing
    CHECK(ClientCheck(3, 3, 0, ok) == Verdict::AlreadyDead);
}

// follower weapons, decided once per weapon id
static void FollowerGiveOnce()
{
    using namespace coop::enemyweapon;
    using coop::pidtrack::Verdict;
    const uint64_t A = 0xA1, B = 0xB2;
    uint64_t given = 0;
    CHECK(!GiveDue(0, given));                         // no weapon from the host yet
    CHECK(GiveDue(A, given));
    CHECK(DecideGive(A, given, 0) && given == A);      // the copy holds nothing: give
    CHECK(!GiveDue(A, given));                         // never again for A (even if the give failed in game)
    CHECK(GiveDue(B, given));                          // the host's enemy switched weapons
    CHECK(DecideGive(B, given, A) && given == B);      // holds A: give B
    CHECK(!GiveDue(B, given));
    OnPidVerdict(Verdict::Relocated, given);           // heap compaction: keep
    OnPidVerdict(Verdict::Same, given);
    OnPidVerdict(Verdict::Unknown, given);             // an unreadable id is not a proven new object
    CHECK(!GiveDue(B, given));
    OnPidVerdict(Verdict::Replaced, given);            // a real new object: decide again
    CHECK(given == 0 && GiveDue(B, given));
    CHECK(!DecideGive(B, given, B) && given == B);     // it already holds B: no npc-give-weapon (it would fail)
    CHECK(!GiveDue(B, given));
    // 1000 frames with the same weapon: exactly one give
    uint64_t g2 = 0; int gives = 0;
    for (int i = 0; i < 1000; ++i) if (GiveDue(A, g2) && DecideGive(A, g2, 0)) ++gives;
    CHECK(gives == 1);
}

static void EnemyPoseReuse()
{
    EnemyCapture c;
    int n = 0;
    float q[kCoopPoseJoints][4] = {}, root[3] = { 1, 2, 3 };
    c.Set(10, 100, false);
    CHECK(c.Publish(10, 100, 140, root, q, 100));
    CHECK(c.Read(&n, root, q, 400) && n == 140);
    CHECK(!c.Read(&n, root, q, 401));
    c.Set(11, 100, true); // heap compaction
    CHECK(c.Read(&n, root, q, 200));
    c.Set(11, 200, false); // reused address
    CHECK(!c.Publish(11, 100, 140, root, q, 202));
    CHECK(!c.Read(&n, root, q, 203));
    CHECK(!c.Publish(11, 200, 0, root, q, 204));
    CHECK(!c.Publish(11, 200, kCoopPoseJoints + 1, root, q, 204));
    CHECK(c.Publish(11, 200, 80, root, q, 205));
    CHECK(c.Read(&n, root, q, 206) && n == 80);
    CHECK(!coop::CombatPoseFitsBuffer(false, 140, -1, -1, n));
    CHECK(!coop::CombatPoseFitsBuffer(true, 140, 79, 80, n));
    CHECK(coop::CombatPoseFitsBuffer(true, 140, 79, 0, n));
    c.Set(0, 0, false);
    CHECK(!c.Publish(11, 200, 80, root, q, 210));
    CHECK(!c.Read(&n, root, q, 211));
}

// the frame step of the pose clocks, and a play clock stepped by it. Our tick lands early / late in a 10 ms frame by turns:
// tick-to-tick steps (13 / 7 ms) made a walking copy pulse +-30 % against the world; the frame's own step does not.
static void FrameStep()
{
    CHECK(FrameStepMs(0.010f, 0.0104f) > 9.99 && FrameStepMs(0.010f, 0.0104f) < 10.01);   // steady vsync: the engine's evened step
    CHECK(FrameStepMs(0.1f, 0.3f) > 299.9);                                              // a hitch counts whole
    CHECK(FrameStepMs(0.005f, 0.010f) > 9.99);                                           // slow motion: real time
    CHECK(FrameStepMs(0.0f, 0.0f) == 0.0 && FrameStepMs(NAN, NAN) == 0.0 && FrameStepMs(1.0f, -1.0f) == 0.0);
    double worst[2] = {};
    for (int own = 0; own < 2; ++own) {
        double play = 1000.0;
        for (int i = 0; i < 200; ++i) {
            const double was = play, delay = PoseDelayMs(10.0);
            const double newest = 1000.0 + delay + i * 10.0;
            play = ChasePlayClock(play, newest, delay, own ? FrameStepMs(0.010f, 0.0101f) : (i & 1 ? 13.0 : 7.0));
            if (i) worst[own] = (std::max)(worst[own], std::fabs(play - was - 10.0));
        }
    }
    CHECK(worst[0] > 2.5 && worst[1] < 0.6);
}

// the moving parts of a gun: what goes on the wire, when, and when the other PC shows it
static TrsJoint Joint(float s, float x, float turn)
{
    return { { s, s, s, 0.25f }, { std::sin(turn / 2), 0, 0, std::cos(turn / 2) }, { x, 0, 0, 0.75f } };
}
static CoopGunPosePayload GunList(uint32_t ms, uint64_t id, std::initializer_list<int> joints, float x = 0.05f)
{
    CoopGunPosePayload p{};
    p.sendMs = ms; p.id = id; p.skelId = 9;
    for (const int j : joints) p.j[p.count++] = gunpose::Pack(j, Joint(1, x, 0));
    return p;
}
static void GunParts()
{
    using namespace gunpose;
    const TrsJoint rest = Joint(1, 0.02f, 0);
    const float deg = 3.14159265f / 180;
    CHECK(!Moved(rest, rest) && !Moved(Joint(1, 0.0201f, 0.1f * deg), rest) && Moved(Joint(1, 0.0205f, 0), rest) && Moved(Joint(1, 0.02f, 0.5f * deg), rest));
    CHECK(Moved(Joint(0, 0.02f, 0), rest) && !Moved(Joint(1.005f, 0.02f, 0), rest));
    TrsJoint turned = rest; for (float& v : turned.q) v = -v;
    CHECK(!Moved(turned, rest));                                              // the same rotation written the other way round
    TrsJoint bad = Joint(1, 0.5f, 1); bad.t[1] = NAN; CHECK(!Moved(bad, rest));
    bad = Joint(1, 0.5f, 1); bad.q[2] = INFINITY; CHECK(!Moved(bad, rest));

    // over the wire and back: 0.25 mm, 0.3 degrees; the far parked bolt of the crossbow too
    float worst = 0;
    for (float x : { 0.0f, 0.0123f, -0.68f, 14.4f }) for (float s : { 0.0f, 1.0f, 2.0f, 4.0f }) for (float a : { 0.0f, 0.7f, 2.9f, -1.6f }) {
        TrsJoint out = rest;
        Unpack(Pack(200, Joint(s, x, a)), out);
        worst = (std::max)(worst, std::fabs(out.t[0] - x));
        CHECK(out.s[0] == s && out.s[2] == s && out.s[3] == 0.25f && out.t[3] == 0.75f);
        CHECK(!Moved({ { s }, { out.q[0], out.q[1], out.q[2], out.q[3] }, {} }, { { s }, { std::sin(a / 2), 0, 0, std::cos(a / 2) }, {} }));
    }
    CHECK(worst <= 0.00026f);
    TrsJoint far = rest; Unpack(Pack(1, Joint(1, -50, 0)), far); CHECK(far.t[0] < -16.38f);   // the edge of what fits, never the other side

    CoopGunPosePayload p = GunList(10, 7, { 3, 8, 200 });
    CHECK(WireSize(3) == 54 && WireSize(kGunJoints) == sizeof p && Valid(p, 54) && !Valid(p, 53) && !Valid(p, 55) && !Valid(p, 0) && Valid(GunList(1, 7, {}), 18));
    p.kind = kGunKinds; CHECK(!Valid(p, 54)); p.kind = 2; CHECK(Valid(p, 54));
    p.id = 0; CHECK(!Valid(p, 54)); p.id = 7; p.skelId = 0; CHECK(!Valid(p, 54)); p.skelId = 9;
    uint8_t big[sizeof p + sizeof(CoopGunJoint)];                              // one more than fits, all else right
    const uint8_t tooMany = kGunJoints + 1;
    memcpy(big, &p, sizeof p); big[offsetof(CoopGunPosePayload, count)] = tooMany;
    for (int i = 0; i < tooMany; ++i) { const CoopGunJoint j = Pack(i + 1, rest); memcpy(big + WireSize(i), &j, sizeof j); }
    CHECK(!Valid(*reinterpret_cast<CoopGunPosePayload*>(big), WireSize(tooMany)));
    p.j[1].joint = 3; CHECK(!Valid(p, 54)); p.j[1].joint = 2; CHECK(!Valid(p, 54)); p.j[1].joint = 8;
    p.j[0].joint = 0; CHECK(!Valid(p, 54)); p.j[0].joint = 3;                  // joint 0 belongs to the hand

    // the hidden magazine: in the list already, in between, at the end; no such joint; a full list
    Hide(p, 8);   CHECK(p.count == 3 && p.j[1].scale == 0 && p.j[0].scale == 32 && p.j[2].scale == 32);
    Hide(p, 5);   CHECK(p.count == 4 && p.j[1].joint == 5 && p.j[1].scale == 0 && p.j[2].joint == 8 && p.j[3].joint == 200 && Valid(p, WireSize(4)));
    Hide(p, 255); CHECK(p.count == 5 && p.j[4].joint == 255 && Valid(p, WireSize(5)));
    Hide(p, -1); Hide(p, 0); Hide(p, 256); CHECK(p.count == 5);
    CoopGunPosePayload full{}; for (int j = 1; j <= kGunJoints; ++j) full.j[full.count++] = Pack(j, rest);
    Hide(full, 90); CHECK(full.count == kGunJoints && full.j[kGunJoints - 1].joint == kGunJoints);

    // when it goes out: a change at once, three more, then once a second
    Sender out; int sent = 0;
    for (int f = 0; f < 90; ++f) sent += out.Due(GunList(f, 7, { 3 }), f / 30.0f);
    CHECK(sent == 4 + 2);
    CHECK(out.Due(GunList(1, 7, { 3 }, 0.06f), 3.0f) && out.Due(GunList(1, 7, {}), 3.0f) && out.Due(GunList(1, 8, {}), 3.0f));

    // shown when the body gets there; overtaken ones are left out; the last one stays
    Receiver in;
    CHECK(!in.Step(true, 1e9) && !in.have);
    in.Add(GunList(100, 7, { 3 })); in.Add(GunList(133, 7, { 3, 4 })); in.Add(GunList(120, 7, { 5 })); in.Add(GunList(166, 7, {}));
    CHECK(!in.Step(true, 99.0) && !in.have && in.Step(true, 100.0) && in.cur.count == 1 && !in.Step(true, 132.9) && in.cur.count == 1);
    CHECK(in.Step(true, 140.0) && in.cur.count == 2 && in.Step(true, 170.0) && in.cur.count == 0 && in.have);
    in.Add(GunList(200, 7, {})); CHECK(!in.Step(true, 300.0));                 // a repeat is no change
    in.Add(GunList(400, 7, { 3 })); CHECK(in.Step(false, 0.0) && in.cur.count == 1);   // no play clock yet: at once
    for (int i = 0; i < 20; ++i) in.Add(GunList(500 + i, 7, { 3 }, 0.01f * i));  // more than it holds: the newest survive
    CHECK(in.Step(true, 1000.0) && in.cur.sendMs == 519);
}

int main()
{
    RUN(FrameStep);
    RUN(GunParts);
    RUN(EnemyPoseReuse);
    RUN(Classify);
    RUN(SelectionPriority);
    RUN(SelectionFillsWithNoiseLast);
    RUN(T0Resolution);
    RUN(JointMapping);
    RUN(MapAndPacketRules);
    RUN(Blend);
    RUN(PackRoundTrip);
    RUN(PidTracking);
    RUN(WireFraming);
    RUN(RootYScale);
    RUN(HostDeathLatch);
    RUN(ClientDeathGuard);
    RUN(PeerDeathSenderAndEcho);
    RUN(SegmentInterpolation);
    RUN(PoseCurveHasNoCorners);
    RUN(SegJointDecode);
    RUN(RetailClutterAndPalm);
    RUN(EllieToAbbyFingers);
    RUN(FollowerGiveOnce);
    std::printf("pose tests: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
