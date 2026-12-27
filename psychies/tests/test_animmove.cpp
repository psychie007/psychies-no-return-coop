// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
// the REAL src/net/anim/anim-hooks.cpp in the engine's own frame order: the anim jobs (hk_CreateAnimCmds, hk_Case5,
// hk_PostAnim), then our tick (which stores the addresses), then the heap moves a character. Every pose, list, root and capture must
// survive the move, and a stranger at the old address must stay a stranger. Engine and other mod parts are stubs below.
#include "net/anim/anim-hooks.cpp"
#include <cstdio>

AnimReplay s_replay[kMaxNetPlayers];
ActorKey g_localAC, g_enemyCapAC;
volatile uintptr_t g_localFgAnimData = 0, g_localSkel = 0, g_enemyCapSkel = 0;
uint64_t g_base = 0;
namespace to1log { void Printf(const char*, ...) {} void HideName(const char*, const char*) {} void Hook(const char*, bool) {} }
namespace engine { void* GetEngineComponent(size_t) { return nullptr; } }
namespace net::engine { uint64_t GetWeaponAttachPoint(uint64_t) { return 0; } }
namespace net::session { uint64_t ConnectionGeneration() { return 1; } }
namespace ENTITY { bool DOES_EXIST(uint64_t) { return false; } }
namespace PLAYER { bool IS_IN_STATE(uint64_t) { return false; } }
namespace DC::detail { bool NativeSlotOk(uint64_t, const char*) { return false; } }
uint64_t DcManager::LookupObject(uint64_t) { return 0; }
DcValue* DcManager::LookupInModule(uint64_t, uint64_t) { return nullptr; }
const DcValue* DcManager::Lookup(uint64_t) { return nullptr; }
void NetSnapNodeService() {}
void AnimReplay::ConsumePendingClear() {}
bool SlotCrossRig(int) { return false; }
struct TxChan {} g_txEnemy;
int EncodeBackpackList(const uint32_t*, int, uint32_t*, int) { return 0; }
// what ran for the last hk_CreateAnimCmds call
enum : uintptr_t { kEngineList = 1, kOurList = 2 };
static int g_captured = 0, g_capturedEnemy = 0;
static uintptr_t g_gripPid = 0;
uintptr_t ReplayOntoNpc(uintptr_t, uintptr_t, uintptr_t, const uint32_t*, int, int) { return kOurList; }
uintptr_t ReplayBackpackList(uintptr_t, const uint32_t*, int) { return kOurList; }
void OpenPuppetGripGate(const LiveActor& live, int) { g_gripPid = live.pid; }
void CaptureLocalList(uintptr_t, uint32_t, uint32_t, TxChan* ch) { ++(ch ? g_capturedEnemy : g_captured); }

static int g_pass = 0, g_fail = 0;
static void Check(const char* what, long got, long want)
{
    ++(got == want ? g_pass : g_fail);
    if (got != want) printf("FAIL %s: %ld, want %ld\n", what, got, want);
}

