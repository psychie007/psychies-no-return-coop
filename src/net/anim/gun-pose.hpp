// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
// The moving parts of a gun (slide, magazine, bolt, cylinder): the joints that stand away from the model's rest pose, as its
// owner's PC animates them. Pure rules, tested in psychies/tests/test_pose.cpp; the engine side is in anim-hooks.cpp.
#pragma once
#include "pose-map.hpp"

// one joint of the engine's local pose and of a skeleton's rest pose: scale, rotation, place
struct TrsJoint { float s[4], q[4], t[4]; };
static_assert(sizeof(TrsJoint) == 48, "TRS joint stride");

namespace gunpose {

inline size_t WireSize(int count) { return offsetof(CoopGunPosePayload, j) + sizeof(CoopGunJoint) * static_cast<size_t>(count); }

// away from its rest pose: 0.3 mm, 0.3 degrees or 1 % of its size (the game scales a joint the same on all three axes)
inline bool Moved(const TrsJoint& j, const TrsJoint& rest)
{
    float away = 0.0f, minus = 0.0f, plus = 0.0f;
    for (int k = 0; k < 3; ++k) away += (j.t[k] - rest.t[k]) * (j.t[k] - rest.t[k]);
    for (int k = 0; k < 4; ++k) { minus += (j.q[k] - rest.q[k]) * (j.q[k] - rest.q[k]); plus += (j.q[k] + rest.q[k]) * (j.q[k] + rest.q[k]); }
    if (!std::isfinite(away) || !std::isfinite(minus) || !std::isfinite(j.s[0])) return false;
    return away > 9.0e-8f || (std::min)(minus, plus) > 6.85e-6f || std::fabs(j.s[0] - rest.s[0]) > 0.01f;
}

inline CoopGunJoint Pack(int joint, const TrsJoint& j)
{
    CoopGunJoint out{};
    out.joint = static_cast<uint8_t>(joint);
    out.scale = static_cast<uint8_t>(std::lround(std::clamp(j.s[0] * 32.0f, 0.0f, 255.0f)));
    for (int k = 0; k < 3; ++k) out.t[k] = static_cast<int16_t>(std::lround(std::clamp(j.t[k] * 2000.0f, -32767.0f, 32767.0f)));
    out.q = PackPoseQuat(j.q);
    return out;
}
// out comes in as the joint's rest pose: the fourth numbers of scale and place stay the game's own
inline void Unpack(const CoopGunJoint& in, TrsJoint& out)
{
    for (int k = 0; k < 3; ++k) { out.s[k] = in.scale / 32.0f; out.t[k] = in.t[k] / 2000.0f; }
    UnpackPoseQuat(in.q, out.q);
}

// whole, and its joints in rising order. Joint 0 is never in it: where the gun is comes from the hand / the workbench
inline bool Valid(const CoopGunPosePayload& p, size_t size)
{
    if (size < WireSize(0) || p.kind >= kGunKinds || p.count > kGunJoints || size != WireSize(p.count) || !p.id || !p.skelId) return false;
    for (int i = 0, last = 0; i < p.count; last = p.j[i++].joint) if (p.j[i].joint <= last) return false;
    return true;
}

inline bool Same(const CoopGunPosePayload& a, const CoopGunPosePayload& b)
{
    return a.id == b.id && a.skelId == b.skelId && a.count == b.count && memcmp(a.j, b.j, sizeof(CoopGunJoint) * a.count) == 0;
}

// the magazine the game hides on its owner's PC after the pose is done: size 0 in the list
inline void Hide(CoopGunPosePayload& p, int joint)
{
    if (joint <= 0 || joint > 255) return;
    int i = 0;
    while (i < p.count && p.j[i].joint < joint) ++i;
    if (i == p.count || p.j[i].joint != joint) {
        if (p.count == kGunJoints) return;
        memmove(&p.j[i + 1], &p.j[i], sizeof(CoopGunJoint) * (p.count - i));
        ++p.count;
        const TrsJoint none{ {}, { 0.0f, 0.0f, 0.0f, 1.0f }, {} };
        p.j[i] = Pack(joint, none);
    }
    p.j[i].scale = 0;
}

// SENDER: a list goes out when it changed, three times more (packets get lost), then once a second
struct Sender {
    CoopGunPosePayload last{};
    int   repeats = 0;
    float next = 0.0f;
    bool Due(const CoopGunPosePayload& p, float now)
    {
        if (!Same(p, last)) { last = p; repeats = 3; }
        else if (repeats > 0) --repeats;
        else if (now < next) return false;
        next = now + 1.0f;
        return true;
    }
};

// RECEIVER: the lists wait for the moment the partner's body has reached (it is played 50 to 120 ms late), and the last one stays
struct Receiver : posemap::PoseQueue<8> {
    CoopGunPosePayload s[8]{}, cur{};
    bool     have = false, any = false;
    uint32_t newestMs = 0;
    void Add(const CoopGunPosePayload& p)
    {
        if (any && static_cast<int32_t>(p.sendMs - newestMs) < 0) return;   // overtaken on the way
        any = true;
        newestMs = p.sendMs;
        s[Append()] = p;
    }
    // clock = the body has a play clock, now = its time on the sender's clock. true = another list than before
    bool Step(bool clock, double now)
    {
        bool changed = false;
        for (; n && (!clock || s[first].sendMs <= now); Pop()) {
            changed = changed || !have || !Same(cur, s[first]);
            cur = s[first];
            have = true;
        }
        return changed;
    }
};

}
