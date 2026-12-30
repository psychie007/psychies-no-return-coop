// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#pragma once
// pure decisions for the partner's combat-pose streams and the Hideout partner spawn.
// No engine includes: tested offline in psychies/tests/test_nrlook.cpp.
#include <cmath>
#include <cstdint>
#include <cstring>

#include "net/anim/pose-map.hpp"   // BuildJointMap / ComputeRootYScale (pure, engine-free)

namespace coop {

    // A combat stream whose pose never reached the copy after this many rig-check skips is a different rig
    // (the copy keeps its native locomotion instead of floating on a locator nobody animates).
    constexpr long kCombatRigMismatchSkips = 10;

    // The copy follows the streamed locator only once at least one streamed pose was written onto it.
    inline bool ShouldDriveCombatLocator(long appliedFrames) { return appliedFrames > 0; }

    inline bool ShouldRejectCombatRigMismatch(long appliedFrames, long rigSkips)
    {
        return appliedFrames == 0 && rigSkips >= kCombatRigMismatchSkips;
    }

    // a death / execution victim's streamed pose has stopped moving since the previous packet: every
    // joint within ~1.5 deg (|dot| > kPoseStillDot; q and -q are the same turn), root offset and locator within 1 cm.
    constexpr float kPoseStillDot = 0.99991f;
    constexpr float kPoseStillMeters = 0.01f;
    inline bool PoseHeldStill(const float (*a)[4], const float (*b)[4], int n, const float t0a[3], const float t0b[3],
        const float posA[3], const float posB[3])
    {
        if (n <= 0) return false;
        for (int j = 0; j < n; ++j)
            if (std::fabs(a[j][0] * b[j][0] + a[j][1] * b[j][1] + a[j][2] * b[j][2] + a[j][3] * b[j][3]) <= kPoseStillDot) return false;
        for (int i = 0; i < 3; ++i)
            if (std::fabs(t0a[i] - t0b[i]) >= kPoseStillMeters || std::fabs(posA[i] - posB[i]) >= kPoseStillMeters) return false;
        return true;
    }

    // Hideout: the partner's last reported position is still from the encounter while they load out of it.
    // Spawning there would put the copy far outside the Hideout, so the spawn waits until they report a
    // position near us. Unknown local position or the (0,0,0) "no position yet" sentinel never block.
    constexpr float kHubSpawnMaxDist = 50.0f;

    inline bool PartnerCoordsNearHub(const float localPos[3], const float remotePos[3], float maxDist = kHubSpawnMaxDist)
    {
        if (!std::isfinite(localPos[0]) || !std::isfinite(localPos[1]) || !std::isfinite(localPos[2])) return true;
        if (std::fabs(remotePos[0]) < 0.001f && std::fabs(remotePos[1]) < 0.001f && std::fabs(remotePos[2]) < 0.001f) return true;
        if (!std::isfinite(remotePos[0]) || !std::isfinite(remotePos[1]) || !std::isfinite(remotePos[2])) return false;
        const float dx = localPos[0] - remotePos[0], dy = localPos[1] - remotePos[1], dz = localPos[2] - remotePos[2];
        return dx * dx + dy * dy + dz * dz <= maxDist * maxDist;
    }

    // a CoopCombatPose transform is usable as a follower target: finite, and a quaternion near unit length.
    inline bool CombatPoseHasValidTransform(const float pos[3], const float rot[4])
    {
        for (int i = 0; i < 3; ++i) if (!(std::fabs(pos[i]) < 1.0e6f)) return false;
        for (int i = 0; i < 4; ++i) if (!std::isfinite(rot[i])) return false;
        const float len2 = rot[0] * rot[0] + rot[1] * rot[1] + rot[2] * rot[2] + rot[3] * rot[3];
        return len2 >= 0.5f && len2 <= 1.5f;
    }

