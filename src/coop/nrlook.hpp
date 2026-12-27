// Look2 walker and actor97.txt filter based on Twelve Weeks (https://github.com/kelliex3/Twelve-Weeks, winmm/src/engine/script.cpp: LOAD_LOOK_ASSETS, LoadValidActorsList). Copyright (C) Kellie and the Twelve Weeks contributors. GPL-3.0 with the attribution term in NOTICE.
// Modified for Psychies No Return Co-op since December 2026. Changes and the rest Copyright (C) 2026 Psych; attribution terms: NOTICE-PSYCHIES.
#pragma once
// SafeRW Look2 asset walker and retail actor97.txt filter.
// Pure helpers below are tested offline in psychies/tests/test_nrlook.cpp.
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_set>

namespace coop::nrlook {

    // Bounded, deduplicated list of actor package names discovered from a Look2 entry.
    struct LookAssetList {
        static constexpr int kMaxAssets = 64;
        static constexpr size_t kNameCap = 96;
        int count = 0;
        bool overflow = false;
        bool incomplete = false; // a failed guarded read is not an empty asset list
        bool Complete() const { return count > 0 && !overflow && !incomplete; }
        char skel[kNameCap] = {};
        char names[kMaxAssets][kNameCap] = {};

        void Clear() { count = 0; overflow = incomplete = false; skel[0] = 0; }

        bool Contains(const char* name) const
        {
            if (!name || !name[0]) return false;
            for (int i = 0; i < count; ++i)
                if (std::strcmp(names[i], name) == 0) return true;
            return false;
        }

        bool Add(const char* name)
        {
            if (!name || !name[0]) return false;
            const size_t len = std::strlen(name);
            if (len == 0 || len >= kNameCap) return false;
            for (size_t i = 0; i < len; ++i) {
                const unsigned char c = static_cast<unsigned char>(name[i]);
                if (c < 0x21 || c > 0x7E) return false;
            }
            if (Contains(name)) return false;
            if (count >= kMaxAssets) { overflow = true; return false; }
            std::memcpy(names[count], name, len + 1);
            ++count;
            return true;
        }
    };

    // Retail actor97.txt line parser (pure; no disk I/O in ParseText so it is tested offline).
    struct ActorFilter {
        std::unordered_set<std::string> valid;
        bool loaded = false;

        void ParseText(const char* data, size_t len)
        {
            valid.clear();
            loaded = true;
            if (!data || !len) return;
            size_t i = 0;
            while (i < len) {
                size_t lineEnd = i;
                while (lineEnd < len && data[lineEnd] != '\n') ++lineEnd;
                size_t s = i, e = lineEnd;
                while (s < e && (data[s] == ' ' || data[s] == '\t' || data[s] == '\r')) ++s;
                while (e > s && (data[e - 1] == ' ' || data[e - 1] == '\t' || data[e - 1] == '\r')) --e;
                if (e > s && (e - s) < LookAssetList::kNameCap)
                    valid.emplace(data + s, e - s);
                i = (lineEnd < len) ? (lineEnd + 1) : len;
            }
        }

        bool Has(const char* name) const
        {
            return name && name[0] && valid.find(name) != valid.end();
        }
    };

    // adds an actor and, when the retail list has it, its "<name>-skel" companion (the cloth skeleton
    // that ellie-jacket-cloth, ellie-strand-hair-cloth, abby-braid-cloth ... need to skin on a foreign character).
    inline void AddActorWithCompanionSkel(const ActorFilter& filter, LookAssetList& out, const char* name)
    {
        out.Add(name);
        if (!name || !name[0]) return;
        const size_t len = std::strlen(name);
        if ((len >= 5 && std::strcmp(name + len - 5, "-skel") == 0) || len + 5 >= LookAssetList::kNameCap) return;
        char skelBuf[LookAssetList::kNameCap];
        std::memcpy(skelBuf, name, len);
        std::memcpy(skelBuf + len, "-skel", 6);
        if (filter.Has(skelBuf)) out.Add(skelBuf);
    }