constexpr int kBody = 100, kFing = 38, kSlot = 1;
template<class T> static void Put(void* p, size_t off, T v) { memcpy(static_cast<char*>(p) + off, &v, sizeof v); }
static uintptr_t At(const void* p) { return reinterpret_cast<uintptr_t>(p); }
// The part the heap moves: the object with its AnimControl and its joint array.
struct Block { alignas(16) char obj[0x2000]; char ac[0x100]; alignas(16) TrsJoint trs[kBody + 1]; };
static Block g_heap[10];
struct Chr {
    Block* at = nullptr;
    alignas(16) char fg[0x400]{}, skel[0x100]{}, hier[0x200]{}, owner[0x20]{};      // these stay where they are
    alignas(16) TrsJoint fing[kFing]{};
    uint32_t cmds[64]{};
    void Place(Block* b)
    {
        if (at) { memcpy(b, at, sizeof *b); memset(at, 0xCD, sizeof *at); }
        at = b;
        Put(b->obj, GO_ANIMCONTROL, At(b->ac)); Put(b->obj, 0x1C0, At(fg)); Put(b->ac, 0x18, At(fg));
        Put(fg, 0x10, At(b->ac)); Put(fg, 0xE0, At(b->trs)); Put(owner, 8, At(b->obj));
    }
    Chr(Block* b, uint32_t pid, uint32_t skelId)
    {
        Place(b);
        Put(b->obj, 0x94, pid); Put(fg, 0x1B8, At(owner)); Put(fg, 0x1C0, pid);
        Put(fg, 0x28, At(skel)); Put(fg, 0x30, At(hier));
        Put(skel, SKEL_SKELID, skelId); Put(skel, 0x68, At(hier));
        Put<uint16_t>(hier, 0x12, kBody + kFing); Put<uint8_t>(hier, 0x16, 2); Put<uint32_t>(hier, 0x2C, 0x100);
        Put<uint16_t>(hier, 0x112, kBody); Put<uint16_t>(hier, 0x120, kBody); Put<uint16_t>(hier, 0x132, kFing);
    }
    // one frame of anim jobs; returns which list ran. Joints start as the engine's own pose (identity).
    uintptr_t Jobs(float own = 0.0f)
    {
        const float q[4] = { std::sin(own), 0, 0, std::cos(own) };
        for (auto& j : at->trs) memcpy(j.q, q, sizeof q);
        for (auto& j : fing) memcpy(j.q, q, sizeof q);
        uintptr_t a2[3] = { At(skel), At(fg), 0 };
        char a3[0x40]{}; Put(a3, 0, At(cmds));
        const uintptr_t list = hk_CreateAnimCmds(At(at->ac), At(a2), At(a3));
        uintptr_t ctx[8]{}, ep[16]{}; uint32_t status = 0;
        ctx[2] = At(skel); ctx[3] = At(fg); ep[1] = At(ctx); ep[7] = At(hier) + 0x120; ep[10] = At(fing);
        Put<uint16_t>(ep, 0x48, 1);
        hk_Case5(&status, ep);
        hk_PostAnim(At(at->obj));
        return list;
    }
    // the body's part of a frame: the engine's own pose, then our two jobs (case5: the first one got its turn). Returns joint 5's angle.
    float Body(float own, bool case5 = true)
    {
        const float q[4] = { std::sin(own), 0, 0, std::cos(own) }, t[3] = { 0, 1, 0 };
        for (auto& j : at->trs) { memcpy(j.q, q, sizeof q); memcpy(j.t, t, sizeof t); }
        uintptr_t ctx[8]{}, ep[16]{}; uint32_t status = 0;
        ctx[2] = At(skel); ctx[3] = At(fg); ep[1] = At(ctx); ep[7] = At(hier) + 0x100; ep[10] = At(at->trs);
        if (case5) hk_Case5(&status, ep);
        hk_PostAnim(At(at->obj));
        return std::atan2(at->trs[5].q[0], at->trs[5].q[3]);
    }
    float Height() const { return at->trs[0].t[1]; }
    bool Own() const { return at->trs[5].q[0] == 0.0f; }
    bool OwnFingers() const { return fing[5].q[0] == 0.0f; }
};

static void PublishMap()
{
    posemap::JointMap m;
    m.remoteSkelId = 0x11; m.puppetSkelId = 0x22; m.srcCount = m.matchedCount = kBody + kFing; m.dstT0Joint = 0;
    m.puppetTotalJoints = m.puppetSeg1Base = kBody; m.puppetSeg1Count = kFing;
    for (int i = 0; i < m.srcCount; ++i) m.srcToDst[i] = static_cast<int16_t>(i);
    g_mapPub[kSlot].m = m; g_mapPub[kSlot].gen = 2;
}

