// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#pragma once
// pure, engine-free 2-player aggro split decision (tested offline in psychies/tests/test_nrlook.cpp).
// Host side: an enemy that knows about the host's real Player never picks the partner's puppet on its own (the
// engine's target scoring gives every non-Player target FLT_MAX, exe+6D2220 / exe+6D2650), so the host decides per
// enemy whom it should go for and forces that with npc-force-target / npc-prefer-target.

#include <cmath>
#include <cstdint>

namespace coop::aggro {

enum class AggroTarget : uint8_t { NativeHost = 0, Partner = 1 };

// A held pair owns its animation even during a previous foe hold.
inline AggroTarget PairedTarget(bool remoteStream, bool hostPair, bool hostBuddyPair, AggroTarget other)
{
    if (remoteStream) return AggroTarget::Partner;
    return hostPair || hostBuddyPair ? AggroTarget::NativeHost : other;
}

// failed or blocked delegation does not give a host enemy knowledge of the guest.
inline AggroTarget EffectiveTarget(AggroTarget wanted, bool delegated, bool forced)
{
    return wanted == AggroTarget::Partner && (delegated || forced) ? AggroTarget::Partner : AggroTarget::NativeHost;
}
inline void CountTransfer(AggroTarget before, AggroTarget after, int& host, int& partner)
{
    if (before == after) return;
    const int delta = after == AggroTarget::Partner ? 1 : -1;
    host -= delta;
    partner += delta;
}

// exactly one of us is down: the other one's PC runs every enemy and they all go for him. The downed one is ignored by NPCs, but his PC's
// enemies still know a real Player there, so without this they would stand without a target. +1 only the partner stands, -1 only the host, 0 no rule.
inline int StandingSide(bool hostDown, bool partnerDown) { return hostDown == partnerDown ? 0 : hostDown ? 1 : -1; }
// what an enemy knows of the one who stands: in the fight with the downed one (certain, missing or lost), it is certain of him at once. One that
// has already lost him searches on, and one that is calm or merely heard something stays so.
inline int64_t AwareOfStanding(int64_t ofDowned, int64_t ofStanding) { return ofDowned >= 2 && ofStanding < 2 ? 2 : ofStanding; }

struct AggroInput {
    float dHost = 0, dPartner = 0;          // metres from the enemy to the host / the partner's puppet
    bool  partnerAlive = false;
    bool  partnerHitRecent = false;         // the partner hurt this enemy within the last few seconds
    bool  hostHitRecent = false;            // the host hurt it (a client-run enemy shot by the host turned back to him)
    bool  partnerAware = false;             // it perceives the partner's copy (awareness > 0, or its AI runs on the partner's PC)
    bool  inMeleeWithHost = false;
    AggroTarget cur = AggroTarget::NativeHost;
    float sinceLastSwapSec = 0;
    float sinceQuickSwapSec = 1000.0f;      // since it last changed sides within kAggroSettleSec of the change before
    int   hostCount = 0, partnerCount = 0;  // alerted enemies currently on each player
    int   side = 0;                         // StandingSide
};

constexpr float kAggroHitPull = 4.0f;       // a partner hit counts as being this much closer
constexpr float kAggroMaxPartnerDist = 32.0f;
constexpr float kAggroPeelDist = 4.5f;      // closer than this: swap at once, cooldown or not
constexpr float kAggroHysteresis = 2.5f;
constexpr float kAggroCooldownSec = 2.0f;   // asked for 4 s (63 of 163 hand-offs went back at 2.0-2.5 s); kAggroSettleSec covers those close calls, so a clear swap still goes at 2 s
constexpr float kAggroSplitHoldSec = 8.0f;  // the count-based split (both ways) re-balances an enemy at most this often
constexpr float kAggroSwapMaxDist = 28.0f;
constexpr float kAggroSplitMaxDist = 24.0f;
// 2-PC host: 207 hand-offs (9), 49 of them back at the first pass after the 2 s cooldown = the rules
// fed each other (a split sends an enemy to the farther player by up to the hysteresis, the distance rule sends it back at the
// same 2.5 m; the split-back and the lifted 28 m cap doubled the paths). A close call and a pack split now wait
// kAggroSettleSec, the split band is half the hysteresis, and the hysteresis grows with distance (2.5 m is nothing at 30 m).
constexpr float kAggroSettleSec = 6.0f;
// a hit-and-run enemy (Rat King stalker) runs from the player whose PC runs it towards the other one, so the big lead that
// may swap right after the cooldown is its own doing: 19:35:55-19:36:31, 4 swaps back 2.0-3.5 s after the last. After one quick
// swap the big lead waits kAggroSettleSec too, for this long.
constexpr float kAggroRingSec = 20.0f;
constexpr float kAggroSplitBand = 1.25f;
constexpr float kAggroHystFrac = 0.15f;

inline AggroTarget DecideAggroTarget(const AggroInput& in, const char** why = nullptr)   // why (the rule that decided, for the log)
{
    using T = AggroTarget;
    const auto r = [why](T t, const char* w) { if (why) *why = w; return t; };
    if (!in.partnerAlive) return r(T::NativeHost, "no partner");
    if (in.side) return in.side > 0 ? r(T::Partner, "we are down") : r(T::NativeHost, "the partner is down");   // at once, wherever it is
    if (!std::isfinite(in.dHost) || !std::isfinite(in.dPartner)) return r(T::NativeHost, "no partner");
    if (in.inMeleeWithHost) return r(in.cur, "melee");                // never yank an enemy off an active melee / grab
    const float effPartner = in.dPartner - (in.partnerHitRecent ? kAggroHitPull : 0.0f);
    const float effHost = in.dHost - (in.hostHitRecent ? kAggroHitPull : 0.0f);
    if (in.dPartner > kAggroMaxPartnerDist && !in.partnerAware) return r(T::NativeHost, "range cap");   // no partner-only range cap once it knows the partner (the host has none)
    // urgent close-range peel (ignores the cooldown)
    if (in.cur == T::NativeHost && in.dPartner < kAggroPeelDist && effPartner + kAggroHysteresis < effHost) return r(T::Partner, "peel");
    if (in.cur == T::Partner && in.dHost < kAggroPeelDist && effHost + kAggroHysteresis < effPartner) return r(T::NativeHost, "peel");
    if (in.sinceLastSwapSec < kAggroCooldownSec) return r(in.cur, "cooldown");
    // distance hysteresis (grows with distance; a close call, inside twice the hysteresis, waits kAggroSettleSec)
    const float dNear = in.dHost < in.dPartner ? in.dHost : in.dPartner;
    const float hyst = kAggroHystFrac * dNear > kAggroHysteresis ? kAggroHystFrac * dNear : kAggroHysteresis;
    const bool settled = in.sinceLastSwapSec >= kAggroSettleSec;
    const bool bigLeadOk = settled || in.sinceQuickSwapSec >= kAggroRingSec;
    // a distance swap that leaves the receiving side 2+ ahead (counts include this enemy) needs the close-call margin too.
    // 2-PC host: waves 20-28 m out went 6/0 -> 0/6 and 5/0 -> 0/5 on 3.5-4.5 m leads, then came back one by one (24 of 73 swaps).
    const bool pileP = in.partnerCount > 0 && in.partnerCount >= in.hostCount;
    const bool pileH = in.hostCount > 0 && in.hostCount >= in.partnerCount;
    if (in.cur == T::NativeHost && (in.dPartner <= kAggroSwapMaxDist || in.partnerAware) && effPartner + hyst < effHost
        && ((settled && !pileP) || (bigLeadOk && effPartner + 2.0f * hyst < effHost))) return r(T::Partner, "distance");   // || partnerAware   // hyst, settle   // pileP
    if (in.cur == T::Partner && effHost + hyst < effPartner && ((settled && !pileH) || (bigLeadOk && effHost + 2.0f * hyst < effPartner))) return r(T::NativeHost, "distance");   // pileH
    if (!settled) return r(in.cur, "settling");                       // no pack split within kAggroSettleSec of a swap
    // side by side: split the pack
    // never off a player it is in close quarters with (< kAggroPeelDist): host 23:52:13.926 31C7DEAED6ADBC22 split back
    // 1.4 m from the partner (one host hit), the client's copy then lost its gun and the host's AI fed it back as "foe" 2.1 s later
    if (in.cur == T::NativeHost && in.dHost >= kAggroPeelDist && in.dPartner <= kAggroSplitMaxDist && std::fabs(effHost - effPartner) <= kAggroSplitBand   // band   // dHost
        && in.hostCount >= in.partnerCount + 2 && in.sinceLastSwapSec >= kAggroSplitHoldSec)   // hold
        return r(T::Partner, "split");
    // ... and back: the split was one-way (2-PC: "alerted=3 host=0 partner=3" side by side stayed so)
    if (in.cur == T::Partner && in.dPartner >= kAggroPeelDist && in.dHost <= kAggroSplitMaxDist && std::fabs(effHost - effPartner) <= kAggroSplitBand   // band   // dPartner
        && in.partnerCount >= in.hostCount + 2 && in.sinceLastSwapSec >= kAggroSplitHoldSec)   // hold (16 passes swapped one enemy each way at once)
        return r(T::NativeHost, "split back");
    return r(in.cur, "");
}

// each PC spawns its own waves, the guest up to ~3 s later. An enemy handed over before the guest has it stands frozen on the host
// until then (24 of 212 hand-offs, 0.25-2.98 s), and a third of all hand-offs come within 1.5 s of the spawn.
constexpr float kSpawnHoldSec = 1.5f;
inline bool GuestMayLackIt(float knownForSec) { return !(knownForSec >= kSpawnHoldSec); }

inline bool PartnerHitIsRecent(float nowSec, float lastHitSec, float windowSec = 4.0f)
{
    return lastHitSec > 0.0f && nowSec - lastHitSec <= windowSec;
}

// every delegation slot is taken and one more enemy should go for the partner. Index of the delegated enemy
// to hand back to the host = the one farthest from the partner, if it is more than `margin` m farther than the newcomer; else -1.
constexpr float kCapSwapMargin = 5.0f;
inline int PickCapSwap(const float* dPartner, int n, float candDist, float margin)
{
    if (!dPartner || n <= 0 || !std::isfinite(candDist)) return -1;
    int best = -1;
    for (int i = 0; i < n; ++i)
        if (std::isfinite(dPartner[i]) && (best < 0 || dPartner[i] > dPartner[best])) best = i;
    return (best >= 0 && dPartner[best] > candDist + margin) ? best : -1;
}

// each player and each AI companion is real only on its owner's PC; the other PC has a posed copy. An enemy whose AI runs
// on one PC and fights the OTHER side's character there (a melee / grab pairs it with that copy, or it targets that copy from closer
// than kFoeNearDist) must be run by that side, so the real character takes the attack and both PCs show the real paired animation.
// +1 = the partner's side must run it, -1 = the host's side, 0 = no rule (the distance split decides). A pairing decides over a target.
constexpr float kFoeNearDist = 4.0f;
constexpr float kFoeHoldSec = 6.0f;         // the side is kept this long after the last sighting (no distance swap mid-fight)
inline int FoeSide(bool meleeHostSide, bool meleePartnerSide, bool targetsHostSide, float dHostSide, bool targetsPartnerSide, float dPartnerSide)
{
    if (meleeHostSide != meleePartnerSide) return meleeHostSide ? -1 : 1;
    if (meleeHostSide) return 0;
    const bool p = targetsPartnerSide && dPartnerSide < kFoeNearDist;   // NaN fails
    const bool h = targetsHostSide && dHostSide < kFoeNearDist;
    return p == h ? 0 : (p ? 1 : -1);
}
// while one of us is down, no fight with his companion keeps an enemy on his side
inline bool FoeHoldCounts(int foeSide, int side) { return foeSide * side >= 0; }

// ss-wave-manager-infected-zoner keeps every infected wave enemy inside a zone that follows 'player = on the host the HOST
// only. A host-run one follows the player it knows (only one of them) or else the nearer one, with a margin both ways; true = the partner.
constexpr float kZoneSwapMargin = 5.0f;
// npc-get-awareness / npc-make-aware-of levels are states, not a scale: 0 none, 1 potential, 2 certain, 3 missing, 4 lost
// (engine exe+6BFBA0; the game's own fight scripts attack with 2). make-aware-of forces the state, so 3 / 4 pull a certain enemy off its target.
constexpr uint64_t kAwareCertain = 2;
// the level to give the partner's copy so a wave knows both players (0 = leave it): only an enemy that has not noticed the partner yet
inline int64_t MirrorAware(int64_t hostAware, int64_t partnerAware)
{
    return partnerAware < 2 && hostAware > partnerAware ? (hostAware < 4 ? hostAware : 4) : 0;
}
// the level an enemy wakes with on the client = the more alarmed of the host's (its view of our copy) and what the client's own
// copy already knows (it keeps perceiving): the host's "lost" / "potential" pulled a copy that was certain of our player off him
inline uint8_t TakeAware(uint8_t hostAlert, int64_t ownAware)
{
    constexpr uint8_t kAlarm[5] = { 0, 1, 4, 3, 2 };   // by level: certain > missing > lost > potential > none
    const uint8_t host = hostAlert ? hostAlert : 4;    // no level from the host: lost, as before
    return ownAware > 0 && ownAware <= 4 && host <= 4 && kAlarm[ownAware] > kAlarm[host] ? static_cast<uint8_t>(ownAware) : host;
}
constexpr float kZoneHoldSec = 4.0f;        // a moved zone stays at least this long
inline bool ZoneOnPartner(bool onPartner, float dHost, float dPartner, bool knowsHost, bool knowsPartner, int side = 0)
{
    if (side) return side > 0;
    if (!std::isfinite(dHost) || !std::isfinite(dPartner)) return false;
    if (knowsHost != knowsPartner) return knowsPartner;
    return onPartner ? dPartner <= dHost + kZoneSwapMargin : dPartner + kZoneSwapMargin < dHost;
}

// the partner's copy leaves no scent trail on the host; its recent positions (xyz triples) stand in for one. A dog smells it
// within kDogSniffCopyDist of the copy or kDogSniffTrailDist of a trail point.
// shortcut: fixed radii -- the dog's own scent range is its sensor settings +0x34 (exe+5D61A0), unread; read it if dogs react too late / early.
constexpr float kDogSniffCopyDist = 6.0f, kDogSniffTrailDist = 2.5f;
inline bool DogSmellsPartner(const float* trail, int n, const float dog[3], const float copy[3])
{
    const auto within = [dog](const float* p, float r) {
        const float dx = p[0] - dog[0], dy = p[1] - dog[1], dz = p[2] - dog[2];
        return dx * dx + dy * dy + dz * dz <= r * r;   // NaN fails
    };
    if (copy && within(copy, kDogSniffCopyDist)) return true;
    for (int i = 0; trail && i < n; ++i) if (within(trail + 3 * i, kDogSniffTrailDist)) return true;
    return false;
}

}   // namespace coop::aggro

