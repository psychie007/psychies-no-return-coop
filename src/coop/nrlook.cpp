// Look2 walker and actor97.txt filter based on Twelve Weeks (https://github.com/kelliex3/Twelve-Weeks, winmm/src/engine/script.cpp: LOAD_LOOK_ASSETS, LoadValidActorsList). Copyright (C) Kellie and the Twelve Weeks contributors. GPL-3.0 with the attribution term in NOTICE.
// Modified for Psychies No Return Co-op since December 2026. Changes and the rest Copyright (C) 2026 Psych; attribution terms: NOTICE-PSYCHIES.
#include "coop/nrlook.hpp"
#include "coop/coop.hpp"
#include "engine/script.hpp"
#include "net-session.hpp"
#include "net-common.hpp"
#include "sid/sidbase.hpp"
#include "log.hpp"
#include "safe-mem.hpp"

#include <Windows.h>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <vector>

// SafeRW Look2 asset walker + retail actor97.txt filter + Hideout 2nd-character streaming
// probe. Retail tlou-ii.exe 1.6.0 (PE timestamp 0x687DF976, base 0x140000000).
// Every engine helper prologue is checked before first call. Every Look2 memory read uses SafeRW /
// Rd / CopyJointName (zero raw game-pointer derefs inside __try).
namespace coop::nrlook {

    namespace {
        struct SigTarget { const char* name; uint32_t rva; uint8_t sig[16]; };

        constexpr SigTarget kGetSubsys  { "GetSubsystem",    0x1270A80,
            { 0x8B, 0xC1, 0x48, 0x8D, 0x0D, 0x27, 0x01, 0xFE, 0x02, 0x48, 0x8B, 0x04, 0xC1, 0xC3, 0xCC, 0xCC } };
        constexpr SigTarget kIsLoaded   { "IsActorLoaded",   0x1A51E10,
            { 0x48, 0x83, 0xEC, 0x28, 0x44, 0x8B, 0x91, 0x08, 0x01, 0x00, 0x00, 0x4C, 0x8B, 0xC2, 0x4C, 0x8B } };
        constexpr SigTarget kLookLookup { "Look_Lookup",     0x152F620,
            { 0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x6C, 0x24, 0x18, 0x48, 0x89, 0x74, 0x24, 0x20, 0x57 } };

        bool g_inited = false;
        bool g_helpersOk = false;
        bool g_lookLookupOk = false;
        ActorFilter g_actorFilter;

        bool CheckSig(const SigTarget& t)
        {
            uint8_t have[sizeof(t.sig)] = {};
            if (!SafeRW(g_base + t.rva, have, sizeof(have), false) || std::memcmp(have, t.sig, sizeof(have)) != 0) {
                to1log::Hook(t.name, false);
                return false;
            }
            return true;
        }

        void LoadRetailActorFilter()
        {
            if (g_actorFilter.loaded) return;
            const std::filesystem::path dir = coop::GameDir();
            if (dir.empty()) return;
            const std::filesystem::path path = dir / "build/pc/main/actor97.txt";
            std::ifstream f(path, std::ios::binary);
            if (!f.is_open()) {
                TO1_LOG("[look] WARNING: the game's character list (actor97.txt) could not be opened\n");
                g_actorFilter.loaded = true;
                return;
            }
            std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            g_actorFilter.ParseText(text.data(), text.size());
        }

        // SEH-guarded calls into prologue-verified retail 1.6.0 functions (zero game-pointer derefs
        // inside __try, per SEH rules).
        __declspec(noinline) uintptr_t CallLevelMgr()
        {
            if (!g_helpersOk) return 0;
            using Fn = uintptr_t(__fastcall*)(uint32_t, uint32_t);
            const auto fn = reinterpret_cast<Fn>(g_base + kGetSubsys.rva);
            __try { return fn(6, 0); }
            __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
        }

        __declspec(noinline) int CallIsActorLoaded(uintptr_t levelMgr, StringId64 actorSid)
        {
            if (!g_helpersOk || !levelMgr || !actorSid) return -1;
            using Fn = bool(__fastcall*)(uintptr_t, StringId64);
            const auto fn = reinterpret_cast<Fn>(g_base + kIsLoaded.rva);
            __try { return fn(levelMgr, actorSid) ? 1 : 0; }
            __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
        }

