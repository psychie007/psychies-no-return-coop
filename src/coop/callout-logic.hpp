// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#pragma once
#include <cmath>
#include <cstdint>
namespace coop::callouts {
enum class Cue : uint8_t { None, Left, Right, Behind, Danger, Lift };
constexpr uint64_t Hash(const char* p) {
    uint64_t h = 0xcbf29ce484222325ull;
    while (*p) h = (h ^ static_cast<unsigned char>(*p++)) * 0x100000001b3ull;
    return h;
}
// Approved event pools, not stream IDs. No named addressee in the English takes.
constexpr uint64_t Line(uint64_t v, Cue c, bool quiet) {
    const bool manny = v == Hash("manny");
    const bool main = v == Hash("ellie") || v == Hash("abby") || v == Hash("bill") || v == Hash("marlene");
    const bool side = v == Hash("dina") || v == Hash("jesse") || v == Hash("joel") ||
        v == Hash("lev") || v == Hash("mel") || v == Hash("tommy") || v == Hash("yara") || manny;
    if ((!main && !side) || c == Cue::None) return 0;
    if (c == Cue::Lift) return side && v != Hash("tommy") && !quiet ? 0xC729EBDB43E80A55ull : 0;
    if (quiet) {
        if (!side) return 0;
        if (c == Cue::Left) return 0x74B4F7BED5D1AE38ull;
        if (c == Cue::Right) return 0xA3185A431F45AEFFull;
        return 0;
    }
    if (side && c == Cue::Behind) return 0x5B1AE7CA72B7C182ull;
    if (side && !manny && c == Cue::Left) return 0x74CC0BBED5E4AF15ull;
    if (side && !manny && c == Cue::Right) return 0xA3016A431F32EB4Eull;
    return v == Hash("lev") || v == Hash("mel") ? 0x87D130BE4129B977ull : 0x42B6DF67C1EAD4EAull;
}
// +Z is forward and -X is screen right at identity, matching the game's radar.
inline Cue Direction(float fx, float fz, float dx, float dz) {
    const float f = std::hypot(fx,fz), d = std::hypot(dx,dz);
    if (!std::isfinite(f) || !std::isfinite(d) || f < .2f || d < .35f) return Cue::None;
    const float dot = (fx*dx + fz*dz)/(f*d);
    if (!std::isfinite(dot) || dot > .50f) return Cue::None;
    if (dot < -.707107f) return Cue::Behind;
    return fx*dz > fz*dx ? Cue::Right : Cue::Left;
}
// A reconnect can reuse both the puppet SID and the first encounter number.
struct PeerContext {
    uint64_t route{};
    uint32_t epoch{};
    int slot{-1};
    uint64_t partner{};
    constexpr bool Matches(uint64_t generation, uint32_t encounter, int seat, uint64_t npc) const {
        return epoch && route == generation && epoch == encounter && slot == seat && partner == npc;
    }
};
constexpr bool Current(uint32_t epoch, uint32_t id, uint32_t expectedEpoch, uint32_t expectedId,
                       uint64_t age, Cue asked, Cue actual) {
    return epoch && epoch == expectedEpoch && id && id == expectedId && age <= 650 &&
           asked != Cue::None && asked == actual;
}
constexpr bool Newer(uint32_t id, uint32_t previous) {
    return id && (!previous || (id != previous && id-previous < 0x80000000u));
}
}
namespace coop::callouts {
#pragma pack(push,1)
struct Warning {
    uint64_t enemy, voice, line; // zero voice and line on the listener's request
    uint32_t epoch, id;
    Cue cue;
    uint8_t quiet;
};
#pragma pack(pop)
static_assert(sizeof(Warning)==34);

inline bool ValidCamera(float x,float y,float z,float w) {
    const float norm=x*x+y*y+z*z+w*w;
    return std::isfinite(norm) && norm>=.90f && norm<=1.10f;
}
// The speech engine accepts "say" asynchronously. A canceled or repeated callback
// must never fall through to ordinary voice relay, which lacks a direction and TTL.
enum class Relay { Ordinary, Directed, Suppress };
struct Speech {
    Warning warning{};
    uint64_t at{};
    bool retired{};
    Relay Match(uint64_t line,uint64_t voice,uint64_t now,bool active) {
        if (!warning.id || line!=warning.line || voice!=warning.voice || now-at>=2000) return Relay::Ordinary;
        const bool send=!retired && active && now-at<=400;
        retired=true;
        return send ? Relay::Directed : Relay::Suppress;
    }
};
constexpr bool StableApproach(uint64_t previous, uint64_t current, uint64_t elapsed,
                              Cue previousCue, Cue currentCue, float oldRange, float range) {
    return current && current==previous && elapsed<=300 && previousCue==currentCue &&
           currentCue!=Cue::None && (range<=3.25f || range+.12f<oldRange);
}
}
