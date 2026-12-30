// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#pragma once

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cmath>
#include <cstring>

// Hideout encounter-board vote. No game calls, so the offline tests can run it.
// The hook holds the game's launch and asks ShouldRelease before it fires.
//
// A pick stays armed while this PC is still in the Hideout, including a walk
// over to the workbench. OnHideoutLeave drops it. The player whose vote
// completes a match waits kFlushDelayMs so the reliable vote can leave before
// the launch. The player who was already waiting releases on the next poll.
// Three launch tries that are still in the Hideout after kWatchdogMs fail open
// for the rest of this visit.
namespace coop::encvote {

    // The generator tests stat-value?(key) != 0. Only these 16 yes/no
    // decisions travel with START. No stat counters or profile writes.
    inline constexpr uint64_t kBoardStats[] = {
        0x156C6E6645F702D4ull, // first run completed
        0x93F65BA684611637ull, 0x6A3440459BF4D082ull, // Capture, Holdout
        0xCB0D0922BA03D928ull, // faction
        0xA0303A623D014375ull, 0xA03033623D013790ull, 0xA03034623D013943ull, 0xA03035623D013AF6ull, // modifiers
        0x736A3CC1831AF990ull, 0x10BDF10BE4F0DE3Dull, 0x10BDF00BE4F0DC8Aull, // boss progression
        0x10BDEB0BE4F0D40Bull, 0x10BDEA0BE4F0D258ull, 0x10BDED0BE4F0D771ull,
        0x47FFAC86A2BC650Aull, 0x266CC5049A804626ull // buddy pool
    };
    inline constexpr uint32_t kBoardValid = 1u << 16, kGenerating = 1u << 17;
    inline uint64_t BoardStat(uint32_t rules, uint64_t key, uint64_t local) {
        if ((rules >> 16) != 3) return local;
        for (unsigned i = 0; i < 16; ++i) {
            if (key != kBoardStats[i]) continue;
            return (rules & (1u << i)) ? (local ? local : 1ull) : 0ull;
        }
        return local;
    }
    inline bool BoardSeeded(uint64_t category) {
        return category == 0xDADE95C51DF64389ull || category == 0xA718985C05199578ull
            || category == 0x3236E240D45BF62Dull || category == 0x73F5C99FEEB87129ull
            || category == 0xF3200ED150477D6Eull;
    }

    // The deal asks "which character?" once for its cards (the map picker scores Bill's maps lower) and later for the companions
    // and upgrade manuals. The picker's answer on the guest is the host's character, so both get the same cards; the rest stay ours.
    inline int32_t DealCharacter(uint32_t rules, int32_t host, int32_t ours) {
        return (rules >> 16) == 3 && host >= 0 && host < 12 ? host : ours;
    }
    // The run's random numbers: a table with one entry per category, in the RogueManager. seed is the category's own, draws how
    // often it was used since the run's seed was set. read(address, out, bytes) copies game memory, false when it can't.
    template <class Read> bool FindCategory(uintptr_t manager, uint64_t category, Read&& read, uint32_t& seed, uint32_t& draws) {
        uintptr_t table = 0;
        uint32_t count = 0;
        if (!read(manager + 0x72F0, &table, 8) || !read(manager + 0x7300, &count, 4) || !table || count > 64) return false;
        for (uint32_t i = 0; i < count; ++i) {
            uint8_t e[0x3C];                  // of 0x150: +0x00 category, +0x24 seed, +0x38 draws
            if (!read(table + static_cast<uintptr_t>(i) * 0x150, e, sizeof e)) return false;
            uint64_t id = 0;
            std::memcpy(&id, e, 8);
            if (id != category) continue;
            std::memcpy(&seed, e + 0x24, 4);
            std::memcpy(&draws, e + 0x38, 4);
            return true;
        }
        return false;
    }
    // Only a deal draws from this category: once per card, right before the picker asks.
    inline constexpr uint64_t kCardDraws = 0xEBBB693101E1C134ull;
    // Finds the picker's question: the first one after cards were drawn, on the thread that set the seed. Setting the seed puts
    // the draws back to 0. The run's load does that too, about 10 s before the deal: questions from then on stay ours (saving
    // and trophies go by that answer, mpmenu NoteRunCommit).
    struct DealAsk {
        std::atomic<uint32_t> thread{0};      // 0 = no deal to come
        void Seeded(uint32_t rules, uint32_t tid) { thread = rules ? tid : 0; }
        void Done() { thread = 0; }
        template <class Draws> bool IsPicker(uint32_t tid, Draws&& cardDraws) {
            return thread == tid && cardDraws() > 0 && thread.compare_exchange_strong(tid, 0);
        }
    };