        __declspec(noinline) uintptr_t CallLookLookup(uint64_t lookSid)
        {
            if (!g_lookLookupOk || !lookSid) return 0;
            using Fn = uint64_t*(__fastcall*)(uint64_t*, uint64_t);
            const auto fn = reinterpret_cast<Fn>(g_base + kLookLookup.rva);
            uint64_t out4[4] = {};
            __try {
                fn(out4, lookSid);
                return static_cast<uintptr_t>(out4[0]);
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
        }

        uintptr_t ResolveLookDataPtr(uint64_t lookSid)
        {
            if (!lookSid) return 0;
            uintptr_t p = CallLookLookup(lookSid);
            if (!p) {
                DcValue* v = DcManager::LookupInModule(lookSid, SID("look2/characters"));
                if (v) p = static_cast<uintptr_t>(Rd<uint64_t>(reinterpret_cast<uintptr_t>(&v->val[0])));
            }
            return San(p) ? p : 0;
        }

        void CollectAssetLists(uintptr_t lists, int listCount, LookAssetList& out, uintptr_t visited[32], int& visitedCount, int depth);

        // Walks a Look2 entry strictly via SafeRW / Rd / CopyJointName (zero raw derefs, zero
        // t2r-looks.txt). Bounded by depth <= 4 and visited <= 32 to prevent cycles.
        void CollectLookAssetsRec(uintptr_t basePtr, LookAssetList& out, uintptr_t visited[32], int& visitedCount, int depth)
        {
            if (!San(basePtr) || depth > 4) { out.incomplete = true; return; }
            for (int i = 0; i < visitedCount; ++i)
                if (visited[i] == basePtr) return;
            if (visitedCount >= 32) { out.incomplete = true; return; }
            visited[visitedCount++] = basePtr;

            // 1) Skeleton name at +0x10
            uintptr_t skelPtr = 0;
            if (!SafeRW(basePtr + 0x10, &skelPtr, sizeof skelPtr, false)) { out.incomplete = true; return; }
            char nameBuf[LookAssetList::kNameCap] = {};
            if (skelPtr && CopyJointName(reinterpret_cast<const char*>(skelPtr), nameBuf, sizeof(nameBuf))) {
                if (!out.skel[0]) std::strncpy(out.skel, nameBuf, sizeof(out.skel) - 1);
                if (g_actorFilter.valid.empty() || g_actorFilter.Has(nameBuf))
                    out.Add(nameBuf);
            } else if (skelPtr) out.incomplete = true;

            // 2) Kits array: count at +0x190, ptr at +0x198 (each entry 16 bytes, name ptr at +0x00)
            uint64_t kitCount = 0;
            if (!SafeRW(basePtr + 0x190, &kitCount, sizeof kitCount, false)) { out.incomplete = true; return; }
            const uintptr_t kitPtr = Rd<uintptr_t>(basePtr + 0x198);
            if (kitCount && (!San(kitPtr) || kitCount >= 64)) { out.incomplete = true; return; }
            if (kitCount) {
                for (uint64_t i = 0; i < kitCount; ++i) {
                    const uintptr_t kNamePtr = Rd<uintptr_t>(kitPtr + i * 16);
                    if (kNamePtr && CopyJointName(reinterpret_cast<const char*>(kNamePtr), nameBuf, sizeof(nameBuf))) {
                        if (g_actorFilter.valid.empty() || g_actorFilter.Has(nameBuf))
                            AddActorWithCompanionSkel(g_actorFilter, out, nameBuf);
                    } else out.incomplete = true;
                }
            }

            CollectAssetLists(basePtr + 0x90, 4, out, visited, visitedCount, depth);
        }

        // 3) asset lists (stride 0x10): { arrayPtr (+0x00), u32 count (+0x08) }
        //    Each element is an assetPtr whose name string pointer sits at +0x10.
        void CollectAssetLists(uintptr_t lists, int listCount, LookAssetList& out, uintptr_t visited[32], int& visitedCount, int depth)
        {
            char nameBuf[LookAssetList::kNameCap] = {};
            for (int listIdx = 0; listIdx < listCount; ++listIdx) {
                const uintptr_t listOff = lists + static_cast<uintptr_t>(listIdx) * 0x10;
                const uintptr_t arrPtr = Rd<uintptr_t>(listOff);
                uint32_t count = 0;
                if (!SafeRW(listOff + 8, &count, sizeof count, false)) { out.incomplete = true; return; }
                if (!count) continue;
                if (!San(arrPtr) || count > 128) { out.incomplete = true; return; }
                for (uint32_t i = 0; i < count; ++i) {
                    const uintptr_t assetPtr = Rd<uintptr_t>(arrPtr + static_cast<uintptr_t>(i) * 8);
                    if (!San(assetPtr)) { out.incomplete = true; continue; }
                    const uintptr_t nPtr = Rd<uintptr_t>(assetPtr + 0x10);
                    if (!nPtr || !CopyJointName(reinterpret_cast<const char*>(nPtr), nameBuf, sizeof(nameBuf))) { out.incomplete = true; continue; }
                    if (g_actorFilter.Has(nameBuf)) {
                        AddActorWithCompanionSkel(g_actorFilter, out, nameBuf);
                    } else if (depth < 4) {
                        // Not a direct actor pak in actor97.txt -> check if it is a referenced sub-look.
                        const uintptr_t sub = ResolveLookDataPtr(ToStringId64(nameBuf));
                        if (sub) CollectLookAssetsRec(sub, out, visited, visitedCount, depth + 1);
                    }
                }
            }
        }

        bool WalkLook(uint64_t lookSid, LookAssetList& out)
        {
            out.Clear();
            LoadRetailActorFilter();
            const uintptr_t basePtr = ResolveLookDataPtr(lookSid);
            if (!basePtr) return false;
            uintptr_t visited[32] = {};
            int visitedCount = 0;
            CollectLookAssetsRec(basePtr, out, visited, visitedCount, 0);
            // 'ellie-plaid, 'abby-santabarbara-ps-holster ... (26 of the 88 outfits) resolve to a base look without body and backpack:
            // those are in the entry's own three lists, which the game's loader adds the same way (exe+152EC20)
            constexpr uint64_t kLookVariantType = 0xB99CB92447DFE0D0;
            const DcValue* v = DcManager::LookupInModule(lookSid, SID("look2/characters"));
            const uintptr_t own = v ? Rd<uintptr_t>(reinterpret_cast<uintptr_t>(v)) : 0;
            if (own && Rd<uint64_t>(own - 8) == kLookVariantType) CollectAssetLists(own + 0x10, 3, out, visited, visitedCount, 0);
            if (out.Complete()) return true;
            // The partner path reads the persistent list even when WalkLook fails.
            out.Clear();
            return false;
        }

        int CountLoaded(uintptr_t lm, const LookAssetList& list, char* missingBuf, size_t missingCap)
        {
            if (missingBuf && missingCap) missingBuf[0] = 0;
            int loaded = 0;
            size_t pos = 0;
            for (int i = 0; i < list.count; ++i) {
                const int st = CallIsActorLoaded(lm, ToStringId64(list.names[i]));
                if (st == 1) {
                    ++loaded;
                } else if (missingBuf && missingCap && pos + 1 < missingCap) {
                    const int w = std::snprintf(missingBuf + pos, missingCap - pos, "%s%s(%d)",
                        pos ? ", " : "", list.names[i], st);
                    if (w > 0) pos += static_cast<size_t>(w) < missingCap - pos ? static_cast<size_t>(w) : (missingCap - pos - 1);
                }
            }
            return loaded;
        }

        int QueueMissing(uintptr_t lm, const LookAssetList& list)
        {
            int queued = 0;
            for (int i = 0; i < list.count; ++i) {
                if (CallIsActorLoaded(lm, ToStringId64(list.names[i])) == 1) continue;
                if (MEMORY::LOAD_ACTOR(list.names[i], AssetType::Actor, false))
                    ++queued;
            }
            return queued;
        }

        // WI2: 2-PC partner look gate (walk cached per look; retried while it finds nothing).
        PartnerLookGate g_partnerGate;
        LookAssetList g_partnerAssets;
        uint64_t g_partnerAssetsSid = 0;
        std::vector<uint64_t> g_attachLooks;   // game thread: looks GivePlayerAttachPoints changed

        bool g_partnerInHub = false;   // the last Tick was in the Hideout
    }

