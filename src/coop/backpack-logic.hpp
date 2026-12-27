// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#pragma once
// pure, engine-free rules of the synced backpack take-off (tested offline in psychies/tests/test_nrlook.cpp).

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>

#include "net/anim/pose-map.hpp"   // posemap::ContainsI
#include "net/protocol/net-protocol.hpp"

namespace coop::backpack {

// asset lookup and copy position may be temporarily unavailable.
// Only retry preflight, never an engine spawn or a rejected rig mount.
struct HolsterPreflight {
    float next = 0;
    unsigned misses = 0;
    bool Due(float now) const { return misses < 4 && now >= next; }
    void Miss(float now) { ++misses; next = now + 1.0f; }
};

// look2/characters looks of the prop that stands in for the partner's backpack
inline uint8_t BackpackLookKindFromName(const char* look) { return posemap::ContainsI(look, "abby") ? 1 : 0; }

// every look the engine's own bag spawn (PlayerBackpackCtrl spawn exe+AFD7F0, the only spawner of ProcessBackpack)
// can give the player's bag: backpack-ellie / backpack-abby by player vt+0xB18, then *sp-skel-backpack-swap-info* (skeleton)
// and *sp-skin-backpack-swap-info* (look / skin) from dc1/sp-bonuses.bin. CoopBackpackEvent.lookKind = the index (0 / 1 as
// before); the sender reads its bag's look (object +0x180, get-object-look) and the receiver spawns the prop by name
struct BackpackLookEntry { uint64_t sid; const char* name; };
inline constexpr BackpackLookEntry kBackpackLooks[] = {
    { 0xF572C5628ACF7083ull, "backpack-ellie" },                     // default: player vt+0xB18 false (Ellie; others INFERRED)
    { 0xDE9B4CC92A73DFF0ull, "backpack-abby" },                      // default: player vt+0xB18 true (Abby; others INFERRED)
    { 0x52EF53C04C0EDC3Eull, "backpack-rogue-ellie-base" },          // dina / mel / lev / yara -player (+ their skins)
    { 0x119BABC187387AA1ull, "backpack-rogue-ellie-base-marlene" },  // marlene-player, marlene-sweater-player
    { 0xDE333240A5EADFBDull, "backpack-abby-bill-western" },         // bill-player-western
    { 0xE6EB89465EA137C0ull, "backpack-abby-santa-barbara" },        // abby-santabarbara(-skin)
    { 0x90D2A038CE13B1BCull, "backpack-abby-80s" },                  // abby-80s
    { 0xB174201C88425590ull, "backpack-abby-badlands" },             // abby-badlands(-holster)
    { 0x9841DCBEADD59299ull, "backpack-ellie-astro" },               // ellie-astro(-no-helmet)
    { 0x4433ACEE93DCB424ull, "backpack-ellie-intergalactic" },       // ellie-intergalactic
    { 0xF766B37DEF3387D5ull, "backpack-ellie-16" },                  // ellie-14-skel
    { 0xE7CE75D5E9E86325ull, "backpack-abby-young" },                // young-abby-skel
};
constexpr uint8_t kBackpackLookCount = static_cast<uint8_t>(sizeof kBackpackLooks / sizeof kBackpackLooks[0]);
inline const char* BackpackLookName(uint8_t kind) { return kind < kBackpackLookCount ? kBackpackLooks[kind].name : "backpack-ellie"; }
// the sender's bag look id -> its index; a look outside the table keeps the skeleton / name rule
inline uint8_t BackpackLookKindFromSid(uint64_t lookSid, uint8_t fallback)
{
    for (uint8_t i = 0; i < kBackpackLookCount; ++i) if (lookSid && kBackpackLooks[i].sid == lookSid) return i;
    return fallback;
}
// what a look that is not resident here falls back to: the preloaded backpack-abby / backpack-ellie
inline uint8_t BackpackLookBaseKind(uint8_t kind) { return BackpackLookKindFromName(BackpackLookName(kind)); }

// the live backpack skeleton decides the prop look (No Return looks are "#hash" names, so the name alone said
// Ellie for Abby / Jesse); an unknown skeleton falls back to the name
constexpr uint32_t kEllieBackpackSkelId = 0x1A01B39Eu;
constexpr uint32_t kAbbyBackpackSkelId  = 0x345C7EA2u;
inline uint8_t BackpackLookKind(uint32_t bpSkelId, const char* look)
{
    if (bpSkelId == kAbbyBackpackSkelId) return 1;
    if (bpSkelId == kEllieBackpackSkelId) return 0;
    return BackpackLookKindFromName(look);
}

// verified retail No Return worn-backpack mesh SIDs (from live 1.6.0 player-get-backpack-mesh
// logs) used as a fallback when sidbase.bin is absent and the copy's look differs from the sender's.
inline bool IsKnownBackpackMeshSid(uint64_t sid)
{
    switch (sid) {
    case 0xA4EA1EB122AE8453ull:   // Ellie
    case 0xD24CFD4AC60E8854ull:   // Abby
    case 0x3CFD6B0AAA5178F5ull:   // Joel
    case 0xB34EF38B0E26C7D2ull:   // Jesse / partner
        return true;
    default:
        return false;
    }
}

// spawn-attachable's class argument. ProcessBackpack (retail PlayerBackpackCtrl::SpawnBackpack's class) runs
// CreateAnimCmds unparented; 0 = the default NdAttachableObject, which skips it (acSeen=0 in an earlier build).
// NOT usable through spawn-attachable -- it builds an NdAttachableObject init block (+0x30 = the spawn
// quaternion), which ProcessBackpack::Init (exe+11590F0) reads as its owner and crashes (exe+1159114). EnsureBackpackProp
// passes BackpackPropClassSid(false) = 0ull.
constexpr uint64_t kProcessBackpackClassSid = 0x7811FFD978BCA914ull;
inline uint64_t BackpackPropClassSid(bool tryProcessBackpack) { return tryProcessBackpack ? kProcessBackpackClassSid : 0ull; }

inline bool BackpackPacketOk(size_t size, const CoopBackpackEvent& e)
{
    if (size < kCoopBackpackHeader || e.cmdCount > kCoopBackpackCmds || size < CoopBackpackWireSize(e.cmdCount)) return false;
    if (!e.active) return true;
    for (float v : e.pos) if (!SaneNumber(v)) return false;
    float l2 = 0.0f;
    for (float v : e.rot) { if (!std::isfinite(v)) return false; l2 += v * v; }
    return l2 >= 0.5f && l2 <= 1.5f;
}

// a finite position and a unit-ish quaternion
inline bool WorkbenchPoseOk(const float* pos, const float* rot)
{
    for (int i = 0; i < 3; ++i) if (!SaneNumber(pos[i])) return false;
    float l2 = 0.0f;
    for (int i = 0; i < 4; ++i) { if (!std::isfinite(rot[i])) return false; l2 += rot[i] * rot[i]; }
    return l2 >= 0.5f && l2 <= 1.5f;
}

// a NEVT_COOP_WORKBENCH update worth applying: whole, and finite, unit-ish poses where it carries them
inline bool WorkbenchPacketOk(size_t size, const CoopWorkbenchEvent& e)
{
    if (size < sizeof(CoopWorkbenchEvent)) return false;
    if ((e.flags & kWbParts) && !WorkbenchPoseOk(e.partsPos, e.partsRot)) return false;
    return !(e.flags & kWbWeaponPose) || WorkbenchPoseOk(e.pos, e.rot);
}

// an update carries a list worth replaying. An empty update while the backpack is off keeps the last list
// (the sender re-sends at 20 Hz and mostly has none; clearing on it wiped every list before the prop animated).
inline bool ShouldApplyRemoteBackpackCmds(bool active, uint8_t cmdCount)
{
    return active && cmdCount > 0 && cmdCount <= kCoopBackpackCmds;
}

// the partner stopped sending while its backpack was off (20 Hz while active): put it back on here
inline bool BackpackActiveTimedOut(bool active, float nowSec, float lastRxSec, float timeoutSec = 1.5f)
{
    return active && nowSec - lastRxSec > timeoutSec;
}

// The backpack's own AnimCmd list in WIRE form (anim-tx.cpp EncodeBackpackList): exactly one header first, exactly one
// terminator last, and in between only 7-dword clips (clip pointer replaced by its name id), 6-dword blends and 2-dword
// empty poses, every pose slot below the header's count. Anything else is refused whole (anim-rx.cpp ReplayBackpackList).
enum : uint32_t { kBpOpHeader = 0x03, kBpOpTerm = 0x04, kBpOpClip = 0x07, kBpOpBlend = 0x08, kBpOpEmpty = 0x0D };   // = OP_* (anim-internal.hpp)
constexpr uint32_t kBpMaxPoseSlots = 8;   // the retail backpack uses 1 (2 while blending)

inline bool BackpackListShapeOk(const uint32_t* c, int n)
{
    if (!c || n < 4 || n > kCoopBackpackCmds) return false;
    if (c[0] != ((2u << 16) | kBpOpHeader) || c[1] == 0 || c[1] > kBpMaxPoseSlots) return false;
    const uint32_t slots = c[1];
    for (int i = 2; i < n; ) {
        const uint32_t op = c[i] & 0xFFFF, sz = c[i] >> 16;
        if (sz == 0 || i + static_cast<int>(sz) > n) return false;
        if (op == kBpOpTerm && sz == 2) return i + 2 == n;            // the terminator ends the list, nothing after it
        if (op == kBpOpClip && sz == 7) {
            float phase;
            std::memcpy(&phase, &c[i + 5], sizeof phase);
            if (c[i + 4] >= slots || !(std::fabs(phase) <= 1.0e6f) || (c[i + 2] == 0 && c[i + 3] == 0)) return false;
        }
        else if (op == kBpOpBlend && sz == 6) {
            float w;
            std::memcpy(&w, &c[i + 5], sizeof w);
            if (c[i + 1] >= slots || c[i + 2] >= slots || c[i + 3] >= slots || c[i + 4] >= 64 || !(std::fabs(w) <= 1.0e4f)) return false;   // mode limit: see AnimListValid
        }
        else if (op == kBpOpEmpty && sz == 2) { if (c[i + 1] >= slots) return false; }
        else return false;
        i += static_cast<int>(sz);
    }
    return false;                                                      // no terminator
}

// One frame of the prop following the partner's backpack: exponential approach (rate per second) and a normalised lerp
// on the shorter arc. Snaps on the first frame or when more than snapDist away (returns true). dt <= 0 (paused): no change.
inline bool BackpackFollow(float pos[3], float rot[4], const float tgtPos[3], const float tgtRot[4], float dt, bool first,
                           float rate = 12.0f, float snapDist = 2.0f)
{
    const float dx = tgtPos[0] - pos[0], dy = tgtPos[1] - pos[1], dz = tgtPos[2] - pos[2];
    if (first || dx * dx + dy * dy + dz * dz > snapDist * snapDist) {
        for (int i = 0; i < 3; ++i) pos[i] = tgtPos[i];
        for (int i = 0; i < 4; ++i) rot[i] = tgtRot[i];
        return true;
    }
    if (!(dt > 0.0f)) return false;
    const float a = 1.0f - std::exp(-rate * (std::min)(dt, 0.25f));
    for (int i = 0; i < 3; ++i) pos[i] += (tgtPos[i] - pos[i]) * a;
    const float s = (rot[0] * tgtRot[0] + rot[1] * tgtRot[1] + rot[2] * tgtRot[2] + rot[3] * tgtRot[3]) < 0.0f ? -1.0f : 1.0f;
    float l2 = 0.0f;
    for (int i = 0; i < 4; ++i) { rot[i] += (s * tgtRot[i] - rot[i]) * a; l2 += rot[i] * rot[i]; }
    if (l2 > 1e-12f) { const float inv = 1.0f / std::sqrt(l2); for (int i = 0; i < 4; ++i) rot[i] *= inv; }
    else for (int i = 0; i < 4; ++i) rot[i] = tgtRot[i];
    return false;
}

// height of the prop below the backpack's streamed position (its bind-pose height, above the partner's head) while
// no animation is replayed onto it: near the shoulders (-0.15 m) as it leaves the back, smoothly down to the floor between
// the kneeling partner's hands (-0.82 m) once it is 0.40 m or more out. A replayed clip drops it itself (0).
inline float BackpackGroundOffsetY(float horizDistFromPartner, bool hasReplayedAnim)
{
    if (hasReplayedAnim) return 0.0f;
    float t = (horizDistFromPartner - 0.12f) / 0.28f;
    if (!(t > 0.0f)) t = 0.0f;                                         // also NaN
    if (t > 1.0f) t = 1.0f;
    const float s = t * t * (3.0f - 2.0f * t);
    return -0.15f + (-0.82f - (-0.15f)) * s;
}

// a remote backpack prop that NdDrawableObject::Update put to sleep (PutAnimToSleep exe+1AFE050: fg+4 = 0,
// *fg &= ~0x38, fg+0x260 = exe+1B009C0) or that is suspended ([obj+0x178] bit 26) needs ResumeAnim (exe+1AFF310)
inline bool ShouldWakeBackpackProp(uint64_t objFlags178, bool hasFg, uint8_t fgMode, uintptr_t fgCustomFn)
{
    return (objFlags178 & 0x4000000ULL) != 0 || (hasFg && (fgMode == 0 || fgCustomFn != 0));
}

// the PutAnimToSleep hook refuses to sleep an object whose ProcessId is one of the shown remote props
inline bool ShouldBlockBackpackSleep(uint32_t objPid, const uint32_t* activePids, int count)
{
    if (objPid == 0 || !activePids) return false;
    for (int i = 0; i < count; ++i)
        if (activePids[i] == objPid) return true;
    return false;
}

// the prop takes the partner's streamed backpack pose only on frames where its AnimCmd list was declined, while the
// pose is fresh (< 500 ms) and of this very skeleton, and both sides have joints.
inline bool ShouldApplyBackpackPose(bool cmdReplayed, long ageMs, uint32_t poseSkel, uint32_t propSkel, int count, int animCnt)
{
    return !cmdReplayed && ageMs >= 0 && ageMs < 500 && poseSkel && poseSkel == propSkel && count > 0 && animCnt > 0;
}
inline size_t CoopBackpackPoseWireSize(int count)
{
    return offsetof(CoopBackpackPosePayload, q) + sizeof(uint32_t) * static_cast<size_t>(count < 0 ? 0 : count);
}
inline bool IsValidBackpackPoseHeader(int seg, int count)
{
    return seg >= 0 && seg < kBpPoseSegs && count > 0 && count <= kBpPoseJoints;
}

// PlayerWeapons (exe+BDD3D0) explicitly distinguishes these two back points from
// hand, hip and temporary inventory attachments.
constexpr uint64_t kBackPoint1 = 0x4B173A4B5B5958A5ull;
constexpr uint64_t kBackPoint2 = 0xA8FA234B902133AFull;
// CoopBackMount.point = index: every holster the art def places differently for Abby, Bill, Jesse, Joel, Manny and Tommy (+0x158, exe+1161F20)
// than for an NPC like our copy (+0x150): a revolver sat 18 cm off and upside down, an axe 16 cm off. Never a hand or a temporary attachment
constexpr uint64_t kMountPoints[] = { 0, kBackPoint1, kBackPoint2, 0xD759D160824B4341ull /* gun_holster */, 0x0AA4FA955366785Cull /* 2nd pistol, Ellie rigs */,
                                      0x182DF3111B872B0Bull /* 2nd pistol, Abby rigs */, 0x102FE183E38DFF94ull /* machete_holster */ };
inline uint8_t MountPointIndex(uint64_t point) {
    for (uint8_t i = 1; i < std::size(kMountPoints); ++i) if (kMountPoints[i] == point) return i;
    return 0;
}
inline CoopBackMount EncodeBackMount(uint64_t point, const float* xf) {
    CoopBackMount out{};
    if (!MountPointIndex(point)) return {};
    float norm = 0;
    for (int i = 4; i < 8; ++i) norm += xf[i] * xf[i];
    if (!(norm > 0.9f && norm < 1.1f)) return {};
    for (int i = 0; i < 3; ++i) {
        if (!std::isfinite(xf[i]) || std::fabs(xf[i]) > 1.0f) return {};
        out.mm[i] = static_cast<int16_t>(std::lround(xf[i] * 1000.f));
    }
    out.point = MountPointIndex(point);
    out.rotation = PackPoseQuat(xf + 4);
    return out;
}
inline uint64_t DecodeBackMount(const CoopBackMount& mount, float* xf) {
    if (!mount.point || mount.point >= std::size(kMountPoints) || mount.reserved) return 0;
    for (int i = 0; i < 3; ++i) {
        if (mount.mm[i] < -1000 || mount.mm[i] > 1000) return 0;
        xf[i] = mount.mm[i] * 0.001f;
    }
    xf[3] = 0;
    UnpackPoseQuat(mount.rotation, xf + 4);
    return kMountPoints[mount.point];
}
inline int HolsterIndex(const uint64_t* weapons, int count, uint64_t id) {
    for (int i = 0; id && i < count && i < kCoopHolsterMax; ++i)
        if (weapons[i] == id) return i;
    return -1;
}

// a new holster list keeps the props it still names: fromOld[i] = the old index holding newIds[i] (-1 = spawn
// one); each old entry is taken at most once, id 0 never matches. Old entries nobody took are killed by the caller.
inline void MatchHolsterProps(const uint64_t* oldIds, int oldN, const uint64_t* newIds, int newN, int* fromOld)
{
    bool used[kCoopHolsterMax] = {};
    for (int i = 0; i < newN; ++i) {
        fromOld[i] = -1;
        for (int k = 0; newIds[i] && k < oldN && k < kCoopHolsterMax; ++k)
            if (!used[k] && oldIds[k] == newIds[i]) { used[k] = true; fromOld[i] = k; break; }
    }
}

// where the upgrade bytes of holstered weapon `id` are kept (ids[cap], 0 = free): its own entry, else the first
// free one, else `evict` (the caller's round robin). -1 for id 0.
inline int HolsterModsIndex(const uint64_t* ids, int cap, uint64_t id, int evict)
{
    if (!id || cap <= 0) return -1;
    int freeAt = -1;
    for (int i = 0; i < cap; ++i) {
        if (ids[i] == id) return i;
        if (!ids[i] && freeAt < 0) freeAt = i;
    }
    return freeAt >= 0 ? freeAt : ((evict % cap) + cap) % cap;
}

// the look a partner weapon is spawned with here (Weapon_SpawnCore exe+115E610 info+0x50; artLook 0 = its model is not loaded). A gun
// skin wears its art look's skeleton + meshes with other materials (look2/weapons): anything else, or no skin, is the art look.
inline uint64_t WeaponSkinSpawnLook(uint64_t partnerLook, uint64_t artLook, bool sameAssets)
{
    return partnerLook && artLook && sameAssets ? partnerLook : artLook;
}

}   // namespace coop::backpack