    constexpr uint64_t kFlushDelayMs = 150;
    constexpr uint64_t kDedupMs = 1000;
    constexpr uint64_t kWatchdogMs = 3000;
    // Our own release is usually deferred by the engine and comes back through the hook a few ms
    // later (seen 1-9 ms). The token lets that one copy through.
    constexpr uint64_t kOwnReleaseMs = 1000;
    constexpr int kMaxTries = 3;

    enum class Banner : uint8_t {
        None,
        LocalWait,       // we picked, partner has not
        PeerWait,        // partner picked, we have not
        Mismatch,        // both picked, card numbers differ
        BoardDiverged,   // same card number on different boards, or board keys differ
        Matched
    };

    // card labels. Card record (RogueManager+0x528, 0x80 each), field names from the game's save
    // writer exe+1226330: +0x00 id (the map, e.g. "capitol-hill"), +0x08 mode, +0x10 task, +0x18 subtask,
    // +0x20 buddy, +0x28 upgrade-manual, +0x40 layout, +0x48 skulls[6], +0x78 skulls-count.
    // Mode names: exe+3A3010's switch (-1 invalid, 0 assault ... 4 boss); the custom-run menu pairs them with
    // MENU_CUSTOM_RUN_SETTING_ASSAULT/HUNTED/HOLDOUT/CAPTURE (exe+F2B6AF..F2B810).
    constexpr uint64_t Fnv(const char* s)
    {
        uint64_t h = 0xCBF29CE484222325ull;
        while (*s) h = 0x100000001B3ull * (h ^ static_cast<uint8_t>(*s++));
        return h;
    }

    inline const char* ModeName(int32_t mode)
    {
        static const char* const k[] = { "ASSAULT", "HUNTED", "HOLDOUT", "CAPTURE", "BOSS" };
        return (mode >= 0 && mode < 5) ? k[mode] : nullptr;
    }

    // shortcut: map ids seen so far (brewery, capitol-hill, hardware) plus the rogue-map art names found in
    // bin.psarc and guesses; an unlisted map shows as "Card #N" and its id is in the [nr-board] log.
    inline const char* MapSlug(uint64_t id)
    {
        static const char* const k[] = {
            "aquarium", "arcade", "brewery", "capitol-hill", "hardware", "hardware-store", "gondola",
            "ski-restaurant", "forest", "overpass", "train-station", "infected-corridor", "med-rooftop", "pass", "resort", "ski-resort", "restaurant", "santa-barbara", "shipyard",
            "supermarket", "police-station", "rat-king", "ratking", "log-camp", "logging-camp", "hotel",
            "park", "amusement-park", "water-park", "hillcrest", "downtown", "farm", "jackson", "patrol",
            "coast", "island", "seraphite-island", "theater", "theatre", "hospital", "tunnels", "marina",
            "gas-station", "bank", "grocery", "laundromat", "courthouse", "tv-station", "flooded-city",
            "forward-base", "docks", "bookstore", "school", "mall", "subway", "sewers", "boatyard", "ferry",
            "motel", "street-patrol", "bloater-king", "bloater-arcade", "super-stalker", "brute-archer",
            "infected-theater", "super-slaver",
            "mystery", "mystery-a", "mystery-b", "mystery-c", "mystery-d", "mystery-1", "mystery-2",
            "mystery-3", "mystery-4" };
        if (!id) return nullptr;
        // School's retail map ID from the board capture (index 8, HUNTED).
        if (id == 0x422355F121C1C940ull) return "school";
        if (id == 0x9F3CF99CC8DE6390ull) return "neighborhood";
        if (id == 0xB7F74ABF576ADC63ull) return "basement";
        if (id == 0xE4673501293E5E42ull) return "office";
        for (const char* s : k) if (Fnv(s) == id) return s;
        return nullptr;
    }

    inline const char* BuddySlug(uint64_t id)
    {
        static const char* const k[] = { "dina", "jesse", "manny", "lev", "yara", "joel", "tommy", "mel" };
        if (!id) return nullptr;
        for (const char* s : k) if (Fnv(s) == id) return s;
        return nullptr;
    }