// an enemy changes sides. Its own pose is angle 0 / height 1, the streamed one 0.6 / 3 (x yScale when mapped).
static void ShowFoe(int k, const Chr& c, bool mapped)
{
    static float q[kCoopPoseJoints][4];
    for (auto& j : q) { j[0] = std::sin(0.6f); j[1] = j[2] = 0; j[3] = std::cos(0.6f); }
    const float t0[3] = { 0, 3, 0 };
    NetSetRemoteCombatPose(k, At(c.at->ac), Rd<uint32_t>(At(c.at->obj) + 0x94), At(c.at->obj), kBody, t0, q, 1.0f);
    coop::CombatPoseMap& m = g_rxCombatMap[k];                      // no rigs are learned in here
    m = {};
    m.mode = mapped ? coop::CombatPoseMap::Mapped : coop::CombatPoseMap::Direct;
    m.srcCount = kBody; m.maxDstJoint = kBody - 1; m.dstT0Joint = 0; m.rootYScale = mapped ? 0.5f : 1.0f;
    for (int i = 0; i < kBody; ++i) m.srcToDst[i] = static_cast<int16_t>(i);
}
static void Fades()
{
    static Block* spare = &g_heap[9];
    for (int mode = 0; mode < 4; ++mode) {
        const bool mapped = mode & 1, case5 = !(mode & 2);
        const float top = mapped ? 1.5f : 3.0f;
        Chr foe(&g_heap[7], 1006, 0x22), other(&g_heap[8], 1007, 0x22);
        const int k = 3 + mode;
        long jumps = 0, outside = 0, strangers = 0;
        float last = foe.Body(0.0f, case5), h = foe.Height();
        auto Run = [&](int frames, bool stream) {
            for (int f = 0; f < frames; ++f) {
                g_nowMs += 10;
                if (stream && f % 3 == 0) ShowFoe(k, foe, mapped);
                const float a = foe.Body(0.0f, case5), y = foe.Height();
                jumps += std::fabs(a - last) > 0.05f || std::fabs(y - h) > 0.09f * (top - 1.0f);
                outside += a < -1e-4f || a > 0.6001f || y < 0.9999f || y > top + 1e-3f;
                strangers += other.Body(0.0f, case5) != 0.0f;
                last = a; h = y;
                if (f % 7 == 3) { Block* const old = foe.at; foe.Place(spare); spare = old; }   // the heap moves it
            }
        };
        Run(4, true);  Check("fade in begins at its own pose", last < 0.1f, 1);
        Run(12, true); Check("fade in: half way", last > 0.1f && last < 0.59f, 1);
        Run(30, true); Check("then the streamed pose", std::fabs(last - 0.6f) < 1e-4f && std::fabs(h - top) < 1e-3f, 1);
        Check("not fading out", NetCombatPoseFading(k), 0);
        NetFadeRemoteCombatPose(k);
        Run(12, false); Check("fade out: half way", last > 0.05f && last < 0.59f, 1);
        Check("fading out", NetCombatPoseFading(k), 1);
        Run(30, false); Check("then its own pose", last == 0.0f && h == 1.0f, 1);
        Check("faded out", NetCombatPoseFading(k), 0);
        Check("jumps", jumps, 0); Check("outside of both poses", outside, 0); Check("a stranger posed", strangers, 0);
        // it dies / we grab it in the middle of a fade: nothing of ours touches it any more
        Run(30, true); NetFadeRemoteCombatPose(k); Run(5, false); NetClearRemoteCombatPose(k);
        Check("cleared while it fades", foe.Body(0.0f, case5) == 0.0f && !NetCombatPoseFading(k), 1);
        // the partner held it until now: no fade, its own pose would flash up
        static float q[kCoopPoseJoints][4];
        const float t0[3] = { 0, 1, 0 };
        for (auto& j : q) { j[0] = j[1] = j[2] = 0; j[3] = 1; }
        NetSetRemoteVictimPose(At(foe.at->ac), 1006, At(foe.at->obj), kBody, t0, q);
        g_nowMs += 10; ShowFoe(k, foe, mapped); NetClearRemoteVictimPose();
        Check("held until now: at once", std::fabs(foe.Body(0.0f, case5) - 0.6f) < 1e-4f, 1);
        NetClearRemoteCombatPose(k);
    }
}

