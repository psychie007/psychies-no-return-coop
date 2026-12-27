// Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
// ============================================================================
//  anim-hooks.cpp -- the two engine anim hooks (hk_CreateAnimCmds and
//  hk_PostAnim), NetPuppetAnimInstall, NetAnimTickEarly, and the frame clock
//  the anim thread reads.
//
//  Both hook bodies run OFF the game thread (the async anim job and the
//  post-anim job). The hooks are installed once and NEVER removed: an inline
//  hook cannot be torn down while a job may still be inside it.
// ============================================================================
#include "anim.hpp"
#define PNR_SAFE_MEM_IMPL              // this TU emits the one SafeRW / CopyJointName definition
#include "anim-internal.hpp"
#include "pose-map.hpp"
#include "enemy-pose.hpp"
#include "gun-pose.hpp"
#include <shared_mutex>
#include <optional>
#include "coop/combat-pose-logic.hpp"   // EnemyRigTable / PlanCombatPoseMap
#include "coop/backpack-logic.hpp"      // ShouldWakeBackpackProp / ShouldBlockBackpackSleep
#include "coop/aggro-logic.hpp"        // ReplayedWithin
#include "anim-base.hpp"       // DecideAnimBase
#include "net-debug.hpp"
#include "engine/gameinfo.hpp"   // GetEngineComponent
#include "net-session.hpp"
#include "net-engine.hpp"      // GetWeaponAttachPoint
#include "sid/sidbase.hpp"       // StringIdToStringInternal
#include <safetyhook.hpp>
#include <intrin.h>            // _InterlockedExchange / _ReadWriteBarrier
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// ============================================================================
//  Shared CreateAnimCmds hook. One machine is BOTH a sender (its own local
//  player -> capture the list to ship) and a receiver (the remote's NPC puppet
//  -> replay the received list). The two AnimControls are distinct objects, so
//  a pointer compare on `this` decides which role this call plays. Every other
//  character's CreateAnimCmds runs untouched.
// ============================================================================
// >>> KILL SWITCH: false = the whole AnimCmdList pipeline is inert (no hooks
// installed, nothing captured, sent, replayed, or written). Set false to take the
// whole feature out of the picture (e.g. to attribute a crash to it or rule it out).
bool g_animSyncEnabled = true;

static SafetyHookInline g_hkCreateAnimCmds;
static std::atomic<bool> g_CreateAnimCmdsReady{ false };

// Diagnostics (copy flicker): per replay slot, how its frames went since the last read.
static volatile long g_rsOk[kMaxNetPlayers], g_rsFail[kMaxNetPlayers], g_rsTorn[kMaxNetPlayers],
                     g_rsHold[kMaxNetPlayers], g_rsNative[kMaxNetPlayers];
void NetTakeReplayStats(int slot, long* ok, long* fail, long* torn, long* hold, long* native)
{
    if (slot < 0 || slot >= kMaxNetPlayers) return;
    *ok = _InterlockedExchange(&g_rsOk[slot], 0);     *fail = _InterlockedExchange(&g_rsFail[slot], 0);
    *torn = _InterlockedExchange(&g_rsTorn[slot], 0); *hold = _InterlockedExchange(&g_rsHold[slot], 0);
    *native = _InterlockedExchange(&g_rsNative[slot], 0);
}
// Frame clock for the anim thread's staleness ladder, published once per frame
// by NetAnimTickEarly below. A plain monotonic MILLISECOND counter, NOT
// GetTickCount64 called from the anim job -- the anim path must stay
// syscall-free; it only ever reads this long. Truncated to 31 bits so the
// subtraction in the hook stays well-defined for ~24 days of uptime.
volatile long g_nowMs = 0;

// g_nowMs at each slot's last successfully replayed list (0 = none since attach / peer drop).
static std::atomic<long> g_rsLastOkMs[kMaxNetPlayers]{};
// the puppet AnimControl a mapped partner pose was last written onto (hk_PostAnim). While that same live copy
// is still the slot's, PlanRxPose keeps the partner's last pose on it past the 1.5 s freshness (a pause / hitch stops the
// stream); 0 on detach / peer drop (NetClearSlotReplayed) so a new copy at a reused address never inherits it.
// ActorKey::Id(), not the address: a copy the heap moved keeps its held pose and its streamed root.
static std::atomic<uintptr_t> g_poseHoldId[kMaxNetPlayers]{};
static std::atomic<uintptr_t> g_poseAppliedId[kMaxNetPlayers]{}; // includes raw identical-rig poses
bool NetSlotReplayedRecently(int slot, long windowMs)
{
    if (slot < 0 || slot >= kMaxNetPlayers) return false;
    return coop::ReplayedWithin(g_nowMs, g_rsLastOkMs[slot].load(std::memory_order_relaxed), windowMs);
}
void NetClearSlotReplayed(int slot)
{
    if (slot < 0 || slot >= kMaxNetPlayers) return;
    g_rsLastOkMs[slot].store(0, std::memory_order_relaxed);
    g_poseAppliedId[slot].store(0, std::memory_order_release);
    g_poseHoldId[slot].store(0, std::memory_order_relaxed);
}

// Anim frames in which the heap had moved a tracked character since our tick, since the game started: caught = still
// recognised, missed = not. [slot] = that slot's copy, [kMaxNetPlayers] = the local player.
static volatile long g_moveCaught[kMaxNetPlayers + 1], g_moveMissed[kMaxNetPlayers + 1];
static bool OwnsAndCounts(const ActorKey& key, const LiveActor& live, int who)
{
    using coop::pidtrack::Hit;
    const Hit h = key.Match(live);
    if (h == Hit::Moved) _InterlockedIncrement(&g_moveCaught[who]);
    if (h == Hit::Lost) _InterlockedIncrement(&g_moveMissed[who]);
    return h == Hit::Same || h == Hit::Moved;
}
void NetGetMoveStats(int slot, long* caught, long* missed)
{
    const int who = slot >= 0 && slot < kMaxNetPlayers ? slot : kMaxNetPlayers;
    *caught = g_moveCaught[who];
    *missed = g_moveMissed[who];
}

// Capture timestamps for the pose interpolator (AnimCmdPayload::sendMs, enemy-anim packets).
// Twelve Weeks used GetTickCount64, which only ticks every ~15.6 ms: at high frame rates several
// consecutive lists got the same stamp, the ring kept the first one's time but the bank the
// last one's pose, and the replayed puppet flickered. Its value (ms since boot) is also too
// big for the receiver's float play clock after a few days of uptime. This is a 1 ms
// QueryPerformanceCounter clock counted from the first call (game start).
uint32_t NetAnimClockMs()
{
    static LARGE_INTEGER freq{}, start{};
    if (!freq.QuadPart) { QueryPerformanceFrequency(&freq); QueryPerformanceCounter(&start); }
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    return static_cast<uint32_t>((now.QuadPart - start.QuadPart) * 1000 / freq.QuadPart);
}

// The game thread's id, stamped by NetAnimTickEarly -- backs the thread assert
// on AnimReplay::Detach (drive-pointer clears must be synchronous game-thread
// writes that precede the puppet kill).
DWORD g_gameThreadId = 0;

// How long a puppet may hold its last pose before we stop pretending the stream is alive.
// Holding covers ordinary loss (several dropped packets) and is invisible. Past kStaleMs the
// stream is gone: we RELEASE the puppet to the engine's own CreateAnimCmds so it plays its
// native idle. A breathing idle at a replicated position is not "masking a failure" -- it is the
// only non-broken thing to show, and the RELEASED log line makes it far louder than a silent
// statue would be. Hold-vs-stale is this single threshold; there is no intermediate tier.
// (kAnimStaleMs lives in anim-base.hpp since an earlier build, next to DecideAnimBase.)

// See NetSetSlotStreamAlive in anim.hpp. Plain volatile long: one game-thread writer, one
// anim-thread reader, single machine word -- no barrier or interlock is required for a
// value that is only ever a hint about whether to release.
static volatile long g_slotStreamAlive[kMaxNetPlayers] = {};

void NetSetSlotStreamAlive(int slot, bool alive)
{
    if (slot < 0 || slot >= kMaxNetPlayers) return;
    g_slotStreamAlive[slot] = alive ? 1 : 0;
}

static bool SlotStreamAlive(int slot)
{
    return slot >= 0 && slot < kMaxNetPlayers && g_slotStreamAlive[slot] != 0;
}
// Consecutive accepted frames required before a released puppet is re-latched, so a stream
// hovering at the boundary cannot flip between replay and native every frame.
static constexpr long kAnimReacquireFrames = 3;

// A minimal, valid bind-pose list ({header count=1} + {empty-pose -> slot 0} + {terminator}).
// Since only DecideAnimBase's Bind fallback uses it: cross-rig copies and copies before
// their first list get the engine's own animation instead (the bind pose WAS the online A-pose).
// Root motion from that native base is overwritten by ApplyRemote's locator every tick.
static uintptr_t EmitBindPoseList(uintptr_t a3) {
    uintptr_t buf = Rd<uintptr_t>(a3);
    uint32_t  cursorIn = Rd<uint32_t>(a3 + 12);
    if (!San(buf)) return 0;

    uint32_t out[6];
    out[0] = MakeCmd(OP_HEADER, 2); out[1] = 1;   // exactly one pose slot
    out[2] = MakeCmd(OP_EMPTY,  2); out[3] = 0;   // real producer -> slot 0, always finite
    out[4] = MakeCmd(OP_TERM,   2); out[5] = 0;   // terminator last; publishes slot 0
    if (!SafeRW(buf + 4ull * cursorIn, out, sizeof(out), true)) return 0;

    Wr<uint32_t>(a3 + 12, cursorIn + 6);
    Wr<uintptr_t>(a3 + 16, 0);
    Wr<uint32_t>(a3 + 24, 0);
    return buf + 4ull * (cursorIn + 1);
}

// ---- synced backpack take-off (anim-thread half) ------------------------------------------------------------
// SENDER: our ProcessBackpack's AnimControl, published by NetReadLocalBackpack ONLY while it is off the back (0 otherwise:
// one compare here), and its own list in wire form (EncodeBackpackList), seqlocked for the game thread.
static ActorKey g_localBpAC;
// our ProcessBackpack object / FgAnimData while it is off
static std::atomic<uintptr_t> g_localBpObj{ 0 };
static std::atomic<uintptr_t> g_localBpFg{ 0 };
static std::atomic<uint32_t> g_txBpGen{ 0 };
static int g_txBpN = 0;
static long g_txBpStampMs = 0;
static uint32_t g_txBpCmd[kCoopBackpackCmds];
static void CaptureBpList(uintptr_t a3, uint32_t cursorIn, uint32_t cursorOut)
{
    uint32_t raw[2 * kCoopBackpackCmds], wire[kCoopBackpackCmds];
    const uint32_t n = cursorOut > cursorIn ? cursorOut - cursorIn : 0;
    const uintptr_t buf = Rd<uintptr_t>(a3);
    int w = 0;
    if (n > 0 && n <= 2u * kCoopBackpackCmds && San(buf) && SafeRW(buf + 4ull * cursorIn, raw, 4ull * n, false))
        w = EncodeBackpackList(raw, static_cast<int>(n), wire, kCoopBackpackCmds);
    g_txBpGen.fetch_add(1, std::memory_order_acq_rel);     // odd: writing
    g_txBpN = w;
    g_txBpStampMs = g_nowMs;
    if (w > 0) memcpy(g_txBpCmd, wire, 4ull * w);
    g_txBpGen.fetch_add(1, std::memory_order_release);     // even: done
}
// RECEIVER: per partner slot, the prop standing in for that partner's backpack (its AnimControl) and the list it replays.
struct RxBackpack {
    ActorKey ac;
    std::atomic<uint32_t>  gen{ 0 };
    uint32_t skel = 0;
    int      n = 0;
    long     stampMs = 0;
    uint32_t cmd[kCoopBackpackCmds] = {};
    volatile long ok = 0;
    std::atomic<uintptr_t> fg{ 0 };                        // the prop's FgAnimData
    std::atomic<uint32_t>  propPid{ 0 };                   // the shown prop's ProcessId (0 = none / hidden)
    volatile long posed = 0;                               // segments hk_Case5 wrote from the pose stream
    std::atomic<int> cmdOk{ 0 };                           // 1 = the prop's last CreateAnimCmds replayed the list
};
static RxBackpack g_rxBp[kMaxNetPlayers];
static std::atomic<uint32_t> g_rxBpActiveMask{ 0 };        // bit s set iff g_rxBp[s].propPid != 0
// per-segment backpack local pose, seqlocked. TX: hk_Case5 (worker) writes ours, NetReadLocalBackpackPose (game
// thread) reads it. RX: NetSetRemoteBackpackPose (game thread) writes a partner's, hk_Case5 reads it for that prop.
struct BpPoseBuf { std::atomic<uint32_t> gen{ 0 }; uint32_t skel = 0; int count = 0; long stampMs = 0; float t0[3] = {}; float q[kBpPoseJoints][4] = {}; };   // 240
static BpPoseBuf g_txBpPose[kBpPoseSegs];
static BpPoseBuf g_rxBpPose[kMaxNetPlayers][kBpPoseSegs];
static constexpr long kBpListStaleMs = 1500;
// a fresh, untorn list of the same backpack skeleton -> replayed (header pointer); else 0 = the engine's own list
static uintptr_t ReplayRemoteBp(RxBackpack& r, uintptr_t a2, uintptr_t a3)
{
    const uint32_t g0 = r.gen.load(std::memory_order_acquire);
    if (g0 & 1u) return 0;
    const int n = r.n;
    const uint32_t skel = r.skel;
    const long stamp = r.stampMs;
    uint32_t c[kCoopBackpackCmds];
    memcpy(c, r.cmd, sizeof c);
    std::atomic_thread_fence(std::memory_order_acquire);
    if (r.gen.load(std::memory_order_relaxed) != g0) return 0;  // a writer lapped the copy
    if (n <= 0 || n > kCoopBackpackCmds || g_nowMs - stamp >= kBpListStaleMs) return 0;
    const uintptr_t sk = Rd<uintptr_t>(a2);
    if (!San(sk) || Rd<uint32_t>(sk + SKEL_SKELID) != skel) return 0;
    return ReplayBackpackList(a3, c, n);
}

static uintptr_t __fastcall hk_CreateAnimCmds(uintptr_t a1, uintptr_t a2, uintptr_t a3) {
    while (!g_CreateAnimCmdsReady.load(std::memory_order_acquire)) _mm_pause();
    if (!g_animSyncEnabled)                                      // kill switch: pure pass-through
        return g_hkCreateAnimCmds.unsafe_call<uintptr_t>(a1, a2, a3);

    // Co-op enemy copies: learn each own-rig slot's skeleton from its NPC's own call.
    const LiveActor live(a1);                                    // valid here, the engine's own caller read the same links
    if (a1) for (int s = 0; s < kMaxNetPlayers; ++s)
        if (s_replay[s].probeAC.Owns(live)) s_replay[s].ownSkel = Rd<uintptr_t>(a2);

    // RECEIVER: replay the remote list onto the NPC puppet. THIS OR NOTHING --
    // there is no fallback to any other anim-sync method. Find WHICH remote slot's puppet this
    // AnimControl is (a 4-element search on the anim thread is negligible); each has its own list.
    int rxSlot = -1;
    if (a1) for (int s = 0; s < kMaxNetPlayers; ++s) if (OwnsAndCounts(s_replay[s].npcAC, live, s)) { rxSlot = s; break; }
    if (rxSlot >= 0) {
        AnimReplay& rep = s_replay[rxSlot];
        rep.puppetSkel = Rd<uintptr_t>(a2);
        // Apply any clears the game thread deferred to us -- HERE, before any read of the
        // anim-owned fields (last-good, interp stores, reacquire), so a cleared slot can never
        // replay stale state and the game thread never writes these fields at all.
        rep.ConsumePendingClear();
        // Open the off-hand grip gate. HERE, not in a post-anim hook: the opcode-26 command that
        // consumes it is emitted immediately after this returns, so there is no frame lag, and this
        // lands LATER in the frame than the modifier Update that zeroes the weight.
        OpenPuppetGripGate(live, rxSlot);
        // Copy the latched bank into a reader-private buffer, then confirm no writer lapped us
        // mid-copy (seqlock: rxGen unchanged across the copy). Only a whole, untorn snapshot reaches
        // ReplayOntoNpc -- a spliced list would int3 the executor. This closes the 2-bank double-flip
        // race (the receive pump can drain 2+ anim packets for one sender in a single frame).
        const bool crossRig = SlotCrossRig(rxSlot);            // never replay a mismatched-rig list (even 1 latched on frame 0)
        if (crossRig && rep.rxLastLen > 0) rep.rxLastLen = 0;  // anim thread owns rxLastLen
        const long gen0 = rep.rxGen;
        const long bank = rep.rxBank;
        long len = (!crossRig && (bank == 0 || bank == 1)) ? rep.rxLenB[bank] : 0;
        if (len > 0 && len <= (long)kMaxAnimCmdDwords) {
            memcpy(rep.rxScratch, rep.rxCmd[bank], (size_t)len * 4);
            _ReadWriteBarrier();                                   // finish the copy before re-reading gen
            if (rep.rxGen == gen0) {                               // no writer lapped us -> copy is untorn
                uintptr_t hdr = ReplayOntoNpc(a1, a2, a3, rep.rxScratch, (int)len, rxSlot);
                _InterlockedIncrement(hdr ? &g_rsOk[rxSlot] : &g_rsFail[rxSlot]);
                if (hdr) g_rsLastOkMs[rxSlot].store(g_nowMs, std::memory_order_relaxed);
                if (!hdr && rep.ownRig) {
                    static volatile long s_ownReplayFails = 0;
                    if (_InterlockedIncrement(&s_ownReplayFails) <= 6)
                        TO1_LOG("[enemies] an enemy's animation from the partner could not be played (%ld values)\n", len);
                }
                if (hdr) {
                    memcpy(rep.rxLast, rep.rxScratch, (size_t)len * 4);   // promote: last-good
                    rep.rxLastLen = len;
                    // Re-acquire hysteresis: a released puppet needs several consecutive good
                    // frames before we take it back, so a stream sitting on the staleness
                    // boundary cannot pop between replay and native every frame. While we are
                    // still counting, fall through to the ENGINE's own CreateAnimCmds (see the
                    // bottom of this function) -- we must never return 0 here, the caller
                    // dereferences the returned header-count pointer.
                    if (rep.rxReleased) {
                        if (++rep.rxReacquire < kAnimReacquireFrames)
                            return g_hkCreateAnimCmds.unsafe_call<uintptr_t>(a1, a2, a3);
                        _InterlockedExchange(&rep.rxReleased, 0);
                        rep.rxReacquire = 0;
                    }
                    return hdr;                                    // replayed; skip original
                }
            }
            // else: writer lapped mid-copy -> the copy may be torn -> fall through to HOLD LAST-GOOD.
            else _InterlockedIncrement(&g_rsTorn[rxSlot]);
        }
        // No fresh list replayed this frame: DecideAnimBase (anim-base.hpp) picks the base.
        //  - Co-op enemy copy (ownRig): its OWN animation, never a held or bind pose (an enemy is a
        //    real NPC here, its native animation is always valid).
        //  -: a cross-rig copy, or any copy before its first accepted list: the engine's own
        //    animation instead of the bind pose (the online A-pose). ApplyRxPose still writes the
        //    mapped pose over it after post-anim; unmapped joints keep the native values.
        // HOLD LAST-GOOD (ND's underrun rule): re-emit the last cleanly-replayed list rather than a
        // bind pose. Holding the previous pose for one frame is invisible; the bind-pose snap was the
        // flicker. Only BEFORE the very first packet (no last-good yet) do we fall to the bind pose.
        //
        // BUT BOUNDED. Holding is correct for lost packets and catastrophic for a dead stream: with
        // no age check this branch rendered the same pose for the rest of the match. The ladder:
        //   age <  kAnimStaleMs -> hold (invisible for ordinary loss, degraded past ~250 ms but
        //                          still better than a snap)
        //   age >= kAnimStaleMs -> RELEASE: fall through to the engine's own CreateAnimCmds so the
        //                          NPC plays its native idle. Position is still replicated by
        //                          ApplyRemote, so it stays put rather than wandering off.
        //   ...AND the slot itself is gone. While the owner is still sending STATE packets the
        //   anim stream is merely stuttering, and releasing would hand the puppet to its native
        //   anim-state machine (which npc-set-script-mode does NOT stop) -- it would start
        //   idling and looking around mid-match. Hold last-good however long that takes; only a
        //   really dead slot gets released.
        const long stampMs = rep.rxStampMs;
        const long ageMs = g_nowMs - stampMs;
        const bool alive = SlotStreamAlive(rxSlot);
        const long lastLen = rep.rxLastLen;
        const AnimBaseAction act = DecideAnimBase(false, rep.ownRig != 0, crossRig,
                                                  stampMs, ageMs, alive, lastLen > 0 ? static_cast<size_t>(lastLen) : 0);
        if (act == AnimBaseAction::Native) {
            if (!rep.ownRig && IsAnimRelease(stampMs, ageMs, alive)) {
                if (!rep.rxReleased) {
                    _InterlockedExchange(&rep.rxReleased, 1);
                    rep.rxReacquire = 0;
                    TO1_LOG("[anim] slot%d RELEASED to native anims (no accepted list for %ldms)\n",
                            rxSlot, ageMs);
                }
                _InterlockedIncrement(&g_rsNative[rxSlot]);
            } else {
                if (rep.ownRig) _InterlockedIncrement(&g_rsNative[rxSlot]);
            }
            // Run the ENGINE's own CreateAnimCmds and return at once: NOT `return 0` (the caller
            // dereferences the returned header-count pointer), and a puppet slot never reaches the
            // sender capture below.
            return g_hkCreateAnimCmds.unsafe_call<uintptr_t>(a1, a2, a3);
        }
        if (act == AnimBaseAction::Replay) {
            _InterlockedIncrement(&g_rsHold[rxSlot]);
            uintptr_t hdr = ReplayOntoNpc(a1, a2, a3, rep.rxLast, (int)lastLen, rxSlot);
            if (hdr) return hdr;
        }
        // Bind: same rig, a list was accepted but none was ever replayed (or the held replay just
        // failed). Visibly nothing rather than quietly doing something else.
        if (uintptr_t hdr = EmitBindPoseList(a3)) return hdr;
        // Only if we cannot even write the command buffer do we defer to the engine.
    }

    // RECEIVER: a partner's backpack prop replays that partner's backpack list; anything else -> its own (engine) list.
    if (a1) for (int s = 0; s < kMaxNetPlayers; ++s) {
        if (!g_rxBp[s].ac.Owns(live)) continue;
        if (const uintptr_t hdr = ReplayRemoteBp(g_rxBp[s], a2, a3)) {
            g_rxBp[s].cmdOk.store(1, std::memory_order_relaxed);   // the exact list runs, no pose fallback
            _InterlockedIncrement(&g_rxBp[s].ok);
            return hdr;
        }
        g_rxBp[s].cmdOk.store(0, std::memory_order_relaxed);       // hk_Case5 may write the streamed pose instead
        return g_hkCreateAnimCmds.unsafe_call<uintptr_t>(a1, a2, a3);
    }

    // SENDER: run the original, then snapshot the local player's inner list.
    const bool isLocal = OwnsAndCounts(g_localAC, live, kMaxNetPlayers);
    const bool isEnemySrc = g_enemyCapAC.Owns(live);       // co-op: the enemy being streamed
    if (isLocal) {
        // the player's own ArtItemSkeleton, for skeleton-matched feather masks on replay
        g_localSkel = Rd<uintptr_t>(a2);
    }
    if (isEnemySrc) g_enemyCapSkel = Rd<uintptr_t>(a2);
    const bool isLocalBp = g_localBpAC.Owns(live);         // our backpack, while it is off
    uint32_t cursorIn = (isLocal || isEnemySrc || isLocalBp) ? Rd<uint32_t>(a3 + 12) : 0;
    uintptr_t r = g_hkCreateAnimCmds.unsafe_call<uintptr_t>(a1, a2, a3);
    if (isLocalBp) CaptureBpList(a3, cursorIn, Rd<uint32_t>(a3 + 12));
    if (isLocal)
        CaptureLocalList(a3, cursorIn, Rd<uint32_t>(a3 + 12));
    else if (isEnemySrc)
        CaptureLocalList(a3, cursorIn, Rd<uint32_t>(a3 + 12), &g_txEnemy);
    return r;
}