    // "capitol-hill" -> "Capitol Hill"
    inline void TitleCase(char* out, size_t n, const char* slug)
    {
        if (!n) return;
        size_t i = 0;
        bool up = true;
        for (; slug[i] && i + 1 < n; ++i) {
            char c = slug[i] == '-' ? ' ' : slug[i];
            if (up && c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
            up = (c == ' ');
            out[i] = c;
        }
        out[i] = 0;
    }

    // Both ss-map-table and its 3D photo controller search the active six-slot
    // modifier list, even when the map id and mode are already fully populated.
    constexpr uint64_t kMysterySkull = 0x4B169014E959CDB9ull;
    inline bool ConcealCard(const uint8_t (&record)[0x80])
    {
        uint32_t count = 0;
        std::memcpy(&count, record + 0x78, sizeof count);
        if (count > 6) return true;
        for (uint32_t i = 0; i < count; ++i) {
            uint64_t skull = 0;
            std::memcpy(&skull, record + 0x48 + 8 * i, sizeof skull);
            if (skull == kMysterySkull) return true;
        }
        return false;
    }

    // The photo origin is its pin. World-to-screen returns 1280-wide X and
    // 720-high Y. Text is aspect-corrected only on X, physical offsets use Y scale.
    struct PhotoMark { float x, y, size; };
    inline PhotoMark ProjectMark(float x, float y, float ppm, float aspect)
    {
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(ppm) || !std::isfinite(aspect)
            || ppm < 1.f || ppm > 12000.f || aspect < .5f || aspect > 3.f
            || x < 0 || x > 1280 || y < 0 || y > 720) return {};
        const float scale = ppm * .00145f;
        return {x * aspect + ppm * .038f, y + ppm * .008f,
                scale < .56f ? .56f : scale > 1.8f ? 1.8f : scale};
    }

    // "HUNTED - Capitol Hill - with Lev". A mystery map shows "MYSTERY" and nothing else, for both players.
    // Unknown parts fall back to "Card #N" (1-based).
    inline void FormatCardLabel(char* out, size_t n, int32_t index, uint64_t id, int32_t mode, uint64_t buddy, bool hidden = false, bool peerVote = false)
    {
        if (!n) return;
        const char* map = MapSlug(id);
        if (hidden || (map && std::strncmp(map, "mystery", 7) == 0)) {
            std::snprintf(out, n, "MYSTERY");
            return;
        }
        char where[48], who[24] = "";
        // The board's own names where the slug reads differently (from the game's English text).
        static const char* const kBoard[][2] = {
            { "shipyard", "Shipping Yard" }, { "tv-station", "TV Station" }, { "neighborhood", "Houses" }, { "basement", "Office 1F" },
            { "office", "Office 2F" }, { "med-rooftop", "Overlook" }, { "ski-restaurant", "Restaurant" }, { "train-station", "State Street" },
            { "infected-corridor", "Nest" }, { "capitol-hill", "Gas Station" }, { "motel", "Motel Lobby" }, { "hardware", "Hardware Store" },
            { "gondola", "Gondola Station" }, { "subway", "Subway Station" }, { "street-patrol", "Streets" }, { "bloater-king", "Garage Bloater" } };
        const char* board = nullptr;
        for (const auto& b : kBoard) if (map && std::strcmp(map, b[0]) == 0) board = b[1];
        if (board) std::snprintf(where, sizeof(where), "%s", board);
        else if (map) TitleCase(where, sizeof(where), map);
        else std::snprintf(where, sizeof(where), "Card #%d", index + 1);
        // a peer vote carries the card, never their per-player companion.
        if (const char* b = peerVote ? nullptr : BuddySlug(buddy)) {
            char bn[16];
            TitleCase(bn, sizeof(bn), b);
            std::snprintf(who, sizeof(who), " - with %s", bn);
        }
        const char* m = ModeName(mode);
        if (m) std::snprintf(out, n, "%s - %s%s", m, where, who);
        else std::snprintf(out, n, "%s%s", where, who);
    }

    constexpr uint8_t kVoteUp = 1, kVoteCompanion = 2;   // VOTE's active byte: a pick is up, the voter's own card has a companion

    struct Pick {
        bool active = false;
        bool companion = false;
        int32_t card = -1;
        int32_t depth = -1;
        uint64_t node = 0;
        uint64_t sub = 0;
    };

    struct Machine {
        uint64_t myBoardKey = 0;
        uint64_t peerBoardKey = 0;
        Pick local;
        Pick peer;
        uint8_t first = 0;               // 1 = this PC voted first, 2 = the partner did, 0 = no vote up
        bool releaseArmed = false;
        uint64_t releaseAtMs = 0;