    void ResetPartnerLook()
    {
        for (const uint64_t sid : g_attachLooks)   // leave the game's look data as we found it
            if (const uintptr_t look = ResolveLookDataPtr(sid); look && Rd<uint64_t>(look + 0x170) == SID("player"))
                Wr<uint64_t>(look + 0x170, 0);
        g_attachLooks.clear();
        g_partnerGate.Reset();
        g_partnerAssets.Clear();
        g_partnerAssetsSid = 0;
    }

    PartnerLookAction PreparePartnerLook(uint64_t lookSid, uint64_t nowMs)
    {
        if (!g_inited) Init();
        LoadRetailActorFilter();
        const uintptr_t lm = (g_helpersOk && lookSid) ? CallLevelMgr() : 0;
        const bool usable = lm != 0 && !g_actorFilter.valid.empty();
        int loaded = 0, total = 0;
        if (usable) {
            if (g_partnerAssetsSid != lookSid || g_partnerAssets.count == 0) {
                WalkLook(lookSid, g_partnerAssets);
                g_partnerAssetsSid = lookSid;
            }
            total = g_partnerAssets.count;
            if (total > 0) loaded = CountLoaded(lm, g_partnerAssets, nullptr, 0);
        }
        const PartnerLookState before = g_partnerGate.state;
        const uint64_t beforeSid = g_partnerGate.sid;
        const PartnerLookAction act = g_partnerGate.Step(lookSid, loaded, total, usable, nowMs);
        const bool changed = before != g_partnerGate.state || beforeSid != lookSid;
        if (changed && g_partnerGate.state == PartnerLookState::Loading) QueueMissing(lm, g_partnerAssets);
        if (changed) {
            TO1_LOG("[look] the partner's character %016llX: %s after %llu ms (%d of %d parts loaded)\n",
                static_cast<unsigned long long>(lookSid), PartnerLookActionName(act), static_cast<unsigned long long>(nowMs - g_partnerGate.startMs), loaded, total);
        }
        return act;
    }

