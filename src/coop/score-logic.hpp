// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#pragma once

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <string_view>

// One encounter result for both players. Each PC's 'ss-score-manager-1 only counts what its own player did. Both send their
// counters to each other, and the script scores with the two put together (coop.cpp TickScore / hk_LogEvent), so points,
// bonuses and rank come out the same on both. Offline-tested in psychies/tests/test_nrlook.cpp.
namespace coop::score {

    // Sum: only our own player moves it. Max: the partner's action moves ours too (his copy's molotov, any dead enemy), so both
    // already have it. Kills: a sum, but both can kill the same enemy before the message arrives, and "headshots only" is dead == headshots
    enum class How : uint8_t { Sum, Max, Kills };
    enum class Is : uint8_t { Int, Flag, List, Health };   // what the script keeps: List = the length of a list, which can't be set
    struct Counter { uint64_t sid; How how; const char* name; Is is = Is::Int; };
    inline constexpr Counter kCounters[] = {
        { 0xD55FCE4352228F18, How::Max, "dead" },
        { 0xD234B3BB1D4E2081, How::Sum, "damage" },
        { 0x7BE11AE9368AF71A, How::Sum, "fired" },
        { 0x5FFAA1A7E90E74BD, How::Sum, "used" },
        { 0xADBE720B47B0497C, How::Sum, "missed" },
        { 0xF3927B62A9BDDDCE, How::Sum, "flame-fuel" },
        { 0x2055BFA5379D0DD6, How::Sum, "flame-shots" },
        { 0x380395DC88F55D32, How::Sum, "flame-hits" },
        { 0xB34E316CD31B0393, How::Max, "molotovs" },
        { 0x6CB2B9A0E360C4DD, How::Sum, "molotov-hits", Is::List },
        { 0xE580CD433A933C63, How::Sum, "mines" },
        { 0x7939A0E35FF41545, How::Max, "mines-blown" },
        { 0x582DAA486AC7E9EC, How::Max, "bombs" },
        { 0x25A398AA4E990507, How::Sum, "bomb-hits" },
        { 0x4ABCDE9737FBD711, How::Kills, "headshots" },
        { 0x46FF0FE91F601FC8, How::Kills, "melee" },
        { 0x44BB4EB8A2D325A4, How::Kills, "hostage" },
        { 0xBF0DD54A32D8E2CB, How::Sum, "stuns" },
        { 0x47A8635183A1B591, How::Max, "stealth" },
        { 0xAAC53ECA9C91942B, How::Max, "multi" },
        { 0x923DFBCF466666E0, How::Max, "gambit" },
        { 0xFEBD23B10A1BB425, How::Max, "spotted", Is::Flag },
        { 0x0A2866A0B9E2A3CD, How::Max, "companion", Is::Flag },
        { 0x9F2164611C211F24, How::Max, "companion-damage", Is::Health },   // HOLDOUT: what the health on ss-defense-manager-1 has lost
    };
    inline constexpr int kCount = static_cast<int>(std::size(kCounters));
    constexpr int At(std::string_view name) { int i = 0; while (name != kCounters[i].name) ++i; return i; }
    inline constexpr uint64_t kSeconds = 0x4AA5D2981955AA34;      // a float
    inline constexpr uint64_t kStunnedList = 0xD099B0F3A2086243;  // the names of the enemies counted in "stuns"
    inline constexpr int kMaxStunned = 32;

    struct Values {
        float    seconds = 0.0f;
        int32_t  n[kCount] = {};
        uint8_t  stunned = 0;                      // entries of who
        uint16_t who[kMaxStunned] = {};            // short hashes of kStunnedList
        bool SameCounts(const Values& o) const { return std::equal(std::begin(n), std::end(n), o.n) && stunned == o.stunned; }
    };
    constexpr uint16_t Short(uint64_t sid) { return static_cast<uint16_t>(sid ^ (sid >> 16) ^ (sid >> 32) ^ (sid >> 48)); }

    inline Values Merge(const Values& a, const Values& b)
    {
        Values m;
        m.seconds = b.seconds + 2.5f < a.seconds ? b.seconds : a.seconds;   // it includes loading: the faster PC's. b's is up to 2.3 s old
        for (int i = 0; i < kCount; ++i) {
            const int32_t sum = a.n[i] + b.n[i], most = (std::max)(a.n[i], b.n[i]);
            m.n[i] = kCounters[i].how == How::Max ? most : kCounters[i].how == How::Sum ? sum : (std::min)(sum, m.n[At("dead")]);
        }
        for (int i = 0; i < a.stunned; ++i)        // the same enemy: a stun we relayed, or one bomb seen by both
            if (std::find(b.who, b.who + b.stunned, a.who[i]) != b.who + b.stunned) --m.n[At("stuns")];
        // accuracy counts these pairs as "wasted" = thrown - hit, set - gone off: never below 0
        m.n[At("molotovs")] = (std::max)(m.n[At("molotovs")], m.n[At("molotov-hits")]);
        m.n[At("bombs")] = (std::max)(m.n[At("bombs")], m.n[At("bomb-hits")]);
        m.n[At("mines-blown")] = (std::min)(m.n[At("mines-blown")], m.n[At("mines")]);
        return m;
    }

    // from the partner's PC: never a number that could overflow the sum or give a negative count
    inline bool Valid(const Values& v)
    {
        return v.seconds >= 0.0f && v.seconds < 1.0e6f && v.stunned <= kMaxStunned
            && std::all_of(std::begin(v.n), std::end(v.n), [](int32_t x) { return x >= -1000 && x < 1000000; });
    }

    // One encounter. The PC that scores first tells the other one the result, so a shot between the two can't split them.
    struct Shared {
        uint32_t epoch = 0;
        uint16_t seq = 0;
        bool haveTheirs = false, haveResult = false, scored = false, mine = false;   // mine: we put the result together, the partner needs it
        Values theirs, result;

        void Enter(uint32_t ep) { if (ep != epoch) { *this = {}; epoch = ep; } }

        void Receive(uint32_t ep, uint16_t s, bool isResult, const Values& v)
        {
            if (!ep || ep != epoch || scored || !Valid(v)) return;
            if (isResult) { result = v; haveResult = true; return; }
            if (haveTheirs && static_cast<int16_t>(static_cast<uint16_t>(s - seq)) <= 0) return;   // events are not ordered
            theirs = v; seq = s; haveTheirs = true;
        }

        // our script scores now. False: nothing from the partner, its own numbers stand. tell: the partner gets the result
        bool Score(const Values& ours, bool& tell)
        {
            tell = false;
            if (!haveResult) {
                if (!epoch || !haveTheirs) return false;
                result = Merge(ours, theirs);
                haveResult = mine = tell = true;
            }
            scored = true;
            return true;
        }
    };
}
