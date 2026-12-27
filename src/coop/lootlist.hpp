// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#pragma once

#include <cstddef>
#include <cstdint>
#include <unordered_set>
#include <unordered_map>
#include <iterator>
#include <vector>

#include "net/protocol/net-protocol.hpp"

// SHARED LOOT full-list chunking (coop/lootsync), kept pure for the tests.
// A full list goes out as several NEVT_COOP_LOOT chunks; EVERY chunk carries kLootListFull, the first
// also kLootListFirst, the last also kLootListLast, all with the same seq. Incremental adds carry 0.
// tagged only the first and last chunk, so the guest dropped every middle chunk's keys and the
// last chunk pruned them (most of the host's loot removed on the guest every 10 s).
namespace coop::lootlist {

    // A late host snapshot can still contain a pickup we just took.
    constexpr size_t kMaxKeys = 512;   // a level has under 100 pickups: only a partner that makes keys up gets here
    struct TakenKeys {
        std::unordered_map<uint32_t, float> until;
        void Mark(uint32_t key, float now) { if (until.size() < kMaxKeys) until[key] = now + 15.0f; }
        void Expire(float now) {
            for (auto it = until.begin(); it != until.end();)
                it = it->second <= now ? until.erase(it) : std::next(it);
        }
        bool Contains(uint32_t key) const { return until.count(key) != 0; }
    };

    // A remaining count can arrive before the corresponding add, or after
    // it was pruned. Within one epoch a pickup can only shrink.
    struct PendingAmounts {
        std::unordered_map<uint32_t, int32_t> counts;
        void Note(uint32_t key, int32_t amount) {
            if (amount <= 0) { counts.erase(key); return; }
            if (counts.size() >= kMaxKeys) return;
            auto [it, inserted] = counts.try_emplace(key, amount);
            if (!inserted && amount < it->second) it->second = amount;
        }
        int32_t Consume(uint32_t key, int32_t amount) {
            const auto it = counts.find(key);
            if (it == counts.end()) return amount;
            if (it->second < amount) amount = it->second;
            counts.erase(it);
            return amount;
        }
    };

    // A delayed take can outlive the process that originally owned this name.
    constexpr bool SamePickup(uint32_t expected, uint32_t current, uint64_t type, uint64_t pickupType) {
        return expected != 0 && expected == current && type == pickupType;
    }

    constexpr bool PartialPickup(int32_t previous, int32_t current, bool substitute) {
        return !substitute && current > 0 && current < previous;
    }

    constexpr bool KeepForBinding(float age, bool usableAmmo) {
        return age < (usableAmmo ? 5.0f : 1.5f);
    }

    // guest: our own kill reaches the host only when its death stream ends (<= 4 s), and the host's same drop is announced
    // ~1 s after that. Until then ours is kept, and one our player already took is not given again.
    struct OwnDrops {
        static constexpr float kFor = 8.0f;
        struct Taken { uint64_t item; float at, x, y, z; };
        std::unordered_map<uint64_t, float> rolled;        // item -> when we sent its roll
        std::vector<Taken> taken;
        bool Held(uint64_t item, float now) const {
            const auto it = rolled.find(item);
            return it != rolled.end() && now - it->second < kFor;
        }
        bool Consume(uint64_t item, float now, float x, float y, float z) {
            for (auto it = taken.begin(); it != taken.end(); ++it) {
                const float dx = x - it->x, dy = y - it->y, dz = z - it->z;
                if (it->item != item || now - it->at >= kFor || !(dx*dx + dy*dy + dz*dz < 1.5f * 1.5f)) continue;
                taken.erase(it);
                return true;
            }
            return false;
        }
    };

    // Match the pickup at birth, even if the player walks away before the next host list.
    struct ContainerOpens {
        struct Open { float at, x, y, z; };
        Open recent[8]{};
        unsigned count = 0;
        void Note(float now, float x, float y, float z) {
            recent[count++ % 8] = { now, x, y, z };
        }
        bool Near(float now, float x, float y, float z) const {
            for (unsigned i = 0; i < count && i < 8; ++i) {
                const auto& o = recent[i];
                const float dx = x - o.x, dy = y - o.y, dz = z - o.z;
                if (now >= o.at && now - o.at <= 5.0f && dx*dx + dy*dy + dz*dz <= 2.5f * 2.5f) return true;
            }
            return false;
        }
    };

    inline uint8_t ChunkFlags(bool full, size_t first, size_t count, size_t total)
    {
        if (!full) return 0;
        return static_cast<uint8_t>(kLootListFull | (first == 0 ? kLootListFirst : 0)
            | (first + count >= total ? kLootListLast : 0));
    }

    // Guest: the keys of the full list being received. Prune only when a Last chunk closes the list
    // that a First chunk with the same seq opened.
    struct FullListTracker {
        std::unordered_set<uint32_t> keys;
        uint16_t seq = 0;
        bool active = false;

        // First + Last cannot prove that every middle chunk arrived. A real
        // take has an explicit zero. Require two distinct full-list misses
        // before using absence alone to remove a pickup.
        std::unordered_map<uint32_t, uint16_t> missing;
        bool Prune(uint32_t key) {
            if (keys.count(key)) { missing.erase(key); return false; }
            auto [it, inserted] = missing.try_emplace(key, seq);
            if (inserted || it->second == seq) return false;
            missing.erase(it);
            return true;
        }

        void Reset() { keys.clear(); missing.clear(); seq = 0; active = false; }

        void Begin(uint8_t flags, uint16_t s)
        {
            if (flags & kLootListFirst) { keys.clear(); seq = s; active = true; }
        }

        // A chunk of the active list, or an incremental add that lands while a list is in flight
        // (newer than the list's snapshot, so it must survive the prune).
        void Item(uint8_t flags, uint16_t s, uint32_t key)
        {
            missing.erase(key);
            if (!active) return;
            if (!(flags & kLootListFull) || s == seq) keys.insert(key);
        }

        // True = the list is complete: prune against `keys` now.
        bool End(uint8_t flags, uint16_t s)
        {
            if (!(flags & kLootListLast) || !active || s != seq) return false;
            active = false;
            return true;
        }
    };
}