static SafetyHookInline g_hkPostAnim;
static std::atomic<bool> g_PostAnimReady{ false };
// ---- Pose streaming (executions / grabs): the local player's finished pose is kept here every
// frame (anim thread) for the game thread to send while an execution runs; a partner's received
// pose is written onto their copy after post-anim while it is fresh. Seqlocked both ways.
struct PoseBuf {
    std::atomic<uint32_t> gen{ 0 };
    int   count = 0;
    float t0[3] = {};
    float q[kCoopPoseJoints][4] = {};
    long  stampMs = 0;
    uint32_t skelId = 0;    // local pose: the skeleton the joint selection was taken on
    bool  mapped = false;   // local pose: q[i] is selection joint i (else joints 0..count-1)
};
struct RxPose2 {                       // the two newest poses, for interpolation between updates
    std::atomic<uint32_t> gen{ 0 };
    int   count = 0;
    float t0[4][3] = {};               // [2] before the older, [3] after the newer (the partner's body only: posemap::CurveWeights)
    float q[4][kCoopPoseJoints][4] = {};
    long  span[3] = {};                // ms [2]..[0], [0]..[1], [1]..[3]; 0 = that neighbour is not there
    long  stamp[2] = {};               // [0] older, [1] newer (g_nowMs)
    bool  havePrev = false;
    int   countPrev = 0;               // joints in [0] (the count can change between updates)
    uint32_t skelId = 0;               // the sender's skeleton (a CoopPoseMap names its joints)
    uint8_t  flags = 0;                // kCoopPoseFlag*
};
static PoseBuf g_localPose;
static RxPose2 g_rxPose[kMaxNetPlayers];
// game thread publishes the clock fraction beside a new pair under its
// generation, then advances only this atomic while that same pair remains live.
static std::atomic<float> g_playerPairAlpha[kMaxNetPlayers]{};
static volatile long g_poseApplied[kMaxNetPlayers];
static volatile long g_poseAppliedMs[kMaxNetPlayers];   // g_nowMs of the last frame a streamed pose was written onto the copy

// ---- chunked TRS reads ----------------------------------------------------------------------------
// A TRS joint is 48 bytes: scale +0, rotation +16, translation +32. One guarded copy reads 16 joints (768 B)
// instead of one SafeRW per quat. A chunk that faults (a small rig's array ending at a page edge, c-lev-1) is
// read again one quat (+16, 16 B) at a time, so exactly the quats the old per-joint reads reached are read.
// Writes are unchanged: only the 16-byte quat (+16) and 12-byte t0 (+32) of a joint, never a whole chunk.
constexpr int kTrsChunk = 16;
// joints [first, first + count) (count <= kTrsChunk) into out; the number read from first on (after a faulting
// chunk only out[i].q is filled)
static int ReadTrsChunk(uintptr_t arr, int first, int count, TrsJoint* out)
{
    if (SafeRW(arr + 48ull * first, out, sizeof(TrsJoint) * count, false)) return count;
    for (int i = 0; i < count; ++i)
        if (!SafeRW(arr + 48ull * (first + i) + 16, out[i].q, sizeof out[i].q, false)) return i;
    return count;
}
// take(j, quat) for joints 0, 1, ... until it returns false, a read fails or lim is reached; returns joints taken
template<class F> static int ScanTrsQuats(uintptr_t arr, int lim, F&& take)
{
    TrsJoint buf[kTrsChunk];
    for (int base = 0; base < lim; base += kTrsChunk) {
        const int want = (std::min)(kTrsChunk, lim - base);
        const int got = ReadTrsChunk(arr, base, want, buf);
        for (int i = 0; i < got; ++i) if (!take(base + i, buf[i].q)) return base + i;
        if (got < want) return base + got;
    }
    return lim;
}

static int LiveSegmentLimit(uintptr_t fg, int capacity = kCoopPoseJoints)
{
    const auto hier = San(fg) ? Rd<uintptr_t>(fg + 0x30) : 0;
    if (!San(hier)) return 0;
    const auto off = Rd<uint32_t>(hier + 0x2C);
    if (!off || off >= 0x1000000u) return 0;
    return posemap::PoseSegmentLimit(Rd<uint16_t>(hier + off + 0x12), Rd<uint16_t>(hier + 0x12), capacity);
}

static int ReadPose(uintptr_t arr, uintptr_t fg, float (*q)[4], float* t0)
{
    const int limit = LiveSegmentLimit(fg);
    if (!limit) return 0;
    const int n = ScanTrsQuats(arr, limit, [q](int j, const float* v) {
        const float len2 = v[0] * v[0] + v[1] * v[1] + v[2] * v[2] + v[3] * v[3];
        if (!(len2 > 0.9f && len2 < 1.1f)) return false;
        memcpy(q[j], v, 4 * sizeof(float));
        return true;
    });
    if (!SafeRW(arr + 32, t0, 3 * sizeof(float), false)) t0[0] = t0[1] = t0[2] = 0.0f;
    return n;
}

bool NetGetLocalPose(int* count, float* t0, float (*q)[4], uint32_t* skelId, bool* mapped)
{
    for (int t = 0; t < 3; ++t) {
        const uint32_t g0 = g_localPose.gen.load(std::memory_order_acquire);
        if (g0 & 1u) continue;
        const int n = g_localPose.count;
        if (n <= 0 || n > kCoopPoseJoints || g_nowMs - g_localPose.stampMs > 250) return false;   // no frame lately: nothing to send
        memcpy(q, g_localPose.q, sizeof(float) * 4 * n);
        memcpy(t0, g_localPose.t0, sizeof g_localPose.t0);
        const uint32_t sk = g_localPose.skelId; const bool mp = g_localPose.mapped;
        std::atomic_thread_fence(std::memory_order_acquire);
        if (g_localPose.gen.load(std::memory_order_relaxed) == g0) { *count = n; *skelId = sk; *mapped = mp; return true; }
    }
    return false;
}

// was NetSetRemotePose (stamped with the arrival time); now fed by TickPosePlayout with send-time stamps
// the pose after it when it has arrived (nextMs after this one, 0 = not yet)
static void PushRxPose(int slot, int count, const float* t0, const float (*q)[4], uint32_t skelId, uint8_t flags, long stamp1, long stamp0, float alpha,
                       const float* nextT0, const float (*nextQ)[4], long nextMs)
{
    if (slot < 0 || slot >= kMaxNetPlayers || count <= 0 || count > kCoopPoseJoints) return;
    RxPose2& b = g_rxPose[slot];
    // interpolate only between two poses of the same joint layout, and not across a gap
    const bool cont = b.count > 0 && b.skelId == skelId && ((b.flags ^ flags) & kCoopPoseFlagMapped) == 0 && g_nowMs - b.stamp[1] < 500;
    b.gen.fetch_add(1, std::memory_order_acq_rel);           // odd: writing
    b.span[0] = cont && b.havePrev && b.countPrev == b.count && b.count == count ? b.span[1] : 0;
    if (b.span[0]) {                                         // older -> before
        memcpy(b.q[2], b.q[0], sizeof(float) * 4 * count);
        memcpy(b.t0[2], b.t0[0], sizeof b.t0[2]);
    }
    b.span[1] = stamp1 - stamp0;
    b.span[2] = nextMs;
    if (nextMs) {
        memcpy(b.q[3], nextQ, sizeof(float) * 4 * count);
        memcpy(b.t0[3], nextT0, sizeof b.t0[3]);
    }
    b.havePrev = cont;
    if (cont) {                                              // newer -> older
        memcpy(b.q[0], b.q[1], sizeof(float) * 4 * b.count);
        memcpy(b.t0[0], b.t0[1], sizeof b.t0[0]);
        b.countPrev = b.count;
    }
    b.count = count;
    memcpy(b.q[1], q, sizeof(float) * 4 * count);
    memcpy(b.t0[1], t0, sizeof b.t0[1]);
    b.stamp[0] = stamp0;                                     // stamps remain for freshness checks
    g_playerPairAlpha[slot].store(alpha, std::memory_order_relaxed);
    b.stamp[1] = stamp1;
    b.skelId = skelId;
    b.flags = flags;
    b.gen.fetch_add(1, std::memory_order_release);           // even: done
}

// playout buffer for the partner's streamed pose and root. The interpolation used the ARRIVAL time (g_nowMs)
// and the last arrival gap as its span, so network jitter and the sender's frame-quantized 30 Hz cadence reached the
// copy as snaps (early packet) and holds (late packet), and the root came from other packets (State, 60 Hz) on another
// clock. Now each CoopPose carries its send time and the sender's root; up to kPosePending wait here and a per-slot
// play clock adapts its cushion to local frame time. Game thread only.
constexpr int kPosePending = posemap::kPosePending;
struct PosePending {
    uint32_t sendMs = 0;
    int      count = 0;
    uint32_t skelId = 0;
    uint8_t  flags = 0;
    bool     hasRoot = false;
    float    t0[3] = {}, rootPos[3] = {}, rootRot[4] = {};
    float    q[kCoopPoseJoints][4] = {};
};
struct PosePlayout : posemap::PoseQueue<kPosePending> {
    PosePending s[kPosePending];            // ring, first indexes the oldest sample
    bool     clock = false, upper = false;  // play clock running / g_rxPose holds a promoted pair
    bool     teleport = false;              // current pair crosses a native relocation
    float    alpha = 1.0f;                  // shared with the body and finger jobs
    double   emaFrameMs = 0.0;
    double   playMs = 0.0;                  // in the SENDER's ms
    uint32_t newestMs = 0, lowerMs = 0, upperMs = 0;
    long     lastTickMs = 0, lastRxMs = 0, lastPromoteMs = 0;
    bool     rootOk[2] = {};                // root of the promoted pair: [0] at lowerMs, [1] at upperMs
    float    rootPos[2][3] = {}, rootRot[2][4] = {};
};
static PosePlayout g_posePlay[kMaxNetPlayers];
// who moves a slot's play clock on for the next frame. The tick runs late in frame N and what it placed is shown in frame N+1,
// so the copy moved by the time between two ticks while everything around it moved by the frame's own step (up to several ms apart: the
// body jittered against the world at any frame rate). The tick arms the slot, the copy's root update in frame N+1 takes it (NetStepRemoteRoot);
// a frame without one (paused, asleep, ragdoll, execution) is moved on by the next tick as before.
enum : int { kStepIdle, kStepArmed, kStepBusy, kStepDone };
static std::atomic<int> g_poseStep[kMaxNetPlayers]{};
static bool g_poseStepped[kMaxNetPlayers]{};     // game thread: the frame before this tick was stepped by its root update
static double EngineFrameMs()                    // NdFrameState +0x14 / +0x18, set at the start of every frame (exe+139B9F0)
{
    const auto* fs = static_cast<const char*>(::engine::GetEngineComponent(1));
    return fs ? posemap::FrameStepMs(*reinterpret_cast<const float*>(fs + 0x14), *reinterpret_cast<const float*>(fs + 0x18)) : 0.0;
}
static double g_frameClockMs = 0.0;              // game thread
uint32_t NetFrameClockMs() { return static_cast<uint32_t>(static_cast<uint64_t>(g_frameClockMs)); }
static void ResetPosePlayout(PosePlayout& p) { p.first = p.n = 0; p.clock = p.upper = false; p.rootOk[0] = p.rootOk[1] = false; }
// how the partner's copy moved on THIS PC, per 10 s (2-PC: "rubberbanding" on the host, and no line said
// whether the copy's root was smooth there). Game thread only (playout tick + NetGetRemoteRoot).
struct RootMotionStats {
    long  stream = 0, state = 0, flips = 0, holds = 0, resets = 0, snaps = 0, pops = 0, stepped = 0;
    long  poses = 0, curved = 0;                 // poses shown, and those whose next one was already here
    long  guns = 0, shots = 0;                   // lists of moving gun parts shown, shots that left them to the copy's own gun
    float maxStep = 0.0f;
    bool  have = false, lastStream = false;
    float lastPos[3] = {};
    long  lastMs = 0, nextNoteMs = 0;
    uint32_t snapUpper = 0;                      // a teleport pair is current for several frames: count it once
};
static RootMotionStats g_rootMotion[kMaxNetPlayers];
static void NoteRootSource(int slot, bool stream)
{
    RootMotionStats& m = g_rootMotion[slot];
    ++(stream ? m.stream : m.state);
    if ((m.stream + m.state) > 1 && stream != m.lastStream) ++m.flips;
    m.lastStream = stream;
    if (!stream) m.have = false;                 // the next streamed root starts a fresh step history
}

void NetSetRemotePose(int slot, int count, const float* t0, const float (*q)[4], uint32_t skelId, uint8_t flags,
                      uint32_t sendMs, const float* rootPos, const float* rootRot)
{
    if (slot < 0 || slot >= kMaxNetPlayers || count <= 0 || count > kCoopPoseJoints) return;
    PosePlayout& p = g_posePlay[slot];
    if (p.clock || p.n) {
        if (!posemap::PoseNewer(sendMs, p.newestMs)) return;
        if (g_nowMs - p.lastRxMs > 1000 || sendMs < p.newestMs) { // gap or forward wrap
            // a 2-PC check line (pauses / loading hitches only): the copy held the partner's last pose meanwhile
            if (g_nowMs - p.lastRxMs > 1500)
                TO1_LOG("[partner] no movement data for %.1f s (pause, loading or a network gap) - it is back\n", (g_nowMs - p.lastRxMs) / 1000.0);
            ResetPosePlayout(p);
        }
    }
    p.lastRxMs = g_nowMs;
    PosePending& s = p.s[p.Append()];
    s.sendMs = sendMs;
    s.count = count;
    s.skelId = skelId;
    s.flags = flags;
    memcpy(s.t0, t0, sizeof s.t0);
    memcpy(s.q, q, sizeof(float) * 4 * count);
    s.hasRoot = rootPos && rootRot;
    if (s.hasRoot) { memcpy(s.rootPos, rootPos, sizeof s.rootPos); memcpy(s.rootRot, rootRot, sizeof s.rootRot); }
    p.newestMs = sendMs;
}

// One slot's play clock `stepMs` on; every sample it reached goes into g_rxPose with stamps that make BlendAlpha walk
// exactly the send-time gap of the pair (split out of NetTickPosePlayout; 0 = only take what has arrived)
static void StepPosePlayout(int slot, PosePlayout& p, double delay, double stepMs)
{
        if (stepMs > 0.0) {
            if (static_cast<double>(p.newestMs) - delay - p.playMs > 250.0) ++g_rootMotion[slot].resets;   // ChasePlayClock jumps
            p.playMs = posemap::ChasePlayClock(p.playMs, static_cast<double>(p.newestMs), delay, stepMs);
        }
        bool promoted = false;
        while (p.n > 0) {
            const PosePending& s = p.s[p.first];
            const uint32_t lower = p.upper ? p.upperMs : s.sendMs;
            if (p.playMs < static_cast<double>(lower)) break;   // the current pair still holds the clock
            const long stamp1 = g_nowMs - static_cast<long>(p.playMs - static_cast<double>(lower));   // g_nowMs when the clock was at lower
            p.rootOk[0] = p.rootOk[1];
            memcpy(p.rootPos[0], p.rootPos[1], sizeof p.rootPos[0]);
            memcpy(p.rootRot[0], p.rootRot[1], sizeof p.rootRot[0]);
            p.rootOk[1] = s.hasRoot;
            memcpy(p.rootPos[1], s.rootPos, sizeof p.rootPos[1]);
            memcpy(p.rootRot[1], s.rootRot, sizeof p.rootRot[1]);
            p.lowerMs = lower;
            p.upperMs = s.sendMs;
            p.upper = true;
            p.teleport = false;
            if (p.rootOk[0] && p.rootOk[1]) {
                const float dx = p.rootPos[1][0] - p.rootPos[0][0], dy = p.rootPos[1][1] - p.rootPos[0][1], dz = p.rootPos[1][2] - p.rootPos[0][2];
                p.teleport = posemap::RootPairIsTeleport(dx*dx + dy*dy + dz*dz, p.upperMs - p.lowerMs);
            }
            p.alpha = posemap::PlayerPairAlpha(p.playMs, p.lowerMs, p.upperMs, p.teleport);
            const PosePending& next = p.s[(p.first + 1) % kPosePending];
            const bool curve = p.n > 1 && !p.teleport && next.count == s.count && next.skelId == s.skelId && !((next.flags ^ s.flags) & kCoopPoseFlagMapped);
            PushRxPose(slot, s.count, s.t0, s.q, s.skelId, s.flags, stamp1, stamp1 - static_cast<long>(s.sendMs - lower), p.alpha,
                next.t0, next.q, curve ? static_cast<long>(next.sendMs - s.sendMs) : 0);
            ++g_rootMotion[slot].poses;
            if (curve) ++g_rootMotion[slot].curved;
            promoted = true;
            p.lastPromoteMs = g_nowMs;
            p.Pop();
        }
        if (p.upper && !promoted && p.alpha < 1.0f) {
            p.alpha = posemap::PlayerPairAlpha(p.playMs, p.lowerMs, p.upperMs, p.teleport);
            g_playerPairAlpha[slot].store(p.alpha, std::memory_order_relaxed);
        }
        if (stepMs > 0.0 && p.n == 0 && p.playMs >= static_cast<double>(p.newestMs) && g_nowMs - p.lastRxMs < 1000) ++g_rootMotion[slot].holds;   // starved (pose + root hold)
}