    // a follower we place with LOCATOR::SET_OBJECT_LOCATOR (its pose comes from the host's combat
    // stream, or a dog) needs the root-locator guard, or UpdateRootLocator (exe+1D59650) puts it back.
    inline bool ShouldGuardEnemyFollower(bool combatReplayed, bool isDog) { return combatReplayed || isDog; }

    // the raw CoopEnemyAnim melee stream is Campaign only; No Return keeps the CoopCombatPose channel.
    inline bool ShouldSendLegacyMeleeAnim(bool inNoReturn) { return !inNoReturn; }

    // a follower whose animation comes from the host's combat stream (or a dog) snaps past this distance instead
    // of gliding there in a straight line (was 15 m: a long glide went through walls).
    constexpr float kCombatSnapDist = 6.0f;

    // the first host position of a follower: our copy further than threshold from it (spawned early at another
    // door) jumps there once instead of walking or gliding across the map.
    inline bool ShouldSnapInitialFollower(bool snapped, float errMeters, float threshold = 3.0f)
    {
        return !snapped && errMeters > threshold;
    }

    // AliveSnap is cleared on every epoch change. Never release a
    // client-only enemy on a timer while the authority is still reporting.
    inline bool HostRosterFresh(uint32_t epoch, bool have, float now, float at)
    {
        return epoch && have && now >= at && now - at < 5.0f;
    }

    inline bool UnclaimedHideTimedOut(float nowSec, float hiddenAtSec, float maxSec = 12.0f, bool fresh = false)
    {
        return !fresh && nowSec - hiddenAtSec > maxSec;
    }

    inline bool HoldArcadeTimer(bool fresh, bool placed, bool waiting, float remaining)
    {
        return fresh && placed && waiting && std::isfinite(remaining) && remaining < 0.5f;
    }

    // npc+0x9FC bit 0x02 is isBuddy (dc npc-is-buddy?); clear it, keep every other bit.
    inline uint8_t ClearBuddyFlagByte(uint8_t flags9fc) { return static_cast<uint8_t>(flags9fc & ~0x02u); }

    // the host's combat-pose stream ranges. A No Return arena is small and holds at most 8 wave enemies, so all
    // of them stay streamed whatever the partner's camera sees; Campaign keeps 30 / 38 m.
    inline void CombatStreamRanges(bool inNoReturn, float& pickRange, float& keepRange)
    {
        pickRange = inNoReturn ? 80.0f : 30.0f;
        keepRange = inNoReturn ? 90.0f : 38.0f;
    }

    // the nametag / vote text X scale: the 720-tall virtual width / 1280 (16:9 = 1). An unusable client rect keeps 1, and so does
    // a picture narrower than 16:9: there the engine keeps text 1280 wide and squeezes its height instead (NarrowTextY).
    inline float ClampVoteTextScale(int width, int height)
    {
        if (width < 64 || height < 64) return 1.0f;
        const float s = (720.0f * (static_cast<float>(width) / static_cast<float>(height))) / 1280.0f;
        return s < 1.0f ? 1.0f : (s > 3.0f ? 3.0f : s);
    }

    // Narrower than 16:9 the engine draws text at r * (y + 360 (1 - r)), r = the picture's width / its width at 16:9: the y that ends up at `y`.
    inline float NarrowTextY(float y, int width, int height)
    {
        if (width < 64 || height < 64) return y;
        const float r = 0.5625f * static_cast<float>(width) / static_cast<float>(height);
        return r < 0.999f ? y / r - 360.0f * (1.0f - r) : y;
    }

    // a combat / victim pose fits a segment-0 local TRS buffer of exactly bufJoints joints (hk_Case5: the buffer
    // is a bump allocation of animCnt x 48 B, so nothing may be written past it). Direct writes joints 0 .. srcCount-1;
    // Mapped writes joints up to maxDstJoint and the root translation onto dstT0Joint (-1 = none).
    inline bool CombatPoseFitsBuffer(bool mapped, int srcCount, int maxDstJoint, int dstT0Joint, int bufJoints)
    {
        if (bufJoints <= 0 || srcCount <= 0) return false;
        if (mapped) return maxDstJoint >= 0 && maxDstJoint < bufJoints && (dstT0Joint < 0 || dstT0Joint < bufJoints);
        return srcCount <= bufJoints;
    }

