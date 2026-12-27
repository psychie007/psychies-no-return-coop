// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
// ============================================================================
//  pose-map.hpp -- pure logic for cross-character partner animation.
//  No engine access, so the offline tests build it too.
//
//  SENDER: BuildSelection() picks the <= kCoopPoseJoints joints of the local rig that go on the
//  wire (core body first, face / cloth last) and hashes their names.
//  RECEIVER: BuildJointMap() maps those joint-name hashes onto the puppet's own joints.
//  Both rigs only need to share joint NAMES; indices and joint counts may differ.
// ============================================================================
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

#include "../protocol/net-protocol.hpp"   // kCoopPoseJoints, CoopPose flags
#include "../../sid/sid.hpp"              // ToStringId64 (FNV-1a 64, same as the engine's exe+124FC80)

namespace posemap {

constexpr int kSel = kCoopPoseJoints;     // joints on the wire
constexpr int kMaxJoints = 2048;          // sanity ceiling on a rig's joint count

inline char Lower(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c; }

inline bool ContainsI(const char* s, const char* key)
{
    if (!s || !*key) return false;
    const size_t kn = std::strlen(key);
    for (; *s; ++s) {
        size_t i = 0;
        while (i < kn && s[i] && Lower(s[i]) == key[i]) ++i;
        if (i == kn) return true;
    }
    return false;
}

// "Noise" = facial / cloth joints, matched per token (a run of letters: "l_ear_01" -> l, ear).
// Short keys must be a whole token (so "forearm" is not an "ear", "clip" is not a "lip"); longer
// keys may start a token ("eyelid_upper", "hairband").
inline bool IsNoise(const char* name)
{
    if (!name) return false;
    static const char* const kWhole[] = { "ear", "lip", "jaw" };
    static const char* const kPrefix[] = { "eyelid", "eyebrow", "tongue", "brow", "nostril", "cheek", "hair",
                                           "ponytail", "braid", "cloth", "coat", "skirt", "strap", "pouch",
                                           // retail Ellie clutter (~60 joints) sorts last, so body + fingers fit kSel
                                           "suture", "baby", "jacket", "collider", "mover" };
    char tok[32];
    for (const char* p = name; *p;) {
        while (*p && !((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z'))) ++p;
        size_t n = 0;
        while (((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z'))) { if (n < sizeof(tok) - 1) tok[n++] = Lower(*p); ++p; }
        if (!n) continue;
        tok[n] = 0;
        for (const char* k : kWhole) {
            const size_t kn = std::strlen(k);
            if (std::strncmp(tok, k, kn) == 0 && (n == kn || (n == kn + 1 && tok[n - 1] == 's'))) return true;
        }
        for (const char* k : kPrefix) if (std::strncmp(tok, k, std::strlen(k)) == 0) return true;
    }
    return false;
}

inline bool IsCore(const char* name)
{
    static const char* const kCore[] = {
        "pelvis", "root", "cog", "spine", "chest", "neck", "head", "clavicle", "shoulder", "upperarm", "forearm", "arm",
        "elbow", "wrist", "hand", "thumb", "index", "middle", "ring", "pinky", "finger", "hip", "thigh", "leg", "knee",
        "calf", "shin", "ankle", "foot", "toe", "ball", "weapon", "gun", "prop", "holster", "palm" };
    if (!name) return false;
    for (const char* k : kCore) if (ContainsI(name, k)) return true;
    return false;
}

inline bool EqualsI(const char* a, const char* b)
{
    if (!a || !b) return false;
    for (; *a && *b; ++a, ++b) if (Lower(*a) != Lower(*b)) return false;
    return !*a && !*b;
}

// What the sender puts on the wire for one skeleton.
struct Selection {
    uint32_t srcSkelId = 0;
    uint16_t srcTotalJoints = 0;
    uint16_t selectedCount = 0;            // <= kSel
    // position in 0..selectedCount-1 whose joint carries t0: "root", else joint 0, else "pelvis". On retail ND rigs the
    // height / crouch / prone translation lives on joint 0 "root" (~0.85 m standing); "pelvis" (joint 35) is (0,0,0).
    uint16_t t0SelectedPos = 0;
    uint16_t srcJointIdx[kSel] = {};       // index in the local-transform array
    uint64_t srcJointSid[kSel] = {};       // ToStringId64(joint name)
    float    srcBindRootY = 0;             // the rig's bind-pose joint-0 height (0 = unknown)
    // segment 0's live joint count. srcJointIdx < seg0Count is a segment-0
    // index; srcJointIdx >= seg0Count is segment-1 (finger) local index srcJointIdx - seg0Count. See DecodeSegJoint.
    uint16_t seg0Count = 0;
};

// names[j] = the joint's name (null / empty = unnamed). Pass 1 core body, pass 2 other non-noise,
// pass 3 anything left, each in ascending index order, until kSel joints are chosen.
inline void BuildSelection(const char* const* names, int total, uint32_t skelId, Selection& out)
{
    out = Selection{};
    out.srcSkelId = skelId;
    total = total < 0 ? 0 : (total > kMaxJoints ? kMaxJoints : total);
    out.srcTotalJoints = static_cast<uint16_t>(total);
    static thread_local uint8_t cls[kMaxJoints];      // 0 core, 1 plain, 2 noise, 3 unnamed
    static thread_local uint8_t taken[kMaxJoints];
    for (int j = 0; j < total; ++j) {
        const char* n = names ? names[j] : nullptr;
        cls[j] = (!n || !*n) ? 3 : (IsNoise(n) ? 2 : (IsCore(n) ? 0 : 1));
        taken[j] = 0;
    }
    int cnt = 0;
    auto pass = [&](bool (*want)(uint8_t)) {
        for (int j = 0; j < total && cnt < kSel; ++j) {
            if (taken[j] || !want(cls[j])) continue;
            taken[j] = 1;
            out.srcJointIdx[cnt] = static_cast<uint16_t>(j);
            out.srcJointSid[cnt] = (names && names[j] && *names[j]) ? ToStringId64(names[j]) : 0ull;
            ++cnt;
        }
    };
    pass([](uint8_t c) { return c == 0; });
    pass([](uint8_t c) { return c == 1; });
    pass([](uint8_t c) { return c != 3; });   // the rest, except unnamed ones (they cannot be mapped)
    pass([](uint8_t c) { return c == 3; });
    out.selectedCount = static_cast<uint16_t>(cnt);
    int t0 = -1;                               // root first (it carries the height), then joint 0, then pelvis
    for (int i = 0; names && i < cnt && t0 < 0; ++i) if (EqualsI(names[out.srcJointIdx[i]], "root")) t0 = i;
    for (int i = 0; i < cnt && t0 < 0; ++i) if (out.srcJointIdx[i] == 0) t0 = i;
    for (int i = 0; names && i < cnt && t0 < 0; ++i) if (EqualsI(names[out.srcJointIdx[i]], "pelvis")) t0 = i;
    out.t0SelectedPos = static_cast<uint16_t>(t0 < 0 ? 0 : t0);
}

// Receiver: where each wire joint lands on the puppet.
struct JointMap {
    uint32_t remoteSkelId = 0, puppetSkelId = 0;
    uint16_t puppetTotalJoints = 0;        // = dstJointCap: no write at or past this index
    uint16_t srcCount = 0;
    uint16_t matchedCount = 0;
    int16_t  dstT0Joint = -1;              // srcToDst[t0Pos]
    int16_t  srcToDst[kSel];               // -1 = the puppet has no joint of that name
    float    rootYScale = 1.0f;            // ComputeRootYScale(srcBindRootY, dstBindRootY), applied to t0.y
    float    srcBindRootY = 0, dstBindRootY = 0;
    // the puppet's segment 1 (fingers) follows segment 0 in the joint list the map was built
    // from, at puppetSeg1Base (= puppetTotalJoints). srcToDst >= puppetSeg1Base = segment-1 joint (0 = none).
    uint16_t puppetSeg1Base = 0;
    uint16_t puppetSeg1Count = 0;
    JointMap() { for (auto& d : srcToDst) d = -1; }
};

// which segment a combined joint index (segment 0 first, then segment 1) belongs to, and its index there.
inline bool DecodeSegJoint(int idx, int seg0Count, int seg1Count, int& outSeg, int& outLocal)
{
    if (idx >= 0 && idx < seg0Count) { outSeg = 0; outLocal = idx; return true; }
    if (idx >= seg0Count && idx >= 0 && idx < seg0Count + seg1Count) { outSeg = 1; outLocal = idx - seg0Count; return true; }
    return false;
}

// ---- root height across rigs -------------------------------------------------------------
// t0 is joint 0 "root", whose height is the rig's own: Abby's standing root is ~0.97 m, Lev's
// ~0.85 m. Written raw onto a shorter puppet it lifts the whole body off the ground. The bind-pose
// heights of both rigs (hier + u32[hier+0x20] + 0x24) give the scale for t0.y.
inline bool BindRootYOk(float y) { return std::isfinite(y) && y >= 0.40f && y <= 1.40f; }

inline float ComputeRootYScale(float srcBindY, float dstBindY)
{
    if (!BindRootYOk(srcBindY) || !BindRootYOk(dstBindY)) return 1.0f;   // unknown: leave t0 as sent
    const float r = dstBindY / srcBindY;
    return r < 0.70f ? 0.70f : (r > 1.35f ? 1.35f : r);
}

// dstSids[j] = hash of the puppet's joint j name (0 = unnamed). Duplicate names: the lowest index wins.
inline void BuildJointMap(const uint64_t* srcSids, int srcCount, int t0Pos, const uint64_t* dstSids, int dstTotal,
    uint32_t remoteSkelId, uint32_t puppetSkelId, JointMap& out)
{
    out = JointMap{};
    out.remoteSkelId = remoteSkelId;
    out.puppetSkelId = puppetSkelId;
    srcCount = srcCount < 0 ? 0 : (srcCount > kSel ? kSel : srcCount);
    dstTotal = dstTotal < 0 ? 0 : (dstTotal > kMaxJoints ? kMaxJoints : dstTotal);
    out.srcCount = static_cast<uint16_t>(srcCount);
    out.puppetTotalJoints = static_cast<uint16_t>(dstTotal);
    std::vector<std::pair<uint64_t, uint16_t>> d;
    d.reserve(static_cast<size_t>(dstTotal));
    for (int j = 0; j < dstTotal; ++j) if (dstSids[j]) d.push_back({ dstSids[j], static_cast<uint16_t>(j) });
    std::sort(d.begin(), d.end());
    for (int i = 0; i < srcCount; ++i) {
        if (!srcSids[i]) continue;
        auto it = std::lower_bound(d.begin(), d.end(), std::make_pair(srcSids[i], static_cast<uint16_t>(0)));
        if (it != d.end() && it->first == srcSids[i]) { out.srcToDst[i] = static_cast<int16_t>(it->second); ++out.matchedCount; }
    }
    out.dstT0Joint = (t0Pos >= 0 && t0Pos < srcCount) ? out.srcToDst[t0Pos] : static_cast<int16_t>(-1);
}

// these joints hold the rig's own tuning (children of mover_offset_jnts), and the weapon slots, the flashlight mount and the
// backpack are computed from them. Their bind rotations differ by 179 / 27 / 90 degrees between the two player rig families.
inline bool IsRigTuningJoint(const char* name)
{
    return name && (ContainsI(name, "attach_offset") || std::strncmp(name, "backpack_", 9) == 0);
}
// Two different rigs: the puppet keeps its own value there. dstNames = the names behind BuildJointMap's dstSids.
inline void KeepRigTuning(JointMap& m, const char* const* dstNames)
{
    if (m.remoteSkelId == m.puppetSkelId) return;
    for (int i = 0; i < m.srcCount; ++i)
        if (m.srcToDst[i] >= 0 && IsRigTuningJoint(dstNames[m.srcToDst[i]])) { m.srcToDst[i] = -1; --m.matchedCount; }
}

// The post-anim hook may write a streamed pose through this map only when the pose was taken on the skeleton
// the map names and the map was built for the puppet that is on screen now (skeletons change on a respawn).
inline bool MapAccepts(const JointMap& m, uint32_t poseSkelId, uint32_t puppetSkelId)
{
    return m.matchedCount > 0 && m.remoteSkelId == poseSkelId && m.puppetSkelId == puppetSkelId;
}

// A CoopPoseMap packet: a skeleton, 1..kSel names, t0 inside them, and every name present.
inline bool PoseMapPacketOk(size_t size, uint32_t skelId, int count, int t0Pos)
{
    return skelId != 0 && count > 0 && count <= kSel && t0Pos >= 0 && t0Pos < count
        && size >= CoopPoseMapWireSize(count);
}

// ---- interpolation between the two newest received poses ------------------------------------
// Shortest-hemisphere blend a -> c (q and -q are the same rotation), result normalised.
// From TLOU2 Campaign Co-op by cheese123113 (ApplyCombatPose in anim-hooks.cpp), GPL-3.0.
inline void NlerpShortest(const float* a, const float* c, float alpha, float* out)
{
    const float dot = a[0] * c[0] + a[1] * c[1] + a[2] * c[2] + a[3] * c[3];
    const float sgn = dot < 0.0f ? -1.0f : 1.0f;
    float len2 = 0.0f;
    for (int k = 0; k < 4; ++k) { out[k] = a[k] * (1.0f - alpha) + c[k] * sgn * alpha; len2 += out[k] * out[k]; }
    const float inv = len2 > 1.0e-8f ? 1.0f / std::sqrt(len2) : 0.0f;
    for (int k = 0; k < 4; ++k) out[k] *= inv;
}

// a curve through the pair (Catmull-Rom) from the pose before it and the one after it, which already waits in the queue. The
// straight blend changed the speed of every joint in one frame at each received pose, 30 times a second.
// span = ms before..older, older..newer, newer..next; 0 = that neighbour is not known and the pair's own straight speed stands in.
struct PoseCurve { float w[4] = {}; };                   // weights of before, older, newer, next
inline PoseCurve CurveWeights(float a, const long span[3])
{
    const auto ratio = [&](long other) { return other >= 16 && span[1] > 0 && span[1] <= 3 * other ? static_cast<float>(span[1]) / other : 0.0f; };
    const float r0 = ratio(span[0]), r1 = ratio(span[2]);
    const float a2 = a * a, a3 = a2 * a, s0 = a3 - 2.0f * a2 + a, s1 = a3 - a2, c = 3.0f * a2 - 2.0f * a3;
    const float d = c + (r0 > 0.0f ? 0.5f : 1.0f) * s0 + (r1 > 0.0f ? 0.5f : 1.0f) * s1;   // the pair's own step
    const float b = 0.5f * r0 * s0, n = 0.5f * r1 * s1;                                    // the neighbours' steps
    return { { -b, 1.0f - d + b, d - n, n } };
}
inline void CurveQuat(const float* before, const float* older, const float* newer, const float* next, const PoseCurve& c, float* out)
{
    const auto same = [](const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3] < 0.0f ? -1.0f : 1.0f; };
    const float w0 = c.w[0] * same(before, older), w2 = c.w[2] * same(older, newer), w3 = c.w[3] * same(older, newer) * same(newer, next);
    float len2 = 0.0f;
    for (int k = 0; k < 4; ++k) { out[k] = w0 * before[k] + c.w[1] * older[k] + w2 * newer[k] + w3 * next[k]; len2 += out[k] * out[k]; }
    const float inv = len2 > 1.0e-8f ? 1.0f / std::sqrt(len2) : 0.0f;
    for (int k = 0; k < 4; ++k) out[k] *= inv;
}

// Each evaluator consumes only its own segment. Keep wire indices intact so the
// seqlock check can still reject a torn packet before any engine writes occur.
inline void BlendPoseSegment(const JointMap* map, bool fingers, int n, int previousCount,
                             const float (*older)[4], const float (*newer)[4], float alpha, float (*out)[4],
                             const PoseCurve* curve = nullptr, const float (*before)[4] = nullptr, const float (*next)[4] = nullptr)
{
    const int count = map ? (std::min)(n, static_cast<int>(map->srcCount)) : n;
    for (int j = 0; j < count; ++j) {
        if (map) {
            int segment, local;
            if (!DecodeSegJoint(map->srcToDst[j], map->puppetTotalJoints, map->puppetSeg1Count, segment, local)
                || (segment == 1) != fingers) continue;
        }
        if (curve && j < previousCount) CurveQuat(before[j], older[j], newer[j], next[j], *curve, out[j]);
        else NlerpShortest(j < previousCount ? older[j] : newer[j], newer[j], alpha, out[j]);
    }
}

// How far the playback clock is from the older pose to the newer one (0..1): one update interval of delay.
inline float BlendAlpha(long nowMs, long stampNew, long stampOld, bool havePrev)
{
    if (!havePrev) return 1.0f;
    const long span = (std::max)(16L, stampNew - stampOld);
    const float raw = static_cast<float>(nowMs - stampNew) / static_cast<float>(span);
    return raw < 0.0f ? 0.0f : (raw > 1.0f ? 1.0f : raw);            // a clock behind the newest stamp never extrapolates
}

// an enemy changes sides: the stream's share of its pose, 0 -> 1 when the stream starts, 1 -> 0 when its AI runs here again
constexpr long kFadeMs = 300;
inline float FadeWeight(long ageMs, bool out)
{
    const float x = std::clamp(static_cast<float>(ageMs) / kFadeMs, 0.0f, 1.0f), s = x * x * (3.0f - 2.0f * x);
    return out ? 1.0f - s : s;
}

// a received pose still drives the partner's copy: an execution pose for 250 ms, any other for 1.5 s, or for as
// long as `held` (a mapped pose was last written onto this same live copy: a pause / loading hitch must not show its NPC base)
inline bool RxPoseDrives(long ageMs, bool exec, bool held)
{
    return exec ? ageMs < 250 : (ageMs < 1500 || held);
}

// Sender time is monotonic until the 32-bit clock wraps. A fresh connection
// clears the slot explicitly. An old datagram is never a stream restart.
constexpr bool PoseNewer(uint32_t next, uint32_t previous)
{
    return next != previous && next - previous < 0x80000000u;
}

template<int Capacity> struct PoseQueue {
    static_assert(Capacity > 0);
    int first = 0, n = 0;
    void Pop() { first = (first + 1) % Capacity; --n; }
    int Append() {
        if (n == Capacity) Pop();
        return (first + n++) % Capacity;
    }
};

// The live segment count, not the whole skeleton or the first non-unit quat,
// bounds traversal. A failed descriptor read drops this capture.
constexpr int PoseSegmentLimit(int seg0, int total, int capacity = kCoopPoseJoints)
{
    return seg0 > 0 && seg0 <= total && total <= kMaxJoints ? (std::min)(seg0, capacity) : 0;
}

constexpr int kPosePending = 16;
inline double PoseDelayMs(double frameMs)
{
    return std::clamp(1.5 * frameMs + 25.0, 50.0, 120.0);
}
inline double PoseFrameMs(double ema, long dt)
{
    // A single load hitch should not determine the delay for subsequent frames.
    if (dt <= 0 || dt > 250) return ema;
    return ema > 0.0 ? ema + 0.1 * (dt - ema) : double(dt);
}
constexpr long PoseStepMs(long dt) { return std::clamp(dt, 0L, 250L); }
// the ms the engine moves its world by in one frame. `used` is that step in seconds, but cut at 100 ms in a hitch and scaled in
// a global slow motion; `raw` is the frame's real length. They only differ by < 1 ms when the engine evens out a steady vsync. 0 = unusable.
inline double FrameStepMs(float used, float raw)
{
    const double ms = 1000.0 * (std::fabs(used - raw) < 0.001f ? used : raw);
    return ms > 0.0 && ms < 1.0e7 ? ms : 0.0;
}

inline bool PoseRootLive(uintptr_t puppet, uintptr_t applied, long appliedAge, long sampleAge)
{
    return puppet && puppet == applied && appliedAge >= 0 && appliedAge <= 1500 && sampleAge >= 0 && sampleAge <= 1500;
}
inline bool RigKnown(bool valid, uint64_t receivedRoute, uint64_t currentRoute)
{
    return valid && receivedRoute == currentRoute;
}

// Preserve the usual 1% forward correction while buffered. Recover a depleted
// cushion faster, without ever reversing or extrapolating the playback clock.
inline double ChasePlayClock(double playMs, double newestMs, double delayMs, double dtMs)
{
    // Correct the predicted end-of-frame position. Using the previous
    // clock would consume one full frame of the requested cushion.
    const double gap = (newestMs - delayMs) - playMs;
    const double lag = gap - dtMs;
    if (gap > 250.0) playMs = newestMs - delayMs;
    else playMs += dtMs + (lag < 0.0 ? (std::max)(-0.15 * dtMs, 0.05 * lag)
                                      : (std::min)(0.1 * dtMs, 0.01 * lag));
    return (std::min)(playMs, newestMs);
}

// On a genuine clock change ease from the last displayed root for 100 ms.
// A fresh puppet, an interrupted display or a teleport has no continuous path.
struct RootHandoff {
    uintptr_t owner = 0;
    bool stream = false;
    uint32_t start = 0;
    bool blending = false;
    float Weight(uintptr_t ptr, bool shown, bool pose, float distance2, uint32_t now) {
        if (!shown || ptr != owner || !(distance2 <= 9.0f)) blending = false;
        else if (stream != pose) { start = now; blending = true; }
        owner = ptr;
        stream = pose;
        const uint32_t elapsed = now - start;
        if (!blending || elapsed >= 100) { blending = false; return 1.0f; }
        return float(elapsed) * 0.01f;
    }
};

// a root pair is a teleport (snap, no glide) when its ends are > 3 m apart, or > 0.5 m apart
// faster than kRootTeleportMps over the pair's send-time span: the start-spot step-aside (0.9 m in one 33 ms pair
// host 15:04:59.858 / 15:05:24.586) glided at 27 m/s over 3-4 frames. Sprint ~6 m/s and a 5 m drop ~10 m/s stay smooth.
constexpr double kRootTeleportMps = 15.0;
inline bool RootPairIsTeleport(float dist2, double spanMs)
{
    if (dist2 > 9.0f) return true;
    if (!(dist2 > 0.25f)) return false;
    const double maxM = kRootTeleportMps * (spanMs > 0.0 ? spanMs : 0.0) / 1000.0;
    return static_cast<double>(dist2) > maxM * maxM;
}

// the streamed root, body and fingers use one sender-clock fraction.
// Play time is fractional and can advance more slowly than the local frame.
// A teleport or the first sample of a new clock has no path to interpolate.
inline float PlayerPairAlpha(double playMs, uint32_t lowerMs, uint32_t upperMs, bool teleport)
{
    if (teleport || upperMs <= lowerMs) return 1.0f;
    return static_cast<float>(std::clamp((playMs - lowerMs) / (upperMs - lowerMs), 0.0, 1.0));
}

// enemy copies play the owner's packets by SEND time too (the partner's body does since an earlier build). Arrival time gave root
// and joints uneven steps on two clocks: feet slid. One clock for all enemy streams of the partner; a packet carries the low 16 bits of its ms.
struct StreamClock {
    bool on = false;
    double playMs = 0.0, frameMs = 0.0, gameMs = 0.0;   // playMs: in the SENDER's ms; frame length on the wall clock / the game's clock
    uint32_t newestMs = 0, rxMs = 0, tickMs = 0;
    uint32_t Receive(uint16_t low, uint32_t now)    // -> the full send time
    {
        const uint32_t expect = newestMs + (now - rxMs);
        const uint32_t ms = expect + static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(static_cast<uint16_t>(low - expect))));
        const bool quiet = now - rxMs > 1000;       // the first packet, or the streams were away: the clock starts again
        if (quiet) on = false;
        if (quiet || PoseNewer(ms, newestMs)) { newestMs = ms; rxMs = now; }
        return ms;
    }
    // Once per frame, after the packets. It steps by the game's own dt, as everything around the copy does (our tick comes early or late inside
    // a frame), scaled to real time: the packets carry real time, also in slow motion.
    double Advance(uint32_t now, float gameDt)
    {
        const long dt = tickMs ? static_cast<long>(now - tickMs) : 0;
        if (tickMs && dt > 0 && dt <= 250 && gameDt > 0.0f) { frameMs = PoseFrameMs(frameMs, dt); gameMs += (gameMs > 0.0 ? 0.1 : 1.0) * (gameDt * 1000.0 - gameMs); }
        tickMs = now;
        const double delay = PoseDelayMs(frameMs);
        const double step = gameDt > 0.0f && gameMs > 0.0 ? gameDt * 1000.0 * frameMs / gameMs : dt;
        playMs = on ? ChasePlayClock(playMs, static_cast<double>(newestMs), delay, std::clamp(step, 0.0, 250.0)) : static_cast<double>(newestMs) - delay;
        on = true;
        return playMs;
    }
};
// The two samples a streamed copy is between: root and joints use the same Alpha.
struct StreamPair {
    bool shown = false, teleport = false;
    uint32_t lowerMs = 0, upperMs = 0;
    float pos[2][3] = {}, rot[2][4] = {};
    bool Due(double playMs) const { return !shown || playMs >= static_cast<double>(upperMs); }   // the first sample at once: a stream start never waits
    void Take(uint32_t ms, const float* p, const float* r)
    {
        const bool path = shown && ms - upperMs - 1u < 1000u;       // not across a gap
        memcpy(pos[0], path ? pos[1] : p, sizeof pos[0]);
        memcpy(rot[0], path ? rot[1] : r, sizeof rot[0]);
        lowerMs = path ? upperMs : ms;
        upperMs = ms;
        memcpy(pos[1], p, sizeof pos[1]);
        memcpy(rot[1], r, sizeof rot[1]);
        teleport = RootPairIsTeleport(Dist2(), upperMs - lowerMs);
        shown = true;
    }
    float Dist2() const
    {
        const float x = pos[1][0] - pos[0][0], y = pos[1][1] - pos[0][1], z = pos[1][2] - pos[0][2];
        return x * x + y * y + z * z;
    }
    float Speed() const { return upperMs != lowerMs ? std::sqrt(Dist2()) * 1000.0f / static_cast<float>(upperMs - lowerMs) : 0.0f; }   // m/s
    float Alpha(double playMs) const { return PlayerPairAlpha(playMs, lowerMs, upperMs, teleport); }
};

// a frame's root step the pair's own speed cannot explain (2x its speed over the frame + 5 cm): a visible pop
inline bool RootStepIsPop(float stepM, float pairSpeedMps, long dtMs)
{
    return stepM > 0.05f + 2.0f * pairSpeedMps * static_cast<float>(dtMs > 0 ? dtMs : 0) * 0.001f;
}

}   // namespace posemap