// Once per frame after session::Update
void NetTickPosePlayout()
{
    for (int slot = 0; slot < kMaxNetPlayers; ++slot) {
        PosePlayout& p = g_posePlay[slot];
        const long dt = g_nowMs - p.lastTickMs;
        if (p.lastTickMs) p.emaFrameMs = posemap::PoseFrameMs(p.emaFrameMs, dt);
        p.lastTickMs = g_nowMs;
        const double delay = posemap::PoseDelayMs(p.emaFrameMs);
        const bool stepped = p.clock && g_poseStepped[slot];   // its root update already did this frame
        if (stepped) ++g_rootMotion[slot].stepped;
        if (!p.clock) {
            if (!p.n) continue;
            p.playMs = static_cast<double>(p.newestMs) - delay;
            p.clock = true;
        }
        else if (!stepped) StepPosePlayout(slot, p, delay, static_cast<double>(posemap::PoseStepMs(dt)));
        StepPosePlayout(slot, p, delay, 0.0);
        {   // one motion line per minute while this PC places a copy of the partner (1-2 frame holds included)
            RootMotionStats& m = g_rootMotion[slot];
            if (g_nowMs - m.nextNoteMs >= 0) {
                m.nextNoteMs = g_nowMs + 60000;
                if (m.stream + m.state > 0)
                    TO1_LOG("[partner] last minute: placed on %ld frames by the pose stream, %ld by the position stream (%ld switches) | waited %ld frames for data, "
                        "%ld clock jumps, %ld teleports, %ld jumps (biggest step %.2f m) | %ld frames in step with the world, %ld of %ld poses joined smoothly "
                        "| gun parts moved %ld times, %ld shots\n",
                        m.stream, m.state, m.flips, m.holds, m.resets, m.snaps, m.pops, m.maxStep, m.stepped, m.curved, m.poses, m.guns, m.shots);
                m.stream = m.state = m.flips = m.holds = m.resets = m.snaps = m.pops = m.stepped = m.poses = m.curved = m.guns = m.shots = 0;
                m.maxStep = 0.0f;
            }
        }
    }
}

// split out of NetGetRemoteRoot. The root the play clock is at now.
static void PosePairRoot(const PosePlayout& p, float* pos, float* rot)
{
    const int lo = p.rootOk[0] ? 0 : 1;
    const float a = lo == 0 ? p.alpha : 1.0f;
    for (int k = 0; k < 3; ++k) pos[k] = p.rootPos[lo][k] + (p.rootPos[1][k] - p.rootPos[lo][k]) * a;
    posemap::NlerpShortest(p.rootRot[lo], p.rootRot[1], a, rot);
}

bool NetStepRemoteRoot(int slot, float* frame)
{
    int armed = kStepArmed;
    if (slot < 0 || slot >= kMaxNetPlayers || !g_poseStep[slot].compare_exchange_strong(armed, kStepBusy, std::memory_order_acq_rel)) return false;
    PosePlayout& p = g_posePlay[slot];
    const float* const at = g_rootMotion[slot].lastPos;
    const float dx = frame[0] - at[0], dy = frame[1] - at[1], dz = frame[2] - at[2];
    const double ms = EngineFrameMs();
    // only a copy that still stands where the tick put it: not one being eased between time bases, moved by an execution or riding something
    const bool ours = ms > 0.0 && p.clock && p.rootOk[1] && dx * dx + dy * dy + dz * dz < 0.01f * 0.01f;
    if (ours) {
        StepPosePlayout(slot, p, posemap::PoseDelayMs(p.emaFrameMs), (std::min)(ms, 250.0));
        PosePairRoot(p, frame, frame + 4);
    }
    g_poseStep[slot].store(ours ? kStepDone : kStepIdle, std::memory_order_release);
    return ours;
}

bool NetGetRemoteRoot(int slot, float* pos, float* rot)
{
    if (slot < 0 || slot >= kMaxNetPlayers) return false;
    const PosePlayout& p = g_posePlay[slot];
    // only while the streamed pose drives the copy and the stream is live (in No Return that is every rig)
    if (!p.upper || !p.rootOk[1] || !posemap::PoseRootLive(s_replay[slot].npcAC.Id(),
            g_poseAppliedId[slot].load(std::memory_order_acquire), g_nowMs - g_poseAppliedMs[slot], g_nowMs - p.lastPromoteMs)) {
        NoteRootSource(slot, false);   // ApplyRemote falls back to the state root this frame
        return false;
    }
    NoteRootSource(slot, true);
    const bool snap = p.teleport;
    float pairSpeed = 0.0f;
    if (!snap && p.rootOk[0] && p.upperMs != p.lowerMs) {
        const float dx = p.rootPos[1][0] - p.rootPos[0][0], dy = p.rootPos[1][1] - p.rootPos[0][1], dz = p.rootPos[1][2] - p.rootPos[0][2];
        pairSpeed = std::sqrt(dx*dx + dy*dy + dz*dz) * 1000.0f / static_cast<float>(p.upperMs - p.lowerMs);
    }
    PosePairRoot(p, pos, rot);
    {   // the step this frame vs the motion the pair itself carries
        RootMotionStats& m = g_rootMotion[slot];
        const long dtMs = g_poseStepped[slot] ? static_cast<long>(EngineFrameMs()) : g_nowMs - m.lastMs;   // the step it was moved by
        if (snap) { if (p.upperMs != m.snapUpper) ++m.snaps; m.snapUpper = p.upperMs; }
        else if (m.have && dtMs > 0 && dtMs <= 250) {
            const float sx = pos[0] - m.lastPos[0], sy = pos[1] - m.lastPos[1], sz = pos[2] - m.lastPos[2];
            const float step = std::sqrt(sx * sx + sy * sy + sz * sz);
            if (step > m.maxStep) m.maxStep = step;
            if (posemap::RootStepIsPop(step, pairSpeed, dtMs)) ++m.pops;
        }
        memcpy(m.lastPos, pos, sizeof m.lastPos);
        m.lastMs = g_nowMs;
        m.have = !snap;
    }
    g_poseStep[slot].store(kStepArmed, std::memory_order_release);   // from here to the next tick the root update may step it
    return true;
}