    // ---- enemy combat / victim poses across skeleton variants ----------------------------------------
    // Host and partner spawn the same enemy on different skeletons (Infected: 2696D0B4 = 69 animated segment-0
    // joints, 74EE4562 = 66). A pose packet carries no skeleton id, only its joint count (the sender's segment-0
    // run), so the receiver names the sender's rig by that count among the rigs it has seen on its own enemies,
    // and maps joints by name. A count it has not seen is rejected -- never written by raw index.
    struct EnemyRig {
        uint32_t skelId = 0;
        uint16_t seg0Anim = 0;
        float    bindRootY = 0.0f;
        uint64_t sids[kCoopPoseJoints] = {};    // joint-name hashes of joints 0 .. seg0Anim-1 (0 = unnamed)
    };
    struct EnemyRigTable {
        static constexpr int kMax = 16;
        EnemyRig e[kMax];
        int      count = 0;
        uint32_t version = 0;                   // bumped by every Learn that adds a rig
        const EnemyRig* Find(int seg0Anim) const
        {
            for (int i = 0; i < count; ++i) if (e[i].seg0Anim == seg0Anim) return &e[i];
            return nullptr;
        }
        // true only when a new seg0Anim count is added: the first valid rig per count wins (skeleton assets never
        // change in-process, so the table outlives encounters)
        bool Learn(uint32_t skelId, int seg0Anim, const uint64_t* sids, float bindRootY)
        {
            if (!skelId || !sids || seg0Anim <= 0 || seg0Anim > kCoopPoseJoints || count >= kMax || Find(seg0Anim)) return false;
            EnemyRig& r = e[count++];
            r.skelId = skelId;
            r.seg0Anim = static_cast<uint16_t>(seg0Anim);
            r.bindRootY = bindRootY;
            std::memcpy(r.sids, sids, sizeof(uint64_t) * seg0Anim);
            ++version;
            return true;
        }
    };
    struct CombatPoseMap {
        enum Mode : uint8_t { Direct, Mapped, Reject };
        Mode     mode = Reject;
        uint16_t srcCount = 0, dstCount = 0, matchedCount = 0;
        int16_t  dstT0Joint = -1, maxDstJoint = -1;
        int16_t  srcToDst[kCoopPoseJoints];     // -1 = the copy has no joint of that name
        float    rootYScale = 1.0f;
        uint32_t srcSkelId = 0, dstSkelId = 0;
        float    srcBindRootY = 0.0f, dstBindRootY = 0.0f;
        CombatPoseMap() { for (auto& d : srcToDst) d = -1; }
    };
    constexpr int kCombatMapMinMatched = 16;
    inline const char* CombatPoseModeName(uint8_t m)
    {
        return m == CombatPoseMap::Direct ? "direct" : m == CombatPoseMap::Mapped ? "mapped" : "reject";
    }