    void Init()
    {
        if (g_inited) return;
        g_inited = true;
        if (!g_base) g_base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        const bool subOk = CheckSig(kGetSubsys);
        const bool actOk = CheckSig(kIsLoaded);
        g_helpersOk = subOk && actOk;
        g_lookLookupOk = CheckSig(kLookLookup);
    }

    void Reset()
    {
        g_partnerInHub = false;
        ResetPartnerLook();
    }

    static bool InspectLook(uint64_t lookSid, const char* tag, int* loadedOut, int* totalOut, bool queue)
    {
        if (loadedOut) *loadedOut = 0;
        if (totalOut) *totalOut = 0;
        if (!g_inited) Init();
        if (!g_helpersOk || !lookSid) return false;
        LoadRetailActorFilter();
        // fail closed if actor97.txt did not load so we can never report
        // READY on a partial (skel/kits-only) list and hit exe+14F8607.
        if (g_actorFilter.valid.empty()) {
            TO1_LOG("[look] character %016llX is not used: the game's character list is missing\n", static_cast<unsigned long long>(lookSid));
            return false;
        }
        const uintptr_t lm = CallLevelMgr();
        if (!lm) return false;
        LookAssetList assets;
        if (!WalkLook(lookSid, assets)) {
            TO1_LOG("[look] character %016llX has no readable parts list\n", static_cast<unsigned long long>(lookSid));
            return false;
        }
        const int loaded = CountLoaded(lm, assets, nullptr, 0);
        if (loadedOut) *loadedOut = loaded;
        if (totalOut) *totalOut = assets.count;
        if (loaded >= assets.count) {
            return true;
        }
        if (!queue) return false;
        QueueMissing(lm, assets);
        TO1_LOG("[look] character %016llX: %d of %d parts loaded, the rest is loading\n", static_cast<unsigned long long>(lookSid), loaded, assets.count);
        return false;
    }

    void GivePlayerAttachPoints(uint64_t lookSid)
    {
        if (!g_inited) Init();
        const uintptr_t look = ResolveLookDataPtr(lookSid);
        uint64_t base = 0;
        if (!look || Rd<uint64_t>(look - 8) != SID("look2") || !SafeRW(look + 0x170, &base, sizeof base, false) || base) return;
        const bool ok = Wr<uint64_t>(look + 0x170, SID("player"));
        if (ok) g_attachLooks.push_back(lookSid);
        if (!ok) TO1_LOG("[look] WARNING: character %016llX has no holster points and could not be given any\n", static_cast<unsigned long long>(lookSid));
    }

    bool CheckOrQueueLook(uint64_t lookSid, const char* tag, int* loadedOut, int* totalOut)
    {
        return InspectLook(lookSid, tag, loadedOut, totalOut, true);
    }

    bool CheckOrQueueActor(const char* name)
    {
        if (!g_inited) Init();
        LoadRetailActorFilter();
        const uintptr_t lm = g_actorFilter.Has(name) ? CallLevelMgr() : 0;
        if (!lm) return false;
        if (CallIsActorLoaded(lm, ToStringId64(name)) == 1) return true;
        MEMORY::LOAD_ACTOR(name, AssetType::Actor, false);
        return false;
    }

