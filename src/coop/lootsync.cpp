// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#include "coop/lootsync.hpp"
#include "coop/coop.hpp"
#include "coop/enemysync.hpp"
#include "coop/lobbylink.hpp"
#include "coop/lootlist.hpp"

#include "engine/script.hpp"
#include "net-common.hpp"   // g_base
#include "net-protocol.hpp"
#include "net-session.hpp"
#include "safe-mem.hpp"
#include "log.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <iterator>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace coop::loot {

    namespace {
        // ItemPickup::Init (exe+884C60) registers every ItemPickup here: 16 B {handle slot, pid}, at most
        // 0x200, count at exe+402FDC0; a removal swaps the last entry in (exe+8872DA). An entry is live when
        // [slot+8] is a process with that pid and the ItemPickup type id at +0x48.
        constexpr uintptr_t kRvaPickups = 0x402FEF0, kRvaPickupCount = 0x402FDC0;
        constexpr uint32_t  kPickupCap = 0x200;
        constexpr uint64_t  kItemPickupType = 0x39D20CC705B86152ull;
        // Npc death (exe+504DA0, at exe+5060EE): when +0x76E4 is 0 it rolls the drop (exe+4EE9B0) into
        // +0x76A8 item, +0x76B0 art group, +0x76B8 amount, sets +0x76E4 and drops it (exe+4ED530).
        constexpr uintptr_t kNpcDropRoll = 0x76A8, kNpcDropRolled = 0x76E4;

        constexpr float kScanEvery = 0.25f, kFullListEvery = 10.0f;
        constexpr float kBindDist2 = 0.75f * 0.75f, kBindDistYoung2 = 1.5f * 1.5f;   // young (< 10 s): a fresh drop rolls a bit
        constexpr float kTakenDist2 = 4.0f * 4.0f;
        // the host layout is rolled for the host's weapons, so ammo for a gun this player does not carry shows
        // the game's "?" icon and cannot be taken. The drop table's own check (exe+3C9C60) answers it: inventory
        // snapshot exe+3C8EB0(out 0x6C8 B), then exe+AB5430(snapshot, ammo item) = a carried weapon fires it.
        constexpr uintptr_t kRvaInventorySnapshot = 0x3C8EB0, kRvaHasWeaponForAmmo = 0xAB5430;

        struct Live { uintptr_t proc; StringId64 name; };
        using LiveMap = std::unordered_map<uint32_t, Live>;

        struct HostItem {
            StringId64 name = 0;
            CoopLootEntry e{};
            float firstSeen = 0.0f, lastMove = 0.0f, nextAmount = 0.0f;
            bool announced = false;
        };
        struct Mirror { uint32_t pid = 0; StringId64 name = 0; bool own = false; int32_t lastAmount = 0; float spawnedAt = -1.0f; };   // own = our ammo standing for the host's
        struct Native {
            float firstSeen = 0.0f;
            StringId64 item = 0;
            Vector3 pos;
            bool fromContainer = false, bornSent = false, kept = false, ownRoll = false;
        };

        float g_clock = 0.0f, g_nextScan = 0.0f;
        uint32_t g_epoch = 0;
        float g_epochAt = 0.0f;

        // host
        std::unordered_map<uint32_t, HostItem> g_host;     // by our pid (the key the guest gets)
        uint32_t g_lastCount = 0xFFFFFFFFu;
        float g_countSince = 0.0f, g_nextFull = 0.0f;
        bool g_settled = false;
        uint16_t g_seq = 0;
        std::vector<CoopLootEntry> g_outAdds;
        std::vector<CoopLootLeft> g_outLeft;               // both sides

        // guest
        std::unordered_map<uint32_t, CoopLootEntry> g_want;   // host key -> the host's pickup
        std::unordered_map<uint32_t, Mirror> g_mirrors;       // host key -> ours standing for it
        std::unordered_map<uint32_t, Native> g_natives;       // our pid -> ours that stands for nothing (yet)
        coop::lootlist::FullListTracker g_list;               // keys + seq of the full list being received
        std::unordered_map<uint32_t, int> g_spawnFails;
        std::vector<uint32_t> g_spawnQ;                       // host keys the last scan wants spawned, one a frame
        bool g_haveList = false;                              // a full list of this encounter arrived
        lootlist::ContainerOpens g_opens;
        lootlist::ContainerOpens g_ownRolls;                  // guest: enemies whose host roll no gun here fires, they roll their own drop
        lootlist::OwnDrops g_ownDrops;
        int g_guestBorn = 0;                                  // host: pickups made at the guest's word in this encounter
        lootlist::TakenKeys g_takenKeys;
        lootlist::PendingAmounts g_pendingAmounts;

        // both sides : every live pickup's item, and whether we switched its interaction off
        struct AmmoState { StringId64 item = 0; bool off = false; StringId64 name = 0; };
        std::unordered_map<uint32_t, AmmoState> g_ammo;
        float g_nextAmmoRecheck = 0.0f;
        std::unordered_map<uint32_t, float> g_ownAmmoWait; // host key -> when we first had no own ammo for it


        float Dist2(const float* a, const Vector3& b)
        {
            const float dx = a[0] - b.x, dy = a[1] - b.y, dz = a[2] - b.z;
            return dx * dx + dy * dy + dz * dz;
        }

        bool InEncounter()
        {
            return coop::InNoReturn() && !coop::InNoReturnHub() && coop::enemies::EncounterEpoch() != 0
                && ENTITY::DOES_EXIST(SID("player"));
        }

        bool Active() { return net::session::IsConnected() && coop::link::SharedLoot() && InEncounter(); }

        bool StillPickup(StringId64 name, uint32_t pid);   // defined below

        void ClearAll()
        {
            g_host.clear(); g_outAdds.clear(); g_outLeft.clear();
            g_lastCount = 0xFFFFFFFFu; g_settled = false; g_nextFull = 0.0f;
            g_want.clear(); g_mirrors.clear(); g_natives.clear(); g_list.Reset(); g_spawnFails.clear(); g_spawnQ.clear();
            g_haveList = false;
            g_guestBorn = 0;
            g_opens = {};
            g_ownRolls = {};
            g_ownDrops = {};
            g_takenKeys.until.clear();
            g_pendingAmounts.counts.clear();
            for (const auto& [pid, a] : g_ammo)            // nobody would look at it again: usable once this player carries that gun
                if (a.off && StillPickup(a.name, pid)) DC::Call<"interactable-enable">(a.name);
            g_ammo.clear();
            g_ownAmmoWait.clear();
        }

        void EnsureEpoch()
        {
            const uint32_t ep = coop::enemies::EncounterEpoch();
            if (ep == g_epoch) return;
            ClearAll();
            g_epoch = ep;
            g_epochAt = g_clock;
            TO1_LOG("[loot] shared loot is on for encounter %u (%s)\n", ep, net::session::IsHost() ? "ours decides" : "we follow the host");
        }

        // This PC's live ItemPickups by pid. Names go through the engine's own lookup: a name that does not
        // lead back to this process (shared or stale) is skipped, never read or killed.
        bool ReadLive(LiveMap& out)
        {
            out.clear();
            uint32_t n = 0;
            if (!SafeRW(g_base + kRvaPickupCount, &n, sizeof n, false) || n > kPickupCap) return false;
            if (!n) return true;
            struct E { uintptr_t slot; uint32_t pid; uint32_t pad; };
            static E e[kPickupCap];                        // main thread only
            if (!SafeRW(g_base + kRvaPickups, e, n * sizeof(E), false)) return false;
            for (uint32_t i = 0; i < n; ++i) {
                if (!e[i].slot || !e[i].pid) continue;
                const uintptr_t p = Rd<uintptr_t>(e[i].slot + 8);
                if (!p || Rd<uint32_t>(p + 0x94) != e[i].pid || Rd<uint64_t>(p + 0x48) != kItemPickupType) continue;
                const StringId64 name = Rd<uint64_t>(p + 0xC0);
                if (!name || static_cast<uintptr_t>(DcManager::LookupObject(name)) != p) continue;
                out[e[i].pid] = { p, name };
            }
            return true;
        }

        bool ValidItem(StringId64 item) { return item != 0 && item != ~0ull; }
        // A pickup from the other PC, before its numbers reach the engine.
        bool EntryOk(const CoopLootEntry& e)
        {
            return ValidItem(e.item) && e.amount > 0 && e.amount <= 999
                && std::fabs(e.pos[0]) < 1.0e6f && std::fabs(e.pos[1]) < 1.0e6f && std::fabs(e.pos[2]) < 1.0e6f;
        }

        void Fill(CoopLootEntry& e, uint32_t key, StringId64 name)
        {
            e.key = key;
            e.item = DC::Call<"item-pickup-get-item-id">(name);
            e.amount = static_cast<int32_t>(DC::Call<"item-pickup-get-amount">(name));
            const Transform t = LOCATOR::GET_TRANSFORM(name);
            e.pos[0] = t.Position.x; e.pos[1] = t.Position.y; e.pos[2] = t.Position.z;
            e.rot[0] = t.Rotation.x; e.rot[1] = t.Rotation.y; e.rot[2] = t.Rotation.z; e.rot[3] = t.Rotation.w;
        }

        // A network update can land between scans after the pickup name was reused.
        bool StillPickup(StringId64 name, uint32_t pid)
        {
            const uintptr_t p = name ? static_cast<uintptr_t>(DcManager::LookupObject(name)) : 0;
            return p && p != ~uintptr_t{0} &&
                lootlist::SamePickup(pid, Rd<uint32_t>(p + 0x94), Rd<uint64_t>(p + 0x48), kItemPickupType);
        }

        bool KillIf(StringId64 name, uint32_t pid)
        {
            return StillPickup(name, pid) && ENTITY::KILL_ENTITY(name);
        }

        // run coins (CAPTURE safe, supply box). They have no item definition, so spawn-item-pickup finds no art for them and
        // gives nothing; and the level pickup's own script (ss-vendor-currency-pickup) is what pays them. The supply box puts them down as
        // item-pickup-currency-1..4 (rogue-encounters-const, in every encounter) with this call. A name in use is skipped: the call would
        // move that pickup.
        StringId64 SpawnCoins(const CoopLootEntry& e, uint64_t frame)
        {
            for (const StringId64 s : { SID("item-pickup-currency-1"), SID("item-pickup-currency-2"), SID("item-pickup-currency-3"), SID("item-pickup-currency-4") }) {
                if (ENTITY::DOES_EXIST(s)) continue;
                const uint64_t r = DC::Call<"spawn-entity-at">(s, frame, 0ull);
                TO1_LOG("[loot] coins x%d of the partner's layout -> %s here\n", e.amount, r && r != ~0ull ? "spawned" : "NOT spawned");
                if (!r || r == ~0ull) return 0;
                DC::Call<"item-pickup-set-amount">(r, e.amount);
                return r;
            }
            return 0;
        }

        StringId64 Spawn(const CoopLootEntry& e)
        {
            const Vector3 pos{ e.pos[0], e.pos[1], e.pos[2] };
            const Quaternion rot{ e.rot[0], e.rot[1], e.rot[2], e.rot[3] };
            // (item, bound frame, amount, 1, art 0 = the item's default), as Twelve Weeks' drops call it
            for (float v : e.rot) if (!(std::fabs(v) <= 2.0f)) return 0;
            const auto frame = MEMORY::ALLOC_BOUND_FRAME(pos, rot);
            if (!frame || frame == ~0ull) return 0;
            if (e.item == SID("vendor-currency")) return SpawnCoins(e, frame);
            const uint64_t r = DC::Call_V2<"spawn-item-pickup">(e.item, frame, e.amount, 1, 0);
            return r == ~0ull ? 0 : r;
        }

        void SendList(const std::vector<CoopLootEntry>& v, bool full)
        {
            if (full) ++g_seq;
            size_t i = 0;
            do {
                CoopLootList l{};
                l.epoch = g_epoch;
                l.seq = g_seq;
                l.count = static_cast<uint8_t>((std::min)(v.size() - i, static_cast<size_t>(kCoopLootPerEvent)));
                l.flags = coop::lootlist::ChunkFlags(full, i, l.count, v.size());   // kLootListFull on every chunk
                if (l.count) std::memcpy(l.items, &v[i], l.count * sizeof(CoopLootEntry));
                net::session::SendEventRaw(NEVT_COOP_LOOT, &l, static_cast<uint8_t>(offsetof(CoopLootList, items) + l.count * sizeof(CoopLootEntry)));
                i += l.count;
            } while (i < v.size());
        }

        void SendLeft()
        {
            for (size_t i = 0; i < g_outLeft.size(); i += kCoopLootLeftPerEvent) {
                CoopLootLeftList l{};
                l.epoch = g_epoch;
                l.count = static_cast<uint8_t>((std::min)(g_outLeft.size() - i, static_cast<size_t>(kCoopLootLeftPerEvent)));
                std::memcpy(l.items, &g_outLeft[i], l.count * sizeof(CoopLootLeft));
                net::session::SendEventRaw(NEVT_COOP_LOOT_LEFT, &l, static_cast<uint8_t>(offsetof(CoopLootLeftList, items) + l.count * sizeof(CoopLootLeft)));
            }
            g_outLeft.clear();
        }

        // Boss arena: emergency ammo for a player with under 4 bullets. Each PC's script counts its own pieces and only 'player-pickup
        // frees a place, so they stay out of the shared list. The values of the script's table are the pickups' names.
        bool BossAmmo(StringId64 name)
        {
            constexpr StringId64 kMgr = SID("ss-dynamic-boss-ammo-manager-1");
            if (!ENTITY::DOES_EXIST(kMgr) || static_cast<int32_t>(DC::Call<"get-int32">(0x9A310B4394E25554ull, kMgr)) <= 0) return false;
            const uint64_t places = DC::Call<"get-symbol">(0xB4163107E49B79E4ull, kMgr);
            const int n = DC::BoolResult(places) ? static_cast<int32_t>(DC::Call<"ddict-key-count">(places)) : 0;
            for (int i = 0; i < n && i < 64; ++i)
                if (Rd<uint64_t>(DC::Call<"ddict-get">(places, DC::Call<"ddict-key-at">(places, static_cast<uint64_t>(i)))) == name) return true;
            return false;
        }

        void TickHost(const LiveMap& live)
        {
            // The encounter's own spawns come first: the registry count unchanged for 3 s (or 15 s in).
            const uint32_t n = static_cast<uint32_t>(live.size());
            if (n != g_lastCount) { g_lastCount = n; g_countSince = g_clock; }
            if (!g_settled && (g_clock - g_countSince >= 3.0f || g_clock - g_epochAt >= 15.0f)) {
                g_settled = true;
                g_nextFull = g_clock;
                TO1_LOG("[loot] %u pickups here, the partner gets the same\n", n);
            }
            for (const auto& [pid, l] : live) {
                auto it = g_host.find(pid);
                if (it == g_host.end()) {
                    if (BossAmmo(l.name)) continue;
                    HostItem h;
                    h.name = l.name;
                    Fill(h.e, pid, l.name);
                    h.firstSeen = h.lastMove = g_clock;
                    h.nextAmount = g_clock + 1.0f;
                    g_host.emplace(pid, h);
                    continue;
                }
                HostItem& h = it->second;
                if (!h.announced) {
                    // A fresh drop is still falling: it is announced where it comes to rest.
                    if (!ValidItem(h.e.item) || h.e.amount <= 0 || Dist2(h.e.pos, LOCATOR::GET_TRANSFORM(h.name).Position) > 0.02f * 0.02f) {
                        h.lastMove = g_clock;
                        Fill(h.e, pid, h.name);
                    }
                    if (g_settled && ValidItem(h.e.item) && h.e.amount > 0 && (g_clock - h.lastMove >= 0.5f || g_clock - h.firstSeen >= 6.0f)) {
                        h.announced = true;
                        g_outAdds.push_back(h.e);
                    }
                }
                else if (g_clock >= h.nextAmount) {
                    h.nextAmount = g_clock + 1.0f;
                    const int32_t a = static_cast<int32_t>(DC::Call<"item-pickup-get-amount">(h.name));
                    if (a > 0 && a != h.e.amount) { h.e.amount = a; g_outLeft.push_back({ pid, a }); }
                }
            }
            for (auto it = g_host.begin(); it != g_host.end();) {
                if (live.count(it->first)) { ++it; continue; }
                if (it->second.announced) g_outLeft.push_back({ it->first, 0 });   // taken here, on the guest's word, or despawned
                it = g_host.erase(it);
            }
            if (g_settled && g_clock >= g_nextFull) {
                // The full list heals whatever the guest missed (events give up after a few seconds).
                g_nextFull = g_clock + kFullListEvery;
                std::vector<CoopLootEntry> all;
                for (const auto& [pid, h] : g_host) if (h.announced) all.push_back(h.e);
                SendList(all, true);
                g_outAdds.clear();
            }
            if (!g_outAdds.empty()) {
                SendList(g_outAdds, false);
                g_outAdds.clear();
            }
        }

        bool IsAmmo(StringId64 item);                      // defined below
        int AmmoUsableHere(StringId64 item);

        void SendBorn(uint32_t pid, const Live& l, const Native& nv)
        {
            CoopLootBorn b{};
            b.epoch = g_epoch;
            Fill(b.e, pid, l.name);
            b.e.item = nv.item;
            net::session::SendEvent(NEVT_COOP_LOOT_BORN, b);
            TO1_LOG("[loot] our pickup %u (%016llX x%d) is new: the host was asked to add it\n", pid, static_cast<unsigned long long>(b.e.item), b.e.amount);
        }

        // a spawn takes 2.1 ms (b486 [perf-sub]); six in one scan were the guest's 10-18 ms frames at every encounter start
        void SpawnNext()
        {
            while (!g_spawnQ.empty()) {
                const uint32_t key = g_spawnQ.back();
                g_spawnQ.pop_back();
                const auto w = g_want.find(key);
                if (w == g_want.end() || g_mirrors.count(key)) continue;
                const CoopLootEntry& e = w->second;
                const StringId64 name = Spawn(e);
                const uintptr_t p = name ? static_cast<uintptr_t>(DcManager::LookupObject(name)) : 0;
                const uint32_t pid = p ? Rd<uint32_t>(p + 0x94) : 0;
                if (!pid) {
                    if (++g_spawnFails[key] == 3) {
                        TO1_LOG("[loot] WARNING: the host's pickup %u (%016llX x%d) could not be made here\n", key, static_cast<unsigned long long>(e.item), e.amount);
                    }
                    return;
                }
                g_mirrors[key] = { pid, name, false, e.amount, g_clock };
                return;
            }
        }

        void TickGuest(const LiveMap& live)
        {
            const Vector3 me = LOCATOR::GET_TRANSFORM(SID("player")).Position;
            std::unordered_set<uint32_t> bound;
            // 1. Ours standing for a host pickup and gone without us: we took it (we stood at it), else it
            //    was lost here and is spawned again below.
            for (auto it = g_mirrors.begin(); it != g_mirrors.end();) {
                auto w = g_want.find(it->first);
                Mirror& m = it->second;
                if (g_clock - m.spawnedAt < kScanEvery) {  // too new to be judged gone (it was a whole scan old before)
                    bound.insert(m.pid);
                    ++it;
                    continue;
                }
                if (live.count(m.pid)) {
                    bound.insert(m.pid);
                    if (!m.own && w != g_want.end() && Dist2(w->second.pos, me) < kTakenDist2) {
                        const auto amount = static_cast<int32_t>(DC::Call<"item-pickup-get-amount">(m.name));
                        if (lootlist::PartialPickup(m.lastAmount, amount, m.own)) {
                            m.lastAmount = w->second.amount = amount;
                            g_outLeft.push_back({ it->first, amount });
                        }
                    }
                    ++it;
                    continue;
                }
                if (w != g_want.end() && Dist2(w->second.pos, me) < kTakenDist2) {
                    g_takenKeys.Mark(it->first, g_clock);
                    g_outLeft.push_back({ it->first, 0 });
                    TO1_LOG("[loot] we took %u (%016llX)\n", it->first, static_cast<unsigned long long>(w->second.item));
                    g_want.erase(w);
                }
                it = g_mirrors.erase(it);
            }
            // 2. Ours that stand for nothing yet.
            for (const auto& [pid, l] : live) {
                if (bound.count(pid) || g_natives.count(pid)) continue;
                Native nv;
                nv.firstSeen = g_clock;
                nv.item = DC::Call<"item-pickup-get-item-id">(l.name);
                nv.pos = LOCATOR::GET_TRANSFORM(l.name).Position;
                nv.fromContainer = g_opens.Near(g_clock, nv.pos.x, nv.pos.y, nv.pos.z);
                nv.ownRoll = !nv.fromContainer && !g_ownDrops.Held(nv.item, g_clock) && g_ownRolls.Near(g_clock, nv.pos.x, nv.pos.y, nv.pos.z);
                nv.kept = BossAmmo(l.name);
                g_natives.emplace(pid, nv);
            }
            for (const auto& [pid, nv] : g_natives) {      // taken before the host listed it: our kill's drop, one from a container, or anything before his first list
                const float at[3] = { nv.pos.x, nv.pos.y, nv.pos.z };
                if (!live.count(pid) && !nv.kept && (!g_haveList || nv.bornSent || g_ownDrops.Held(nv.item, g_clock)) && Dist2(at, me) < kTakenDist2)
                    g_ownDrops.taken.push_back({ nv.item, g_clock, at[0], at[1], at[2] });
            }
            for (auto it = g_natives.begin(); it != g_natives.end();)
                it = (live.count(it->first) && !bound.count(it->first)) ? std::next(it) : g_natives.erase(it);
            // 3. Every host pickup we do not have: one of ours with the same item at its spot, else a new one.
            g_spawnQ.clear();
            const bool again = g_clock >= g_nextFull;      // every 10 s also what failed 3 times (its name was in use, its art not loaded)
            if (again) g_nextFull = g_clock + kFullListEvery;
            for (const auto& [key, e] : g_want) {
                if (g_mirrors.count(key)) continue;
                uint32_t best = 0;
                float bestD = 0.0f;
                // the host's rolls only give ammo for the host's guns (the drop table exe+3C9C60 weighs ammo no carried
                // gun fires 0), so with other guns here its ammo is dead for us (2-PC: 9 host revolver-ammo pickups switched
                // off on the guest, none taken). Then our own usable ammo at its spot, rolled for our guns as in solo, stands for it
                // (pass 0); taking either still removes the other. Pass 1 = the same item, as before.
                const bool ownAmmo = IsAmmo(e.item) && AmmoUsableHere(e.item) == 0;
                for (int pass = ownAmmo ? 0 : 1; pass < 2 && !best; ++pass)
                    for (const auto& [pid, nv] : g_natives) {
                        if (pass == 0 ? !(nv.ownRoll || (IsAmmo(nv.item) && AmmoUsableHere(nv.item) == 1)) : nv.item != e.item) continue;
                        const float d2 = Dist2(e.pos, nv.pos);
                        const float lim = (g_clock - nv.firstSeen < 10.0f) ? kBindDistYoung2 : kBindDist2;
                        if (d2 < lim && (!best || d2 < bestD)) { best = pid; bestD = d2; }
                    }
                if (best) {
                    const Live& l = live.at(best);
                    const StringId64 ourItem = g_natives.at(best).item;
                    g_mirrors[key] = { best, l.name, ourItem != e.item, e.amount };
                    if (ourItem == e.item && static_cast<int32_t>(DC::Call<"item-pickup-get-amount">(l.name)) != e.amount)
                        DC::Call<"item-pickup-set-amount">(l.name, e.amount);
                    g_natives.erase(best);
                    continue;
                }
                if (ownAmmo && g_clock - g_ownAmmoWait.try_emplace(key, g_clock).first->second < 3.0f)
                    continue;                              // our copy's own drop may land a moment after the host's
                if (g_spawnFails[key] < 3 || again) g_spawnQ.push_back(key);   // SpawnNext
            }
            // 4. Ours that the host does not have, once its first full list is here: removed. One that showed
            //    up at our player later (an opened drawer / safe) goes to the host, which adds it to the layout
            //    (its pickup then binds this one in step 3).
            if (!g_haveList) return;
            int kills = 0;
            for (auto& [pid, nv] : g_natives) {
                if (nv.kept) continue;
                const float age = g_clock - nv.firstSeen;
                // the host's same drop lies here already (a streamed kill reaches us 1-4 s after it): ours goes now, not in 1.5 / 5 s
                const bool twin = std::any_of(g_want.begin(), g_want.end(), [&nv](const auto& w) {
                    return w.second.item == nv.item && g_mirrors.count(w.first) && Dist2(w.second.pos, nv.pos) < kBindDistYoung2;
                });
                if (!twin && lootlist::KeepForBinding(age, nv.ownRoll || (IsAmmo(nv.item) && AmmoUsableHere(nv.item) != 0))) continue;
                if (!twin && DC::BoolResult(DC::Call<"weapon-get-default-ammo-id">(nv.item))) { nv.kept = true; continue; }   // a gun the level script made for our character (Jackson): ours, as in solo
                if (nv.fromContainer) {
                    if (age < 4.0f) continue;              // the host's drop of the same kill may still bind it
                    if (!nv.bornSent) { nv.bornSent = true; SendBorn(pid, live.at(pid), nv); }
                    if (age >= 12.0f) {
                        nv.kept = true;
                        TO1_LOG("[loot] our pickup %u never joined the host's list: it stays here only\n", pid);
                    }
                    continue;
                }
                if (kills >= 8 || g_ownDrops.Held(nv.item, g_clock)) continue;   // our kill's: the host's same drop is on its way
                if (KillIf(live.at(pid).name, pid)) { ++kills; }
            }
        }

        bool IsAmmo(StringId64 item)
        {
            static const StringId64 k[] = { SID("ammo-arrow"), SID("ammo-arrow-explosive"), SID("ammo-crossbow"),
                SID("ammo-flamethrower"), SID("ammo-pistol"), SID("ammo-revolver"), SID("ammo-revolver-joel"), SID("ammo-rifle"), SID("ammo-rifle-mpx5"),
                SID("ammo-rifle-tommy"), SID("ammo-rifle-vepr"), SID("ammo-shotgun"), SID("ammo-shotgun-baserri"), SID("ammo-xcaliber") };
            return std::find(std::begin(k), std::end(k), item) != std::end(k);
        }

        // 1 = a gun this player carries fires `item`, 0 = none does, -1 = no
        // readable inventory (never treated as dead). One snapshot per scan, shared by TickGuest, TickUnusableAmmo and OnRoll.
        alignas(16) uint8_t g_snap[0x800];                 // main thread only; the engine fills 0x6C8 B
        uint64_t g_carriedAmmo[0x48];                      // default ammo of each snapshot item (0 = not a gun)
        int g_snapItems = 0;
        float g_snapAt = -1.0f;
        std::unordered_map<StringId64, int> g_usable;      // answers for this snapshot

        int AmmoUsableHere(StringId64 item)
        {
            if (g_snapAt != g_clock) {
                g_snapAt = g_clock;
                g_usable.clear();
                std::memset(g_snap, 0, sizeof g_snap);
                reinterpret_cast<void(__fastcall*)(void*)>(g_base + kRvaInventorySnapshot)(g_snap);
                // the drop table (exe+3C9C60) asks exe+AB5430 only when the snapshot's valid byte +0x6C8 is set
                // (items at +0, 0x18 B each, count +0x6C0). 2-PC: every ammo pickup was switched off on BOTH PCs, even
                // ammo for the gun in hand (host revolver-taurus / ammo-revolver, guest pistol-glock / its own ammo-pistol drop).
                g_snapItems = g_snap[0x6C8] ? (std::min)(*reinterpret_cast<const int32_t*>(g_snap + 0x6C0), 0x48) : 0;
                for (int i = 0; i < g_snapItems; ++i) {
                    const uint64_t id = *reinterpret_cast<const uint64_t*>(g_snap + i * 0x18);
                    g_carriedAmmo[i] = id ? static_cast<uint64_t>(DC::Call<"weapon-get-default-ammo-id">(id)) : 0;   // 0 for a non-gun (exe+1185210)
                }
            }
            if (g_snapItems <= 0) return -1;
            const auto it = g_usable.find(item);
            if (it != g_usable.end()) return it->second;
            // a carried gun's default ammo is always usable
            const int u = (std::find(g_carriedAmmo, g_carriedAmmo + g_snapItems, item) != g_carriedAmmo + g_snapItems
                || reinterpret_cast<char(__fastcall*)(void*, uint64_t)>(g_base + kRvaHasWeaponForAmmo)(g_snap, item) != 0) ? 1 : 0;
            g_usable[item] = u;
            return u;
        }

        // ammo no carried weapon fires gets its interaction (and the "?" icon) switched off; checked again
        // every 2 s, so it comes back if this player picks up that gun. Both PCs: rolls cross over too.
        void TickUnusableAmmo(const LiveMap& live)
        {
            const bool recheck = g_clock >= g_nextAmmoRecheck;
            if (recheck) g_nextAmmoRecheck = g_clock + 2.0f;
            for (const auto& [pid, l] : live) {
                const auto it = g_ammo.find(pid);
                if (it != g_ammo.end() && !(recheck && it->second.off)) continue;
                const StringId64 item = it != g_ammo.end() ? it->second.item : DC::Call<"item-pickup-get-item-id">(l.name);
                if (!IsAmmo(item)) { g_ammo[pid] = { item, false }; continue; }
                const bool usable = AmmoUsableHere(item) != 0;   // shared snapshot (rules: unreadable = usable)
                const bool wasOff = it != g_ammo.end() && it->second.off;
                if (usable == wasOff) {                    // changed (a new pickup starts as on)
                    if (usable) DC::Call<"interactable-enable">(l.name);
                    else DC::Call<"interactable-disable">(l.name);
                }
                g_ammo[pid] = { item, !usable, l.name };
            }
            for (auto it = g_ammo.begin(); it != g_ammo.end();) it = live.count(it->first) ? std::next(it) : g_ammo.erase(it);
        }

        // A snapshot and a take may cross in flight. Never refill a partially taken stack.
        void ApplyRemaining(CoopLootEntry& wanted, int32_t amount, bool snapshot)
        {
            auto it = g_mirrors.find(wanted.key);
            if (it == g_mirrors.end() || it->second.own) {
                wanted.amount = (std::min)(wanted.amount, amount);
                return;
            }
            Mirror& m = it->second;
            if (amount < m.lastAmount) {
                if (!StillPickup(m.name, m.pid)) {
                    wanted.amount = (std::min)(wanted.amount, amount);
                    return;
                }
                const auto current = static_cast<int32_t>(DC::Call<"item-pickup-get-amount">(m.name));
                if (current <= 0) return;
                if (current > amount) DC::Call<"item-pickup-set-amount">(m.name, amount);
                m.lastAmount = amount; // a smaller local amount is still reported by TickGuest
            }
            else if (snapshot && amount > m.lastAmount) {
                g_outLeft.push_back({ wanted.key, m.lastAmount });
            }
            wanted.amount = m.lastAmount;
        }
    }

    void NoteContainerOpen(float x, float y, float z)
    {
        if (net::session::IsHost() || !Active()) return;
        EnsureEpoch();
        g_opens.Note(g_clock, x, y, z);
    }

    void Tick(float dt)
    {
        if (!(dt > 0.0f) || dt > 1.0f) return;
        g_clock += dt;
        if (g_epoch && g_epoch != enemies::EncounterEpoch()) { ClearAll(); g_epoch = 0; }
        if (g_clock < g_nextScan) {
            if (!g_spawnQ.empty() && Active() && !net::session::IsHost()) SpawnNext();
            return;
        }
        g_nextScan = g_clock + kScanEvery;
        if (!Active()) {
            if (g_epoch) { ClearAll(); g_epoch = 0; }
            return;
        }
        EnsureEpoch();
        LiveMap live;
        if (!ReadLive(live)) return; // an unreadable registry is not an empty map
        if (net::session::IsHost()) TickHost(live);
        else { g_takenKeys.Expire(g_clock); TickGuest(live); }
        TickUnusableAmmo(live);
        if (!g_outLeft.empty()) SendLeft();
    }

    // 1-3 s after a death the enemy's name leads to its ragdoll object, which has no roll (Npc_Cast exe+4FB040 class id)
    static bool IsNpc(uintptr_t p)
    {
        const uint32_t id = Rd<uint32_t>(g_base + 0x3DA8898);
        return id <= 4096 && ((Rd<uint64_t>(Rd<uintptr_t>(p + 0x40) + 0x28 + (id >> 6) * 8) >> (id & 63)) & 1) != 0;
    }

    bool DropRolled(uint64_t npc)
    {
        if (!Active()) return false;
        const uintptr_t p = static_cast<uintptr_t>(DcManager::LookupObject(npc));
        return p && IsNpc(p) && Rd<uint8_t>(p + kNpcDropRolled) != 0;
    }

    void OnLocalEnemyDied(uint64_t npc)
    {
        if (!Active()) return;
        const uintptr_t p = static_cast<uintptr_t>(DcManager::LookupObject(npc));
        if (!p) return;
        if (!IsNpc(p) || Rd<uint8_t>(p + kNpcDropRolled) == 0) return;   // not rolled yet: the layout heals the drop
        CoopLootRoll r{};
        r.epoch = coop::enemies::EncounterEpoch();
        r.npc = npc;
        if (!SafeRW(p + kNpcDropRoll, r.roll, sizeof r.roll, false)) return;
        net::session::SendEvent(NEVT_COOP_LOOT_ROLL, r);
        StringId64 item = 0;
        std::memcpy(&item, r.roll, sizeof item);
        if (item && !net::session::IsHost()) g_ownDrops.rolled[item] = g_clock;
    }

    void OnList(uint8_t senderSlot, const uint8_t* data, uint8_t size)
    {
        (void)senderSlot;
        if (net::session::IsHost() || size < offsetof(CoopLootList, items) || !Active()) return;
        CoopLootList l{};
        std::memcpy(&l, data, (std::min)(static_cast<size_t>(size), sizeof l));
        if (l.epoch != coop::enemies::EncounterEpoch()) return;
        const uint8_t n = (std::min)(l.count, static_cast<uint8_t>(kCoopLootPerEvent));
        if (size < offsetof(CoopLootList, items) + n * sizeof(CoopLootEntry)) return;
        EnsureEpoch();
        g_takenKeys.Expire(g_clock);
        g_list.Begin(l.flags, l.seq);
        for (uint8_t i = 0; i < n; ++i) {
            const CoopLootEntry& e = l.items[i];
            if (!EntryOk(e) || (g_want.size() >= lootlist::kMaxKeys && !g_want.count(e.key))) continue;
            if (g_takenKeys.Contains(e.key)) {
                g_outLeft.push_back({ e.key, 0 }); // retry if the host missed the take
                continue;
            }
            if (!g_want.count(e.key) && g_ownDrops.Consume(e.item, g_clock, e.pos[0], e.pos[1], e.pos[2])) {
                TO1_LOG("[loot] %u (%016llX) is a drop we already took: the host removes it\n", e.key, static_cast<unsigned long long>(e.item));
                g_takenKeys.Mark(e.key, g_clock);
                g_outLeft.push_back({ e.key, 0 });
                continue;
            }
            auto [it, added] = g_want.try_emplace(e.key, e);
            if (added) it->second.amount = g_pendingAmounts.Consume(e.key, e.amount);
            if (!added) {
                const int32_t previous = it->second.amount;
                it->second = e;
                it->second.amount = previous;
                ApplyRemaining(it->second, e.amount, true);
            }
            g_list.Item(l.flags, l.seq, e.key);
        }
        if (g_list.End(l.flags, l.seq)) {               // a Last without its First (lost / other seq) never prunes
            // Whatever the full list left out the host no longer has: ours standing for it goes too.
            for (auto it = g_want.begin(); it != g_want.end();) {
                if (!g_list.Prune(it->first)) { ++it; continue; }
                if (auto m = g_mirrors.find(it->first); m != g_mirrors.end()) { KillIf(m->second.name, m->second.pid); g_mirrors.erase(m); }
                it = g_want.erase(it);
            }
            if (!g_haveList) {
                g_haveList = true;
                TO1_LOG("[loot] the host has %zu pickups, ours follow them\n", g_want.size());
            }
        }
    }

    void OnLeft(uint8_t senderSlot, const uint8_t* data, uint8_t size)
    {
        (void)senderSlot;
        if (size < offsetof(CoopLootLeftList, items) || !Active()) return;
        CoopLootLeftList l{};
        std::memcpy(&l, data, (std::min)(static_cast<size_t>(size), sizeof l));
        if (l.epoch != coop::enemies::EncounterEpoch()) return;
        const uint8_t n = (std::min)(l.count, static_cast<uint8_t>(kCoopLootLeftPerEvent));
        if (size < offsetof(CoopLootLeftList, items) + n * sizeof(CoopLootLeft)) return;
        EnsureEpoch();
        const bool host = net::session::IsHost();
        for (uint8_t i = 0; i < n; ++i) {
            const CoopLootLeft& x = l.items[i];
            if (host) {
                auto h = g_host.find(x.key);
                if (h == g_host.end()) continue;
                if (x.amount == 0) {
                    const bool ok = KillIf(h->second.name, x.key);
                    TO1_LOG("[loot] the partner took %u (%016llX)%s\n", x.key, static_cast<unsigned long long>(h->second.e.item), ok ? "" : " - WARNING: it could not be removed here");
                }
                else if (lootlist::PartialPickup(h->second.e.amount, x.amount, false)) {
                    if (!StillPickup(h->second.name, x.key)) continue;
                    const auto current = static_cast<int32_t>(DC::Call<"item-pickup-get-amount">(h->second.name));
                    if (current <= x.amount) continue;
                    DC::Call<"item-pickup-set-amount">(h->second.name, x.amount);
                    h->second.e.amount = x.amount;
                }
                continue;
            }
            auto m = g_mirrors.find(x.key);
            if (x.amount == 0) {
                if (m != g_mirrors.end()) { KillIf(m->second.name, m->second.pid); g_mirrors.erase(m); }
                g_takenKeys.Mark(x.key, g_clock);
                g_list.missing.erase(x.key);
                g_pendingAmounts.Note(x.key, 0);
                g_want.erase(x.key);
            }
            else if (x.amount > 0) {
                if (auto w = g_want.find(x.key); w != g_want.end()) ApplyRemaining(w->second, x.amount, false);
                else if (!g_takenKeys.Contains(x.key)) g_pendingAmounts.Note(x.key, x.amount);
            }
        }
    }

    void OnBorn(uint8_t senderSlot, const uint8_t* data, uint8_t size)
    {
        (void)senderSlot;
        if (!net::session::IsHost() || size < sizeof(CoopLootBorn) || !Active()) return;
        CoopLootBorn b{};
        std::memcpy(&b, data, sizeof b);
        if (b.epoch != coop::enemies::EncounterEpoch()) return;
        // The friend's PC is trusted, but its numbers still have to make sense before they reach the engine.
        if (!EntryOk(b.e)) return;
        EnsureEpoch();
        if (++g_guestBorn > static_cast<int>(lootlist::kMaxKeys)) return;
        const StringId64 name = Spawn(b.e);
        TO1_LOG("[loot] the partner found %016llX x%d: %s\n", static_cast<unsigned long long>(b.e.item), b.e.amount, name ? "added here too" : "WARNING: could not be made here");
    }

    void OnRoll(uint8_t senderSlot, const uint8_t* data, uint8_t size)
    {
        (void)senderSlot;
        if (size < sizeof(CoopLootRoll) || !Active()) return;
        CoopLootRoll r{};
        std::memcpy(&r, data, sizeof r);
        if (r.epoch != coop::enemies::EncounterEpoch() || !r.npc) return;
        const uintptr_t p = static_cast<uintptr_t>(DcManager::LookupObject(r.npc));
        // Only an enemy that is alive and has not rolled: its own death then drops what the partner's did.
        // The write below lands in the middle of the object, so it must really be an Npc: any other object with health is smaller.
        if (!p || !IsNpc(p) || ENTITY::GET_HEALTH(r.npc) <= 0.0f || Rd<uint8_t>(p + kNpcDropRolled) != 0) return;
        // guest: the host's roll is ammo no gun here fires -> our copy rolls its own drop at death (for our guns, as in
        // solo) and TickGuest lets that stand for the host's drop. The host keeps the killer's roll (a guest kill's roll).
        StringId64 rolled = 0;
        std::memcpy(&rolled, r.roll, sizeof rolled);
        int32_t amount = 0;                                // -1 = the item's own; the engine's rolls never go past these
        std::memcpy(&amount, r.roll + 16, sizeof amount);
        if (rolled == ~0ull || amount < -1 || amount > 999) return;
        if (!net::session::IsHost() && IsAmmo(rolled) && AmmoUsableHere(rolled) == 0) {
            const Vector3 at = LOCATOR::GET_TRANSFORM(r.npc).Position;
            g_ownRolls.Note(g_clock, at.x, at.y, at.z);
            return;
        }
        if (SafeRW(p + kNpcDropRoll, r.roll, sizeof r.roll, true)) Wr<uint8_t>(p + kNpcDropRolled, 1);
    }
}