    // rxN = joints in the packet; dst* = the local copy's rig. dstSeg0Anim <= 0 (copy's segment table unreadable)
    // keeps the old rule (Direct: the apply writes only while the copy shows that many live joints).
    inline CombatPoseMap::Mode PlanCombatPoseMap(const EnemyRigTable& table, int rxN, uint32_t dstSkelId, int dstSeg0Anim,
        const uint64_t* dstSids, float dstBindRootY, CombatPoseMap& out)
    {
        out = CombatPoseMap{};
        out.dstSkelId = dstSkelId;
        out.dstBindRootY = dstBindRootY;
        out.srcCount = static_cast<uint16_t>(rxN > 0 ? rxN : 0);
        out.dstCount = static_cast<uint16_t>(dstSeg0Anim > 0 ? dstSeg0Anim : 0);
        if (rxN <= 0 || rxN > kCoopPoseJoints) return out.mode = CombatPoseMap::Reject;
        if (dstSeg0Anim <= 0 || rxN == dstSeg0Anim) return out.mode = CombatPoseMap::Direct;
        const EnemyRig* src = table.Find(rxN);
        if (!src || !dstSids) return out.mode = CombatPoseMap::Reject;   // e.g. 66 -> 69 before any local 66 rig is seen
        out.srcSkelId = src->skelId;
        out.srcBindRootY = src->bindRootY;
        posemap::JointMap jm;
        posemap::BuildJointMap(src->sids, rxN, 0, dstSids, dstSeg0Anim, src->skelId, dstSkelId, jm);
        out.matchedCount = jm.matchedCount;
        for (int i = 0; i < rxN; ++i) {
            out.srcToDst[i] = jm.srcToDst[i];
            if (jm.srcToDst[i] > out.maxDstJoint) out.maxDstJoint = jm.srcToDst[i];
        }
        out.dstT0Joint = jm.dstT0Joint;
        out.rootYScale = posemap::ComputeRootYScale(src->bindRootY, dstBindRootY);
        return out.mode = (jm.matchedCount >= kCombatMapMinMatched) ? CombatPoseMap::Mapped : CombatPoseMap::Reject;
    }

    // encounter end sync. 'ss-encounter-manager-1 state SIDs (FNV-1a of the names, checked against the dumped
    // state script): the encounter is over on its success path once it reaches one of these.
    inline bool EncStateComplete(uint64_t state, bool successBool)
    {
        return state == 0xC3FD98C31DBE1BCEull          // encounter-success-continue
            || state == 0x0DE675B82BA7A936ull          // encounter-success-reset (last encounter of the run)
            || state == 0x74B71A560CD7320Aull          // wait-for-post-flow-encounter-complete
            || (state == 0x860726577DC9B85Aull && successBool);   // wait-for-post-flow-run-complete (fail goes there too)
    }

    // Client, seconds since the host's success edge arrived -> the furthest step due. Late partner kills land within
    // ~6 s, HOLDOUT's own forced win fires at +3 s (H1), so the game gets 6 s to finish on its own first.
    enum class EncEndStep : uint8_t { Wait = 0, KillLeftovers = 1, ForceMode = 2, ForceEncounter = 3 };
    inline EncEndStep EncEndStepDue(float sinceHostEnd)
    {
        if (!(sinceHostEnd >= 6.0f)) return EncEndStep::Wait;   // NaN / negative too
        if (sinceHostEnd < 9.0f) return EncEndStep::KillLeftovers;
        return sinceHostEnd < 20.0f ? EncEndStep::ForceMode : EncEndStep::ForceEncounter;
    }

    // HUNTED timer. Client, both survival managers in 'survival-wave-active: take the host's seconds left when they
    // differ by 2 s or more (the barrier head start alone is ~1 s) and both are above 15 s, so the script's one-shot tests
    // (== 13 / <= 11 / == 10 / == 5 / == 0 s: music, spawn cadence, final countdown, the end) are never jumped over. -1 = keep ours.
    inline int HuntedFollowSecs(int hostSecs, int mySecs)
    {
        if (hostSecs <= 15 || mySecs <= 15 || hostSecs > 3600) return -1;
        const int d = hostSecs - mySecs;
        return d >= 2 ? hostSecs - 1 : d <= -2 ? hostSecs + 1 : -1;   // one short: the full step overshot and swung back and forth
    }

    // HUNTED spawns. Each PC runs its own spawner (next = base delay + 1 s per enemy alive HERE), so one count that
    // differs left the client 2-3.5 s behind for minutes. Client, the host has an enemy we never spawned: true = our next
    // spawn is due now. Not while a spawn is already due (a second go would put us one ahead).
    inline bool HuntedSpawnNow(bool spawnDue, int countdown) { return !spawnDue && countdown > 0 && countdown < 600; }