    bool CheckOrQueueWeapon(const char* art)
    {
        if (!g_inited) Init();
        LookAssetList parts;
        if (!WalkLook(ToStringId64(art), parts) && g_actorFilter.Has(art)) parts.Add(art);   // no look2 entry (shotguns, machetes): the package itself
        const uintptr_t lm = g_actorFilter.valid.empty() ? 0 : CallLevelMgr();
        if (!lm || CountLoaded(lm, parts, nullptr, 0) >= parts.count) return true;
        QueueMissing(lm, parts);
        return false;
    }

    bool PrepareBuddyLook(uint64_t lookSid, uint64_t started, uint64_t now)
    {
        static BuddyLookGate gate;  // game thread only, keyed by spawn attempt and look
        const auto action = gate.Step(lookSid, started, now);
        if (action == BuddyLookPoll::Wait) return false;
        return InspectLook(lookSid, "partner-buddy", nullptr, nullptr, action == BuddyLookPoll::Queue);
    }

    // same Look2 layout as CollectLookAssetsRec (all reads SafeRW / Rd / CopyJointName)
    LookMatch CompareLookAssets(uint64_t lookA, uint64_t lookB)
    {
        if (!g_inited) Init();
        if (!g_helpersOk || !lookA || !lookB) return LookMatch::Unavailable;
        const uintptr_t pa = ResolveLookDataPtr(lookA), pb = ResolveLookDataPtr(lookB);
        if (!pa || !pb) return LookMatch::Unavailable;
        auto nameAt = [](uintptr_t strPtrAt, char* out) {
            const uintptr_t s = Rd<uintptr_t>(strPtrAt);
            return s && CopyJointName(reinterpret_cast<const char*>(s), out, LookAssetList::kNameCap);
        };
        char na[LookAssetList::kNameCap] = {}, nb[LookAssetList::kNameCap] = {};
        if (!nameAt(pa + 0x10, na) || !nameAt(pb + 0x10, nb)) return LookMatch::Unavailable;
        if (std::strcmp(na, nb) != 0) return LookMatch::Different;
        for (int li = 0; li < 4; ++li) {
            const uintptr_t la = pa + 0x90 + static_cast<uintptr_t>(li) * 0x10, lb = pb + 0x90 + static_cast<uintptr_t>(li) * 0x10;
            uint32_t ca = 0, cb = 0;
            if (!SafeRW(la + 8, &ca, sizeof ca, false) || !SafeRW(lb + 8, &cb, sizeof cb, false) ||
                ca > 128 || cb > 128) return LookMatch::Unavailable;
            if (ca != cb) return LookMatch::Different;
            if (!ca) continue;
            const uintptr_t aa = Rd<uintptr_t>(la), ab = Rd<uintptr_t>(lb);
            if (!San(aa) || !San(ab)) return LookMatch::Unavailable;
            for (uint32_t i = 0; i < ca; ++i) {
                const uintptr_t a = Rd<uintptr_t>(aa + i * 8), b = Rd<uintptr_t>(ab + i * 8);
                if (!San(a) || !San(b) || !nameAt(a + 0x10, na) || !nameAt(b + 0x10, nb))
                    return LookMatch::Unavailable;
                if (std::strcmp(na, nb) != 0) return LookMatch::Different;
            }
        }
        return LookMatch::Same;
    }

    uint64_t LegHolsterMesh(uint64_t lookSid)
    {
        if (!g_inited) Init();
        const uintptr_t look = ResolveLookDataPtr(lookSid);
        const uintptr_t meshes = look ? Rd<uintptr_t>(look + 0xA0) : 0;   // asset list 1, see CollectAssetLists
        const uint32_t count = meshes ? Rd<uint32_t>(look + 0xA8) : 0;
        char name[LookAssetList::kNameCap];
        for (uint32_t i = 0; i < count && i < 128; ++i) {
            const uintptr_t mesh = Rd<uintptr_t>(meshes + i * 8ull), s = Rd<uintptr_t>(mesh + 0x10);
            if (s && CopyJointName(reinterpret_cast<const char*>(s), name, sizeof name) && std::strstr(name, "leg-holster")) return Rd<uint64_t>(mesh + 0x18);
        }
        return 0;
    }

    void Tick()
    {
        if (!g_inited) Init();
        if (!g_helpersOk) return;
        // zero impact on plain solo No Return. Runs only while a co-op
        // session is active (including Solo MULTIPLAYER host sessions).
        if (!net::session::IsRunning()) {
            if (g_partnerInHub || g_partnerGate.sid) Reset();
            return;
        }
        const bool inHub = coop::InNoReturnHub();
        if (inHub != g_partnerInHub) {
            ResetPartnerLook();
            g_partnerInHub = inHub;
        }
    }
}