// a reload: our gun's moving parts through the real hook, over the wire, onto the partner's gun on the other PC (here the same process)
struct Gun {
    static constexpr int kJoints = 40;
    alignas(16) char obj[0x400]{}, fg[0x400]{}, skel[0x100]{}, hier[0x200]{}, vt[0x400]{};
    alignas(16) TrsJoint rest[kJoints]{}, now[kJoints]{};
    Gun(uint32_t pid, uint32_t skelId)
    {
        Put(obj, 0, At(vt)); Put(obj, 0x94, pid); Put(obj, 0x1C0, At(fg)); Put(fg, 0x1C0, pid); Put<uint8_t>(fg, 4, 1);
        Put(skel, SKEL_SKELID, skelId); Put(skel, SKEL_HIERARCHY, At(hier));
        Put(hier, 0x20, static_cast<uint32_t>(At(rest) - At(hier))); Put<uint16_t>(hier, 0x12, kJoints); Put<uint16_t>(hier, 0x112, kJoints);
        for (int j = 0; j < kJoints; ++j) rest[j] = { { 1, 1, 1, 1 }, { 0, 0, 0, 1 }, { 0.01f * j, 0, 0, 1 } };
    }
    // one frame: its own clip leaves every joint at rest but moves `slide` by x and the root by root; then our hook
    void Draw(int slide = 0, float x = 0, float size = 1, float root = 0)
    {
        memcpy(now, rest, sizeof now);
        now[0].t[1] = root;
        if (slide) { now[slide].t[2] = x; for (int k = 0; k < 3; ++k) now[slide].s[k] = size; }
        uintptr_t ctx[8]{}, ep[16]{}; uint32_t status = 0;
        ctx[2] = At(skel); ctx[3] = At(fg); ep[1] = At(ctx); ep[7] = At(hier) + 0x100; ep[10] = At(now);
        hk_Case5(&status, ep);
    }
};
static void GunPartsThroughTheHook()
{
    constexpr int kTo = 2;                                      // a slot no other test here uses
    constexpr uint64_t kPistol = 0xAB, kRifle = 0xCD;
    static Gun ours(2001, 0x77), theirs(2002, 0x77), other(2003, 0x77), rifle(2004, 0x88);
    auto Send = [](uintptr_t obj, uint64_t id) {
        CoopGunPosePayload p{};
        const int n = NetReadLocalGun(0, obj, &p);
        if (n < 0 || n > kGunJoints) return n;
        p.sendMs = static_cast<uint32_t>(g_nowMs); p.id = id;
        Check("packet taken", NetAddRemoteGun(kTo, reinterpret_cast<uint8_t*>(&p), gunpose::WireSize(p.count)), 1);
        return n;
    };
    auto Show = [&](Gun& g, uint64_t id) { NetShowRemoteGun(kTo, 0, At(g.obj), id); g.Draw(17, 0.5f, 1, 0.9f); };
    Check("nothing seen yet", Send(At(ours.obj), kPistol), -1);
    ours.Draw(20, -0.04f, 1, 0.3f); ours.Draw(33, 0.68f, 0);
    Check("one part moved, the root is not one", Send(At(ours.obj), kPistol), 1);
    Show(theirs, kPistol);
    Check("the magazine followed", theirs.now[33].t[2] == 0.68f && theirs.now[33].s[0] == 0.0f && theirs.now[33].s[3] == 1.0f, 1);
    Check("its own clip does not show", theirs.now[17].t[2] == 0.0f, 1);
    Check("the root stays its own", theirs.now[0].t[1] == 0.9f, 1);
    other.Draw(17, 0.5f); Check("another gun is left alone", other.now[17].t[2] == 0.5f, 1);
    Show(theirs, kRifle); Check("another weapon id: its own clip", theirs.now[17].t[2] == 0.5f, 1);
    Show(rifle, kPistol); Check("another skeleton: its own clip", rifle.now[17].t[2] == 0.5f, 1);
    Show(theirs, kPistol); Check("back at once", theirs.now[33].t[2] == 0.68f, 1);
    Put(theirs.fg, 0x1C0, 9u); theirs.Draw(17, 0.5f); Check("the slot of a dead gun, reused", theirs.now[17].t[2] == 0.5f, 1); Put(theirs.fg, 0x1C0, 2002u);
    // awake a moment after the change, then it may sleep; the hook sees the gun, not others
    g_hkPutAnimToSleep.fn = [](uintptr_t) -> uintptr_t { return true; };
    g_putSleepReady = true;
    Check("kept awake", hk_PutAnimToSleep(At(theirs.obj)), 0); Check("others may sleep", hk_PutAnimToSleep(At(other.obj)), 1);
    g_nowMs += kGunMs; Check("may sleep later", hk_PutAnimToSleep(At(theirs.obj)), 1);
    // a shot: the copy's own clip for a moment, and awake past it
    NetNoteRemoteShot(kTo); Show(theirs, kPistol); Check("its own shot", theirs.now[17].t[2] == 0.5f, 1);
    g_nowMs += kGunShotMs; Show(theirs, kPistol);
    Check("then the list again", theirs.now[33].t[2] == 0.68f && theirs.now[17].t[2] == 0.0f, 1); Check("awake past the shot", hk_PutAnimToSleep(At(theirs.obj)), 0);
    // fired, and the gun is made again in that moment (a swap): the new one takes the list at once
    NetNoteRemoteShot(kTo); NetShowRemoteGun(kTo, 0, 0, 0); Show(theirs, kPistol); Check("made again after a shot", theirs.now[17].t[2] == 0.0f, 1);
    // put away in the middle of the reload, drawn again: the old list isn't true any more
    NetReadLocalGun(0, 0, nullptr);
    Check("drawn again: not seen yet", Send(At(ours.obj), kPistol), -1);
    // the reload ends: everything back at rest
    ours.Draw(); Check("nothing away from rest", Send(At(ours.obj), kPistol), 0);
    Show(theirs, kPistol); Check("at rest here too", theirs.now[33].t[2] == 0.0f && theirs.now[33].s[0] == 1.0f && theirs.now[17].t[2] == 0.0f, 1);
    Check("our other gun: not seen yet", Send(At(rifle.obj), kRifle), -1);
    NetClearSlotPoses(kTo); theirs.Draw(17, 0.5f); Check("session over: its own clip", theirs.now[17].t[2] == 0.5f, 1);
    NetShowRemoteGun(kTo, 0, At(theirs.obj), kPistol); theirs.Draw(17, 0.5f); Check("and nothing old comes back", theirs.now[17].t[2] == 0.5f, 1);
    NetReadLocalGun(0, 0, nullptr);
    Check("nothing watched any more", g_gunOn.load() & ~(1u << (kGunKinds * (kTo + 1))), 0);
}