        void UpdateFirst()
        {
            if (!local.active && !peer.active) first = 0;
            else if (!first) first = local.active ? 1 : 2;
        }
        int retryCount = 0;
        bool failOpen = false;
        bool partnerCompanion = false;   // the encounter we started last: the partner brings a companion (kept after the Hideout)

        bool inFlight = false;
        bool haveArg = false;
        uint8_t lastArg[16] = {};
        uint64_t lastArgMs = 0;

        bool ownReleaseActive = false;
        uint8_t ownReleaseArg0[16] = {};
        uint64_t ownReleaseUntilMs = 0;

        // Armed right before our release call. The deferred copy of that call is the one
        // delivery with this arg0 that must reach the game instead of being held as a vote.
        void ArmOwnRelease(uint64_t nowMs, const uint8_t arg0[16])
        {
            ownReleaseActive = true;
            std::memcpy(ownReleaseArg0, arg0, 16);
            ownReleaseUntilMs = nowMs + kOwnReleaseMs;
        }

        // True once, for our own release's copy. A different arg0 leaves the token armed;
        // an expired token is dropped.
        bool TakeOwnRelease(uint64_t nowMs, const uint8_t arg0[16])
        {
            if (!ownReleaseActive) return false;
            if (nowMs > ownReleaseUntilMs) {
                ownReleaseActive = false;
                return false;
            }
            if (std::memcmp(ownReleaseArg0, arg0, 16) != 0) return false;
            ownReleaseActive = false;
            return true;
        }

        void ClearOwnRelease() { ownReleaseActive = false; }

        bool BoardsDiffer() const
        {
            return myBoardKey != 0 && peerBoardKey != 0 && myBoardKey != peerBoardKey;
        }

        // Node and sub are compared only when both sides actually have that id.
        // A failed read (0) does not invent a mismatch. Depth likewise: -1 is unknown.
        bool SamePlace() const
        {
            if (local.depth >= 0 && peer.depth >= 0 && local.depth != peer.depth) return false;
            if (local.node && peer.node && local.node != peer.node) return false;
            if (local.sub && peer.sub && local.sub != peer.sub) return false;
            return true;
        }

        bool Matched() const
        {
            return !failOpen && local.active && peer.active && local.card >= 0
                && local.card == peer.card && SamePlace() && !BoardsDiffer();
        }

        Banner View() const
        {
            if (failOpen) return Banner::None;
            if (!local.active && !peer.active) return Banner::None;
            if (BoardsDiffer()) return Banner::BoardDiverged;
            if (local.active && peer.active && local.card != peer.card) return Banner::Mismatch;
            const bool nodesDiffer = (local.node && peer.node && local.node != peer.node)
                || (local.sub && peer.sub && local.sub != peer.sub);
            const bool depthsDiffer = local.depth >= 0 && peer.depth >= 0 && local.depth != peer.depth;   // SamePlace never matches
            if (local.active && peer.active && local.card == peer.card && (nodesDiffer || depthsDiffer))   // depthsDiffer
                return Banner::BoardDiverged;
            if (Matched()) return Banner::Matched;
            if (local.active) return Banner::LocalWait;
            if (peer.active) return Banner::PeerWait;
            return Banner::None;
        }

        void Disarm()
        {
            releaseArmed = false;
            inFlight = false;
        }

        // localJustSet: this PC's vote is the one that just changed. That PC waits
        // out the flush. A peer packet that completes a match we were already
        // holding does not.
        void ArmIfMatched(uint64_t nowMs, bool localJustSet, uint64_t flushMs = kFlushDelayMs)
        {
            if (!Matched()) {
                Disarm();
                return;
            }
            if (inFlight || releaseArmed) return;
            releaseArmed = true;
            releaseAtMs = localJustSet ? nowMs + flushMs : nowMs;
        }

        // True when this delivery is a new vote. False when it is the same 16-byte
        // arg0 again inside the dedup window: the caller still holds the event,
        // and the stored vote does not change.
        bool OnLocalVote(uint64_t nowMs, const uint8_t arg0[16], int32_t card, int32_t depth,
                         uint64_t node, uint64_t sub, uint64_t flushMs = kFlushDelayMs)   // SettleMs: a change the partner made at the same moment still arrives
        {
            if (failOpen) return false;
            if (haveArg && nowMs < lastArgMs + kDedupMs && std::memcmp(lastArg, arg0, 16) == 0)
                return false;
            haveArg = true;
            std::memcpy(lastArg, arg0, 16);
            lastArgMs = nowMs;
            local.active = true;
            local.card = card;
            local.depth = depth;
            local.node = node;
            local.sub = sub;
            UpdateFirst();
            Disarm();
            ArmIfMatched(nowMs, true, flushMs);
            return true;
        }

