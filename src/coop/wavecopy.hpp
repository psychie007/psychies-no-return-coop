// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#pragma once
// No Return wave copies are named "<spawner name>-<index>" (exe+1BC3450, "%s-%d").
// C1 Host-side spawner name sanitizer and per-epoch enemy dedup (pure, tested offline in
// psychies/tests/test_hurtguard.cpp).
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace coop::wavecopy {

    // A same-slot reconnect can occur between game ticks. Invalidate snapshots
    // before the first receive OR consumer, whichever runs first.
    struct ClockRoute {
        uint64_t generation = 0;
        bool Changed(uint64_t current) {
            if (generation == current) return false;
            generation = current;
            return true;
        }
    };

    // Same-address respawns must rebind a capture keyed by ProcessId.
    // A failed read alone must not discard a working same-address binding.
    inline bool RebindCapture(uintptr_t oldObj, uint32_t oldPid, uintptr_t obj, uint32_t pid)
    {
        return obj && (obj != oldObj || (pid && pid != oldPid));
    }

    struct PartnerShot {
        uint64_t route = 0;
        float at = -1.0f;
        bool Recent(uint64_t current, float now, float window) const {
            return at >= 0.0f && route == current && now >= at && now - at < window;
        }
    };

    // Single game-thread phase only. Fetching a roster costs darray-count plus
    // darray-at for every enemy. Cache only IDs, never live objects or health.
    template<class Id>
    class TickRoster {
        std::vector<Id> ids;
        bool sampled = false;
    public:
        template<class Fetch>
        const std::vector<Id>& Get(Fetch fetch) {
            if (!sampled) {
                ids = fetch();
                sampled = true;
            }
            return ids;
        }
    };

    // look seed of a wave enemy, the same on both PCs. The game seeds it with the SID of the spawn point,
    // which each PC picks at random. Spawner, copy index and the encounter's wave seed are equal on both.
    constexpr uint64_t WaveLookSeed(uint64_t spawnerSid, int32_t copyIndex, uint32_t waveSeed)
    {
        return spawnerSid + static_cast<uint64_t>(static_cast<int64_t>(copyIndex)) + waveSeed;
    }

    // Copies at most cap - 1 bytes of a spawner name into out (always NUL-terminated), replacing
    // non-printable bytes and single quotes with '?' so single-quoted log fields stay well-formed.
    // Returns the number of characters written (0 on null/empty input or cap <= 1).
    inline size_t SanitizeSpawnerName(const char* in, char* out, size_t cap)
    {
        if (!out || !cap) return 0;
        out[0] = 0;
        if (!in || cap < 2) return 0;
        size_t n = 0;
        while (n + 1 < cap && in[n] != '\0') {
            const unsigned char c = static_cast<unsigned char>(in[n]);
            out[n] = (c >= 0x20 && c <= 0x7E && c != '\'') ? static_cast<char>(c) : '?';
            ++n;
        }
        out[n] = 0;
        return n;
    }

    // A pose channel must never rewind on a duplicate, delayed datagram or a stale epoch.
    struct PoseOrder {
        uint32_t last = 0;
        bool have = false;
        bool Accept(uint32_t seq) {
            const uint32_t d = seq - last;
            if (have && (!d || d >= 0x80000000u)) return false;
            last = seq;
            have = true;
            return true;
        }
    };

    // Preserve both native limits before installing either gate. A failed read must never
    // end up saved as a native target, nor may we re-capture a temporary 0/99.
    struct HoldoutGateState {
        int a = -1, b = -1;
        bool Saved() const { return a >= 0 && b >= 0; }
        bool Save(int high, int normal) {
            if (Saved()) return true;
            if (high <= 0 || normal <= 0 || high >= 99 || normal >= 99) return false;
            a = high; b = normal;
            return true;
        }
    };

    // HUNTED has one countdown per epoch. Only valid active samples can
    // establish its high-water mark. A delayed preparation packet or negative
    // get-int32 sentinel must not reset or poison subsequent ordering.
    inline bool AcceptHuntedSeconds(bool active, int seconds, int previous)
    {
        return active && seconds > 0 && seconds <= 3600 && (previous <= 0 || seconds <= previous);
    }

    // Both managers must be past preparation before a host snapshot can replace
    // the guest's native targets, quota and kill counter.
    // A terminal result belongs to the entire epoch. The host can already
    // be in the result screen when the guest finishes its local grace period.
    constexpr bool HoldoutWon(uint8_t flags, int total, int kills, int alive) {
        return flags == 3 && total > 0 && kills >= total && alive == 0;
    }

    inline bool FollowHoldoutWave(bool fresh, bool localActive, uint8_t hostFlags)
    {
        return fresh && localActive && (hostFlags & 2) != 0;
    }

    // The manager spawns while alive < target. Limit a catch-up burst to the
    // actual spawn deficit and preserve the difficulty's surge ceiling, even
    // when a frame stalls between successive gate updates.
    inline int HoldoutSpawnTarget(int hostSpawned, int ourSpawned, int alive, int surge)
    {
        if (hostSpawned < 0 || ourSpawned < 0 || alive < 0 || surge <= 0 || surge >= 99) return -1;
        if (hostSpawned <= ourSpawned || alive >= surge) return 0;
        const int missing = hostSpawned - ourSpawned;
        return missing >= surge - alive ? surge : alive + missing;
    }

    // HOLDOUT shared buddy pool. The client shows the host's pool minus the part of its own running damage total
    // the host has not taken off yet (ack); never adds HP back.
    inline bool HoldoutNewer(uint16_t revision, uint16_t last)
    {
        const auto d = static_cast<uint16_t>(revision - last);
        return d != 0 && d < 0x8000u;
    }

    inline int HoldoutDeduct(int hp, int pending)
    {
        if (hp <= 0 || pending >= hp) return 0;
        const int left = hp - (pending > 0 ? pending : 0);
        return left > 100 ? 100 : left;
    }

    inline int HoldoutPoolShown(int hostHp, uint16_t ownTotal, uint16_t hostAck)
    {
        const int d = static_cast<int16_t>(static_cast<uint16_t>(ownTotal - hostAck));
        return HoldoutDeduct(hostHp, d);
    }

    // the host takes off only what is new in the client's running total (late / repeated events add nothing).
    inline int HoldoutPeerNew(uint16_t peerTotal, uint16_t applied)
    {
        const int d = static_cast<int16_t>(static_cast<uint16_t>(peerTotal - applied));
        return d > 0 ? d : 0;
    }

    // WAVE SPAWN PLACES. The game never puts a wave where its player is or can see it come in (ss-wave-manager: not into a region with the
    // player in it, not on a spot with a free line to the camera), but it knows only its own player. The same rule with both players in it.
    struct SpawnSpot {
        uint64_t sid;
        uint32_t regions;      // one bit per spawn region it lies in
        uint8_t  hidden;       // bit 0: no free line to our camera, bit 1: none to the partner's (an unanswered ray sets no bit)
        float    nearest;      // metres to the nearer player
    };

    // chosen: the game's region for the whole wave (0 = any of open), open: regions the game may use now, taken: a player is inside.
    // The places this wave may use; empty = leave the game's own pick.
    inline std::vector<uint64_t> WavePlaces(const std::vector<SpawnSpot>& spots, uint32_t chosen, uint32_t open, uint32_t taken, uint32_t rnd)
    {
        std::vector<uint64_t> out;
        const auto in = [&](uint32_t regions, float away) {
            out.clear();
            size_t all = 0;
            for (const SpawnSpot& s : spots) if (s.hidden == 3 && (s.regions & regions) && !(s.regions & taken)) { ++all; if (s.nearest >= away) out.push_back(s.sid); }
            return !out.empty() && out.size() * 2 >= all;     // never a whole wave out of less than half its places
        };
        for (const float away : { 10.0f, 0.0f }) {            // no wave comes in next to either player while any region has places farther off
            if (in(chosen ? chosen : open, away)) return out;
            for (const uint32_t set : { open, ~0u }) {        // another region, still one for the whole wave
                uint32_t ok[32], n = 0;
                for (uint32_t r = 1; r; r <<= 1) if ((set & r) && in(r, away)) ok[n++] = r;
                if (n) { in(ok[rnd % n], away); return out; }
            }
        }
        out.clear();
        // no region is fine for both: hidden from both, else from our camera as the game has it; the farther half (from the nearer
        // player) of the region with the farthest place
        std::vector<const SpawnSpot*> away;
        for (const int unseen : { 3, 1 })
            if (away.empty()) for (const SpawnSpot& s : spots) if ((s.hidden & unseen) == unseen && s.regions) away.push_back(&s);
        std::sort(away.begin(), away.end(), [](const SpawnSpot* a, const SpawnSpot* b) { return a->nearest > b->nearest; });
        if (!away.empty()) std::erase_if(away, [r = away[0]->regions](const SpawnSpot* s) { return !(s->regions & r); });
        for (size_t i = 0; i < (away.size() + 1) / 2; ++i) out.push_back(away[i]->sid);
        return out;
    }

    // Boss reinforcements ask is-on-screen? for the host's camera only. The partner counts too: near the place or looking its way.
    struct PartnerView { bool valid = false; float pos[3] = {}, cam[3] = {}, fwd[3] = {}; };
    inline bool PartnerSees(const PartnerView& v, const float* p)
    {
        if (!v.valid) return false;
        const float fx = p[0] - v.pos[0], fz = p[2] - v.pos[2];
        if (fx * fx + fz * fz < 100.0f) return true;
        const float d[3] = { p[0] - v.cam[0], p[1] - v.cam[1], p[2] - v.cam[2] };
        const float len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        return len > 0.01f && d[0] * v.fwd[0] + d[1] * v.fwd[1] + d[2] * v.fwd[2] > 0.7f * len;
    }
    // ... for 20 s at most without a break of 1 s: somebody who only stares there must not keep them away
    struct PartnerHold {
        uint64_t since = 0, last = 0;
        bool Hold(uint64_t now, bool sees)
        {
            if (!sees) return false;
            if (!last || now - last > 1000) since = now;
            last = now;
            return now - since < 20000;
        }
    };

    // Middle of the biggest group (within 20 m of one of them) of places: two doors don't average to the wall between them.
    using Place = std::array<float, 3>;
    inline Place GroupMiddle(const std::vector<Place>& all)
    {
        const auto near20 = [](const Place& a, const Place& b) { const float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2]; return x * x + y * y + z * z < 400.0f; };
        Place out{};
        int best = 0;
        for (const Place& c : all) {
            Place sum{};
            int n = 0;
            for (const Place& p : all) if (near20(p, c)) { ++n; for (int i = 0; i < 3; ++i) sum[i] += p[i]; }
            if (n <= best) continue;
            best = n;
            for (int i = 0; i < 3; ++i) out[i] = sum[i] / n;
        }
        return out;
    }

    // CAPTURE. bit 0: our player opened the safe by hand (not the game at the end: the partner's game does that too and pays him),
    // bits 1-3: the host's safe + 1. told = what went out so far.
    inline uint8_t CaptureFlags(uint8_t told, bool open, bool selfOpened, bool applied, bool host, int safe)
    {
        if (open && !selfOpened && !applied) told |= 1;
        return host && safe >= 0 ? static_cast<uint8_t>((told & 1) | ((safe + 1) << 1)) : told;
    }
    // The partner's opening counts here at once when one safe pays both, else only once ours waits for it.
    inline bool CaptureOpenNow(bool partnerOpened, bool open, bool applied, bool sharedLoot, bool waiting)
    {
        return partnerOpened && !open && !applied && (sharedLoot || waiting);
    }

    // Where a wave enemy comes in: the game's own pick when this wave may use it, else one of places (spread as the game's picks were).
    inline uint64_t WavePlace(uint64_t pick, const std::vector<SpawnSpot>& spots, const std::vector<uint64_t>& places)
    {
        const auto at = std::find_if(spots.begin(), spots.end(), [pick](const SpawnSpot& s) { return s.sid == pick; });
        if (places.empty() || at == spots.end() || std::find(places.begin(), places.end(), pick) != places.end()) return pick;
        return places[(at - spots.begin()) % places.size()];
    }
}