    // slow time on headshot. A local start: the bool rose, or the timer jumped up by more than a poll's countdown (a new
    // headshot restarts it while it runs). Timer in game seconds; beyond 60 s is garbage.
    inline bool SlowTimeStarted(bool prevOn, float prevSecs, bool on, float secs)
    {
        if (!on || !(secs > 0.05f) || secs > 60.0f) return false;
        return !prevOn || secs > prevSecs + 0.15f;
    }

    // receiver of the partner's slow time: start ours, or extend it when the partner's has clearly more left. Never
    // shortens ours, and the near-equal value of our own slowdown coming back (the partner's replayed bullet) is not applied.
    inline bool SlowTimeShouldApply(float partnerSecs, bool on, float mySecs)
    {
        if (!(partnerSecs > 0.05f) || partnerSecs > 60.0f) return false;
        return !on || !(mySecs >= 0.0f) || partnerSecs > mySecs + 0.15f;
    }

    // time-limit modifier. Client: take the host's seconds left when they differ by 0.75 s or more; never into the last
    // 2 s (the end kills the player: each PC reaches it itself, the mutual wipe takes the other). -1 = keep ours.
    inline float TimeLimitFollowSecs(float hostSecs, float mySecs)
    {
        if (!(hostSecs > 2.0f) || hostSecs > 3600.0f || !(mySecs >= 0.0f) || mySecs > 3600.0f) return -1.0f;
        const float d = hostSecs - mySecs;
        return (d >= 0.75f || d <= -0.75f) ? hostSecs : -1.0f;
    }

    // run digest. Extra draws the PC that is behind makes on PRNG category 0B49458E128C35A4 so both sequences line up
    // again (same seed only; 0 = nothing to do; a gap over 64 is not a lag but a different run).
    inline int TrapRngCatchUp(uint32_t mySeed, uint16_t myDraws, uint32_t theirSeed, uint16_t theirDraws)
    {
        if (!mySeed || mySeed != theirSeed || theirDraws <= myDraws) return 0;
        const int d = static_cast<int>(theirDraws) - static_cast<int>(myDraws);
        return d <= 64 ? d : 0;
    }

