// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>

namespace coop::audio {
    constexpr uint32_t kSfxRing = 1024, kPosSfxRing = 1024;

    // Workers may only reject a pair the game thread has already classified as
    // unrelated. Unknown PIDs (including new AI and swapped gear) pass through.
    // A hash collision evicts an entry, never blocks a different pair.
    class OtherSoundOwners {
        std::atomic<uint64_t> entries[128]{};
        static uint32_t Index(uint32_t attach, uint32_t owner) { return (attach * 31u + owner) & 127u; }
        static uint64_t Key(uint32_t attach, uint32_t owner) { return (uint64_t(attach) << 32) | owner; }
    public:
        bool Capture(uint32_t attach, uint32_t owner) const {
            return (attach || owner) &&
                entries[Index(attach, owner)].load(std::memory_order_relaxed) != Key(attach, owner);
        }
        void Reject(uint32_t attach, uint32_t owner) {
            entries[Index(attach, owner)].store(Key(attach, owner), std::memory_order_relaxed);
        }
        void Clear() {
            for (auto& entry : entries) entry.store(0, std::memory_order_relaxed);
        }
    };

    struct MusicScope {
        uint32_t epoch = 0;
        bool hub = false;
        bool Change(uint32_t next, bool inHub) {
            if (next == epoch && hub == inHub) return false;
            epoch = next;
            hub = inHub;
            return true;
        }
    };

    // the one-shot stingers No Return's own scripts play on EACH PC (play-music-stinger in ss-hub-manager /
    // ss-encounter-manager C920 at Hideout entry, assault / siege / prep-defense 086B, survival B486 / E0AB, post-encounter-flow
    // 3829 / CDC4, boss 7670). get-current-music-playlist reports one while it plays (~3 s), so the host sent it and the guest
    // replayed it late, then the host's next playlist over it: 2-4 music restarts at every Hideout entry (b475live client).
    inline bool IsNrMusicStinger(uint64_t id) {
        constexpr uint64_t k[] = { 0x086BFFAE6B1354F8ull, 0xC9200A0C39F08F63ull, 0x382955773D1787C7ull, 0xCDC425BEDD544275ull,
                                   0xE0ABE45AEA2A9665ull, 0xB4864A7F1954E66Bull, 0x7670D8E9D2A7D248ull };
        for (uint64_t s : k) if (s == id) return true;
        return false;
    }

    template<unsigned N> struct SpotCooldown {
        float last[N]{};
        bool sent[N]{};
        bool Allow(unsigned slot, float now) {
            if (slot >= N || (sent[slot] && now >= last[slot] && now - last[slot] < 3.f)) return false;
            last[slot] = now;
            sent[slot] = true;
            return true;
        }
    };

    // why the game made no sound for a replay: from a sound's own maximum distance on it is silent (exe+1A8FC60), and a sound
    // it has no data for has the maximum 0. Only the rest should have been heard here.
    enum class NoSound : uint8_t { Unknown, TooFar, Refused };
    inline NoSound WhyNoSound(float reach, float distance) {
        return !(reach > 0.f) ? NoSound::Unknown : distance >= reach ? NoSound::TooFar : NoSound::Refused;
    }

    // a minute's sounds of one kind for the log: "12 (3056A26692004441 x7, ...)" = how many, and the three most frequent ids
    struct SoundTally {
        std::map<uint64_t, unsigned> ids;   // bounded: the ids come over the network
        unsigned total = 0;
        void Add(uint64_t id) {
            ++total;
            if (ids.size() < 256 || ids.count(id)) ++ids[id];
        }
        std::string Text() const {
            auto rest = ids;
            std::string top;
            for (int i = 0; i < 3 && !rest.empty(); ++i) {
                const auto most = std::max_element(rest.begin(), rest.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
                char one[40];
                std::snprintf(one, sizeof one, "%s%016llX x%u", i ? ", " : "", static_cast<unsigned long long>(most->first), most->second);
                top += one;
                rest.erase(most);
            }
            return std::to_string(total) + (top.empty() ? top : " (" + top + ")");
        }
    };
}

namespace coop::world {
    // Known level breakable vtables in retail 1.6.0. Compound scenery can
    // also be owned by the level itself. A loose single-body prop cannot.
    inline bool LevelBreakable(uintptr_t vtRva, uint32_t bodies) {
        return bodies && bodies <= 4096 && (bodies > 1 || vtRva == 0x2B33670 ||
            vtRva == 0x2C23DC8 || vtRva == 0x2B341A8 || vtRva == 0x2C1D200 ||
            vtRva == 0x2C1DEF0 || vtRva == 0x2D9CC08);
    }
}