        void OnPeerVote(uint64_t nowMs, bool active, int32_t card, int32_t depth, uint64_t node, uint64_t sub, bool companion = false)
        {
            if (peer.active == active && peer.card == card && peer.depth == depth
                && peer.node == node && peer.sub == sub && peer.companion == companion)
                return;
            if (!active) peer = {};
            else {
                peer.active = true;
                peer.companion = companion;
                peer.card = card;
                peer.depth = depth;
                peer.node = node;
                peer.sub = sub;
            }
            UpdateFirst();
            if (!Matched()) Disarm();
            ArmIfMatched(nowMs, false);
        }

        void SetBoardKeys(uint64_t mine, uint64_t peerKey, uint64_t nowMs)
        {
            if (mine == myBoardKey && peerKey == peerBoardKey) return;
            myBoardKey = mine;
            peerBoardKey = peerKey;
            if (!Matched()) Disarm();
            else ArmIfMatched(nowMs, false);
        }

        bool ShouldRelease(uint64_t nowMs) const
        {
            if (!releaseArmed || inFlight || failOpen) return false;
            if (nowMs < releaseAtMs) return false;
            return Matched();
        }

        // The launch call went out. The watchdog is the time we are willing to
        // stay in the Hideout before trying again.
        void NoteRelease(uint64_t nowMs)
        {
            releaseArmed = false;
            inFlight = true;
            partnerCompanion = peer.companion;
            releaseAtMs = nowMs + kWatchdogMs;
            if (retryCount < 100) ++retryCount;
        }

        // True once, when a try has sat in the Hideout for kWatchdogMs and another
        // try is still allowed. The third expiry fails open and returns false.
        bool PollWatchdog(uint64_t nowMs)
        {
            if (failOpen || !inFlight || nowMs < releaseAtMs) return false;
            inFlight = false;
            if (retryCount >= kMaxTries) {
                failOpen = true;
                releaseArmed = false;
                return false;
            }
            releaseArmed = true;
            releaseAtMs = nowMs;
            return true;
        }

        // True when a local vote was up and the caller should send a clear.
        bool OnHideoutLeave()
        {
            const bool was = local.active;
            local = {};
            UpdateFirst();
            Disarm();
            retryCount = 0;
            failOpen = false;
            haveArg = false;
            releaseAtMs = 0;
            ClearOwnRelease();
            return was;
        }
    };

    // a select / click on the partner's card counts as our vote for it, also where our board shows it
    // burned (the game sends no click for a burned card). A partner character trait (Marlene) can pick one off-path card.
    inline bool FollowsPeerPick(const Machine& m, int32_t focusCard, bool pressed)
    {
        return pressed && !m.failOpen && m.peer.active && m.peer.card >= 0 && focusCard == m.peer.card
            && !(m.local.active && m.local.card == m.peer.card);
    }

    // Burned-card fallback. A native vote consumes the press. A later hover,
    // incoming ballot or board open cannot turn an unrelated click into agreement.
    struct FollowPress {
        uint64_t at = 0;
        uint64_t page = 0;
        int32_t card = -1;

        bool Poll(const Machine& m, uint64_t now, uint64_t board, int32_t focus, bool edge)
        {
            if (edge) {
                at = now;
                page = board;
                card = m.peer.card;
            }
            if (!page) return false;
            if (board != page || !FollowsPeerPick(m, card, true) || m.BoardsDiffer()
                || (m.haveArg && m.lastArgMs >= at) || now - at >= 350) {
                page = 0;
                return false;
            }
            if (now - at < 50) return false;
            page = 0;
            return focus == card;
        }
    };

    // the Hideout line while the partner is not at the board yet. Before, the first PC back sat 7-20 s with only a
    // "1/2" tag (the other PC is still on its encounter results, which wait for its own button press, or loading). A partner whose
    // link phase left ReadyToLoad / InRun is back in the menu: its run is over. kHideoutWaitShowMs hides the flash while both launch.
    constexpr uint64_t kHideoutWaitShowMs = 2500;
    enum class HideoutWait : uint8_t { None, OnTheWay, LeftRun };