    // wave clock (ASSAULT / CAPTURE / HUNTED). phase 0 other, 1 countdown to the next wave, 2 wave active;
    // wave = waves spawned so far. Client counting down: the seconds to write into its countdown, -1 = go now (the host
    // already spawned the wave we count down to; every countdown loop ends below 0), or -2 = keep ours.
    // killEnded (ASSAULT / CAPTURE: a wave ends with its last enemy, not by a clock): never behind the host, whose wave would
    // stand there up to 1.3 s before ours exists. Up to 1 s ahead is fine: ours wait hidden for the host's.
    constexpr int kWaveClockKeep = -2;
    inline int WaveClockFollow(int hostPhase, int hostWave, int hostSecs, int myPhase, int myWave, int mySecs, bool killEnded = false)
    {
        if (myPhase != 1 || mySecs < 0 || hostWave < 0 || hostWave > 255) return kWaveClockKeep;   // not counting (or before its init)
        if (hostWave > myWave) return -1;
        if (hostWave < myWave || hostPhase != 1 || hostSecs < 0 || hostSecs > 600) return kWaveClockKeep;
        const int d = hostSecs - mySecs;
        if (killEnded) return d < 0 ? hostSecs : d >= 2 ? hostSecs - 1 : kWaveClockKeep;
        return (d >= 2 || d <= -2) ? hostSecs : kWaveClockKeep;   // 1 s of barrier head start / tick phase is left alone
    }
    // client counting down after wave N while the host is still IN wave N (a host enemy we never had, or its kill
    // not here yet): hold our countdown at kWaveClockHoldSecs, never below. Its loop ends below 0, so an unheld count spawned
    // wave N+1 here alone: parked 12 s, then shown frozen until the host spawned it. WaveClockFollow takes over at the host's count.
    constexpr int kWaveClockHoldSecs = 2;
    inline bool WaveClockHold(int hostPhase, int hostWave, int myPhase, int myWave, int mySecs)
    {
        return myPhase == 1 && hostPhase == 2 && hostWave == myWave && mySecs >= 0 && mySecs < kWaveClockHoldSecs;
    }
    // Client in a wave the host has finished (the host is in a later wave, or counts down after this one): what is still
    // alive here and not on the host's list are enemies the host never had.
    inline bool WaveClockStale(int hostPhase, int hostWave, int myPhase, int myWave)
    {
        return myPhase == 2 && (hostWave > myWave || (hostWave == myWave && hostPhase == 1));
    }
    inline bool WaveClockSeqNewer(uint8_t seq, uint8_t last) { return static_cast<int8_t>(static_cast<uint8_t>(seq - last)) > 0; }
    // the CLIENT's workbench / player menu pauses the shared countdown too. One pause budget, the
    // host's (the engine keeps one per encounter for its one player). Host, 4 Hz: +1 = set the paused bool (the client wants
    // it), -1 = clear it (we set it, the client left, our own player is not at a bench / in the menu), 0 = leave it (our own
    // player's pause belongs to the script's own handlers).
    inline int WaveClockHostPause(bool peerWant, bool localWant, bool paused, bool held, int phase, int secs, int budget)
    {
        if (peerWant && !paused && phase == 1 && secs >= 0 && budget > 0) return 1;
        if (!peerWant && held && paused && !localWant) return -1;
        return 0;
    }
    // client counting down with the host: our paused bool. Our own bench / menu pauses at once (the host follows
    // our edge); the host's pause is ours too, unless it is only our own want the host has not dropped yet (we left < 2 s ago
    // and the host's own player is not at a bench / in the menu). A spent budget pauses nothing (the engine counts on).
    inline bool WaveClockClientPause(bool localWant, bool hostPaused, bool hostWant, int hostBudget, float sinceLocalOff)
    {
        return hostBudget > 0 && (localWant || (hostPaused && (hostWant || sinceLocalOff > 2.0f)));
    }

    // shared pause. Our own pause = the program pause flag, or the game clock stopped while WE did not stop it (the
    // encounter barrier / the partner's pause hold our clock at scale 0, and game-paused? exe+D40660 is true at scale 0 too).
    inline bool LocalPauseSignal(bool clockStopped, bool progPaused, bool clockHeldByUs)
    {
        return progPaused || (clockStopped && !clockHeldByUs);
    }
    // Observed GUI2 path for menu/page-sp-in-game on the ingame stack.
    // The path differs from the name SID. Keep ownership through options pages.
    constexpr uint64_t kPauseRootPath = 0x6AB7693C21DD834Dull;
    struct LocalPause {
        bool menu = false;
        uint64_t signalSince = 0;
        bool Update(uint64_t now, uint64_t top, bool rootOnStack, bool clock, bool prog, bool held) {
            menu = top && top != ~0ull && (top == kPauseRootPath || rootOnStack || menu);
            // Never infer a new pause from a clock we stopped ourselves.
            if (menu || !LocalPauseSignal(clock, prog, held)) signalSince = 0;
            else if (!signalSince) signalSince = now;
            return menu || (signalSince && now - signalSince >= 300);
        }
    };
    // ourCard: a tutorial card of ours runs on this clock, held it would never close.
    inline bool HoldSharedClock(bool barrier, bool localMenu, bool partner, bool ourCard = false) {
        return barrier || localMenu || (partner && !ourCard);
    }
    // A confirmed menu may stay open as long as its peer is still refreshing it.
    // Retain the safety cap for a pause inferred solely from the game clock.
    constexpr uint64_t kPartnerPauseStaleMs = 2500, kPartnerPauseMaxMs = 120000;
    inline bool PartnerPauseHolds(bool paused, uint64_t nowMs, uint64_t lastRxMs, uint64_t sinceMs, bool menu = false)
    {
        return paused && nowMs >= lastRxMs && nowMs - lastRxMs < kPartnerPauseStaleMs && nowMs >= sinceMs
            && (menu || nowMs - sinceMs < kPartnerPauseMaxMs);
    }