// ---- joint names ------------------------------------------------------------------------
// exe+1444290(pAnimControl*) -> joint count, exe+14442A0(pAnimControl*, index) -> joint name (retail 1.6.0).
// GAME THREAD ONLY -- never from the anim / post-anim job. Both run inside __try, behind a version check, an exact
// prologue check and pointer checks; anything that fails turns the whole feature off (one log line), never a crash.
// retail 1.6.0 (PE timestamp 0x687DF976), through guarded reads
static bool IsExe160()
{
    const uint32_t lfanew = Rd<uint32_t>(g_base + 0x3C);
    return g_base && Rd<uint16_t>(g_base) == 0x5A4D && lfanew > 0 && lfanew < 0x1000 && Rd<uint32_t>(g_base + lfanew + 8) == 0x687DF976u;
}
static bool NamesApiOk()
{
    static int s_ok = -1;
    if (s_ok >= 0) return s_ok == 1;
    static const uint8_t kCount[15] = { 0x48,0x8B,0x49,0x18,0x33,0xD2,0x48,0x8B,0x49,0x30,0xE9,0xB1,0xE0,0xF0,0xFF };
    static const uint8_t kName[15] = { 0x48,0x89,0x5C,0x24,0x08,0x57,0x48,0x83,0xEC,0x20,0x48,0x8B,0xD9,0x8B,0xFA };
    auto sigAt = [](uint32_t rva, const uint8_t* sig) {
        uint8_t b[15];
        return SafeRW(g_base + rva, b, sizeof b, false) && memcmp(b, sig, sizeof b) == 0;
    };
    const bool ok = IsExe160() && sigAt(0x1444290, kCount) && sigAt(0x14442A0, kName);
    s_ok = ok ? 1 : 0;
    to1log::Hook("joint names", ok);
    return ok;
}
static int CallJointCount(uintptr_t ac)
{
    using Fn = uint16_t(__fastcall*)(uintptr_t);
    __try { return reinterpret_cast<Fn>(g_base + 0x1444290)(ac); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
static const char* CallJointName(uintptr_t ac, uint32_t j)
{
    using Fn = const char*(__fastcall*)(uintptr_t, uint32_t);
    __try { return reinterpret_cast<Fn>(g_base + 0x14442A0)(ac, j); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
struct RigCtx { uintptr_t fg = 0, skel = 0; uint32_t skelId = 0; };
// ac -> fgAnimData ([ac+0x18]) -> ArtItemSkeleton ([fg+0x28], skeleton id at +0x34); every link checked first
static bool ReadRigCtx(uintptr_t ac, RigCtx& c)
{
    if (!San(ac)) return false;
    c.fg = Rd<uintptr_t>(ac + 0x18);
    if (!San(c.fg) || !San(Rd<uintptr_t>(c.fg + 0x30))) return false;
    c.skel = Rd<uintptr_t>(c.fg + 0x28);
    if (!San(c.skel) || !San(Rd<uintptr_t>(c.skel + 0x68))) return false;
    c.skelId = Rd<uint32_t>(c.skel + SKEL_SKELID);
    return c.skelId != 0;
}
// the rig's bind-pose joint-0 height. hier = [skel+0x50], bind block = hier + u32[hier+0x20], joint 0's
// 48-byte JointParams (scale +0, quat +16, trans +32) -> trans.y at +0x24 (probe 3, every link proven in
// 1.6.0). Guarded reads only; 0 = unreadable or not a plausible height. Game thread.
static float ReadBindRootY(uintptr_t skel)
{
    const uintptr_t hier = Rd<uintptr_t>(skel + SKEL_HIERARCHY);
    if (!San(hier)) return 0.0f;
    const uint32_t bindOff = Rd<uint32_t>(hier + 0x20);
    if (!bindOff || bindOff >= 0x1000000u || !San(hier + bindOff + 0x24)) return 0.0f;
    const float y = Rd<float>(hier + bindOff + 0x24);
    return posemap::BindRootYOk(y) ? y : 0.0f;
}
// how many joints of a TRS array ([fgAnimData+0xE0]) the engine actually evaluates: the contiguous run of
// unit quaternions from joint 0. The rig's joint count is larger (Manny 304 joints, 109 live; c-lev-1 ~93 live) --
// past the run is another structure, so nothing may be read as a joint or written there.
constexpr int kLiveScanMax = 512;
// out (when given, >= maxJoints quats) receives the live run's quats from the same chunked read
static int CountLiveTrsJoints(uintptr_t arr, int maxJoints, float (*out)[4] = nullptr)
{
    const int lim = (std::min)(maxJoints, posemap::kMaxJoints);
    return ScanTrsQuats(arr, lim, [out](int j, const float* v) {
        if (!IsUnitQuat(v)) return false;
        if (out) memcpy(out[j], v, 4 * sizeof(float));
        return true;
    });
}
// the sender's live joint count, published by CaptureLocalPose (post-anim thread) as (skelId << 32) | joints
static std::atomic<uint64_t> g_localLive{ 0 };
static int JointTotal(uintptr_t ac)
{
    const int n = CallJointCount(ac);
    return (n > 0 && n <= posemap::kMaxJoints) ? n : 0;
}
struct JointNames {                    // game-thread scratch (~150 KB, static)
    int         total = 0;
    char        buf[posemap::kMaxJoints][64];
    const char* name[posemap::kMaxJoints];
    uint64_t    sid[posemap::kMaxJoints];
};
static JointNames g_jn;
// joint-name hash -> name for every rig this PC has read (game thread, at most 4096 names),
// so the receiver can name a sender's unmapped joints when it has seen that rig (else the hash).
static std::unordered_map<uint64_t, std::string> g_jointNameDict;
static void ReadJointNames(uintptr_t ac, int total)
{
    g_jn.total = total;
    for (int j = 0; j < total; ++j) {
        if (CopyJointName(CallJointName(ac, static_cast<uint32_t>(j)), g_jn.buf[j], sizeof g_jn.buf[j])) {
            g_jn.name[j] = g_jn.buf[j];
            g_jn.sid[j] = ToStringId64(g_jn.buf[j]);
            if (g_jointNameDict.size() < 4096) g_jointNameDict.try_emplace(g_jn.sid[j], g_jn.buf[j]);
        } else { g_jn.name[j] = nullptr; g_jn.sid[j] = 0; }
    }
}

// ---- segment 1 (the 38 finger joints on retail Ellie / Abby) --------------------------------------------
// hier = [fg+0x30], segment table at hier + u32[hier+0x2C], 0x20 bytes per segment (base joint u16 +0x00, animated
// count u16 +0x12): the layout read on both rigs. Game thread, guarded reads.
constexpr int kSeg1Max = 64;
static bool ReadSeg1(const RigCtx& c, uint16_t& base1, uint16_t& anim1)
{
    base1 = anim1 = 0;
    const uintptr_t hier = Rd<uintptr_t>(c.fg + 0x30);
    if (!San(hier) || Rd<uint8_t>(hier + 0x16) < 2) return false;
    const uint32_t segOff = Rd<uint32_t>(hier + 0x2C);
    if (segOff == 0 || segOff >= 0x1000000u) return false;
    const uintptr_t seg1 = hier + segOff + 0x20;
    base1 = Rd<uint16_t>(seg1 + 0x00);
    anim1 = Rd<uint16_t>(seg1 + 0x12);
    return anim1 > 0 && anim1 <= kSeg1Max && base1 + anim1 <= posemap::kMaxJoints;
}
// segment 1's names into g_jn[dstOffset ..] (after segment 0's) from the skeleton's name table ([skel+0x68], 16 bytes
// per joint, name pointer at +8) -- no engine call. Caller keeps dstOffset + anim1 <= kMaxJoints.
static void ReadSeg1Names(const RigCtx& c, uint16_t base1, uint16_t anim1, int dstOffset)
{
    const uintptr_t nameTable = Rd<uintptr_t>(c.skel + 0x68);
    for (int j = 0; j < anim1; ++j) {
        const int d = dstOffset + j;
        const char* src = San(nameTable) ? reinterpret_cast<const char*>(Rd<uintptr_t>(nameTable + 16ull * (base1 + j) + 8)) : nullptr;
        if (src && CopyJointName(src, g_jn.buf[d], sizeof g_jn.buf[d])) {
            g_jn.name[d] = g_jn.buf[d];
            g_jn.sid[d] = ToStringId64(g_jn.buf[d]);
            if (g_jointNameDict.size() < 4096) g_jointNameDict.try_emplace(g_jn.sid[d], g_jn.buf[d]);
        } else { g_jn.name[d] = nullptr; g_jn.sid[d] = 0; }
    }
}

// ---- enemy rigs for cross-variant combat / victim poses (game thread) --------------------------------------
static coop::EnemyRigTable g_enemyRigs;
static std::unordered_map<uint32_t, uint16_t> g_enemySkelSeen;    // skelId -> segment-0 animated joints (read once)
struct EnemyRigRead {
    uint32_t skelId = 0;
    int      total = 0, seg0Anim = 0;
    float    bindRootY = 0.0f;
    uint64_t sids[kCoopPoseJoints] = {};
};
// obj -> AnimControl -> fg -> hierarchy: segment 0's animated count (the layout), names 0 .. seg0Anim-1 from
// [skel+0x68] (16 B per joint, name pointer +8), bind root height. Guarded reads only, no engine call.
static bool ReadEnemyRig(uintptr_t obj, EnemyRigRead& r)
{
    r = EnemyRigRead{};
    RigCtx c;
    if (!San(obj) || !ReadRigCtx(Rd<uintptr_t>(obj + GO_ANIMCONTROL), c)) return false;
    r.skelId = c.skelId;
    const uintptr_t hier = Rd<uintptr_t>(c.fg + 0x30);
    if (!San(hier)) return false;
    const uint32_t segOff = Rd<uint32_t>(hier + 0x2C);
    if (segOff == 0 || segOff >= 0x1000000u) return false;
    r.total = Rd<uint16_t>(hier + 0x12);
    r.seg0Anim = Rd<uint16_t>(hier + segOff + 0x12);
    if (r.seg0Anim <= 0 || r.seg0Anim > kCoopPoseJoints) return false;
    const uintptr_t nameTable = Rd<uintptr_t>(c.skel + 0x68);
    char nm[64];
    for (int j = 0; j < r.seg0Anim; ++j)
        if (CopyJointName(reinterpret_cast<const char*>(Rd<uintptr_t>(nameTable + 16ull * j + 8)), nm, sizeof nm)) {
            r.sids[j] = ToStringId64(nm);
            if (g_jointNameDict.size() < 4096) g_jointNameDict.try_emplace(r.sids[j], nm);
        }
    r.bindRootY = ReadBindRootY(c.skel);
    return true;
}
bool NetLearnEnemyRig(uintptr_t obj, uint32_t* outSkelId, int* outSeg0Anim)
{
    if (outSkelId) *outSkelId = 0;
    if (outSeg0Anim) *outSeg0Anim = 0;
    RigCtx c;
    if (!San(obj) || !ReadRigCtx(Rd<uintptr_t>(obj + GO_ANIMCONTROL), c)) return false;
    if (outSkelId) *outSkelId = c.skelId;
    if (const auto it = g_enemySkelSeen.find(c.skelId); it != g_enemySkelSeen.end()) {
        if (outSeg0Anim) *outSeg0Anim = it->second;
        return false;
    }
    static EnemyRigRead r;
    if (!ReadEnemyRig(obj, r)) return false;                   // not ready yet: tried again on the next call
    if (g_enemySkelSeen.size() < 256) g_enemySkelSeen.emplace(r.skelId, static_cast<uint16_t>(r.seg0Anim));
    if (outSeg0Anim) *outSeg0Anim = r.seg0Anim;
    const bool added = g_enemyRigs.Learn(r.skelId, r.seg0Anim, r.sids, r.bindRootY);
    return added;
}
// once per (sender rig, copy rig): how the names matched
static void LogCombatPoseMap(const coop::CombatPoseMap& m)
{
    static std::unordered_set<uint64_t> s_done;
    if (!m.srcSkelId || s_done.size() >= 64 || !s_done.insert((static_cast<uint64_t>(m.srcSkelId) << 32) | m.dstSkelId).second) return;
    const coop::EnemyRig* src = g_enemyRigs.Find(m.srcCount);
    char un[512] = "";
    int len = 0, shown = 0, total = 0;
    for (int i = 0; i < m.srcCount; ++i) {
        if (m.srcToDst[i] >= 0) continue;
        ++total;
        if (shown >= 8 || len > static_cast<int>(sizeof un) - 72) continue;
        const uint64_t sid = src ? src->sids[i] : 0;
        const auto it = sid ? g_jointNameDict.find(sid) : g_jointNameDict.end();
        len += snprintf(un + len, sizeof un - len, "%s%d:%s", shown ? " " : "", i, it != g_jointNameDict.end() ? it->second.c_str() : "?");
        ++shown;
    }
    if (m.matchedCount < m.srcCount) TO1_LOG("[enemies] rig %08X shown on %08X: %d of %d joints fit (%s), without [%s%s]\n",
        m.srcSkelId, m.dstSkelId, m.matchedCount, m.srcCount, coop::CombatPoseModeName(m.mode), un, total > shown ? " ..." : "");
}
// game thread: the map for a pose of rxN joints onto this copy, rebuilt only when (pid, copy skeleton, rxN, table) changes
struct EnemyPoseMapCache { uint32_t pid = 0, skelId = 0, ver = 0; uintptr_t ac = 0; int count = 0; bool valid = false; };
static bool PlanEnemyPoseMap(EnemyPoseMapCache& cache, uintptr_t ac, uint32_t pid, uintptr_t obj, int rxN, coop::CombatPoseMap& out)
{
    RigCtx c;
    const uint32_t skel = ReadRigCtx(ac, c) ? c.skelId : 0;
    if (cache.valid && (pid ? cache.pid == pid : cache.ac == ac) && cache.skelId == skel && cache.count == rxN
        && cache.ver == g_enemyRigs.version) return false;      // unchanged
    static EnemyRigRead dst;
    const bool ok = ReadEnemyRig(obj, dst);
    coop::PlanCombatPoseMap(g_enemyRigs, rxN, ok ? dst.skelId : skel, ok ? dst.seg0Anim : 0, ok ? dst.sids : nullptr,
        ok ? dst.bindRootY : 0.0f, out);
    LogCombatPoseMap(out);
    cache = EnemyPoseMapCache{ pid, skel, g_enemyRigs.version, ac, rxN, true };
    return true;
}
// worker thread, inside the pose snapshot: the map fields the write needs
struct MapView { uint8_t mode = coop::CombatPoseMap::Reject; int srcCount = 0, maxDst = -1, dstT0 = -1; float yScale = 1.0f; };
static void ViewMap(const coop::CombatPoseMap& m, int n, MapView& v, int16_t* dst)
{
    v.mode = m.mode; v.srcCount = m.srcCount; v.maxDst = m.maxDstJoint; v.dstT0 = m.dstT0Joint; v.yScale = m.rootYScale;
    if (v.mode == coop::CombatPoseMap::Mapped && n > 0 && n <= kCoopPoseJoints) memcpy(dst, m.srcToDst, sizeof(int16_t) * n);
}
// worker thread: write a mapped pose (each joint only within the copy's verified run, t0 onto the mapped root)
static void WriteMappedPose(uintptr_t arr, int n, float (*q)[4], float* t0, const MapView& v, const int16_t* dst)
{
    for (int i = 0; i < n; ++i) {
        const int d = dst[i];
        if (d >= 0 && d <= v.maxDst) SafeRW(arr + 48ull * d + 16, q[i], 16, true);
    }
    if (v.dstT0 >= 0 && v.dstT0 <= v.maxDst) {
        t0[1] *= v.yScale;
        SafeRW(arr + 48ull * v.dstT0 + 32, t0, 12, true);
    }
}

// retail 1.6.0 (Ghidra): player+0x2F58 PlayerBackpackAnimCtrl*; ctrl+0x190 u8 isAnimBackpackActive;
// ctrl+0x198 handle slot (object at slot+8), ctrl+0x1A0 u32 ProcessId (== [bp+0x94]); player+0x1B0 mesh component
// (+0x8 entries, stride 0x390: sid +0x28, visible byte +0x384; +0x14 u32 count). Guarded reads only.
constexpr int kMaxMeshScan = 64;
static uintptr_t ResolveBp(uintptr_t ctrl)
{
    const uintptr_t slot = Rd<uintptr_t>(ctrl + 0x198);
    const uint32_t pid = Rd<uint32_t>(ctrl + 0x1A0);
    const uintptr_t bp = (San(slot) && pid) ? Rd<uintptr_t>(slot + 8) : 0;
    return (San(bp) && Rd<uint32_t>(bp + 0x94) == pid) ? bp : 0;
}

// ---- synced backpack take-off (game-thread half) ------------------------------------------------------------
// retail 1.6.0 MeshComponent visibility: each walks [mc+8] (stride 0x390) up to [mc+0x14], sets / clears the layer bits of
// the visible byte +0x384 (+0x386 when alt) of the matching sub-mesh(es), then refreshes it. mask -1 = every layer.
static constexpr uint32_t RVA_HIDE_SUBMESH = 0x1482A30, RVA_SHOW_SUBMESH = 0x1488380, RVA_HIDE_ALL_MESHES = 0x1482880,
                          RVA_SHOW_ALL_MESHES = 0x14881C0;
using SubMeshFn = void(__fastcall*)(uintptr_t mc, uint64_t sid, int mask, uint8_t alt);
using HideAllFn = void(__fastcall*)(uintptr_t mc, int mask, uint8_t alt);
using ShowAllFn = void(__fastcall*)(uintptr_t mc, int mask, uint8_t alt, uint64_t subMeshBits);   // bit i = sub-mesh i (i mod 32)
static bool MeshFnsOk()
{
    static int s_ok = -1;
    if (s_ok >= 0) return s_ok == 1;
    static const uint8_t kSub[16] = { 0x48,0x89,0x5C,0x24,0x10,0x48,0x89,0x6C,0x24,0x18,0x56,0x57,0x41,0x56,0x48,0x83 };
    static const uint8_t kAll[16] = { 0x48,0x89,0x5C,0x24,0x08,0x48,0x89,0x6C,0x24,0x10,0x48,0x89,0x74,0x24,0x18,0x57 };
    auto sigAt = [](uint32_t rva, const uint8_t* sig) {
        uint8_t b[16];
        return SafeRW(g_base + rva, b, sizeof b, false) && memcmp(b, sig, sizeof b) == 0;
    };
    const bool ok = IsExe160() && sigAt(RVA_HIDE_SUBMESH, kSub) && sigAt(RVA_SHOW_SUBMESH, kSub) && sigAt(RVA_HIDE_ALL_MESHES, kAll)
                    && sigAt(RVA_SHOW_ALL_MESHES, kAll);
    s_ok = ok ? 1 : 0;
    to1log::Hook("backpack meshes", ok);
    return ok;
}
// obj's MeshComponent when it has an entry array and a sane count, else 0
static uintptr_t MeshComp(uintptr_t obj, int* count)
{
    const uintptr_t mc = San(obj) ? Rd<uintptr_t>(obj + 0x1B0) : 0;
    const int n = (San(mc) && San(Rd<uintptr_t>(mc + 8))) ? static_cast<int>(Rd<uint32_t>(mc + 0x14)) : 0;
    if (count) *count = n;
    return (n > 0 && n <= 1024) ? mc : 0;
}
bool NetSetCharacterBackpackMeshVisible(uintptr_t charObj, uint64_t preferredMeshSid, bool visible, uint64_t* inoutTrackedSid)
{
    int n = 0;
    const uintptr_t mc = MeshComp(charObj, &n);
    if (!mc || !MeshFnsOk()) return false;
    uint64_t want = (visible && inoutTrackedSid && *inoutTrackedSid) ? *inoutTrackedSid : preferredMeshSid;
    if (want == ~0ull) want = 0;
    const uintptr_t arr = Rd<uintptr_t>(mc + 8);
    uint64_t pick = 0, byName = 0, byKnown = 0;
    for (int i = 0; i < (std::min)(n, kMaxMeshScan); ++i) {
        const uint64_t sid = Rd<uint64_t>(arr + 0x390ull * i + 0x28);
        if (!sid) continue;
        if (want && sid == want) { pick = sid; break; }
        if (!byName) {
            char nm[96] = "";
            if (const char* raw = NdGameSdk::Sidbase::StringIdToStringInternal(sid)) CopyJointName(raw, nm, sizeof nm);
            if (posemap::ContainsI(nm, "backpack")) byName = sid;
        }
        if (!byKnown && coop::backpack::IsKnownBackpackMeshSid(sid)) byKnown = sid;
    }
    if (!pick) pick = byName ? byName : byKnown;
    if (!pick) return false;
    reinterpret_cast<SubMeshFn>(g_base + (visible ? RVA_SHOW_SUBMESH : RVA_HIDE_SUBMESH))(mc, pick, -1, 0);
    // its loose straps / zips are objects of their own in the NPC's parts list (exe+1E23E10): the game hides and shows them with the bag (exe+AFF010)
    const uintptr_t list = Rd<uintptr_t>(charObj + 0x3020), parts = Rd<uintptr_t>(list + 0xA8);
    for (uint32_t i = 0, c = (std::min)(Rd<uint32_t>(list + 0xA0), 64u); i < c; ++i) {
        const uintptr_t e = parts + 0x28ull * i, part = Rd<uintptr_t>(Rd<uintptr_t>(e + 8) + 8);
        char nm[96] = "";
        CopyJointName(reinterpret_cast<const char*>(Rd<uintptr_t>(Rd<uintptr_t>(e + 0x20) + 0x20)), nm, sizeof nm);
        if (part && Rd<uint32_t>(part + 0x94) == Rd<uint32_t>(e + 0x10) && (std::strstr(nm, "backpack-strap") || std::strstr(nm, "backpack-zip")))
            NetSetAllMeshesVisible(part, visible);
    }
    if (inoutTrackedSid) *inoutTrackedSid = visible ? 0 : pick;
    return true;
}
bool NetSetAllMeshesVisible(uintptr_t obj, bool visible, uint32_t* inoutShownBits)
{
    int n = 0;
    const uintptr_t mc = MeshComp(obj, &n);
    if (!mc || !MeshFnsOk()) return false;
    if (visible) {
        const uint32_t bits = (inoutShownBits && *inoutShownBits) ? *inoutShownBits : 0xFFFFFFFFu;
        reinterpret_cast<ShowAllFn>(g_base + RVA_SHOW_ALL_MESHES)(mc, -1, 0, bits);
        return true;
    }
    if (inoutShownBits) {
        const uintptr_t arr = Rd<uintptr_t>(mc + 8);
        uint32_t bits = 0;
        for (int i = 0; i < (std::min)(n, 32); ++i) if (Rd<uint8_t>(arr + 0x390ull * i + 0x384)) bits |= 1u << i;
        *inoutShownBits = bits;
    }
    reinterpret_cast<HideAllFn>(g_base + RVA_HIDE_ALL_MESHES)(mc, -1, 0);
    return true;
}
int NetSubMeshShown(uintptr_t obj, uint64_t meshSid)
{
    int n = 0, shown = -1;
    bool any = false;
    const uintptr_t mc = MeshComp(obj, &n);
    if (!mc || !meshSid) return -1;
    const uintptr_t arr = Rd<uintptr_t>(mc + 8);
    for (int i = 0; i < (std::min)(n, kMaxMeshScan); ++i) {
        const bool up = Rd<uint8_t>(arr + 0x390ull * i + 0x384) != 0;
        any |= up;
        if (Rd<uint64_t>(arr + 0x390ull * i + 0x28) == meshSid) shown = up;
    }
    return any ? shown : -1;
}
void NetSetSubMeshShown(uintptr_t obj, uint64_t meshSid, bool shown)
{
    // -1 = nothing: a body hidden as a whole (photo mode) must not get one floating part
    if (NetSubMeshShown(obj, meshSid) == (shown ? 0 : 1) && MeshFnsOk())
        reinterpret_cast<SubMeshFn>(g_base + (shown ? RVA_SHOW_SUBMESH : RVA_HIDE_SUBMESH))(Rd<uintptr_t>(obj + 0x1B0), meshSid, -1, 0);
}
// the same per-sub-mesh "shown" byte NetSetAllMeshesVisible records before hiding
bool NetGetMeshShownBits(uintptr_t obj, uint32_t* outBits, int* outCount)
{
    *outBits = 0;
    *outCount = 0;
    int n = 0;
    const uintptr_t mc = MeshComp(obj, &n);
    if (!mc) return false;
    const uintptr_t arr = Rd<uintptr_t>(mc + 8);
    for (int i = 0; i < (std::min)(n, 32); ++i) if (Rd<uint8_t>(arr + 0x390ull * i + 0x384)) *outBits |= 1u << i;
    *outCount = n;
    return true;
}
bool NetGetObjectAnimInfo(uintptr_t obj, uintptr_t* outAC, uint32_t* outSkelId, int* outMeshCount)
{
    *outAC = 0; *outSkelId = 0; *outMeshCount = 0;
    if (!San(obj)) return false;
    const uintptr_t ac = Rd<uintptr_t>(obj + GO_ANIMCONTROL);
    RigCtx c;
    if (ReadRigCtx(ac, c)) { *outAC = ac; *outSkelId = c.skelId; }
    MeshComp(obj, outMeshCount);
    return *outAC != 0;
}
bool NetReadLocalBackpack(bool* outActive, uint32_t* outSkelId, float outPos[3], float outRot[4], uint32_t* outCmds, int* outCmdCount,
                          uint64_t* outLookSid)
{
    *outActive = false; *outSkelId = 0; *outCmdCount = 0;
    if (outLookSid) *outLookSid = 0;
    const uintptr_t player = ENTITY::DOES_EXIST(SID("player")) ? static_cast<uintptr_t>(DcManager::LookupObject(SID("player"))) : 0;
    const uintptr_t ctrl = San(player) ? Rd<uintptr_t>(player + 0x2F58) : 0;
    if (!San(ctrl)) { g_localBpAC = 0; return false; }
    if (outLookSid) {   // the look the engine gave our bag (exe+AFD7F0: default / skeleton / skin swap maps)
        if (const uintptr_t lbp = ResolveBp(ctrl)) *outLookSid = Rd<uint64_t>(lbp + 0x180);   // get-object-look exe+D45DF6
    }
    const uintptr_t bp = Rd<uint8_t>(ctrl + 0x190) ? ResolveBp(ctrl) : 0;
    const bool placed = bp && SafeRW(bp + 0x130, outPos, 3 * sizeof(float), false) && SafeRW(bp + 0x140, outRot, 4 * sizeof(float), false);
    const uintptr_t ac = placed ? Rd<uintptr_t>(bp + GO_ANIMCONTROL) : 0;
    RigCtx c;
    const bool rig = ReadRigCtx(ac, c);
    g_localBpAC = rig ? ac : 0;   // the hook captures its list only while it is off
    g_localBpObj.store(bp, std::memory_order_relaxed);
    g_localBpFg.store(placed ? Rd<uintptr_t>(bp + 0x1C0) : 0, std::memory_order_relaxed);
    *outActive = placed;
    if (!placed) {   // worn -- its skeleton still names the prop look (the partner pre-spawns the prop before the first take-off)
        RigCtx w;
        if (const uintptr_t wbp = ResolveBp(ctrl); wbp && ReadRigCtx(Rd<uintptr_t>(wbp + GO_ANIMCONTROL), w)) *outSkelId = w.skelId;
        return true;
    }
    if (!rig) return true;
    *outSkelId = c.skelId;
    for (int t = 0; t < 3; ++t) {
        const uint32_t g0 = g_txBpGen.load(std::memory_order_acquire);
        if (g0 & 1u) continue;
        const int n = g_txBpN;
        const long stamp = g_txBpStampMs;
        memcpy(outCmds, g_txBpCmd, sizeof g_txBpCmd);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (g_txBpGen.load(std::memory_order_relaxed) != g0) continue;
        if (n > 0 && n <= kCoopBackpackCmds && g_nowMs - stamp <= 500) *outCmdCount = n;   // not a list left from the last time
        break;
    }
    return true;
}
void NetStopLocalBackpack()
{
    g_localBpAC = 0;
    g_localBpObj.store(0, std::memory_order_relaxed);
    g_localBpFg.store(0, std::memory_order_relaxed);
}
uintptr_t NetLocalBackpackObj() { return g_localBpObj.load(std::memory_order_relaxed); }
void NetSetRemoteBackpackFg(int slot, uintptr_t fg)
{
    if (slot >= 0 && slot < kMaxNetPlayers) g_rxBp[slot].fg.store(San(fg) ? fg : 0, std::memory_order_relaxed);
}
bool NetReadLocalBackpackPose(int seg, CoopBackpackPosePayload* out, int* outLen)
{
    *outLen = 0;
    if (seg < 0 || seg >= kBpPoseSegs) return false;
    const BpPoseBuf& b = g_txBpPose[seg];
    static float q[kBpPoseJoints][4];                       // game thread only
    for (int t = 0; t < 3; ++t) {
        const uint32_t g0 = b.gen.load(std::memory_order_acquire);
        if (g0 & 1u) continue;
        const uint32_t skel = b.skel;
        const int n = b.count;
        const long stamp = b.stampMs;
        float t0[3];
        memcpy(t0, b.t0, sizeof t0);
        if (n > 0 && n <= kBpPoseJoints) memcpy(q, b.q, sizeof(float) * 4 * n);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (b.gen.load(std::memory_order_relaxed) != g0) continue;   // a writer lapped the copy
        if (!skel || n <= 0 || n > kBpPoseJoints || g_nowMs - stamp > 250) return false;
        out->bpSkelId = skel;
        out->seg = static_cast<uint8_t>(seg);
        out->count = static_cast<uint8_t>(n);
        memcpy(out->t0, t0, sizeof t0);
        for (int j = 0; j < n; ++j) out->q[j] = PackPoseQuat(q[j]);
        *outLen = static_cast<int>(offsetof(CoopBackpackPosePayload, q) + sizeof(uint32_t) * n);
        return true;
    }
    return false;
}
void NetSetRemoteBackpackPose(int slot, int seg, uint32_t skelId, int count, const float t0[3], const float (*q)[4])
{
    if (slot < 0 || slot >= kMaxNetPlayers || seg < 0 || seg >= kBpPoseSegs || count <= 0 || count > kBpPoseJoints) return;
    BpPoseBuf& b = g_rxBpPose[slot][seg];
    b.gen.fetch_add(1, std::memory_order_acq_rel);         // odd: writing
    b.skel = skelId;
    b.count = count;
    memcpy(b.t0, t0, sizeof b.t0);
    memcpy(b.q, q, sizeof(float) * 4 * count);
    b.stampMs = g_nowMs;
    b.gen.fetch_add(1, std::memory_order_release);         // even: done
}
void NetSetRemoteBackpackAnim(int slot, uintptr_t bpAC, uint32_t skelId, const uint32_t* cmds, int cmdCount)
{
    if (slot < 0 || slot >= kMaxNetPlayers) return;
    RxBackpack& r = g_rxBp[slot];
    if (!San(bpAC) || !cmds || cmdCount <= 0 || cmdCount > kCoopBackpackCmds) { r.ac = 0; return; }
    r.gen.fetch_add(1, std::memory_order_acq_rel);         // odd: writing
    r.skel = skelId;
    r.n = cmdCount;
    r.stampMs = g_nowMs;
    memcpy(r.cmd, cmds, sizeof(uint32_t) * cmdCount);
    r.gen.fetch_add(1, std::memory_order_release);         // even: done
    r.ac = bpAC;
}
void NetClearRemoteBackpackAnim(int slot)
{
    if (slot < 0 || slot >= kMaxNetPlayers) return;
    g_rxBp[slot].ac = 0;
    g_rxBp[slot].fg.store(0, std::memory_order_relaxed);
    g_rxBp[slot].propPid.store(0, std::memory_order_relaxed);                       // may sleep again
    g_rxBpActiveMask.fetch_and(~(1u << slot), std::memory_order_relaxed);
    g_rxBp[slot].cmdOk.store(0, std::memory_order_relaxed);
    for (auto& seg : g_rxBpPose[slot]) {
        seg.gen.fetch_add(1, std::memory_order_acq_rel);
        seg.count = 0;
        seg.stampMs = 0;
        seg.skel = 0;
        seg.gen.fetch_add(1, std::memory_order_release);
    }
}
bool NetHasBackpackReplayed(int slot)
{
    // the streamed pose carries the root translation too, so it places the bag like a replayed list
    return slot >= 0 && slot < kMaxNetPlayers && (g_rxBp[slot].ok > 0 || g_rxBp[slot].posed > 0);
}
void NetForgetBackpackReplay(int slot)
{
    if (slot < 0 || slot >= kMaxNetPlayers) return;
    _InterlockedExchange(&g_rxBp[slot].ok, 0);
    _InterlockedExchange(&g_rxBp[slot].posed, 0);
}

// ---- the moving parts of a gun (gun-pose.hpp) -----------------------------------------------------
// hk_Case5 copies out which joints of our gun stand away from rest, and writes the partner's list onto the same gun here.
// An object is known by its FgAnimData AND its ProcessId (the engine hands the FgAnimData of a dead object to a new one).
struct GunObj { std::atomic<uintptr_t> fg{ 0 }; std::atomic<uint32_t> pid{ 0 }; };
struct GunTx : GunObj {                                     // hk_Case5 (worker) writes, the game thread reads
    std::atomic<uint32_t> gen{ 0 };
    uint32_t ofPid = 0, skel = 0;
    int      n = 0;                                         // > kGunJoints = too many, j is not complete
    CoopGunJoint j[kGunJoints]{};
};
struct GunRx : GunObj {                                     // the game thread writes, hk_Case5 reads
    std::atomic<uint32_t> gen{ 0 };
    uint32_t skel = 0;
    int      n = -1;                                        // -1 = nothing to show
    CoopGunJoint j[kGunJoints]{};
    std::atomic<long>     ownUntil{ 0 }, awakeUntil{ 0 };   // g_nowMs: the copy's own shot plays / the gun may not fall asleep
    std::atomic<int>      drawn{ 0 };                       // joints of the list hk_Case5 wrote last
    std::atomic<uint32_t> otherSkel{ 0 };                   // the gun here has another skeleton
    gunpose::Receiver rx;                                   // game thread
};
static GunTx g_gunTx[kGunKinds];
static GunRx g_gunRx[kMaxNetPlayers][kGunKinds];
static std::atomic<uint32_t> g_gunOn{ 0 };                  // bit kind = ours is watched, bit 3 + slot * 3 + kind = that slot's gun is here
static_assert(kGunKinds * (kMaxNetPlayers + 1) <= 32);
constexpr long kGunMs = 250;                                // awake after the last change
constexpr long kGunShotMs = 450;                            // the copy's own shot: slides are shut after 170-330 ms, and the lists come up to 120 ms late
static void SetGunObj(GunObj& g, int bit, uintptr_t obj)
{
    const uintptr_t fg = obj ? Rd<uintptr_t>(obj + 0x1C0) : 0;
    const uint32_t pid = San(fg) ? Rd<uint32_t>(obj + 0x94) : 0;
    g.pid.store(pid, std::memory_order_relaxed);
    g.fg.store(pid ? fg : 0, std::memory_order_relaxed);
    if (pid) g_gunOn.fetch_or(1u << bit, std::memory_order_relaxed);
    else g_gunOn.fetch_and(~(1u << bit), std::memory_order_relaxed);
}
static void WakeObject(uintptr_t obj);
int NetReadLocalGun(int kind, uintptr_t obj, CoopGunPosePayload* out)
{
    static uint32_t s_since[kGunKinds];
    GunTx& g = g_gunTx[kind];
    const uint32_t before = g.pid.load(std::memory_order_relaxed);
    SetGunObj(g, kind, obj);
    const uint32_t pid = g.pid.load(std::memory_order_relaxed);
    if (pid != before) {                                   // in the hand again: what it showed the last time is old, and asleep it never tells
        s_since[kind] = g.gen.load(std::memory_order_relaxed);
        if (pid) WakeObject(obj);
    }
    for (int t = 0; pid && t < 3; ++t) {
        const uint32_t g0 = g.gen.load(std::memory_order_acquire);
        if (g0 & 1u) continue;
        const uint32_t ofPid = g.ofPid, skel = g.skel;
        const int n = g.n;
        if (n <= kGunJoints) memcpy(out->j, g.j, sizeof(CoopGunJoint) * n);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (g.gen.load(std::memory_order_relaxed) != g0) continue;   // a writer lapped the copy
        if (ofPid != pid || g0 == s_since[kind]) return -1;
        out->skelId = skel;
        out->count = static_cast<uint8_t>((std::min)(n, kGunJoints));
        return n;
    }
    return -1;
}
bool NetAddRemoteGun(int slot, const uint8_t* data, size_t size)
{
    CoopGunPosePayload p{};
    memcpy(&p, data, (std::min)(size, sizeof p));
    if (slot < 0 || slot >= kMaxNetPlayers || !gunpose::Valid(p, size)) return false;
    g_gunRx[slot][p.kind].rx.Add(p);
    return true;
}
void NetShowRemoteGun(int slot, int kind, uintptr_t obj, uint64_t id)
{
    if (slot < 0 || slot >= kMaxNetPlayers) return;
    GunRx& g = g_gunRx[slot][kind];
    const PosePlayout& play = g_posePlay[slot];
    const CoopGunPosePayload& cur = g.rx.cur;
    const uint32_t before = g.pid.load(std::memory_order_relaxed);
    const bool changed = g.rx.Step(play.clock, play.playMs);
    SetGunObj(g, kGunKinds * (slot + 1) + kind, obj);
    const uint32_t pid = g.pid.load(std::memory_order_relaxed);
    const bool use = pid && g.rx.have && cur.id == id;
    if (changed || use != (g.n >= 0)) {                    // this thread is the only writer of n
        g.gen.fetch_add(1, std::memory_order_acq_rel);     // odd: writing
        g.skel = cur.skelId;
        g.n = use ? cur.count : -1;
        memcpy(g.j, cur.j, sizeof(CoopGunJoint) * cur.count);
        g.gen.fetch_add(1, std::memory_order_release);     // even: done
        if (use) { g.awakeUntil.store((std::max)(g.awakeUntil.load(std::memory_order_relaxed), g_nowMs + kGunMs), std::memory_order_relaxed); ++g_rootMotion[slot].guns; }
    }
    if (!use) return;
    if (pid != before) {                                   // made again: it hasn't fired, and takes the list at once
        g.ownUntil.store(g_nowMs, std::memory_order_relaxed);
        g.awakeUntil.store(g_nowMs + kGunMs, std::memory_order_relaxed);
    }
    if (g.awakeUntil.load(std::memory_order_relaxed) - g_nowMs > 0) WakeObject(obj);      // asleep it keeps the picture it was last drawn with
    static std::unordered_set<uint64_t> s_said;                                          // once per gun and kind
    if (const int n = g.drawn.load(std::memory_order_relaxed); n && n == cur.count && s_said.insert(id + kind).second)
        TO1_LOG("[gun] the partner's %016llX (%d): %d parts follow\n", static_cast<unsigned long long>(id), kind, n);
    if (const uint32_t here = g.otherSkel.exchange(0, std::memory_order_relaxed); here && s_said.insert(~id - kind).second)
        TO1_LOG("[gun] the partner's %016llX (%d) not used: skeleton %08X here, %08X there\n", static_cast<unsigned long long>(id), kind, here, cur.skelId);
}
void NetNoteRemoteShot(int slot)
{
    if (slot < 0 || slot >= kMaxNetPlayers) return;
    GunRx& g = g_gunRx[slot][0];
    g.ownUntil.store(g_nowMs + kGunShotMs, std::memory_order_relaxed);
    g.awakeUntil.store(g_nowMs + kGunShotMs + kGunMs, std::memory_order_relaxed);   // past the shot, or it falls asleep on "slide shut" after the last round
    ++g_rootMotion[slot].shots;
}

// ---- SENDER: which joints go on the wire ----------------------------------------------------------
// Built on the game thread whenever the local rig changes; hk_PostAnim reads it through a seqlock.
static posemap::Selection g_selMaster;                        // game thread
static uint32_t g_selVersion = 0;
static int g_selRigTotal = 0;                                  // the rig's joint count the selection was built for
struct SelPub { std::atomic<uint32_t> gen{ 0 }; posemap::Selection s; };
static SelPub g_selPub;

void NetTickPoseSelection()
{
    if (!g_animSyncEnabled || !g_localAC || !NamesApiOk()) return;
    // g_localAC can outlive its object across a load (Character Select -> Hideout crashed in ReadRigCtx).
    // Only the player object that exists right now, and only when it still owns that AnimControl.
    if (!ENTITY::DOES_EXIST(SID("player"))) return;
    const uintptr_t obj = static_cast<uintptr_t>(DcManager::LookupObject(SID("player")));
    const uintptr_t liveAC = San(obj) ? Rd<uintptr_t>(obj + GO_ANIMCONTROL) : 0;
    if (!San(liveAC) || liveAC != g_localAC) return;
    RigCtx c;
    if (!ReadRigCtx(liveAC, c)) return;
    const int total = JointTotal(liveAC);
    if (!total) return;
    // select only from the joints the engine evaluates (CaptureLocalPose measures them every frame)
    const uint64_t live = g_localLive.load(std::memory_order_acquire);
    if (static_cast<uint32_t>(live >> 32) != c.skelId) return;
    const int liveJoints = static_cast<int>(static_cast<uint32_t>(live));
    if (liveJoints < 16) return;
    const int effTotal = (std::min)(total, liveJoints);
    // rebuilt on a new rig, or when more joints come alive than the table was built from (never shrinks: churn-free)
    if (g_selMaster.selectedCount && g_selMaster.srcSkelId == c.skelId && g_selRigTotal == total
        && effTotal <= static_cast<int>(g_selMaster.seg0Count)) return;      // segment 0 only
    ReadJointNames(liveAC, effTotal);
    // segment 1 (fingers) after segment 0's live joints
    uint16_t base1 = 0, anim1 = 0;
    const bool seg1 = ReadSeg1(c, base1, anim1) && effTotal + anim1 <= posemap::kMaxJoints;
    if (seg1) ReadSeg1Names(c, base1, anim1, effTotal);
    posemap::Selection sel;
    posemap::BuildSelection(g_jn.name, effTotal + (seg1 ? anim1 : 0), c.skelId, sel);
    sel.seg0Count = static_cast<uint16_t>(effTotal);
    sel.srcBindRootY = ReadBindRootY(c.skel);
    g_selMaster = sel;
    g_selRigTotal = total;
    ++g_selVersion;
    g_selPub.gen.fetch_add(1, std::memory_order_acq_rel);
    g_selPub.s = sel;
    g_selPub.gen.fetch_add(1, std::memory_order_release);
}
bool NetGetPoseSelection(uint32_t* skelId, uint16_t* count, uint16_t* t0Pos, uint64_t* sids, uint32_t* version, float* bindRootY)
{
    if (!g_selMaster.selectedCount) return false;
    *skelId = g_selMaster.srcSkelId; *count = g_selMaster.selectedCount; *t0Pos = g_selMaster.t0SelectedPos; *version = g_selVersion;
    *bindRootY = g_selMaster.srcBindRootY;
    memcpy(sids, g_selMaster.srcJointSid, sizeof(uint64_t) * g_selMaster.selectedCount);
    return true;
}
// any thread: the published selection, cached per thread (null = none yet)
static const posemap::Selection* ReadSelPub()
{
    thread_local uint32_t tlGen = 0;
    thread_local posemap::Selection tl;
    for (int t = 0; t < 3; ++t) {
        const uint32_t g = g_selPub.gen.load(std::memory_order_acquire);
        if (g & 1u) continue;
        if (g == tlGen) return tl.selectedCount ? &tl : nullptr;
        tl = g_selPub.s;
        std::atomic_thread_fence(std::memory_order_acquire);
        if (g_selPub.gen.load(std::memory_order_relaxed) == g) { tlGen = g; return tl.selectedCount ? &tl : nullptr; }
    }
    return tl.selectedCount ? &tl : nullptr;
}

// ---- RECEIVER: the sender's joint names, and our map of them onto each puppet ---------------------
struct RemoteMapInfo { bool valid = false; uint32_t skelId = 0; uint16_t count = 0, t0Pos = 0; uint32_t ver = 0; float bindRootY = 0; uint64_t sids[kCoopPoseJoints] = {}; uint64_t route = 0; };
static RemoteMapInfo g_remoteMap[kMaxNetPlayers];             // game thread
struct MapPub { std::atomic<uint32_t> gen{ 0 }; posemap::JointMap m; };
static MapPub g_mapPub[kMaxNetPlayers];
static uint32_t g_mapBuiltVer[kMaxNetPlayers], g_mapBuiltPupSkel[kMaxNetPlayers];
static int g_mapBuiltTotal[kMaxNetPlayers];

void NetClearSlotPoses(int slot)
{
    if (slot < 0 || slot >= kMaxNetPlayers) return;
    auto& p = g_posePlay[slot];
    ResetPosePlayout(p);
    g_rootMotion[slot] = {};
    p.newestMs = p.lowerMs = p.upperMs = 0;
    p.playMs = p.emaFrameMs = 0;
    p.lastTickMs = p.lastRxMs = p.lastPromoteMs = 0;
    auto& b = g_rxPose[slot];
    b.gen.fetch_add(1, std::memory_order_acq_rel);
    b.count = b.countPrev = 0;
    b.havePrev = false;
    b.stamp[0] = b.stamp[1] = 0;
    b.skelId = b.flags = 0;
    b.gen.fetch_add(1, std::memory_order_release);
    _InterlockedExchange(&g_poseApplied[slot], 0);
    _InterlockedExchange(&g_poseAppliedMs[slot], 0);
    g_remoteMap[slot] = {};
    g_mapBuiltVer[slot] = g_mapBuiltPupSkel[slot] = 0;
    g_mapBuiltTotal[slot] = 0;
    auto& pub = g_mapPub[slot];
    pub.gen.fetch_add(1, std::memory_order_acq_rel);
    pub.m = {};
    pub.gen.fetch_add(1, std::memory_order_release);
    NetClearRemoteBackpackAnim(slot);
    for (int k = 0; k < kGunKinds; ++k) {
        g_gunRx[slot][k].rx = {};
        NetShowRemoteGun(slot, k, 0, 0);
    }
    auto& bag = g_rxBp[slot];
    bag.gen.fetch_add(1, std::memory_order_acq_rel);
    bag.n = bag.stampMs = 0;
    bag.skel = 0;
    bag.gen.fetch_add(1, std::memory_order_release);
    _InterlockedExchange(&bag.ok, 0);
    _InterlockedExchange(&bag.posed, 0);
}

void NetSetRemotePoseMap(int slot, uint32_t skelId, int count, int t0Pos, const uint64_t* sids, float bindRootY)
{
    if (slot < 0 || slot >= kMaxNetPlayers || count <= 0 || count > kCoopPoseJoints || t0Pos < 0 || t0Pos >= count) return;
    if (!posemap::BindRootYOk(bindRootY)) bindRootY = 0.0f;                 // unknown: t0 stays as sent
    RemoteMapInfo& r = g_remoteMap[slot];
    r.route = net::session::ConnectionGeneration();
    if (r.valid && r.skelId == skelId && r.count == count && r.t0Pos == t0Pos && r.bindRootY == bindRootY
        && memcmp(r.sids, sids, sizeof(uint64_t) * count) == 0) return;   // the 1 s repeat
    r.valid = true; r.skelId = skelId; r.count = static_cast<uint16_t>(count); r.t0Pos = static_cast<uint16_t>(t0Pos);
    r.bindRootY = bindRootY;
    memcpy(r.sids, sids, sizeof(uint64_t) * count);
    ++r.ver;
}
static bool ReadMapPub(int slot, posemap::JointMap& out)      // any thread
{
    MapPub& p = g_mapPub[slot];
    for (int t = 0; t < 3; ++t) {
        const uint32_t g = p.gen.load(std::memory_order_acquire);
        if ((g & 1u) || g == 0) { if (g == 0) return false; continue; }
        out = p.m;
        std::atomic_thread_fence(std::memory_order_acquire);
        if (p.gen.load(std::memory_order_relaxed) == g) return out.srcCount != 0;
    }
    return false;
}
void NetTickPoseMapFor(int s, uint64_t npcSid)
{
    if (!g_animSyncEnabled || s < 0 || s >= kMaxNetPlayers) return;
    static uint64_t s_logged[kMaxNetPlayers] = {};
    static float s_loggedScale[kMaxNetPlayers] = {};
    {
        const RemoteMapInfo& r = g_remoteMap[s];
        const uintptr_t ac = s_replay[s].npcAC;
        if (!r.valid || !San(ac) || s_replay[s].ownRig || !NamesApiOk()) return;
        // npcAC is only a key -- touch it only while that puppet exists and still owns it
        if (!npcSid || !ENTITY::DOES_EXIST(npcSid)) return;
        const uintptr_t liveObj = static_cast<uintptr_t>(DcManager::LookupObject(npcSid));
        const uintptr_t liveAC = San(liveObj) ? Rd<uintptr_t>(liveObj + GO_ANIMCONTROL) : 0;
        if (!San(liveAC) || liveAC != ac) return;
        RigCtx c;
        if (!ReadRigCtx(liveAC, c)) return;
        const int total = JointTotal(liveAC);
        if (!total) return;
        if (g_mapBuiltVer[s] == r.ver && g_mapBuiltPupSkel[s] == c.skelId && g_mapBuiltTotal[s] == total) return;
        ReadJointNames(liveAC, total);
        // the puppet's segment-1 (finger) names after its segment 0; a wire joint mapped at >= total is segment 1
        uint16_t base1 = 0, anim1 = 0;
        const bool seg1 = ReadSeg1(c, base1, anim1) && total + anim1 <= posemap::kMaxJoints;
        if (seg1) ReadSeg1Names(c, base1, anim1, total);
        posemap::JointMap m;
        posemap::BuildJointMap(r.sids, r.count, r.t0Pos, g_jn.sid, total + (seg1 ? anim1 : 0), r.skelId, c.skelId, m);
        posemap::KeepRigTuning(m, g_jn.name);
        m.puppetTotalJoints = static_cast<uint16_t>(total);   // segment 0 only: ApplyRxPose never writes at or past it
        m.puppetSeg1Base = static_cast<uint16_t>(total);
        m.puppetSeg1Count = seg1 ? anim1 : 0;
        m.srcBindRootY = r.bindRootY;                       // the sender's root height onto this rig
        m.dstBindRootY = ReadBindRootY(c.skel);
        m.rootYScale = posemap::ComputeRootYScale(m.srcBindRootY, m.dstBindRootY);
        g_mapPub[s].gen.fetch_add(1, std::memory_order_acq_rel);
        g_mapPub[s].m = m;
        g_mapPub[s].gen.fetch_add(1, std::memory_order_release);
        g_mapBuiltVer[s] = r.ver; g_mapBuiltPupSkel[s] = c.skelId; g_mapBuiltTotal[s] = total;
        const uint64_t key = (static_cast<uint64_t>(r.skelId) << 32) | c.skelId;
        if (s_logged[s] != key || s_loggedScale[s] != m.rootYScale) {
            s_logged[s] = key;
            s_loggedScale[s] = m.rootYScale;
            TO1_LOG("[partner] rig %08X shown on %08X: %d of %d joints fit, height x%.3f\n", r.skelId, c.skelId, m.matchedCount, m.srcCount, m.rootYScale);
        }
    }
}
// the partner's rig gate (NetSetRemoteAnimCmds) drops, before decoding, every player list whose skeleton is not
// its own. Map traffic may pause in menus. Keep each ID until the peer changes
// or a new map replaces it on this connection.
uint32_t NetPartnerRigDiffers()
{
    const uint32_t ours = San(g_localSkel) ? Rd<uint32_t>(g_localSkel + SKEL_SKELID) : 0;
    const uint64_t route = net::session::ConnectionGeneration();
    uint32_t theirs = 0;
    for (const RemoteMapInfo& r : g_remoteMap) {
        if (!posemap::RigKnown(r.valid, r.route, route)) continue;
        if (!ours || r.skelId == ours) return 0;
        theirs = r.skelId;
    }
    return theirs;
}
// the execution victim: captured on the attacker's machine, applied on the partner's.
// Matched by object OR by ProcessId (obj+0x94): heap compaction moves the object, not its id.
static posemap::EnemyCapture g_victimPose;
static std::shared_mutex g_victimGate;
static std::atomic<uintptr_t> g_rxVictimAC{ 0 };
static std::atomic<uint32_t> g_rxVictimPid{ 0 };
static RxPose2 g_rxVictimPose;                                 // was the newest pose only (30 Hz steps)
static coop::CombatPoseMap g_rxVictimMap;                      // published with the pose under g_victimGate
static EnemyPoseMapCache g_rxVictimMapCache;                   // game thread
static volatile long g_victimApplied = 0;
static std::atomic<uintptr_t> g_rxVictimFg{ 0 };               // the copy's FgAnimData ([obj+0x1C0]): hk_Case5 matches it
// combat and victim streams, under their gate: the newest pose in, the one before it kept to blend from
static void PushPosePair(RxPose2& b, bool sameTarget, int count, const float* t0, const float (*q)[4])
{
    b.havePrev = sameTarget && posemap::ValidPoseCount(b.count);
    if (b.havePrev) {                                        // newer -> older
        memcpy(b.q[0], b.q[1], sizeof(float) * 4 * b.count);
        memcpy(b.t0[0], b.t0[1], sizeof b.t0[0]);
        b.stamp[0] = b.stamp[1];
        b.countPrev = b.count;
    }
    b.count = count;
    memcpy(b.q[1], q, sizeof(float) * 4 * count);
    memcpy(b.t0[1], t0, sizeof b.t0[1]);
    b.stamp[1] = g_nowMs;
}
static void BlendPosePair(const RxPose2& b, float alpha, float (*q)[4], float* t0)   // alpha
{
    const int nBlend = b.havePrev ? (std::min)(b.count, b.countPrev) : 0;
    for (int j = 0; j < b.count; ++j) posemap::NlerpShortest(j < nBlend ? b.q[0][j] : b.q[1][j], b.q[1][j], alpha, q[j]);   // same hemisphere
    for (int i = 0; i < 3; ++i) t0[i] = (b.havePrev ? b.t0[0][i] : b.t0[1][i]) * (1.0f - alpha) + b.t0[1][i] * alpha;
}
void NetSetVictimCaptureObj(uintptr_t obj, uint32_t pid) { g_victimPose.Set(obj, pid, false); }
bool NetGetVictimPose(int* count, float* t0, float (*q)[4])
{
    return g_victimPose.Read(count, t0, q, g_nowMs);
}
void NetSetRemoteVictimPose(uintptr_t targetAC, uint32_t pid, uintptr_t targetObj, int count, const float* t0, const float (*q)[4])
{
    if (!targetAC || count <= 0 || count > kCoopPoseJoints) return;
    const uint32_t oldPid = g_rxVictimPid.load(std::memory_order_relaxed);
    const bool sameTarget = (pid || oldPid) ? pid == oldPid : g_rxVictimAC.load(std::memory_order_relaxed) == targetAC;
    static coop::CombatPoseMap s_plan;
    const bool changed = PlanEnemyPoseMap(g_rxVictimMapCache, targetAC, pid, targetObj, count, s_plan);
    std::unique_lock lock(g_victimGate);
    if (changed) g_rxVictimMap = s_plan;
    PushPosePair(g_rxVictimPose, sameTarget, count, t0, q);
    g_rxVictimFg.store(San(targetObj) ? Rd<uintptr_t>(targetObj + 0x1C0) : 0, std::memory_order_release);
    g_rxVictimPid.store(pid, std::memory_order_relaxed);
    g_rxVictimAC.store(targetAC, std::memory_order_release);
}
void NetClearRemoteVictimPose()
{
    std::unique_lock lock(g_victimGate);
    g_rxVictimAC.store(0, std::memory_order_release);
    g_rxVictimPid.store(0, std::memory_order_relaxed);
    g_rxVictimFg.store(0, std::memory_order_release);
}
long NetTakeVictimPoseApplied() { return _InterlockedExchange(&g_victimApplied, 0); }

// ---- combat enemies (host captures up to 4, partner applies them interpolated)
static constexpr int kCombatPoses = 10;  // = enemysync kStreams // 8 -> 10 with it
// Heap compaction preserves the ProcessId at obj+0x94. Use it when available
// so an address reused by a different enemy cannot inherit the old stream.
static posemap::EnemyCapture g_combatPose[kCombatPoses];
static std::shared_mutex g_combatGate[kCombatPoses];
static std::atomic<uintptr_t> g_rxCombatAC[kCombatPoses];
static std::atomic<uint32_t> g_rxCombatPid[kCombatPoses];
static RxPose2 g_rxCombat[kCombatPoses];
static std::atomic<float> g_combatPairAlpha[kCombatPoses]{};  // the play clock's place in the pair, the same the root uses
static coop::CombatPoseMap g_rxCombatMap[kCombatPoses];       // published with the pose under g_combatGate[k]
static EnemyPoseMapCache g_rxCombatMapCache[kCombatPoses];    // game thread
static volatile long g_combatApplied[kCombatPoses];
// under g_combatGate[k]. An enemy that changes sides cut from its own pose to the streamed one (and back) in one frame.
struct CombatFade { long ms = 0; bool on = false, out = false; };
static CombatFade g_rxCombatFade[kCombatPoses];
// the copy's FgAnimData ([obj+0x1C0], refreshed by hk_PostAnim after heap compaction) that hk_Case5 matches, and the
// frames hk_Case5 wrote (also counted in g_combatApplied)
static std::atomic<uintptr_t> g_rxCombatFg[kCombatPoses];
// M3.69 (enemy animations flickered on the joined player's screen): a frame whose pose was NOT
// written shows the copy's own animation for that frame. Why frames were skipped, per stream:
// [0] stale (no update for a while), [1] torn read (update arriving mid-apply), [2] rig check.
static volatile long g_combatSkip[kCombatPoses][3];

void NetSetCombatPoseObj(int k, uintptr_t obj, uint32_t pid, bool keepPose)
{
    if (k >= 0 && k < kCombatPoses) g_combatPose[k].Set(obj, pid, keepPose);
}
bool NetGetCombatPose(int k, int* count, float* t0, float (*q)[4])
{
    return k >= 0 && k < kCombatPoses && g_combatPose[k].Read(count, t0, q, g_nowMs);
}
void NetSetCombatPairAlpha(int k, float alpha) { if (k >= 0 && k < kCombatPoses) g_combatPairAlpha[k].store(alpha, std::memory_order_relaxed); }
void NetSetRemoteCombatPose(int k, uintptr_t targetAC, uint32_t targetPid, uintptr_t targetObj, int count, const float* t0, const float (*q)[4],
                            float alpha)
{
    if (k < 0 || k >= kCombatPoses || !targetAC || count <= 0 || count > kCoopPoseJoints) return;
    const uint32_t oldPid = g_rxCombatPid[k].load(std::memory_order_relaxed);
    const bool sameTarget = (targetPid || oldPid) ? targetPid == oldPid : g_rxCombatAC[k].load(std::memory_order_relaxed) == targetAC;
    static coop::CombatPoseMap s_plan;
    if (!sameTarget) g_rxCombatMapCache[k].valid = false;
    const bool changed = PlanEnemyPoseMap(g_rxCombatMapCache[k], targetAC, targetPid, targetObj, count, s_plan);
    std::unique_lock lock(g_combatGate[k]);
    if (changed) g_rxCombatMap[k] = s_plan;
    PushPosePair(g_rxCombat[k], sameTarget, count, t0, q);
    if (!sameTarget)                                         // not when the held enemy's stream goes over into this one: its own pose isn't on screen
        g_rxCombatFade[k] = { g_nowMs, !targetPid || g_rxVictimPid.load(std::memory_order_relaxed) != targetPid, false };
    NetSetCombatPairAlpha(k, alpha);                         // under the gate: never the old alpha on the new pair
    g_rxCombatFg[k].store(San(targetObj) ? Rd<uintptr_t>(targetObj + 0x1C0) : 0, std::memory_order_release);
    g_rxCombatPid[k].store(targetPid, std::memory_order_relaxed);
    g_rxCombatAC[k].store(targetAC, std::memory_order_release);
}
void NetFadeRemoteCombatPose(int k)
{
    if (k < 0 || k >= kCombatPoses) return;
    std::unique_lock lock(g_combatGate[k]);
    g_rxCombatFade[k] = { g_nowMs, true, true };
}
bool NetCombatPoseFading(int k)
{
    std::shared_lock lock(g_combatGate[k]);
    return g_rxCombatFade[k].out && g_nowMs - g_rxCombatFade[k].ms < posemap::kFadeMs;
}
void NetClearRemoteCombatPose(int k)
{
    if (k < 0 || k >= kCombatPoses) return;
    std::unique_lock lock(g_combatGate[k]);
    g_rxCombatFade[k] = {};
    g_rxCombatAC[k].store(0, std::memory_order_release);
    g_rxCombatPid[k].store(0, std::memory_order_relaxed);
    g_rxCombatFg[k].store(0, std::memory_order_release);
}
long NetTakeCombatPoseApplied(int k) { return (k >= 0 && k < kCombatPoses) ? _InterlockedExchange(&g_combatApplied[k], 0) : 0; }
void NetPeekCombatPoseStats(int k, long* applied, long* rigSkips)
{
    const bool ok = k >= 0 && k < kCombatPoses;
    if (applied) *applied = ok ? g_combatApplied[k] : 0;
    if (rigSkips) *rigSkips = ok ? g_combatSkip[k][2] : 0;
}
void NetTakeCombatPoseSkips(int k, long* out3)
{
    for (int i = 0; i < 3; ++i) out3[i] = (k >= 0 && k < kCombatPoses) ? _InterlockedExchange(&g_combatSkip[k][i], 0) : 0;
}

// Interpolated: shows the older pose blending into the newer over one update interval (one
// interval of delay, no stepping at the 20 Hz update rate).
// Case5 supplies the exact segment capacity. PostAnim must verify the current
// live run every time. The hierarchy total includes joints absent from this buffer.
static bool FitsLivePose(uintptr_t arr, uintptr_t fg, bool mapped, int n, const MapView& mv, int knownCap)
{
    if (!knownCap) {
        const int last = (std::max)(mv.maxDst, mv.dstT0);
        if (mapped && (last < 0 || last >= kCoopPoseJoints)) return false;
        const int need = mapped ? last + 1 : n;
        // Use the same segment descriptor as ReadEnemyRig. An unrelated allocation
        // following the live array can also happen to contain unit quaternions.
        if (need > LiveSegmentLimit(fg)) return false;
        knownCap = ScanTrsQuats(arr, need, [](int, const float* q) {
            const float len2 = q[0]*q[0] + q[1]*q[1] + q[2]*q[2] + q[3]*q[3];
            return len2 > 0.9f && len2 < 1.1f;
        });
    }
    return coop::CombatPoseFitsBuffer(mapped, n, mv.maxDst, mv.dstT0, knownCap);
}

// worker thread: q / t0 as WriteMappedPose or the direct write takes them, mixed with the pose that lies in arr (share w)
static void FadeOntoLive(uintptr_t arr, int n, float (*q)[4], float* t0, bool mapped, MapView& mv, const int16_t* dst, float w)
{
    for (int i = 0; i < n; ++i) {
        const int d = mapped ? dst[i] : i;
        float live[4];
        if (d >= 0 && (!mapped || d <= mv.maxDst) && SafeRW(arr + 48ull * d + 16, live, 16, false) && IsUnitQuat(live))
            posemap::NlerpShortest(live, q[i], w, q[i]);
    }
    const int r = mapped ? mv.dstT0 : 0;
    float live[3];
    if (r < 0 || (mapped && r > mv.maxDst) || !SafeRW(arr + 48ull * r + 32, live, 12, false) || !AllFinite(live, 3)) return;
    if (mapped) { t0[1] *= mv.yScale; mv.yScale = 1.0f; }
    for (int i = 0; i < 3; ++i) t0[i] = live[i] + (t0[i] - live[i]) * w;
}

// A worker never waits for publication. Recheck its match after taking the gate
// so an old PostAnim job cannot refresh the Fg pointer for a replacement enemy.
static bool ApplyCombatPose(int k, uintptr_t arr, uintptr_t fg, int knownCap, uintptr_t ac = 0, uint32_t pid = 0)
{
    std::shared_lock lock(g_combatGate[k], std::try_to_lock);
    if (!lock) { _InterlockedIncrement(&g_combatSkip[k][1]); return false; }
    const auto target = g_rxCombatAC[k].load(std::memory_order_relaxed);
    const auto id = g_rxCombatPid[k].load(std::memory_order_relaxed);
    if (!target) return false;
    if (knownCap) {
        if (fg != g_rxCombatFg[k].load(std::memory_order_relaxed)) return false;
    } else {
        if (id ? id != pid : ac != target) return false;
        g_rxCombatFg[k].store(fg, std::memory_order_release);
    }
    const auto& b = g_rxCombat[k];
    const int n = b.count;
    if (!posemap::ValidPoseCount(n)) return false;
    const CombatFade& f = g_rxCombatFade[k];
    const float w = f.on ? posemap::FadeWeight(g_nowMs - f.ms, f.out) : 1.0f;
    if (w <= 0.0f && f.out) return false;
    if (g_nowMs - b.stamp[1] >= 1500) { _InterlockedIncrement(&g_combatSkip[k][0]); return false; }
    static thread_local float q[kCoopPoseJoints][4];
    float t0[3];
    BlendPosePair(b, g_combatPairAlpha[k].load(std::memory_order_relaxed), q, t0);
    MapView mv;
    static thread_local int16_t dst[kCoopPoseJoints];
    ViewMap(g_rxCombatMap[k], n, mv, dst);
    lock.unlock();
    const bool mapped = mv.mode == coop::CombatPoseMap::Mapped && mv.srcCount == n;
    if ((!mapped && mv.mode != coop::CombatPoseMap::Direct) || !FitsLivePose(arr, fg, mapped, n, mv, knownCap)) {
        _InterlockedIncrement(&g_combatSkip[k][2]);
        return false;
    }
    // Case5 and PostAnim both blend, onto what lies there: the stream's share after both is 1-(1-w)^2, still 0 at one end and 1 at the
    // other, and what the engine adds between them (look-at, feet) fades along.
    if (w < 1.0f) FadeOntoLive(arr, n, q, t0, mapped, mv, dst, w);
    if (mapped) { WriteMappedPose(arr, n, q, t0, mv, dst); return true; }
    for (int j = 0; j < n; ++j) SafeRW(arr + 48ull * j + 16, q[j], 16, true);
    SafeRW(arr + 32, t0, 12, true);
    return true;
}

static void CapturePoseInto(posemap::EnemyCapture& b, uintptr_t arr, uintptr_t fg, uintptr_t obj, uint32_t pid)
{
    static thread_local float q[kCoopPoseJoints][4];
    float t0[3];
    const int n = ReadPose(arr, fg, q, t0);
    if (n) b.Publish(obj, pid, n, t0, q, g_nowMs);
}
static bool ApplyVictimPose(uintptr_t arr, uintptr_t fg, int knownCap, uintptr_t ac = 0, uint32_t pid = 0)
{
    std::shared_lock lock(g_victimGate, std::try_to_lock);
    if (!lock) return false;
    const auto target = g_rxVictimAC.load(std::memory_order_relaxed);
    const auto id = g_rxVictimPid.load(std::memory_order_relaxed);
    if (!target) return false;
    if (knownCap) {
        if (fg != g_rxVictimFg.load(std::memory_order_relaxed)) return false;
    } else {
        if (id ? id != pid : ac != target) return false;
        g_rxVictimFg.store(fg, std::memory_order_release);
    }
    const auto& b = g_rxVictimPose;
    const int n = b.count;
    if (!posemap::ValidPoseCount(n) || g_nowMs - b.stamp[1] >= 250) return false;
    static thread_local float q[kCoopPoseJoints][4];
    float t0[3];
    BlendPosePair(b, posemap::BlendAlpha(g_nowMs, b.stamp[1], b.stamp[0], b.havePrev), q, t0);
    MapView mv;
    static thread_local int16_t dst[kCoopPoseJoints];
    ViewMap(g_rxVictimMap, n, mv, dst);
    lock.unlock();
    const bool mapped = mv.mode == coop::CombatPoseMap::Mapped && mv.srcCount == n;
    if ((!mapped && mv.mode != coop::CombatPoseMap::Direct) || !FitsLivePose(arr, fg, mapped, n, mv, knownCap)) return false;
    if (mapped) { WriteMappedPose(arr, n, q, t0, mv, dst); return true; }
    for (int j = 0; j < n; ++j) SafeRW(arr + 48ull * j + 16, q[j], 16, true);
    SafeRW(arr + 32, t0, 12, true);
    return true;
}

long NetTakePoseApplied(int slot)
{
    return (slot >= 0 && slot < kMaxNetPlayers) ? _InterlockedExchange(&g_poseApplied[slot], 0) : 0;
}


// ---- the local player's segment-1 (finger) pose, written by hk_Case5 (worker), read by CaptureLocalPose ----
struct Seg1Buf { std::atomic<uint32_t> gen{ 0 }; uint32_t skelId = 0; int count = 0; long stampMs = 0; float q[kSeg1Max][4] = {}; };
static Seg1Buf g_localSeg1;
// an untorn copy, if it is this skeleton's and under 500 ms old; returns the joint count (0 = none)
static int ReadLocalSeg1(uint32_t skelId, float (*out)[4])
{
    for (int t = 0; t < 2; ++t) {
        const uint32_t g0 = g_localSeg1.gen.load(std::memory_order_acquire);
        if (g0 & 1u) continue;
        const uint32_t sk = g_localSeg1.skelId;
        const int n = g_localSeg1.count;
        const long st = g_localSeg1.stampMs;
        if (sk != skelId || n <= 0 || n > kSeg1Max || g_nowMs - st >= 500) return 0;
        memcpy(out, g_localSeg1.q, sizeof(float) * 4 * n);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (g_localSeg1.gen.load(std::memory_order_relaxed) == g0) return n;
    }
    return 0;
}
static bool IsIdentityQuat(const float* v) { return v[0] == 0.0f && v[1] == 0.0f && v[2] == 0.0f && v[3] == 1.0f; }

// ---- the local player's pose, for the game thread to send (post-anim thread) -------------------------
// With a published joint selection (and the same skeleton) the selected joints go out in selection order
// (a "mapped" pose); without one it is the first joints 0..n-1 as before (executions between identical rigs).
static void CaptureLocalPose(uintptr_t ac, uintptr_t arr, uintptr_t fg)
{
    thread_local float q[kCoopPoseJoints][4];
    float t0[3] = {};
    int n = 0;
    bool mapped = false;
    RigCtx c;
    const bool haveRig = ReadRigCtx(ac, c);
    // how much of the TRS array is live this frame; NetTickPoseSelection builds the table from it.
    // the same chunked read keeps the live quats, so the selection below reads no joint again.
    thread_local float liveQ[kLiveScanMax][4];
    const int liveSrc = haveRig ? CountLiveTrsJoints(arr, LiveSegmentLimit(fg, kLiveScanMax), liveQ) : 0;
    if (haveRig) g_localLive.store((static_cast<uint64_t>(c.skelId) << 32) | static_cast<uint32_t>(liveSrc), std::memory_order_release);
    const posemap::Selection* sel = haveRig ? ReadSelPub() : nullptr;
    if (sel && sel->srcSkelId == c.skelId) {
        // one bad bone (an unused holster / prop helper with a zero quat) must not drop the whole pose:
        // it goes out as identity; only unreadable memory or too few good joints drops the frame.
        // Never read past the live array (a joint there is another structure's bytes): identity too.
        int validQuats = 0;
        thread_local float seg1q[kSeg1Max][4];
        const int seg1n = ReadLocalSeg1(c.skelId, seg1q);     // the fingers hk_Case5 captured (0 = none fresh)
        for (int i = 0; i < sel->selectedCount; ++i) {
            float v[4];
            int seg = -1, j = 0;
            if (!posemap::DecodeSegJoint(sel->srcJointIdx[i], sel->seg0Count, kSeg1Max, seg, j)) seg = -1;
            if (seg == 1) {                                   // identity = no finger pose: the receiver keeps its own
                if (j < seg1n) memcpy(q[i], seg1q[j], sizeof q[i]);
                else { q[i][0] = 0.0f; q[i][1] = 0.0f; q[i][2] = 0.0f; q[i][3] = 1.0f; }
                continue;
            }
            if (seg != 0 || j >= liveSrc) { q[i][0] = 0.0f; q[i][1] = 0.0f; q[i][2] = 0.0f; q[i][3] = 1.0f; continue; }
            memcpy(v, liveQ[j], sizeof v);                    // j < liveSrc: read above
            if (IsUnitQuat(v)) { memcpy(q[i], v, sizeof v); ++validQuats; continue; }
            q[i][0] = 0.0f; q[i][1] = 0.0f; q[i][2] = 0.0f; q[i][3] = 1.0f;
        }
        const int t0Joint = sel->srcJointIdx[sel->t0SelectedPos];
        if (validQuats < 16 || t0Joint >= liveSrc || !SafeRW(arr + 48ull * t0Joint + 32, t0, sizeof t0, false)
            || !AllFinite(t0, 3)) return;
        n = sel->selectedCount;
        mapped = true;
    } else {
        n = ReadPose(arr, fg, q, t0);
    }
    g_localPose.gen.fetch_add(1, std::memory_order_acq_rel);
    g_localPose.count = n;
    g_localPose.skelId = haveRig ? c.skelId : 0;
    g_localPose.mapped = mapped;
    memcpy(g_localPose.t0, t0, sizeof t0);
    memcpy(g_localPose.q, q, sizeof(float) * 4 * n);
    g_localPose.stampMs = g_nowMs;
    g_localPose.gen.fetch_add(1, std::memory_order_release);
}

// ---- a partner's streamed pose onto its puppet (post-anim thread) ---------------------------------------
// mapped: each wire joint goes to the puppet joint of the same NAME (a different character's rig);
// raw: joints 0..n-1 straight over (an execution between identical rigs, protocol <= 64 behaviour).
struct PosePlan { bool mapped = false, raw = false; posemap::JointMap map; };
// pupSkel = the puppet's skeleton id, read by the calling hook from its own live object
static void PlanRxPose(int slot, uint32_t pupSkel, PosePlan& p)
{
    const RxPose2& b = g_rxPose[slot];
    const uint32_t g0 = b.gen.load(std::memory_order_acquire);           // one consistent (count, stamp, skel, flags)
    if (g0 & 1u) return;
    const int count = b.count;
    const long stamp1 = b.stamp[1];
    const uint32_t poseSkel = b.skelId;
    const uint8_t fl = b.flags;
    std::atomic_thread_fence(std::memory_order_acquire);
    if (b.gen.load(std::memory_order_relaxed) != g0) return;
    if (count <= 0) return;
    const bool exec = (fl & kCoopPoseFlagExecution) != 0;
    const AnimReplay& rep = s_replay[slot];
    // past 1.5 s without a pose (partner paused / loading hitch: its own body is frozen too) the copy fell back to
    // its own NPC animation (c-lev-1 base) until the stream was back and the 50 ms playout had refilled; now the same
    // live copy (not dead) keeps the partner's last mapped pose
    const uintptr_t pup = rep.npcAC.Id();
    if (!pup) return;                                        // detached
    const bool held = (fl & kCoopPoseFlagMapped) && rep.rxSpineValid && g_poseHoldId[slot].load(std::memory_order_relaxed) == pup;
    if (!posemap::RxPoseDrives(g_nowMs - stamp1, exec && !(fl & kCoopPoseFlagMapped), held)) return;   // only a raw execution pose is fresh briefly
    if (fl & kCoopPoseFlagMapped) {
        // the mapped pose drives the copy whenever it is fresh. A non-execution pose is only ever sent in No
        // Return (coop.cpp TickPoseStream), where a fresh matched-rig list (both players on the same character) used to
        // win: the never-run 2-PC path (0 lists replayed in the runs) with the State root
        // instead of the pose clock's. A replayed list still animates under it; this write lands after (post-anim).
        if (!ReadMapPub(slot, p.map) || !posemap::MapAccepts(p.map, poseSkel, pupSkel)) return;
        p.mapped = true;
    } else if (exec) {
        p.raw = true;
    }
}
// one untorn, interpolated copy of the slot's newest received pose, still the kind `plan` was made for.
// Shared by the segment-0 apply (post-anim) and the segment-1 finger apply (hk_Case5). q holds kCoopPoseJoints.
static bool ReadInterpolatedRxPose(int slot, const PosePlan& plan, float (*q)[4], float* t0, int* nOut, bool fingers = false)
{
    RxPose2& b = g_rxPose[slot];
    const uint32_t g0 = b.gen.load(std::memory_order_acquire);
    if (g0 & 1u) return false;
    const int n = b.count;
    if (n <= 0 || n > kCoopPoseJoints) return false;
    const uint32_t poseSkel = b.skelId;
    const uint8_t poseFlags = b.flags;
    const int nBlend = b.havePrev ? (std::min)(n, b.countPrev) : 0;
    const float alpha = b.havePrev ? g_playerPairAlpha[slot].load(std::memory_order_relaxed) : 1.0f;
    const posemap::PoseCurve curve = b.havePrev ? posemap::CurveWeights(alpha, b.span) : posemap::PoseCurve{ { 0.0f, 0.0f, 1.0f, 0.0f } };
    posemap::BlendPoseSegment(plan.mapped ? &plan.map : nullptr, fingers, n, nBlend, b.q[0], b.q[1], alpha, q, &curve, b.q[2], b.q[3]);
    for (int i = 0; i < 3; ++i) t0[i] = curve.w[0] * b.t0[2][i] + curve.w[1] * b.t0[0][i] + curve.w[2] * b.t0[1][i] + curve.w[3] * b.t0[3][i];
    std::atomic_thread_fence(std::memory_order_acquire);
    if (b.gen.load(std::memory_order_relaxed) != g0) return false;      // torn by a new packet: skip this frame
    // the plan was made from an earlier read: the pose must still be the kind it planned for
    if (plan.mapped && ((poseFlags & kCoopPoseFlagMapped) == 0 || !posemap::MapAccepts(plan.map, poseSkel, plan.map.puppetSkelId)))
        return false;
    if (plan.raw && ((poseFlags & kCoopPoseFlagMapped) != 0 || (poseFlags & kCoopPoseFlagExecution) == 0)) return false;
    *nOut = n;
    return true;
}
static bool ApplyRxPose(int slot, uintptr_t arr, uintptr_t fg, const PosePlan& plan)
{
    thread_local float q[kCoopPoseJoints][4];
    float t0[3];
    int n = 0;
    if (!ReadInterpolatedRxPose(slot, plan, q, t0, &n)) return false;
    if (plan.mapped) {
        const posemap::JointMap& m = plan.map;
        const int dstMax = (std::min)(static_cast<int>(m.puppetTotalJoints), kLiveScanMax);
        // write only inside the puppet's LIVE TRS array (c-lev-1 ~93 of its rig's joints): past it is not ours
        const int liveDst = CountLiveTrsJoints(arr, LiveSegmentLimit(fg, dstMax));
        if (liveDst < 16) return false;
        const int cnt = (std::min)(n, static_cast<int>(m.srcCount));
        const int dT0 = m.dstT0Joint;
        const bool t0Ok = dT0 >= 0 && dT0 < liveDst;
        for (int i = 0; i < cnt; ++i) {
            const int d = m.srcToDst[i];
            if (d >= 0 && d < liveDst) SafeRW(arr + 48ull * d + 16, q[i], 16, true);
        }
        t0[1] *= m.rootYScale;                                          // the sender's root height, on this rig
        if (t0Ok) SafeRW(arr + 48ull * dT0 + 32, t0, sizeof t0, true);
        return true;
    }
    static thread_local float mine[kCoopPoseJoints][4];
    float mt0[3];
    if (ReadPose(arr, fg, mine, mt0) != n) return false;                    // the copy's own joint count must match (same rig)
    for (int j = 0; j < n; ++j) SafeRW(arr + 48ull * j + 16, q[j], 16, true);
    SafeRW(arr + 32, t0, 12, true);
    return true;
}

static uintptr_t __fastcall hk_PostAnim(uintptr_t obj) {
    while (!g_PostAnimReady.load(std::memory_order_acquire)) _mm_pause();
    // this runs for every animated object. The AnimControl is read once; nothing else of the object is
    // read until it turns out to be one we track.
    const LiveActor live((obj && g_animSyncEnabled) ? Rd<uintptr_t>(obj + GO_ANIMCONTROL) : 0);
    const uintptr_t ac = live.ac;
    int paSlot = -1;
    if (ac) for (int s = 0; s < kMaxNetPlayers; ++s) if (s_replay[s].npcAC.Owns(live)) { paSlot = s; break; }
    const uintptr_t paId = paSlot >= 0 ? s_replay[paSlot].npcAC.Id() : 0;
    uintptr_t r = g_hkPostAnim.unsafe_call<uintptr_t>(obj);          // engine post-anim runs first
    // This hook runs for every animated object. Only the tracked partner needs a joint map.
    std::optional<PosePlan> plan;
    if (paSlot >= 0) {
        RigCtx rig;                                           // the puppet's skeleton id, derived exactly as the map builder does
        ReadRigCtx(ac, rig);
        PlanRxPose(paSlot, rig.skelId, plan.emplace());
    }
    // Recheck ownership after the engine call. A mapped rig's joints 1..5 need not be spine joints.
    if (plan && !plan->mapped) {
        AnimReplay& rep = s_replay[paSlot];
        if (rep.npcAC.Owns(live) && rep.rxSpineValid) {
            // Take an untorn copy of the spine under its seqlock. On a torn read (the game
            // thread is mid-update), retry once, then SKIP this frame's spine write -- the
            // engine's own pose stands for one frame, which is invisible. An unguarded read
            // would hand the puppet a half-updated quat set.
            float q20[20];
            bool  got = false;
            for (int t = 0; t < 2 && !got; ++t) {
                const uint32_t g0 = rep.spineGen.load(std::memory_order_acquire);
                if (g0 & 1u) continue;                        // write in flight
                memcpy(q20, (const void*)rep.rxSpine, sizeof(q20));
                std::atomic_thread_fence(std::memory_order_acquire);
                got = (rep.spineGen.load(std::memory_order_relaxed) == g0);
            }
            if (got) {
                uintptr_t ad  = Rd<uintptr_t>(obj + 0x1C0);
                uintptr_t arr = San(ad) ? Rd<uintptr_t>(ad + 0xE0) : 0;
                if (San(arr))
                    for (int idx = 1; idx <= 5; ++idx) {      // write spinea..neck local quats
                        float q[4]; for (int k = 0; k < 4; ++k) q[k] = q20[(idx - 1) * 4 + k];
                        if (IsUnitQuat(q)) SafeRW(arr + 48ull * idx + 16, q, 16, true);   // zeros (the sender had no player) or made up: the copy's own turn stays
                    }
            }
        }
    }
    // ---- pose streaming
    if (ac) {
        // almost every animated object is none of ours. Match on the pointers already in hand first; read the
        // ProcessId only when no pointer matched and a pid match is armed; read the TRS array only after a match.
        const uintptr_t vcObj = g_victimPose.obj.load(std::memory_order_relaxed);
        const uint32_t vcPid = g_victimPose.pid.load(std::memory_order_relaxed);
        const uintptr_t rvAC = g_rxVictimAC.load(std::memory_order_acquire);
        const uint32_t rvPid = g_rxVictimPid.load(std::memory_order_relaxed);
        uintptr_t cObj[kCombatPoses], rAC[kCombatPoses];
        uint32_t cPid[kCombatPoses], rPid[kCombatPoses];
        const bool puppet = plan && (plan->mapped || plan->raw) && s_replay[paSlot].npcAC.Owns(live);
        const bool local = g_localAC.Owns(live);
        bool ptrHit = obj == vcObj || ac == rvAC || local || puppet;
        bool anyPid = vcPid || rvPid;
        for (int k = 0; k < kCombatPoses; ++k) {
            cPid[k] = g_combatPose[k].pid.load(std::memory_order_relaxed);
            cObj[k] = g_combatPose[k].obj.load(std::memory_order_relaxed);
            rPid[k] = g_rxCombatPid[k].load(std::memory_order_relaxed);
            rAC[k] = g_rxCombatAC[k].load(std::memory_order_acquire);
            ptrHit = ptrHit || obj == cObj[k] || ac == rAC[k];
            anyPid = anyPid || cPid[k] || rPid[k];
        }
        // Heap compaction moves an object but keeps its ProcessId: capture / apply match either one.
        uint32_t objPid = 0; bool pidRead = false;
        auto ObjPid = [&]() { if (!pidRead) { objPid = Rd<uint32_t>(obj + 0x94); pidRead = true; } return objPid; };
        bool pidHit = false;
        if (!ptrHit && anyPid && ObjPid()) {
            pidHit = objPid == vcPid || objPid == rvPid;
            for (int k = 0; k < kCombatPoses && !pidHit; ++k) pidHit = objPid == cPid[k] || objPid == rPid[k];
        }
        const uintptr_t ad = (ptrHit || pidHit) ? Rd<uintptr_t>(obj + 0x1C0) : 0;
        const uintptr_t arr = San(ad) ? Rd<uintptr_t>(ad + 0xE0) : 0;
        if (San(arr)) {
            // the execution victim (attacker side) / the posed victim copy (partner side)
            if (obj == vcObj || (vcPid && ObjPid() == vcPid)) CapturePoseInto(g_victimPose, arr, ad, obj, ObjPid());
            for (int k = 0; k < kCombatPoses; ++k) {
                if (obj == cObj[k] || (cPid[k] && ObjPid() == cPid[k])) CapturePoseInto(g_combatPose[k], arr, ad, obj, ObjPid());
                if (ac == rAC[k] || (rPid[k] && ObjPid() == rPid[k])) {
                    if (ApplyCombatPose(k, arr, ad, 0, ac, ObjPid())) _InterlockedIncrement(&g_combatApplied[k]);
                }
            }
            if (ac == rvAC || (rvPid && ObjPid() == rvPid)) {
                if (ApplyVictimPose(arr, ad, 0, ac, ObjPid())) _InterlockedIncrement(&g_victimApplied);
            }
            // the local player: keep its finished pose for the game thread
            if (local) CaptureLocalPose(ac, arr, ad);
            // a partner's copy with a fresh streamed pose (planned above): joint-name mapped, or raw for an identical rig
            if (puppet && ApplyRxPose(paSlot, arr, ad, *plan)) {
                _InterlockedIncrement(&g_poseApplied[paSlot]);
                _InterlockedExchange(&g_poseAppliedMs[paSlot], g_nowMs);   // NetGetRemoteRoot follows the pose only while it drives the copy
                g_poseAppliedId[paSlot].store(paId, std::memory_order_release);
                if (plan->mapped) g_poseHoldId[paSlot].store(paId, std::memory_order_relaxed);   // this copy may hold it
            }
        }
    }
    return r;
}

// ---- segment-1 (finger) pose -- sender capture + receiver apply ---------------------------------------
// exe+218B4A0 (retail 1.6.0) is case 5 of the segment evaluator: for the segment being evaluated (u16[evalPose+0x48])
// it checks the local TRS buffer ([evalPose+0x50], animCount x 48 bytes, animCount = u16[[evalPose+0x38]+0x12]) and
// clears a dirty bit. At its entry that buffer holds the segment's finished local pose: the sender copies segment 1
// (fingers) out, the receiver writes its partner's fingers into its puppet's. WORKER THREADS: Rd / SafeRW only, no
// engine calls, no allocation; the four RVAs / offsets were checked against game 1.6.0.
// ---- keep the remote backpack prop awake -------------------------------------------------------------------
// NdDrawableObject::Update (exe+1B0C990) puts an idle NdAttachableObject to sleep through PutAnimToSleep (exe+1AFE050,
// vtable +0x328, al = 1 slept / 0 skipped): fg+4 = 0, *fg &= ~0x38, fg+0x260 = exe+1B009C0, and AnimMgr_Eval stops
// calling CreateAnimCmds on it (acSeen=0 in an earlier build). The hook refuses that for the shown props; ResumeAnim
// (exe+1AFF310, vtable +0x358) -> WakeAnim (exe+1AFF230, vtable +0x338) undoes it.
constexpr uint32_t RVA_PUT_ANIM_TO_SLEEP = 0x1AFE050, RVA_RESUME_ANIM = 0x1AFF310, RVA_WAKE_ANIM = 0x1AFF230;
static SafetyHookInline g_hkPutAnimToSleep;
static std::atomic<bool> g_putSleepReady{ false };
static bool g_resumeAnimVerified = false;                 // set once at install, read on the game thread
static bool SigAt(uint32_t rva, const uint8_t* sig, size_t n)
{
    uint8_t b[32];
    return n <= sizeof b && SafeRW(g_base + rva, b, n, false) && memcmp(b, sig, n) == 0;
}
static bool PutAnimToSleepVerified()
{
    static const uint8_t kSig[17] = { 0x40,0x53,0x57, 0x48,0x81,0xEC,0xA8,0x00,0x00,0x00, 0x48,0x8B,0x05,0xD7,0xB1,0xD8,0x01 };
    return IsExe160() && SigAt(RVA_PUT_ANIM_TO_SLEEP, kSig, sizeof kSig);
}
static bool ResumeAnimVerified()
{
    static const uint8_t kResume[14] = { 0x48,0x8B,0x81,0x78,0x01,0x00,0x00, 0x48,0x0F,0xBA,0xE0,0x1A, 0x73,0x10 };
    static const uint8_t kWake[16] = { 0x40,0x53,0x48,0x83,0xEC,0x20, 0x48,0x8B,0xD9, 0x48,0x8B,0x89,0xC0,0x01,0x00,0x00 };
    return IsExe160() && SigAt(RVA_RESUME_ANIM, kResume, sizeof kResume) && SigAt(RVA_WAKE_ANIM, kWake, sizeof kWake);
}
// any thread (the engine's update jobs): no locks, no allocations, no logging
static bool __fastcall hk_PutAnimToSleep(uintptr_t obj)
{
    while (!g_putSleepReady.load(std::memory_order_acquire)) _mm_pause();   // a worker can enter mid-install
    const uint32_t guns = g_gunOn.load(std::memory_order_relaxed) >> kGunKinds;
    if (!g_animSyncEnabled || !obj || (g_rxBpActiveMask.load(std::memory_order_relaxed) == 0 && !guns))
        return g_hkPutAnimToSleep.unsafe_call<bool>(obj);
    const uint32_t pid = Rd<uint32_t>(obj + 0x94);
    for (int s = 0; s < kMaxNetPlayers; ++s) {
        const uint32_t p = g_rxBp[s].propPid.load(std::memory_order_relaxed);
        if (coop::backpack::ShouldBlockBackpackSleep(pid, &p, 1)) return false;   // "skipped": the prop keeps animating
    }
    for (uint32_t m = guns; m && pid; m &= m - 1) {
        const int b = std::countr_zero(m);
        const GunRx& g = g_gunRx[b / kGunKinds][b % kGunKinds];
        if (g.pid.load(std::memory_order_relaxed) == pid && g.awakeUntil.load(std::memory_order_relaxed) - g_nowMs > 0) return false;
    }
    return g_hkPutAnimToSleep.unsafe_call<bool>(obj);
}
static bool InvokeResumeAnim(uintptr_t prop)
{
    using Fn = void(__fastcall*)(uintptr_t);
    const Fn fn = reinterpret_cast<Fn>(g_base + RVA_RESUME_ANIM);
    __try { fn(prop); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void NetKeepRemoteBackpackAwake(int slot, uintptr_t prop)
{
    if (slot < 0 || slot >= kMaxNetPlayers || !San(prop)) return;
    if (!g_gameThreadId) return;   // the frame job moves between OS threads (no thread-id test; callers are the frame tick)
    RxBackpack& r = g_rxBp[slot];
    const uint32_t pid = Rd<uint32_t>(prop + 0x94);
    if (!pid) return;
    r.propPid.store(pid, std::memory_order_relaxed);       // first: the hook refuses to sleep it from here on
    g_rxBpActiveMask.fetch_or(1u << slot, std::memory_order_release);
    WakeObject(prop);
}
// GAME THREAD: an object the engine put to sleep animates again
static void WakeObject(uintptr_t prop)
{
    const uint64_t flags178 = Rd<uint64_t>(prop + 0x178);
    const uintptr_t fg = Rd<uintptr_t>(prop + 0x1C0);
    const bool hasFg = San(fg);
    const uint8_t fgMode = hasFg ? Rd<uint8_t>(fg + 4) : 0;
    const uintptr_t fgCustom = hasFg ? Rd<uintptr_t>(fg + 0x260) : 0;
    if (!coop::backpack::ShouldWakeBackpackProp(flags178, hasFg, fgMode, fgCustom) || !g_resumeAnimVerified) return;
    const uintptr_t vt = Rd<uintptr_t>(prop);
    if (!San(vt) || Rd<uintptr_t>(vt + 0x358) != g_base + RVA_RESUME_ANIM || Rd<uintptr_t>(vt + 0x338) != g_base + RVA_WAKE_ANIM) return;
    InvokeResumeAnim(prop);
}

static SafetyHookInline g_hkCase5;
static std::atomic<bool> g_case5Ready{ false };           // set once g_hkCase5 holds the trampoline
constexpr uint32_t RVA_CASE5_FINALIZE_LOCAL = 0x218B4A0;

static void Seg1Capture(uintptr_t localTrs, int animCnt, uint32_t skelId)
{
    float q[kSeg1Max][4];
    TrsJoint buf[kSeg1Max];                                   // the whole segment in one guarded copy
    const bool whole = SafeRW(localTrs, buf, sizeof(TrsJoint) * animCnt, false);
    for (int j = 0; j < animCnt; ++j) {
        bool ok = whole;                                      // a fault: per joint, exactly as before
        if (whole) memcpy(q[j], buf[j].q, sizeof q[j]);
        else ok = SafeRW(localTrs + 48ull * j + 16, q[j], 16, false);
        if (!ok || !IsUnitQuat(q[j])) { q[j][0] = 0.0f; q[j][1] = 0.0f; q[j][2] = 0.0f; q[j][3] = 1.0f; }
    }
    g_localSeg1.gen.fetch_add(1, std::memory_order_acq_rel);
    g_localSeg1.skelId = skelId;
    g_localSeg1.count = animCnt;
    memcpy(g_localSeg1.q, q, sizeof(float) * 4 * animCnt);
    g_localSeg1.stampMs = g_nowMs;
    g_localSeg1.gen.fetch_add(1, std::memory_order_release);
}

static void Seg1Apply(int slot, uintptr_t localTrs, int animCnt, uint32_t skelId)
{
    PosePlan plan;
    PlanRxPose(slot, skelId, plan);
    const posemap::JointMap& m = plan.map;
    if (!plan.mapped || m.puppetSeg1Count == 0 || m.puppetSkelId != skelId) return;
    thread_local float q[kCoopPoseJoints][4];
    float t0[3];
    int n = 0;
    if (!ReadInterpolatedRxPose(slot, plan, q, t0, &n, true)) return;
    const int cnt = (std::min)(n, static_cast<int>(m.srcCount));
    for (int i = 0; i < cnt; ++i) {
        int seg = 0, loc = 0;
        if (!posemap::DecodeSegJoint(m.srcToDst[i], m.puppetTotalJoints, m.puppetSeg1Count, seg, loc) || seg != 1) continue;
        // identity = the sender had no finger pose this frame: the puppet keeps its own animation's fingers
        if (loc >= animCnt || !IsUnitQuat(q[i]) || IsIdentityQuat(q[i])) continue;
        SafeRW(localTrs + 48ull * loc + 16, q[i], 16, true);
    }
}

// an Infected in script mode 2 bakes FK + the GPU skinning palette (flags & 8) in pass 1 BEFORE
// PostAnimBlending_Async (hk_PostAnim): its [fg+0xE0] write came too late and the copy floated unanimated
// (17B8614 -> 17B9050 -> 169A9D0 -> 1699BD0, retail 1.6.0). Segment 0's finished local TRS here is upstream of both.
// WORKER THREAD: guarded reads only, no engine calls, allocation or blocking waits.
static void Case5Seg0(uintptr_t ep)
{
    uintptr_t cfg[kCombatPoses];
    bool any = false;
    for (int k = 0; k < kCombatPoses; ++k) {                  // a cleared stream never matches a stale fg
        cfg[k] = g_rxCombatAC[k].load(std::memory_order_acquire) ? g_rxCombatFg[k].load(std::memory_order_acquire) : 0;
        any = any || cfg[k];
    }
    const uintptr_t vfg = g_rxVictimAC.load(std::memory_order_acquire) ? g_rxVictimFg.load(std::memory_order_acquire) : 0;
    if (!any && !vfg) return;                                 // nothing posed: no reads for every other animated object
    const uintptr_t ctx = Rd<uintptr_t>(ep + 0x08), segDesc = Rd<uintptr_t>(ep + 0x38), localTrs = Rd<uintptr_t>(ep + 0x50);
    const int animCnt = San(segDesc) ? Rd<uint16_t>(segDesc + 0x12) : 0;
    const uintptr_t fg = San(ctx) ? Rd<uintptr_t>(ctx + 0x18) : 0;
    if (!San(localTrs) || !San(fg) || animCnt <= 0 || animCnt > kCoopPoseJoints) return;
    for (int k = 0; k < kCombatPoses; ++k)
        if (fg == cfg[k] && ApplyCombatPose(k, localTrs, fg, animCnt)) _InterlockedIncrement(&g_combatApplied[k]);
    if (fg == vfg && ApplyVictimPose(localTrs, fg, animCnt)) _InterlockedIncrement(&g_victimApplied);
}

// backpack pose stream. WORKER THREAD: Rd / SafeRW only, no engine calls, no allocation, no locks, no logging.
// SENDER: our off-the-back backpack's finished local pose of one segment (non-unit quats -> identity).
static void BpPoseCapture(int seg, uintptr_t localTrs, int animCnt, uint32_t skelId)
{
    float t0[3];
    if (!SafeRW(localTrs + 32, t0, sizeof t0, false) || !std::isfinite(t0[0]) || !std::isfinite(t0[1]) || !std::isfinite(t0[2])) return;
    static thread_local float q[kBpPoseJoints][4];
    const int n = (std::min)(animCnt, kBpPoseJoints);
    TrsJoint buf[kTrsChunk];
    for (int base = 0; base < n; base += kTrsChunk) {
        const int want = (std::min)(kTrsChunk, n - base);
        const int got = ReadTrsChunk(localTrs, base, want, buf);
        for (int i = 0; i < want; ++i) {
            float* d = q[base + i];
            if (i < got && IsUnitQuat(buf[i].q)) memcpy(d, buf[i].q, sizeof buf[i].q);
            else { d[0] = 0.0f; d[1] = 0.0f; d[2] = 0.0f; d[3] = 1.0f; }
        }
    }
    BpPoseBuf& b = g_txBpPose[seg];
    b.gen.fetch_add(1, std::memory_order_acq_rel);
    b.skel = skelId;
    b.count = n;
    memcpy(b.t0, t0, sizeof t0);
    memcpy(b.q, q, sizeof(float) * 4 * n);
    b.stampMs = g_nowMs;
    b.gen.fetch_add(1, std::memory_order_release);
}
// RECEIVER: a partner prop whose list was declined this frame takes the streamed pose of this segment
static bool BpPoseApply(const RxBackpack& r, const BpPoseBuf& b, uintptr_t localTrs, int animCnt, uint32_t propSkel)
{
    const uint32_t g0 = b.gen.load(std::memory_order_acquire);
    if (g0 & 1u) return false;
    const int n = b.count;
    if (!coop::backpack::ShouldApplyBackpackPose(r.cmdOk.load(std::memory_order_relaxed) != 0, g_nowMs - b.stampMs, b.skel, propSkel, n, animCnt))
        return false;
    const int w = (std::min)((std::min)(n, animCnt), kBpPoseJoints);
    static thread_local float q[kBpPoseJoints][4];
    float t0[3];
    memcpy(q, b.q, sizeof(float) * 4 * w);
    memcpy(t0, b.t0, sizeof t0);
    std::atomic_thread_fence(std::memory_order_acquire);
    if (b.gen.load(std::memory_order_relaxed) != g0) return false;   // a writer lapped the copy
    for (int j = 0; j < w; ++j)
        if (IsUnitQuat(q[j])) SafeRW(localTrs + 48ull * j + 16, q[j], 16, true);
    SafeRW(localTrs + 32, t0, sizeof t0, true);
    return true;
}
static void Case5Backpack(uintptr_t ep, uintptr_t localFg, uint32_t rxMask)
{
    const int seg = Rd<uint16_t>(ep + 0x48);
    if (seg >= kBpPoseSegs) return;
    const uintptr_t ctx = Rd<uintptr_t>(ep + 0x08);
    const uintptr_t fg = San(ctx) ? Rd<uintptr_t>(ctx + 0x18) : 0;
    if (!fg) return;
    int slot = -1;
    if (fg != localFg) {
        for (int s = 0; s < kMaxNetPlayers && slot < 0; ++s)
            if ((rxMask & (1u << s)) && fg == g_rxBp[s].fg.load(std::memory_order_relaxed)) slot = s;
        if (slot < 0) return;                                 // neither our backpack nor a partner's prop
    }
    const uintptr_t segDesc = Rd<uintptr_t>(ep + 0x38), localTrs = Rd<uintptr_t>(ep + 0x50), skel = Rd<uintptr_t>(ctx + 0x10);
    const int animCnt = San(segDesc) ? Rd<uint16_t>(segDesc + 0x12) : 0;
    const uint32_t skelId = San(skel) ? Rd<uint32_t>(skel + SKEL_SKELID) : 0;
    if (!San(localTrs) || animCnt <= 0 || !skelId) return;
    if (slot < 0) {
        BpPoseCapture(seg, localTrs, animCnt, skelId);
        return;
    }
    RxBackpack& r = g_rxBp[slot];
    if (BpPoseApply(r, g_rxBpPose[slot][seg], localTrs, animCnt, skelId)) _InterlockedIncrement(&r.posed);
}

// a gun (or the bench's loose parts) is about to be drawn: ours is copied out, the partner's takes its list. WORKER THREAD, as above.
static void Case5Gun(uintptr_t ep, uint32_t on)
{
    const uintptr_t ctx = Rd<uintptr_t>(ep + 0x08);
    const uintptr_t fg = San(ctx) ? Rd<uintptr_t>(ctx + 0x18) : 0;
    if (!fg) return;
    GunTx* tx = nullptr;
    GunRx* rx = nullptr;
    for (uint32_t m = on; m && !tx && !rx; m &= m - 1) {
        const int b = std::countr_zero(m), kind = b % kGunKinds, slot = b / kGunKinds - 1;
        if (slot < 0) { if (g_gunTx[kind].fg.load(std::memory_order_relaxed) == fg) tx = &g_gunTx[kind]; }
        else if (g_gunRx[slot][kind].fg.load(std::memory_order_relaxed) == fg) rx = &g_gunRx[slot][kind];
    }
    if (!tx && !rx) return;
    const uint32_t pid = Rd<uint32_t>(fg + 0x1C0);
    if (pid != (tx ? tx->pid : rx->pid).load(std::memory_order_relaxed)) return;
    const uintptr_t segDesc = Rd<uintptr_t>(ep + 0x38), joints = Rd<uintptr_t>(ep + 0x50), skel = Rd<uintptr_t>(ctx + 0x10);
    const uintptr_t hier = San(skel) ? Rd<uintptr_t>(skel + SKEL_HIERARCHY) : 0;
    const uint32_t skelId = San(skel) ? Rd<uint32_t>(skel + SKEL_SKELID) : 0, restOff = San(hier) ? Rd<uint32_t>(hier + 0x20) : 0;
    const int count = San(segDesc) ? Rd<uint16_t>(segDesc + 0x12) : 0;
    if (!San(joints) || !skelId || !restOff || restOff >= 0x1000000u || count > 256 || count > Rd<uint16_t>(hier + 0x12)) return;
    CoopGunJoint list[kGunJoints];
    int n = 0;
    if (rx) {
        const uint32_t g0 = rx->gen.load(std::memory_order_acquire);
        if (g0 & 1u) return;
        const uint32_t theirs = rx->skel;
        n = rx->n;
        memcpy(list, rx->j, sizeof list);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (rx->gen.load(std::memory_order_relaxed) != g0 || n < 0) return;
        if (theirs != skelId) { rx->otherSkel.store(skelId, std::memory_order_relaxed); return; }
        if (rx->ownUntil.load(std::memory_order_relaxed) - g_nowMs > 0) return;
    }
    int next = 0;
    for (int base = 1; base < count; base += kTrsChunk) {     // joint 0 is where the gun is: the hand / the workbench places it
        const int want = (std::min)(kTrsChunk, count - base);
        const size_t bytes = sizeof(TrsJoint) * want;
        TrsJoint rest[kTrsChunk], now[kTrsChunk];
        if (!SafeRW(hier + restOff + 48ull * base, rest, bytes, false)) return;
        if (rx) {
            for (; next < n && list[next].joint < base + want; ++next) gunpose::Unpack(list[next], rest[list[next].joint - base]);
            if (!SafeRW(joints + 48ull * base, rest, bytes, true)) return;
            continue;
        }
        if (!SafeRW(joints + 48ull * base, now, bytes, false)) return;
        for (int i = 0; i < want; ++i) {
            if (!gunpose::Moved(now[i], rest[i])) continue;
            if (n < kGunJoints) list[n] = gunpose::Pack(base + i, now[i]);
            ++n;
        }
    }
    if (rx) { rx->drawn.store(n, std::memory_order_relaxed); return; }
    tx->gen.fetch_add(1, std::memory_order_acq_rel);
    tx->ofPid = pid;
    tx->skel = skelId;
    tx->n = n;
    memcpy(tx->j, list, sizeof(CoopGunJoint) * (std::min)(n, kGunJoints));
    tx->gen.fetch_add(1, std::memory_order_release);
}

static uint32_t* __fastcall hk_Case5(uint32_t* outStatus, uintptr_t* evalPose)
{
    while (!g_case5Ready.load(std::memory_order_acquire)) _mm_pause();   // a worker can enter mid-install
    const uintptr_t ep = reinterpret_cast<uintptr_t>(evalPose);
    {   // backpack pose stream -- nothing read while no backpack is off on either side
        const uintptr_t lbf = g_localBpFg.load(std::memory_order_relaxed);
        const uint32_t rxMask = g_rxBpActiveMask.load(std::memory_order_relaxed);
        if ((lbf || rxMask) && g_animSyncEnabled && San(ep)) Case5Backpack(ep, lbf, rxMask);
    }
    if (g_animSyncEnabled && San(ep) && Rd<uint16_t>(ep + 0x48) == 0) {
        Case5Seg0(ep);                                        // enemy combat / victim pose
        if (const uint32_t guns = g_gunOn.load(std::memory_order_relaxed)) Case5Gun(ep, guns);
    }
    if (g_animSyncEnabled && San(ep) && Rd<uint16_t>(ep + 0x48) == 1) {
        const uintptr_t ctx = Rd<uintptr_t>(ep + 0x08), segDesc = Rd<uintptr_t>(ep + 0x38), localTrs = Rd<uintptr_t>(ep + 0x50);
        const int animCnt = San(segDesc) ? Rd<uint16_t>(segDesc + 0x12) : 0;
        if (San(ctx) && San(localTrs) && animCnt > 0 && animCnt <= kSeg1Max) {
            const uintptr_t fg = Rd<uintptr_t>(ctx + 0x18);    // already the FgAnimData* (live: == [object+0x1C0])
            const uintptr_t skel = Rd<uintptr_t>(ctx + 0x10);
            const uint32_t skelId = San(skel) ? Rd<uint32_t>(skel + SKEL_SKELID) : 0;
            if (San(fg) && skelId) {
                int slot = -1;
                for (int s = 0; s < kMaxNetPlayers && slot < 0; ++s)
                    if (fg == s_replay[s].npcAC.Fg()) slot = s;
                if (fg == g_localFgAnimData) Seg1Capture(localTrs, animCnt, skelId);
                else if (slot >= 0) Seg1Apply(slot, localTrs, animCnt, skelId);
            }
        }
    }
    return g_hkCase5.unsafe_call<uint32_t*>(outStatus, evalPose);
}

static bool Case5Verified()
{
    static const uint8_t kSig[15] = { 0x48,0x89,0x5C,0x24,0x08, 0x48,0x89,0x74,0x24,0x10, 0x57, 0x48,0x83,0xEC,0x20 };
    uint8_t b[15];
    return IsExe160() && SafeRW(g_base + RVA_CASE5_FINALIZE_LOCAL, b, sizeof b, false) && memcmp(b, kSig, sizeof b) == 0;
}

// This SafetyHook version patches before assignment. Each entry waits for its own
// trampoline to be published. These hooks are permanent so unsafe_call can run the
// original on parallel workers without holding SafetyHook's mutex across engine code.
void NetPuppetAnimInstall() {
    static bool s_installed = false;
    if (!g_animSyncEnabled) return;   // kill switch: don't install the hooks at all
    if (s_installed) return;
    g_hkPostAnim = safetyhook::create_inline(
        reinterpret_cast<void*>(g_base + RVA_POSTANIM), reinterpret_cast<void*>(hk_PostAnim));
    g_PostAnimReady.store(true, std::memory_order_release);
    g_hkCreateAnimCmds = safetyhook::create_inline(
        reinterpret_cast<void*>(g_base + RVA_CREATEANIMCMDS), reinterpret_cast<void*>(hk_CreateAnimCmds));
    g_CreateAnimCmdsReady.store(true, std::memory_order_release);
    if (Case5Verified()) {                                    // segment-1 finger pose
        g_hkCase5 = safetyhook::create_inline(
            reinterpret_cast<void*>(g_base + RVA_CASE5_FINALIZE_LOCAL), reinterpret_cast<void*>(hk_Case5));
        g_case5Ready.store(true, std::memory_order_release);
    }
    to1log::Hook("fingers of the copy", static_cast<bool>(g_hkCase5));
    g_resumeAnimVerified = ResumeAnimVerified();              // remote backpack prop kept awake
    if (PutAnimToSleepVerified()) {
        g_hkPutAnimToSleep = safetyhook::create_inline(
            reinterpret_cast<void*>(g_base + RVA_PUT_ANIM_TO_SLEEP), reinterpret_cast<void*>(hk_PutAnimToSleep));
        g_putSleepReady.store(true, std::memory_order_release);
    }
    to1log::Hook("the copy's backpack stays awake", g_hkPutAnimToSleep && g_resumeAnimVerified);
    s_installed = true;
    to1log::Hook("animation", g_hkPostAnim && g_hkCreateAnimCmds);
}

// The anim engine's early frame steps, in order. Called FIRST by the driver
// (NetTick, match/match.cpp), before the session work.
void NetAnimTickEarly()
{
    // Publish the frame clock the anim thread uses for its staleness ladder (see the
    // definition of g_nowMs above: the anim job must never make the syscall itself).
    // QPC, 1 ms steps, same ms-since-boot epoch. GetTickCount64 moves in ~15.6 ms steps: at 100-140 fps the
    // pose blend (BlendAlpha) and every arrival stamp stood still every other frame, so the partner's body stepped
    static const ULONGLONG s_tickBase = GetTickCount64() - NetAnimClockMs();
    _InterlockedExchange(&g_nowMs, (long)((s_tickBase + NetAnimClockMs()) & 0x7FFFFFFFull));
    if (!g_gameThreadId) g_gameThreadId = GetCurrentThreadId();
    g_frameClockMs += EngineFrameMs();
    for (int slot = 0; slot < kMaxNetPlayers; ++slot) {           // the play clocks are the game thread's again (anim jobs are done by now)
        while (g_poseStep[slot].load(std::memory_order_acquire) == kStepBusy) YieldProcessor();
        g_poseStepped[slot] = g_poseStep[slot].exchange(kStepIdle, std::memory_order_acq_rel) == kStepDone;
    }

    NetSnapNodeService();        // build any pose-snapshot node the anim thread asked for

    // NPC puppet anim sync -- install the hooks once. The actual capture/apply is
    // driven from net::replication (sender -> NetCaptureLocalAnim, receiver ->
    // NetApplyRemoteAnim).
    NetPuppetAnimInstall();
}