    // partner flashlight on the copy. Npc_HandleEvent (exe+903BF0) 'spawn-flashlight kills the copy's old light
    // and spawns one (ours is a plain NPC: exe+50B220, npc+0x3E40); 'turn-on-flashlight / 'turn-off-flashlight switch it (the game's own remote-character
    // path exe+8FB2C0 sends the same three). state: bit0 spawned, bit1 last sent on, bit2 something sent. Reset per copy.
    enum : uint8_t { kCopyFlashSpawn = 1, kCopyFlashOn = 2, kCopyFlashOff = 4 };
    inline uint8_t DecideCopyFlashlight(bool wantOn, uint8_t& state)
    {
        uint8_t act = 0;
        if (wantOn && !(state & 1)) { act |= kCopyFlashSpawn; state |= 1; }
        if (!(state & 4) || ((state & 2) != 0) != wantOn) {
            if (wantOn) act |= kCopyFlashOn;
            else if (state & 1) act |= kCopyFlashOff;
            state = static_cast<uint8_t>((state & 1) | 4 | (wantOn ? 2 : 0));
        }
        return act;
    }
    // camera quaternion -> world forward (0,0,1 rotated), the direction the partner's flashlight points
    inline void CopyFlashlightDir(float qx, float qy, float qz, float qw, float out[3])
    {
        out[0] = 2.0f * (qx * qz + qw * qy);
        out[1] = 2.0f * (qy * qz - qw * qx);
        out[2] = 1.0f - 2.0f * (qx * qx + qy * qy);
    }

    // strip c-lev-1's starting bow while the mirrored player is unarmed and no weapon has
    // been given yet. Only triggers when the copy actually holds a live weapon object, bounded in
    // time and attempts so a late-attaching bow is removed without spamming npc-destroy-weapon.
    inline bool ShouldStripUnarmedBow(bool inNoReturn, uint64_t desiredWeapon, uint64_t givenWeapon,
        bool copyHasWeaponObj, uint64_t nowMs, uint64_t spawnMs, uint64_t lastTryMs, int tries,
        uint64_t retryMs = 350, uint64_t windowMs = 3000, int maxTries = 5)
    {
        if (!inNoReturn || desiredWeapon != 0 || givenWeapon != 0 || !copyHasWeaponObj) return false;
        if (tries < 0 || tries >= maxTries) return false;
        if (spawnMs != 0 && nowMs > spawnMs + windowMs) return false;
        if (tries > 0 && nowMs < lastTryMs + retryMs) return false;
        return true;
    }

    // WI2: gate for a real 2-PC No Return partner's look. Spawn with the partner's real look
    // only once every actor of it is resident; while it streams the spawn waits (no backoff
    // penalty); on timeout, a failed walk, no level manager or an empty actor97 filter it falls
    // back to c-lev-1 look 0. A look that becomes fully resident later is used on the next spawn.
    constexpr uint64_t kPartnerLookTimeoutMs = 4000;
    enum class PartnerLookState : uint8_t { Idle, Loading, Ready, Fallback };
    enum class PartnerLookAction : uint8_t { Wait, UseRealLook, FallbackLev };

    inline const char* PartnerLookActionName(PartnerLookAction a)
    {
        switch (a) {
        case PartnerLookAction::Wait:        return "still loading";
        case PartnerLookAction::UseRealLook: return "shown";
        case PartnerLookAction::FallbackLev: return "not loaded in time, the level's own body is shown";
        default:                             return "?";
        }
    }

    struct PartnerLookGate {
        PartnerLookState state = PartnerLookState::Idle;
        uint64_t sid = 0;
        uint64_t startMs = 0;

        void Reset() { state = PartnerLookState::Idle; sid = 0; startMs = 0; }

        // One poll. loaded/total: the Look2 walk + IsActorLoaded for requestedSid. When state turns
        // Loading on this call (from anything else), the caller queues the async loads.
        PartnerLookAction Step(uint64_t requestedSid, int loaded, int total, bool filterValid,
            uint64_t nowMs, uint64_t timeoutMs = kPartnerLookTimeoutMs)
        {
            if (requestedSid != sid) { state = PartnerLookState::Idle; sid = requestedSid; startMs = nowMs; }
            if (!filterValid || sid == 0 || total <= 0) { state = PartnerLookState::Fallback; return PartnerLookAction::FallbackLev; }
            if (loaded >= total) { state = PartnerLookState::Ready; return PartnerLookAction::UseRealLook; }
            if (state == PartnerLookState::Fallback) return PartnerLookAction::FallbackLev;   // already timed out for this look
            if (state != PartnerLookState::Loading) {        // Idle, or Ready but unloaded since
                state = PartnerLookState::Loading; startMs = nowMs;
                return PartnerLookAction::Wait;
            }
            if (nowMs - startMs >= timeoutMs) { state = PartnerLookState::Fallback; return PartnerLookAction::FallbackLev; }
            return PartnerLookAction::Wait;
        }
    };