namespace coop {

// weapons whose fire path only works when the holder is the real Player. ProcessWeapon (exe+118A970) takes the
// def[+0xE8] branch, casts the owner to Player* (exe+DA5C20, 0 for an NPC) and reads [owner+0x2F88] unchecked
// (exe+117EFA2 AV, 2-PC boss crash). npc-fire-weapon on a co-op copy holding one = that crash.
constexpr uint64_t kFlamethrowerSid = 0x4C371CCAC251202FULL;   // SID("flamethrower")
inline bool IsPlayerOnlyNpcFireWeapon(uint64_t weaponSid)
{
    return weaponSid == kFlamethrowerSid;
}

// either peer can kill a reinforcement before its counterpart spawns.
inline bool ShouldRecordPreSpawnKill(bool /*isHost*/, bool inNoReturn, bool inHub, bool isDead, bool existsHere, bool isPuppet)
{
    return inNoReturn && !inHub && isDead && !existsHere && !isPuppet;
}

inline bool FoeTakeSettling(float now, float takeAt, bool paired)
{
    return !paired && takeAt >= 0.0f && now >= takeAt && now - takeAt < 1.5f;
}

inline bool DelegationHeld(bool victim, bool melee, bool deathPose)
{
    return victim || melee || deathPose;
}

inline bool EnemyThrowMoving(uint64_t item, const float velocity[3])
{
    if (!item || item == ~0ull) return false;
    const float v2 = velocity[0]*velocity[0] + velocity[1]*velocity[1] + velocity[2]*velocity[2];
    return std::isfinite(v2) && v2 > 0.1f * 0.1f;
}

// Native Arcade wave copies use FNV-1a(base + "-" + ordinal). Only the
// five verified Arcade spawners are eligible, never arbitrary incoming IDs.
inline uint64_t ArcadeReinforcementBase(uint64_t npc)
{
    constexpr uint64_t bases[] = {
        0x5851437A6BF69E06ull, 0x5851427A6BF69C53ull, 0x5851417A6BF69AA0ull, // runner-reinf-1..3
        0x38FC937F2861D939ull, 0xE5027EFF3F3C2724ull // clicker, shambler
    };
    constexpr uint64_t prime = 1099511628211ull;
    for (const auto base : bases) {
        const auto prefix = (base ^ '-') * prime;
        for (unsigned i = 0; i < 3; ++i)
            if (((prefix ^ ('0' + i)) * prime) == npc) return base;
    }
    return 0;
}

// a pre-killed enemy that exists here now dies here -- unless the host reports it alive or we already follow it
inline bool ShouldKillPreKilledEnemy(bool inPreKilled, bool aliveOnHost, bool isFollower)
{
    return inPreKilled && !aliveOnHost && !isFollower;
}

// a partner's gunshot hit gets a real bullet hit reaction (the puppet's replayed bullet counts as friendly
// and is refused), at most once per enemy every `cooldown` s. Never on the client, never for a script-mode follower.
// lastReact < 0 = never reacted; a clock that went back allows it.
inline bool ShouldBulletReact(bool isHost, bool isFollower, float now, float lastReact, float cooldown)
{
    if (!isHost || isFollower) return false;
    return lastReact < 0.0f || now < lastReact || now - lastReact >= cooldown;
}

// a PlayVoxInternalNoLock call is forwarded only while capturing, when the line actually played
// (result 0 / 1; 2+ = refused / busy / error), from a known speaker process and with a line.
inline bool ShouldCaptureVoxPlay(bool captureOn, uint32_t playResult, uint32_t speakerPid, uint64_t lineSid)
{
    return captureOn && playResult < 2 && speakerPid != 0 && lineSid != 0;
}

// SoundInitAttached (exe+1DD7630) ORs init+0x60 with 2 (one-shot) or 1 (looping / streamed) before it returns.
// Only mode-3 (at a joint) one-shots are synced -- a replayed loop would never stop on the partner's PC.
inline bool IsOneShotAttachedSfx(uint32_t initFlags60, uint32_t attachMode, uint64_t soundSid)
{
    return soundSid != 0 && attachMode == 3 && (initFlags60 & 2u) != 0 && (initFlags60 & 1u) == 0;
}

// an enemy's sounds / voice lines are taken only from its AI owner (split authority): the client takes them
// from the host (slot 0) for host-owned enemies, the host from a client for the enemies it delegated to that client.
inline bool IsFromEnemyAiOwner(bool imHost, uint8_t senderSlot, bool clientOwned)
{
    return imHost ? clientOwned : (senderSlot == 0 && !clientOwned);
}

// our own player's sounds go both ways, enemy sounds only from the host. Separate budgets, so enemies never starve our own player's sounds; host enemy sounds only within
// maxEnemyDistSq of the partner's copy (enemyDistSq < 0 = the partner's position is not known: allowed).
inline bool ShouldSendCoopSfxSplit(bool isHost, bool isLocalPlayer, bool isEnemy, int localSentThisSec, int maxLocalPerSec,
                                   int enemySentThisSec, int maxEnemyPerSec, float enemyDistSq, float maxEnemyDistSq)
{
    if (isLocalPlayer) return localSentThisSec < maxLocalPerSec;
    if (isHost && isEnemy)
        return enemySentThisSec < maxEnemyPerSec && (enemyDistSq < 0.0f || enemyDistSq <= maxEnemyDistSq);
    return false;
}

// a partner copy that replays the partner's anim lists fires their clip sounds (footsteps, foley) itself, so
// the synced body sounds (joint != 0) would play twice. A cross-rig copy (lists dropped -> native base) is silent and
// needs them. Weapon / backpack sounds (joint 0) are not clip effects on the copy: always played.
inline bool ShouldPlayRemoteLocalSfx(uint64_t jointSid, bool slotReplayedRecently)
{
    return jointSid == 0 || !slotReplayedRecently;
}

// lastMs = the anim frame clock at the slot's last replayed list (0 = none). A stamp ahead of the clock is not trusted.
inline bool ReplayedWithin(long nowMs, long lastMs, long windowMs)
{
    if (lastMs == 0) return false;
    const long age = nowMs - lastMs;
    return age >= 0 && age <= windowMs;
}

// normal lethal blow damage for syncing a partner's enemy kill onto the host.
// Using 1.0e6f imparted nuclear ragdoll impulse and flung corpses into the air.
inline float KillAttackDamage(float curHealth)
{
    if (curHealth > 0.0f && curHealth < 5000.0f)
        return (curHealth + 50.0f > 150.0f) ? (curHealth + 50.0f) : 150.0f;
    return 250.0f;
}

// the damage of a relayed bullet hit (NEVT_COOP_ENEMY_HIT) as the engine picks the reaction by it: a human's stumble needs
// 10, the strong ones behind cover 34 (row +0x88, exe+5FC350). Never cut it here: ReactionOnlyDamage keeps the enemy alive.
inline float ReactionHitDamage(float reportedDamage)
{
    return (reportedDamage > 0.5f && reportedDamage < 5000.0f) ? reportedDamage : 10.0f;
}

// what such a hit may take off the health (hk_CoopHealthApplyDamage; the exact health comes with NEVT_COOP_ENEMY). Room for a
// 4x multiplier: the engine scales behind this hook (exe+1FEB9A0), No Return modifiers by up to 2.
inline float ReactionOnlyDamage(float health, float amount)
{
    const float maxSafe = health > 1.0f ? (health - 1.0f) * 0.25f : 0.0f;
    return amount < maxSafe ? amount : maxSafe;
}

// the engine clock (exe: seconds * 1.2884902e12). A flinch younger than 0.06 s is the one the partner copy's 0-damage bullet
// played for the very shot whose real hit comes now: it would lock every stumble out for 0.25-0.35 s (row +0x5C, exe+605F30).
inline bool FlinchOfSameShot(int64_t now, int64_t startedAt, uint8_t layer)
{
    return layer != 0 && now >= startedAt && now - startedAt < 77309412000LL;   // layer 0 = a full-body reaction: stays
}

// no change of owner while a full-body hit reaction (stun, knee drop, stagger, knock-down) plays: the take's npc-teleport-to
// ends it on both PCs. Steady fire holds an enemy 6 s at most (longest stun seen 5.5 s).
struct ReactHold {
    float since = -1.0f;
    bool Held(bool reacting, float now) {
        if (!reacting) since = -1.0f;
        else if (since < 0.0f) since = now;
        return reacting && now - since < 6.0f;
    }
};

// an enemy that changes sides while it runs, runs on: the velocity of its streamed place (step at speed m/s), or why it doesn't
// (nullptr = it does). yaw = the way it faces: sideways or backwards (aiming) the engine would turn it round first.
inline const char* RunOnVelocity(const float step[3], float speed, float yaw, float& vx, float& vz)
{
    vx = vz = 0.0f;
    const float x = step[0], z = step[2], d = std::hypot(x, z);
    if (!(speed >= 2.0f) || !(d > 1.0e-4f)) return "it doesn't run";
    if (!(speed <= 7.0f)) return "a jump";
    if (!(std::fabs(step[1]) * speed <= 1.5f * d)) return "up or down";
    if (!(x * std::sin(yaw) + z * std::cos(yaw) >= 0.7071f * d)) return "sideways";
    vx = x / d * speed;
    vz = z / d * speed;
    return nullptr;
}

// our player's bottle / brick hit this enemy process in the last 0.5 s. note = pid << 32 | GetTickCount
inline bool ThrowHitFresh(uint64_t note, uint32_t pid, uint32_t nowMs)
{
    return pid != 0 && static_cast<uint32_t>(note >> 32) == pid && nowMs - static_cast<uint32_t>(note) < 500u;
}

// the unit travel direction of an injected hit, from the attacker's chest to the hit point (engine: AttackInfo +0x120,
// exe+1155360 writes normalize(bullet end - start)). False: no usable direction, leave the engine's default.
inline bool HitTravelDir(const float attackerFeet[3], const float hit[3], float out[3])
{
    const float d[3] = { hit[0] - attackerFeet[0], hit[1] - (attackerFeet[1] + 1.4f), hit[2] - attackerFeet[2] };
    const float len2 = d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
    if (!(d[0] * d[0] + d[2] * d[2] > 0.01f) || !(len2 < 1.0e8f)) return false;   // on top of it, NaN or absurd
    const float k = 1.0f / std::sqrt(len2);
    for (int i = 0; i < 3; ++i) out[i] = d[i] * k;
    return true;
}

// on the client, yield follower positioning & host combat-pose whenever the local player is
// actively grabbing / melee-struggling with that enemy so the host's standing pose never fights the grab.
inline bool LocalMeleeActive(uint64_t attack, uint64_t action)
{
    return attack == 1 || (action && action != ~0ull);
}
inline bool PairedWithPlayer(uint64_t npcPair, uint64_t characterPair)
{
    return npcPair == 1 || characterPair == 1;
}
inline bool ShouldStreamLocalGrab(bool playerInMelee, bool npcInMeleeWithPlayer, bool npcDead)
{
    return playerInMelee && npcInMeleeWithPlayer && !npcDead;
}

// grab guard: the partner's enemy copies are blind and deaf (script mode), so the engine offered a stealth grab
// on enemies that were hunting the partner. The host sends each enemy's awareness of the partner's copy (0-7, at
// least 1 while it targets the partner) in CoopEnemyState.flags bit2-4; the partner raises its copy to that level.
inline uint8_t HostAlertLevel(int64_t awarenessOfPartner, bool targetsPartner)
{
    const int64_t l = awarenessOfPartner > 0 ? awarenessOfPartner : (targetsPartner ? 1 : 0);
    return static_cast<uint8_t>(l > 7 ? 7 : l);
}
inline uint8_t PackHostAlert(uint8_t flags, uint8_t level) { return static_cast<uint8_t>((flags & 0xE3u) | ((level & 7u) << 2)); }
inline uint8_t HostAlertFromFlags(uint8_t flags) { return static_cast<uint8_t>((flags >> 2) & 7u); }
// awareness did not stop the grab (copies were already aware 3-4): the copy is script mode, so the engine treats it
// as off guard. The partner blocks grab moves (player-disable-grab-melee-moves, per frame) while an alerted, unstunned
// host enemy within 2.5 m faces it (forward . to-player > 0.34, about +-70 deg). From behind or stunned: grab allowed.
constexpr uint8_t kEnemyFlagHostStunned = 0x20;
constexpr uint8_t kEnemyFlagClientOwned = 0x40;   // host delegated this enemy's AI to the client
constexpr float   kGrabBlockDist = 2.5f;
inline bool ShouldBlockGrab(uint8_t hostAlert, bool hostStunned, float dist, float facingDot)
{
    return hostAlert > 0 && !hostStunned && dist < kGrabBlockDist && facingDot > 0.34f;
}
// a body that rises > 0.75 m or slides > 3 m within 2 s of dying was flung

// split-authority enemy AI helpers:
// When the host assigns an enemy to AggroTarget::Partner (No Return encounter), the client runs that
// enemy's real native AI against the real local Player (real melee swings, Infected lunges/grabs,
// flanking, native player bullet damage, native anti-stealth-grab) and streams its 30 Hz pose back.
inline bool ShouldClientOwnEnemy(bool isHost, bool inNoReturn, bool inHub, uint8_t flags)
{
    return !isHost && inNoReturn && !inHub && (flags & 1u) == 0 && (flags & kEnemyFlagClientOwned) != 0;
}

inline bool ShouldAcceptCombatPose(bool isHost, bool isClientOwnedOnHost, bool isClientOwnedLocal)
{
    return isHost ? isClientOwnedOnHost : !isClientOwnedLocal;
}

// No Return friendly AI companion sync & paired-melee look-lock protection.
constexpr uint8_t kBuddyFlagAlive       = 0x01;
constexpr uint8_t kBuddyFlagArmed       = 0x02;
constexpr uint8_t kBuddyFlagInMelee     = 0x08;
constexpr uint8_t kBuddyFlagAiHidden    = 0x10;   // enemy AI leaves the real companion alone now (copy: npc-set-ignore)

inline bool ShouldAbortLocalMeleeOnEnemyDeath(bool npcInMeleeWithPlayer, bool isLocalGrabNpc, bool playerHasMeleeAction)
{
    return npcInMeleeWithPlayer || (isLocalGrabNpc && playerHasMeleeAction);
}

inline bool ShouldDisableMeleeOnPartnerGrabbedEnemy(bool isPartnerExecVictim, bool nearPartnerBuddyInMelee, bool isLocallyOwned)
{
    return isPartnerExecVictim || (nearPartnerBuddyInMelee && !isLocallyOwned);
}

// spawn remote buddy copy in No Return (both Hideout -- e.g. Yara's Lev -- and encounters).
// in the Hideout only once its pose stream reached us there (havePos). A partner still finishing the encounter keeps
// announcing its companion; its poses carry the encounter's epoch and are dropped here, so the copy stood still beside our player.
inline bool ShouldSpawnRemoteBuddyCopy(bool inNoReturn, bool inHub, bool buddyAlive, uint64_t buddySid, bool hasCopy, bool havePos)
{
    return inNoReturn && buddyAlive && buddySid != 0 && !hasCopy && (!inHub || havePos);
}

// the partner's companion has the name of a living companion of our own world (both PCs drew the same buddy for the
// card): a copy would show it twice. The host keeps its own and shows no copy; the client's own one mirrors the host's.
enum class RemoteBuddyPlan : uint8_t { SpawnCopy, NoCopy, AdoptOwnAsMirror };
inline RemoteBuddyPlan PlanRemoteBuddy(bool isHost, bool sameCompanionHere)
{
    if (!sameCompanionHere) return RemoteBuddyPlan::SpawnCopy;
    return isHost ? RemoteBuddyPlan::NoCopy : RemoteBuddyPlan::AdoptOwnAsMirror;
}

inline bool ShouldSendBuddyUpdate(uint64_t prevSid, uint64_t prevLook, uint64_t prevWpn, uint8_t prevFlags,
                                  uint64_t curSid, uint64_t curLook, uint64_t curWpn, uint8_t curFlags,
                                  float sinceLastSendSec, float heartbeatSec = 2.0f)
{
    if (prevSid != curSid || prevLook != curLook || prevWpn != curWpn || prevFlags != curFlags) return true;
    return (curFlags & kBuddyFlagAlive) != 0 && sinceLastSendSec >= heartbeatSec;
}

// world-position footstep/surface SFX sync (SoundInitAtPosition exe+1DD7A00 -> play-sound-at-bound-frame).
// Sentinel joint value in CoopSfxEntry.joint (no wire size or protocol bump).
constexpr uint64_t kCoopSfxPosJoint = ~0ull;

inline bool IsOneShotPosSfx(uint32_t initFlags60, uint64_t soundSid)
{
    return soundSid != 0 && (initFlags60 & 2u) != 0 && (initFlags60 & 1u) == 0;
}

inline bool IsPosSfxNearPlayerFeet(uint32_t ownerPid, uint32_t localPid,
                                   float sx, float sy, float sz,
                                   float px, float py, float pz)
{
    if (ownerPid != 0) return localPid != 0 && ownerPid == localPid;
    if (!std::isfinite(sx) || !std::isfinite(sy) || !std::isfinite(sz)
        || !std::isfinite(px) || !std::isfinite(py) || !std::isfinite(pz))
        return false;
    const float dx = sx - px, dz = sz - pz, dy = std::fabs(sy - py);
    return (dx * dx + dz * dz) <= (0.85f * 0.85f) && dy <= 0.55f;
}

// Partner's world-position footsteps (kCoopSfxPosJoint) AND anim-effect foot/body sounds (unk4 == 4)
// replay in 3D world space at the partner puppet's feet (owner=0) to bypass c-lev-1 buddy attenuation.
inline bool ShouldReplaySfxAtWorldPos(uint64_t enemyNpc, uint64_t jointSid, uint8_t unk4)
{
    return enemyNpc == 0 && (jointSid == kCoopSfxPosJoint || unk4 == 4u);
}

// the spawner's handle (+0x60 slot, +0x68 process id) moves to every process it spawns. Unchanged after our
// spawn = the engine moved the level's own spawn instead of making a copy (nothing to rename).
inline bool SpawnHandleMoved(uint64_t beforeSlot, uint32_t beforePid, uint64_t afterSlot, uint32_t afterPid)
{
    return afterSlot != 0 && afterPid != 0 && (afterSlot != beforeSlot || afterPid != beforePid);
}

// kill-entity would kill the spawner's live spawn instead of proc (not multi-spawn, live spawn is another process)
inline bool KillNeedsRedirect(uint8_t spawnerFlag81, uint64_t spawnerLive, uint64_t proc)
{
    return !(spawnerFlag81 & 0x10) && spawnerLive != 0 && proc != 0 && spawnerLive != proc;
}

// NEVT_COOP_ENEMY_STATUS bits (CoopEnemyStatusEvent). Burning / stunned come from the PC running the enemy's AI;
// kCoopStatusRequest = the sender's copy caught fire / its bottle or brick stunned it: the owner does that to the real enemy.
// Newest seq wins (wraps at 16 bits).
constexpr uint8_t kCoopStatusBurning = 0x01;
constexpr uint8_t kCoopStatusStunned = 0x02;
constexpr uint8_t kCoopStatusRequest = 0x80;
constexpr uint8_t kCoopStatusArmed = 0x08;   // client to host only: an enemy the client runs has its weapon in its hand (the host's own say it in the position packets)
constexpr uint8_t kCoopStatusReacting = 0x10;   // client to host only: a full-body hit reaction plays on an enemy the client runs (ReactHold)
constexpr uint8_t kCoopStatusPull = 0x20;   // only with kCoopStatusRequest: the sender pulls this enemy off the player it holds
constexpr uint8_t kCoopStatusFlashlight = 0x04;   // the enemy's flashlight is on (g_FlashlightTable exe+40D7910 entry +0x10 bit1)
// the owner's flashlight on our copy. have = -1 no light on the copy, 0 off, 1 on; spawnedBefore = we already sent
// 'spawn-flashlight to it. Returns kEnemyLight* (send-event 'spawn-flashlight / 'turn-on-flashlight / 'turn-off-flashlight).
constexpr uint8_t kEnemyLightSpawn = 1, kEnemyLightOn = 2, kEnemyLightOff = 4;
inline uint8_t DecideEnemyLight(bool want, int have, bool spawnedBefore)
{
    if (have < 0) return (want && !spawnedBefore) ? static_cast<uint8_t>(kEnemyLightSpawn | kEnemyLightOn) : uint8_t{ 0 };
    if ((have != 0) == want) return 0;
    return want ? kEnemyLightOn : kEnemyLightOff;
}
inline bool StatusSeqNewer(uint16_t seq, uint16_t last) { return static_cast<int16_t>(static_cast<uint16_t>(seq - last)) > 0; }
// seconds to stun our copy for, from the owner's CoopEnemyStatusEvent.stunLeft. A stun with no timer (it ends by its own
// reaction) keeps hit controller +0x738 at 0x7000000000000000 (exe+2DCAFF8, set at exe+601433 / exe+606B4D), read as ~6.26e6 s: the
// copy got 10 s and kept them after the owner's ended (74D7B067D7CE65BC 0.8 s on the host, 10 s on the client's copy).
constexpr float kStunCopyUntimedSecs = 3.0f;
// renew only our own still-running timer on a fresh owner confirmation.
// Never replay npc-stun or extend the engine's own untimed sentinel.
inline bool RenewMirrorStun(int64_t applied, int64_t current, int64_t now, int64_t& until)
{
    constexpr int64_t second = 1288490200000LL;
    if (now < 0 || applied <= now || applied != current || current >= 0x7000000000000000LL
        || current - now > second + second/2) return false;
    until = now + 2 * second;
    return true;
}
// A rapid round trip may precede the first sample. Never interpret the
// forced-send marker as real burn, flashlight or stun bits.
inline uint8_t HandoffStatus(uint8_t sent, uint8_t previous)
{
    return sent == 0xff ? previous : sent;
}
struct EnemyStatusTx {
    uint8_t bits = 0;
    float next = 0;
    bool Due(uint8_t value, float stunLeft, float now) {
        const bool pulse = (value & kCoopStatusStunned) && stunLeft == 0.f;
        if (value == bits && (!pulse || now < next)) return false;
        bits = value;
        next = now + .5f;
        return true;
    }
};
inline float StunCopySecs(float ownerLeft)
{
    if (!(ownerLeft > 0.0f && ownerLeft <= 60.0f)) return kStunCopyUntimedSecs;    // no timer on the owner (or NaN)
    return ownerLeft < 0.3f ? 0.3f : (ownerLeft > 10.0f ? 10.0f : ownerLeft);
}
// damage-over-time ticks that land with 0 damage on a copy whose AI the other PC runs (net-hooks hk_PostAttack,
// exe+3951F0): AttackInfo kind (+0x18) 3 = spore cloud, kind 4 with weapon (+0x20) 'molotov = burning / standing in fire
// (exe+35FF40, npc-deal-flame-damage exe+634770). The owner's own ticks reach the copy through the health sync.
constexpr uint64_t kSidMolotovAttack = 0x2A3164CB4A1C95D9ull;   // SID("molotov")
inline bool IsCopyHazardTick(uint32_t kind, uint64_t weapon) { return kind == 3u || (kind == 4u && weapon == kSidMolotovAttack); }
// a FlameMgr record (coop.cpp TickGroundFlameSend) our flamethrower left goes to the partner. owner: 0 none, 1 our player,
// 2 our held weapon, 3 anything else (a copy: the partner's or an enemy's flame here, never sent back). ss-fx-funcs flames are 14 s,
// molotov flames 1 / 5 / 6 / 9999 s (ss-fx-molotovs). Ownerless only while no partner flamethrower event came in for 2 s (its
// replayed balls here could leave ownerless flames of their own).
constexpr float kGroundFlameMinLeft = 10.0f, kGroundFlameMaxLeft = 14.5f;
inline bool GroundFlameSendable(float secondsLeft, uint8_t owner, bool partnerFlameNear)
{
    if (!(secondsLeft > kGroundFlameMinLeft && secondsLeft <= kGroundFlameMaxLeft)) return false;
    return owner == 1 || owner == 2 || (owner == 0 && !partnerFlameNear);
}
// a fire tick (kind 4 'molotov) on OUR player from a flame the partner's copy owns here (its flamethrower ground fire,
// its replayed molotov) follows the bullet / blast rule: friendly fire off = dropped whole (no damage, no ignite).
inline bool PartnerFireOnUsDropped(uint32_t kind, uint64_t weapon, bool victimIsLocal, bool attackerIsPuppet, bool friendlyFire)
{
    return kind == 4u && weapon == kSidMolotovAttack && victimIsLocal && attackerIsPuppet && !friendlyFire;
}
// an attack whose attacker is a copy that replayed the partner's enemy throw (net-hooks SkipReplayedThrowAttack).
// Its blast (kind 2) stays dropped (the owner relays it). Its lingering fire (kind 4) / gas (kind 3) exists on both PCs, so it
// is judged by the VICTIM's world: real for our player, our buddy and the enemies our AI runs (victimOurs), dropped on follower
// copies and the partner's puppet. Before, it was dropped for everyone and the owner's relay drops < 1 ticks: it hurt no one.
// Other kind 4 hits (a flamethrower) stay dropped as before.
inline bool ReplayThrowAttackDropped(uint32_t kind, uint64_t weapon, bool replayAttacker, bool victimOurs)
{
    if (!replayAttacker || (kind != 2u && kind != 3u && kind != 4u)) return false;
    return !(victimOurs && IsCopyHazardTick(kind, weapon));
}
// CoopHurtEvent.amount is the AttackInfo damage the copy took (an NPC victim adds no difficulty factor). The native player
// path (Player_ProcessAttackDamage exe+B74650) takes it x the difficulty's bullet factor (settings +0x20) for kind 0, x the melee factor
// (+0x24) for kind 1, unscaled for blast / gas / fire (2..4); Health_ApplyDamage exe+1FEB9A0 then x health +0xB0 x +0x154. Unknown
// (0xFF) lands as our kind-0 FireAttack, so as a bullet. A factor outside (0, 100) (unreadable, NaN) counts as 1.
inline float RelayHurtFactorOk(float k) { return k > 0.0f && k < 100.0f ? k : 1.0f; }
inline float RelayHurtKindFactor(uint8_t attackKind, float bulletMul, float meleeMul)
{
    if (attackKind == 1) return RelayHurtFactorOk(meleeMul);
    return (attackKind >= 2 && attackKind <= 4) ? 1.0f : RelayHurtFactorOk(bulletMul);
}
// health the hit takes when written straight to health (ApplyHurt's no-flinch cooldown and last resort): the whole native chain
inline float RelayHurtNative(float amount, uint8_t attackKind, float bulletMul, float meleeMul, float healthScale)
{
    return amount * RelayHurtKindFactor(attackKind, bulletMul, meleeMul) * RelayHurtFactorOk(healthScale);
}
// damage to put in a kind-0 FireAttack (the engine x the bullet factor and the health scales itself) so it lands as native
inline float RelayHurtFireAmount(float amount, uint8_t attackKind, float bulletMul, float meleeMul)
{
    return amount * RelayHurtKindFactor(attackKind, bulletMul, meleeMul) / RelayHurtFactorOk(bulletMul);
}

// stance bits a partner copy reports to the engine (net-hooks hk_NpcIsCrouched / hk_NpcIsProne): bit0 crouched,
// bit1 prone. Prone only when the copy NPC has a crawl demeanor (index 4) of its own, else the closest native state, crouched.
inline uint8_t CopyStanceBits(bool crouched, bool prone, bool hasCrawlDemeanor)
{
    if (prone && !hasCrawlDemeanor) { prone = false; crouched = true; }
    return static_cast<uint8_t>((crouched ? 1 : 0) | (prone ? 2 : 0));
}

// music intensity levels of AudioCombatLevel (exe+3549D90 +0 / +4, rewritten every audio frame by exe+31F0B0: 0, 1,
// 2 or 5, higher = more intense). Packed for the hook's atomics (bit 16 = valid, bits 8-15 = +4, bits 0-7 = +0); wire values
// are clamped to 0..5. The merged level is the higher of ours and the partner's, per field.
constexpr uint32_t kMusicLevelValid = 0x10000u;
inline uint32_t ClampMusicLevel(int32_t v) { return static_cast<uint32_t>(v < 0 ? 0 : v > 5 ? 5 : v); }
inline uint32_t PackMusicLevels(int32_t l0, int32_t l1) { return kMusicLevelValid | (ClampMusicLevel(l1) << 8) | ClampMusicLevel(l0); }
inline void MergeMusicLevels(int32_t own0, int32_t own1, uint32_t partner, int32_t out[2])
{
    const int32_t p0 = static_cast<int32_t>(partner & 0xFFu), p1 = static_cast<int32_t>((partner >> 8) & 0xFFu);
    out[0] = own0 > p0 ? own0 : p0;
    out[1] = own1 > p1 ? own1 : p1;
}

// gore piece union (NEVT_COOP_GORE). known = the piece SIDs of one enemy both PCs have seen (sent or received); gore
// only adds up (Gore merge exe+3B9100 never lowers an area's level), so a piece once known is never sent again.
constexpr int kGoreKnownMax = 32;
inline bool GoreKnows(const uint64_t* list, int n, uint64_t sid)
{
    for (int i = 0; i < n; ++i) if (list[i] == sid) return true;
    return false;
}
// Adds the nonzero SIDs of add[0..cnt) that known lacks; returns how many were added.
// shortcut: a 33rd distinct piece of one enemy is never learned nor sent (16 live slots; 32 covers replaced pieces), raise kGoreKnownMax if logs show it.
inline int GoreLearn(uint64_t (&known)[kGoreKnownMax], uint8_t& n, const uint64_t* add, int cnt)
{
    int fresh = 0;
    for (int i = 0; i < cnt && n < kGoreKnownMax; ++i) {
        if (!add[i] || GoreKnows(known, n, add[i])) continue;
        known[n++] = add[i];
        ++fresh;
    }
    return fresh;
}
// the owner's corpse rest point moves our copy's ragdoll (move-ragdoll-to-position exe+2043A20) only when it lies
// 0.25..4 m away on the ground plane (closer: already right; farther: another fall, maybe a wall between) and within 1 m of height.
inline bool GoreRestMoveOk(float horiz2, float dy) { return horiz2 >= 0.0625f && horiz2 <= 16.0f && dy >= -1.0f && dy <= 1.0f; }
// severed pieces. areas = the 14 {u16 piece mask, u16 level} at character+0x1A40 (or a gore request's state, req+0x20):
// bit k = piece slot k held by an area at level 3 (severed). GoreState_Normalize exe+3B9230 keeps a level-3 mask for area 0 (the
// head) only, so a severed limb's piece leaves the state at once and is caught at Gore_Apply exe+3BE960 instead (NoteGoreApplied).
inline uint16_t GoreSevereSlots(const uint8_t* areas)
{
    uint16_t m = 0;
    for (int a = 0; a < 14; ++a)
        if ((areas[a * 4 + 2] | (areas[a * 4 + 3] << 8)) == 3) m |= static_cast<uint16_t>(areas[a * 4] | (areas[a * 4 + 1] << 8));
    return m;
}
// Known-list keys of a piece list: each SID, plus ~SID when it is severed (a later shot can sever a piece known at level 2: that
// must go out again). out holds 2 * n. Returns the key count.
inline int GoreKeys(const uint64_t* sid, int n, uint16_t severe, uint64_t* out)
{
    int k = 0;
    for (int i = 0; i < n; ++i) {
        if (!sid[i]) continue;
        out[k++] = sid[i];
        if ((severe >> i) & 1) out[k++] = ~sid[i];
    }
    return k;
}
// A severed piece is spawned only while the sender has an area at level 3 that is not severed here (both PCs severing the same
// limb with different pieces must not throw a second one).
// shortcut: one flag for all areas -- a head severed on both PCs plus an arm severed on one re-throws the head; map piece -> area
// (Gore_BuildPieceState exe+3BCA40 region switch) if a log shows it.
inline bool GoreSevereNeeded(const uint8_t* senderLevels, const uint8_t* ourLevels)
{
    for (int a = 0; a < 14; ++a) if (senderLevels[a] == 3 && ourLevels[a] < 3) return true;
    return false;
}

}   // namespace coop