    // the client's supply drop once the host's drop with the same number is known: keep it, move it to the host's
    // spawner, or respawn it in the host's look (the look follows the spawner's tag, lambda AD68, and sticks per PC).
    constexpr int kSupplyDropKeep = 0, kSupplyDropMove = 1, kSupplyDropRespawn = 2;
    inline int SupplyDropPlan(uint64_t ourSpawner, uint64_t hostSpawner, uint64_t ourLook, uint64_t hostLook)
    {
        if (!hostSpawner) return kSupplyDropKeep;
        if (hostLook && hostLook != ourLook) return kSupplyDropRespawn;
        return hostSpawner == ourSpawner ? kSupplyDropKeep : kSupplyDropMove;
    }

    // start beside the host (coop.cpp TickStartSpot). Spot i around a frame q (x, y, z, w): local right, left, behind,
    // in front (+x / -x / -z / +z) flattened to the ground plane, kStartSpotSide away. false = bad index / NaN / straight up.
    constexpr int   kStartSpotCandidates = 4;
    constexpr float kStartSpotSide = 0.9f;
    inline bool StartSpotOffset(const float q[4], int i, float out[3])
    {
        static constexpr float kDir[kStartSpotCandidates][2] = { { 1.0f, 0.0f }, { -1.0f, 0.0f }, { 0.0f, -1.0f }, { 0.0f, 1.0f } };
        if (i < 0 || i >= kStartSpotCandidates) return false;
        for (int k = 0; k < 4; ++k) if (!std::isfinite(q[k])) return false;
        const float vx = kDir[i][0], vz = kDir[i][1];
        // v' = v + w t + u x t, t = 2 (u x v), u = q.xyz, v = (vx, 0, vz)
        const float tx = 2.0f * (q[1] * vz), ty = 2.0f * (q[2] * vx - q[0] * vz), tz = -2.0f * (q[1] * vx);
        const float rx = vx + q[3] * tx + (q[1] * tz - q[2] * ty);
        const float rz = vz + q[3] * tz + (q[0] * ty - q[1] * tx);
        const float len = std::sqrt(rx * rx + rz * rz);
        if (!(len > 1.0e-3f)) return false;
        out[0] = rx / len * kStartSpotSide;
        out[1] = 0.0f;
        out[2] = rz / len * kStartSpotSide;
        return true;
    }
    // A nearby partner is never evidence that our spawn needs correction.
    inline bool StartSpotEncounter(bool hub, uint32_t epoch) { return !hub && epoch != 0; }
    inline bool DifferentStartSpawners(uint64_t own, uint64_t host) {
        return own && host && own != ~0ull && host != ~0ull && own != host;
    }

    // a streamed enemy copy's root plays the owner's 30 Hz positions back at a steady pace: from where the copy was
    // drawn when the newest one arrived to the newest one, over one measured packet interval (u = 0..1). Easing toward the
    // newest target by a = dt*22 moved in 30 Hz steps on a 40 fps host (half a step per frame).
    inline float FollowLerpU(float sinceArrival, float stepSecs) {
        if (!(stepSecs > 0.0f)) return 1.0f;
        const float u = sinceArrival / stepSecs;
        return u < 0.0f ? 0.0f : (u > 1.0f ? 1.0f : u);
    }
    inline float FollowStepSecs(float prevStep, float gap) {   // smoothed packet interval; ignores bursts and gaps
        if (!(gap > 0.005f && gap < 0.25f)) return prevStep;
        const float s = prevStep * 0.75f + gap * 0.25f;
        return s < (1.0f / 60.0f) ? (1.0f / 60.0f) : (s > 0.1f ? 0.1f : s);
    }

}   // namespace coop