int wmain()
{
    g_CreateAnimCmdsReady = g_PostAnimReady = g_case5Ready = true;
    g_hkCreateAnimCmds.fn = [](uintptr_t) -> uintptr_t { return kEngineList; };
    Chr copy(&g_heap[0], 1001, 0x22), me(&g_heap[1], 1002, 0x11), bag(&g_heap[2], 1003, 0x44), enemy(&g_heap[3], 1004, 0x55), stranger(&g_heap[4], 1005, 0x22);
    Block* spare = &g_heap[5];
    AnimReplay& rep = s_replay[kSlot];
    rep.rxLenB[0] = 8;
    PublishMap();
    posemap::RootHandoff handoff;
    long body = 0, fingers = 0, list = 0, state = 0, eased = 0, mine = 0, bagList = 0, bagPose = 0, theirs = 0, grip = 0, chanReset = 0, moves = 0;
    static float q[kCoopPoseJoints][4];
    const float t0[3] = { 0, 1, 0 }, rootRot[4] = { 0, 0, 0, 1 };
    g_nowMs = 100000;
    for (int f = 0; f < 400; ++f) {
        g_nowMs += 10;
        // ---- stage 2: the anim jobs
        const bool warm = f >= 20;
        g_gripPid = 0;
        list += warm && copy.Jobs() != kOurList;
        if (!warm) copy.Jobs();
        body += warm && copy.Own(); fingers += warm && copy.OwnFingers(); grip += warm && g_gripPid != 1001;
        const float now = 0.3f + 0.001f * f;
        me.Jobs(now);
        bagList += warm && bag.Jobs() != kOurList;
        enemy.Jobs();
        theirs += stranger.Jobs() != kEngineList || !stranger.Own();
        // ---- stage 5: our tick. ApplyRemote asks for the root before it stores the new address.
        int n = 0; float lt0[3]; uint32_t sk = 0; bool mapped = false;
        mine += warm && !(NetGetLocalPose(&n, lt0, q, &sk, &mapped) && std::fabs(q[5][0] - std::sin(now)) < 1e-6f);
        if (f % 3 == 0) {
            for (auto& j : q) { j[0] = std::sin(0.4f); j[1] = j[2] = 0; j[3] = std::cos(0.4f); }
            const float rootPos[3] = { 0.01f * f, 0, 0 };
            NetSetRemotePose(kSlot, kBody + kFing, t0, q, 0x11, kCoopPoseFlagMapped, 5000 + 10 * f, rootPos, rootRot);
        }
        NetTickPosePlayout();
        float pos[3], rot[4];
        const bool stream = NetGetRemoteRoot(kSlot, pos, rot);
        state += warm && !stream;
        eased += warm && handoff.Weight(Rd<uint32_t>(At(copy.at->obj) + 0x94), true, stream, 0.0f, 5000 + 10 * f) < 1.0f;
        if (!warm) handoff.Weight(1001, true, stream, 0.0f, 0);
        rep.npcAC = At(copy.at->ac); rep.rxSpineValid = true; rep.rxStampMs = g_nowMs;
        g_localAC = At(me.at->ac); g_localFgAnimData = At(me.fg);
        chanReset += g_enemyCapAC.Set(At(enemy.at->ac));
        const uint32_t cmd[kCoopBackpackCmds] = {};
        NetSetRemoteBackpackAnim(kSlot, At(bag.at->ac), 0x44, cmd, kCoopBackpackCmds);
        // ---- stage 7: the heap moves a character every other frame, and once the stranger lands exactly where the copy was
        if (f % 2) {
            Chr* const who[] = { &copy, &me, &bag, &enemy };
            Chr& c = *who[(f / 2) % 4];
            Block* const old = c.at;
            c.Place(spare);
            spare = old;
            moves += &c == &copy;
            if (&c == &copy) { Block* const s = stranger.at; stranger.Place(old); spare = s; }
        }
    }
    Check("copy body on its own pose", body, 0);
    Check("copy fingers on their own pose", fingers, 0);
    Check("copy on the engine's own list", list, 0);
    Check("grip gate not opened on the live copy", grip, 0);
    Check("copy's root taken from the state", state, 0);
    Check("copy's root eased (late)", eased, 0);
    Check("own pose not captured that frame", mine, 0);
    Check("own list captured", g_captured, 399);                    // all but the frame before the first tick
    Check("backpack prop on its own list", bagList, 0);
    Check("enemy list captured", g_capturedEnemy, 399);
    Check("enemy channel wiped", chanReset, 1);
    Check("our pose on a stranger at the old address", theirs, 0);
    Check("the copy did move", moves > 0, 1); Check("id", static_cast<long>(rep.npcAC.Id()), 1001);

    // a stream gap past 1.5 s: the copy keeps the partner's last pose, also when it moves in the gap
    long gapOwn = 0;
    for (int f = 0; f < 300; ++f) {
        g_nowMs += 10;
        copy.Jobs(); gapOwn += copy.Own();
        NetTickPosePlayout();
        rep.npcAC = At(copy.at->ac);
        if (f == 200) { Block* const old = copy.at; copy.Place(spare); spare = old; }
    }
    Check("held pose dropped by a move in a stream gap", gapOwn, 0);

    // detached (the copy is about to be killed): nothing of ours may touch it, moved or not
    rep.npcAC = 0;
    copy.Place(spare);
    Check("detached copy runs the engine's list", copy.Jobs(), kEngineList);
    Check("detached copy: body, fingers", copy.Own() && copy.OwnFingers(), 1);

    Fades();
    GunPartsThroughTheHook();

    // no readable ProcessId: the address alone, as before
    using coop::pidtrack::Hit; using coop::pidtrack::Match;
    Check("no id, same address", static_cast<long>(Match({ 5, 7, 0 }, { 5, 7, 0 })), static_cast<long>(Hit::Same));
    Check("no id, moved", static_cast<long>(Match({ 5, 7, 0 }, { 6, 7, 0 })), static_cast<long>(Hit::No));
    Check("another process at our old address", static_cast<long>(Match({ 5, 7, 9 }, { 5, 7, 8 })), static_cast<long>(Hit::No));
    Check("same process, other body", static_cast<long>(Match({ 5, 7, 9 }, { 6, 8, 9 })), static_cast<long>(Hit::Lost));
    Check("killed (id 0) and moved", static_cast<long>(Match({ 5, 7, 9 }, { 6, 7, 0 })), static_cast<long>(Hit::No));
    printf("test_animmove: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
