// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#include "coop/nrgate.hpp"
#include "coop/coop.hpp"      // SavesBlocked()
#include "coop/nrunlock.hpp"   // Active() / RealUnlocked(id)

#include "net-common.hpp"      // g_base
#include "safe-mem.hpp"
#include "log.hpp"

#include <atomic>
#include <cstring>
#include <safetyhook.hpp>

// see nrgate.hpp.
namespace coop::nrgate {

    namespace {
        // TrophyManagerImpl enqueue (mgr, trophy id, stat sid, value), game 1.6.0. Every award and progress update
        // goes through it to ProcessQueue exe+296790 (Steam vtable +0x100 and the PS PC SDK path exe+1070C40).
        // Callers: the stat polls exe+452530 / 4526D0 / 4528B0 / 4534B0 and the platinum check exe+106FCA0 only.
        constexpr uint32_t kRvaTrophyQueue = 0x106FF90;
        constexpr uint8_t kTrophyQueueSig[] = { 0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57 };
        // DC native mark-no-return-skin-seen (out, argc, args): sets a seen bit in BonusUnlocks exe+36F740.
        constexpr uint32_t kRvaSkinSeen = 0x41B2D0;
        constexpr uint8_t kSkinSeenSig[] = { 0x40, 0x53, 0x48, 0x83, 0xEC, 0x70, 0x48, 0x8B, 0x05 };

        SafetyHookInline g_hkTrophy, g_hkSkinSeen;
        std::atomic<bool> g_borrowed{ false }, g_cheat{ false }, g_unlockActive{ false };
        std::atomic<int> g_trophiesDropped{ 0 };

        void __fastcall hk_TrophyQueue(void* mgr, int id, uint64_t stat, int value)
        {
            if (coop::SavesBlocked()) {   // a borrowed character, or a guest in the host's run
                const int n = g_trophiesDropped.fetch_add(1, std::memory_order_relaxed) + 1;
                if (n <= 5 || n % 50 == 0)
                    TO1_LOG("[save] trophy %d was not counted: saving is off (%d so far)\n", id, n);
                return;
            }
            g_hkTrophy.unsafe_fastcall<void>(mgr, id, stat, value);
        }

        uint64_t* __fastcall hk_SkinSeen(uint64_t* out, int argc, const uint64_t* args)
        {
            if (g_unlockActive.load(std::memory_order_relaxed)) {
                if (out) *out = 0;   // the native returns 0; DcArgScope only reads argc/args, nothing to pop
                return out;
            }
            return g_hkSkinSeen.unsafe_fastcall<uint64_t*>(out, argc, args);
        }

        bool HookAt(SafetyHookInline& hk, uint32_t rva, const uint8_t* sig, size_t n, void* fn, const char* what)
        {
            uint8_t b[16] = {};
            if (n > sizeof b || !SafeRW(g_base + rva, b, n, false) || memcmp(b, sig, n) != 0) {
                to1log::Hook(what, false);
                return false;
            }
            hk = safetyhook::create_inline(reinterpret_cast<void*>(g_base + rva), fn);
            to1log::Hook(what, static_cast<bool>(hk));
            return static_cast<bool>(hk);
        }
    }

    void Install()
    {
        HookAt(g_hkTrophy, kRvaTrophyQueue, kTrophyQueueSig, sizeof kTrophyQueueSig, reinterpret_cast<void*>(hk_TrophyQueue), "trophy queue");
        HookAt(g_hkSkinSeen, kRvaSkinSeen, kSkinSeenSig, sizeof kSkinSeenSig, reinterpret_cast<void*>(hk_SkinSeen), "skin seen");
    }

    void NoteRunCharacter(int ch, bool daily, const char* where)
    {
        // A daily run's character is the game's pick, not ours (the MULTIPLAYER flow swallows daily runs).
        if (daily || g_borrowed.load(std::memory_order_relaxed)) return;
        if (!IsBorrowed(ch, coop::nrunlock::RealUnlocked(ch))) return;
        if (!g_hkTrophy) TO1_LOG("[save] WARNING: trophies are NOT blocked in this run with a borrowed character\n");
        g_borrowed.store(true, std::memory_order_relaxed);
        g_cheat.store(true, std::memory_order_relaxed);
        TO1_LOG("[save] this run uses borrowed character %d: saving, trophies and trials are off until restart (%s)\n", ch, where);
    }

    bool HooksOk() { return g_hkTrophy && g_hkSkinSeen; }   // borrowed characters need both blocks in place
    bool BorrowedRun() { return g_borrowed.load(std::memory_order_relaxed); }
    bool CheatOverrideOn() { return g_cheat.load(std::memory_order_relaxed); }

    void Tick(bool inNoReturn)
    {
        const bool active = coop::nrunlock::Active();
        g_unlockActive.store(active, std::memory_order_relaxed);
        g_cheat.store(CheatOverride(BorrowedRun(), active, inNoReturn), std::memory_order_relaxed);
    }
}