    struct HideoutWaitWatch {
        bool away = false;
        uint64_t sinceMs = 0;
        HideoutWait shown = HideoutWait::None;

        // Every frame. linked: this PC is in the Hideout with a lobby partner and the link Up. peerBoardKey 0 = partner not at
        // the board. True when `shown` changed.
        bool Update(uint64_t nowMs, bool linked, bool partnerInRun, uint64_t peerBoardKey)
        {
            const HideoutWait w = !linked ? HideoutWait::None : !partnerInRun ? HideoutWait::LeftRun
                : peerBoardKey ? HideoutWait::None : HideoutWait::OnTheWay;
            if (w == HideoutWait::None) away = false;
            else if (!away) { away = true; sinceMs = nowMs; }
            const HideoutWait next = (away && nowMs - sinceMs >= kHideoutWaitShowMs) ? w : HideoutWait::None;
            if (next == shown) return false;
            shown = next;
            return true;
        }
    };

    // The partner has been in an encounter of our run for 5 s while we stand in the Hideout: his vote got lost in a line cut, and
    // leaving the Hideout took it back, so our board held every click for good. The run check tells his card.
    struct StartedWatch {
        uint64_t sinceMs = 0;
        // Every Hideout frame. Flags of the run check: 1 running, 2 in the Hideout. On his results the depth is new already, the
        // card still the last one: ours too.
        bool Update(uint64_t now, bool freshSameRun, uint8_t ours, uint8_t his, int ourDepth, int hisDepth, int ourCard, int hisCard)
        {
            const bool away = freshSameRun && (ours & 3) == 3 && (his & 3) == 1 && hisDepth == ourDepth && hisCard >= 0
                && (hisDepth == 0 || hisCard != ourCard);
            if (!away) sinceMs = 0;
            else if (!sinceMs) sinceMs = now;
            return away && now - sinceMs >= 5000;
        }
    };

    // Our reward box is still closed: starting an encounter loses what is in it. The first pick of a round is held.
    struct BoxWarn {
        int32_t depth = -1;
        uint64_t at = 0;
        // 0 = go on, 1 = hold and tell, 2 = hold, still the same press (it comes in twice, 50 ms apart)
        int Hold(uint64_t now, int32_t d, bool closed)
        {
            if (!closed || (depth == d && now - at >= 500)) return 0;
            const int r = depth == d ? 2 : 1;
            depth = d;
            at = now;
            return r;
        }
    };

    inline void FormatHideoutWait(char* out, size_t n, HideoutWait w, const char* who)
    {
        if (!n) return;
        if (w == HideoutWait::OnTheWay) std::snprintf(out, n, "Waiting for %s - still on the encounter results or loading the Hideout", who);
        else if (w == HideoutWait::LeftRun) std::snprintf(out, n, "%s has left the run - quit to the menu to play on together", who);
        else out[0] = 0;
    }

    // the tag beside a voter's character: "<card label> 1/2", or 2/2 once both picked that card.
    inline void FormatVoteTag(char* out, size_t n, const char* label, bool bothOnIt)
    {
        if (n) std::snprintf(out, n, "%s %s", label, bothOnIt ? "2/2" : "1/2");
    }

    // The partner's pick as a line at the top while its character isn't in our Hideout (other Hideout, or still loading):
    // there is no body to carry the tag.
    inline bool ShowAwayVote(const Machine& m, bool partnerHere)
    {
        const Banner v = m.View();
        return !partnerHere && m.peer.active && v != Banner::None && v != Banner::BoardDiverged;
    }

    inline void FormatAwayVote(char* out, size_t n, const char* label, bool bothOnIt)
    {
        if (n) std::snprintf(out, n, bothOnIt ? "You both picked %s" : "Partner picked %s", label);
    }

    // the check mark a board card gets. Colors follow the role (host / client), not
    // "you / partner", so both PCs paint the same card the same color. Nothing is marked while the
    // boards differ (the same index can be a different card on each PC) or after fail-open.
    enum class Mark : uint8_t { None, Host, Client, Both };

    inline Mark CardMark(const Machine& m, int32_t index, bool localIsHost)
    {
        const Banner v = m.View();
        if (index < 0 || v == Banner::None || v == Banner::BoardDiverged) return Mark::None;
        const bool mine = m.local.active && m.local.card == index;
        const bool theirs = m.peer.active && m.peer.card == index;
        if (mine && theirs) return Mark::Both;
        if (!mine && !theirs) return Mark::None;
        return (mine == localIsHost) ? Mark::Host : Mark::Client;
    }
}