    // poll buddy residency separately from retrying asynchronous loads.
    // The HOLDOUT queued 276 loads across both PCs for 17 missing actors.
    enum class BuddyLookPoll { Wait, Check, Queue };
    struct BuddyLookGate {
        uint64_t sid = 0, start = 0, nextPoll = 0, nextQueue = 0;
        bool checkedDeadline = false;
        BuddyLookPoll Step(uint64_t look, uint64_t started, uint64_t now) {
            if (sid != look || start != started) {
                *this = {};
                sid = look;
                start = started;
            }
            const bool deadline = now - start >= kPartnerLookTimeoutMs;
            if (now < nextPoll && (!deadline || checkedDeadline)) return BuddyLookPoll::Wait;
            checkedDeadline = deadline;
            nextPoll = now + 50;
            if (now < nextQueue) return BuddyLookPoll::Check;
            nextQueue = now + 1000;
            return BuddyLookPoll::Queue;
        }
    };
    bool PrepareBuddyLook(uint64_t lookSid, uint64_t started, uint64_t now);

    // Runtime entry points (game thread only; defined in src/coop/nrlook.cpp).
    void Init();
    void Tick();       // forgets the partner's look on entering and leaving the Hideout
    void Reset();      // on session / level change

    // Inspects lookSid via SafeRW Look2 walker + IsActorLoaded. If all assets are resident (and
    // total > 0), returns true. Otherwise queues async LoadActorByName for missing assets and
    // returns false (so callers safely fall back to c-lev-1 look 0).
    bool CheckOrQueueLook(uint64_t lookSid, const char* tag, int* loadedOut = nullptr, int* totalOut = nullptr);
    // the same for one actor package named directly (a prop that is a plain mesh and no look2 entry).
    bool CheckOrQueueActor(const char* name);
    // the same for a weapon's model, by its art name. True also when it can't be told. A gun made without its model stays invisible, with
    // no error: the game loads Marlene's and Tommy's own rifles only on the PC that plays them.
    bool CheckOrQueueWeapon(const char* art);
    // before a partner copy spawns with this look. Dina / Lev / Yara / Marlene name no attach set (look2 +0x170 = 0): the player
    // class then takes 'player (exe+D9D96D), our NPC copy 'npc-common (exe+4FBEF0), which has no point for a long gun on the back. Game thread.
    void GivePlayerAttachPoints(uint64_t lookSid);
    // both looks resolve (Look_Lookup) and lookA wears exactly lookB's skeleton (+0x10) and asset lists (+0x90 x4)
    // -- a gun skin (pistol-glock-wlf = pistol-glock's meshes, other materials). Game thread.
    enum class LookMatch : uint8_t { Unavailable, Different, Same };
    LookMatch CompareLookAssets(uint64_t lookA, uint64_t lookB);
    // Held and holstered weapons also query this every frame. Retry only unreadable data.
    struct WeaponLookCache {
        bool resolved = false;
        uint64_t retryMs = 0;
        bool Due(uint64_t now) const { return !resolved && now >= retryMs; }
        void Record(LookMatch result, uint64_t now) {
            resolved = result != LookMatch::Unavailable;
            retryMs = resolved ? 0 : now + 1000;
        }
    };

    // the look's leg holster mesh (0 = none). Every playable body spawns with it hidden; the game shows it on the player once the
    // second pistol holster is bought (exe+DBE610), never on our NPC copy. Game thread.
    uint64_t LegHolsterMesh(uint64_t lookSid);

    // WI2: one PartnerLookGate poll for a 2-PC partner's look (walk cached per look, async
    // loads queued once per Loading phase). ResetPartnerLook on session start / stop.
    PartnerLookAction PreparePartnerLook(uint64_t lookSid, uint64_t nowMs);
    void ResetPartnerLook();
}
