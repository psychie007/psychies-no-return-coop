// Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
#include "coop/audiosync.hpp"
#include "coop/coop.hpp"
#include "coop/effect-sync-logic.hpp"
#include "coop/vox-queue.hpp"
#include "coop/callouts.hpp"
#include "coop/aggro-logic.hpp"     // ShouldCaptureVoxPlay; IsOneShotAttachedSfx / ShouldSendCoopSfxSplit
#include "coop/enemysync.hpp"       // IsClientOwned
#include "coop/worldsync.hpp"       // IsRecentRemoteDoor

#include "engine/script.hpp"
#include "net-protocol.hpp"
#include "net-session.hpp"
#include "net-player.hpp"
#include "net-engine.hpp"   // GetCharacterWeaponGuarded
#include "anim.hpp"         // NetLocalBackpackObj
#include "net-common.hpp"   // g_base
#include "log.hpp"
#include "sid/sidbase.hpp"
#include "safe-mem.hpp"
#include <vector>
#include <safetyhook.hpp>
#include <Windows.h>
#include <intrin.h>
#include <atomic>
#include <algorithm>
#include <cstring>
#include <cfloat>
#include <cmath>
#include <unordered_map>

namespace coop::audio {

    namespace {
        template<class T, class V>
        void StoreChanged(std::atomic<T>& field, V value)
        {
            const T next = static_cast<T>(value);
            if (field.load(std::memory_order_relaxed) != next) field.store(next, std::memory_order_relaxed);
        }
        // ------------------------------------------------------------------ retail 1.6.0 checks
        // PE timestamp 0x687DF976 + an exact prologue, through guarded reads; a mismatch skips the hook (one log line).
        bool IsExe160()
        {
            const uint32_t lfanew = Rd<uint32_t>(g_base + 0x3C);
            return g_base && Rd<uint16_t>(g_base) == 0x5A4D && lfanew > 0 && lfanew < 0x1000 && Rd<uint32_t>(g_base + lfanew + 8) == 0x687DF976u;
        }
        bool SigAt(uintptr_t rva, const uint8_t* sig, size_t n)
        {
            uint8_t b[32];
            return n <= sizeof b && SafeRW(g_base + rva, b, n, false) && memcmp(b, sig, n) == 0;
        }

        // ------------------------------------------------------------------ voice lines (host)
        // VoxController::PlayVoxInternalNoLock(ctrl, params, facts, conv, outInfo) (exe+331620): every AI bark and
        // dialog line goes through it (exe+334DA0 was only the scripted request-vox wrapper: 0 enemy lines in every 2-PC
        // log). Result 0 / 1 = played. ctrl+0x50 = the speaker's process handle (ProcessId at +0x58), params+0x30 = the line.
        constexpr uintptr_t kRvaPlayVox = 0x331620;
        constexpr uint8_t kPlayVoxSig[20] = { 0x40,0x55,0x53,0x56,0x57,0x41,0x54,0x41,0x55,0x41,0x56,0x41,0x57,0x48,0x8D,0xAC,0x24,0x68,0xFC,0xFF };

        // All seven audio hooks are installed once and retained for process life.
        // Each callback waits for release publication. Calling the immutable
        // trampoline directly avoids holding the hook mutex across engine jobs.
        SafetyHookInline g_hkVox;
        std::atomic<bool> g_playVoxReady{ false };           // set once g_hkVox holds the trampoline
        // A mode change invalidates late worker publications without touching worker-owned slots.
        std::atomic<uint64_t> g_captureSession{0};
        uint64_t g_captureGeneration = 0, g_captureRoute = 0;
        uint32_t g_captureEpoch = 0;
        std::atomic<uint32_t> g_voxFull{0};
        constexpr int kRing = 64;
        VoxQueue<kRing> g_voices;

        void SetCapture(bool active)
        {
            const auto current = g_captureSession.load(std::memory_order_relaxed);
            const uint32_t epoch = active ? coop::enemies::EncounterEpoch() : 0;
            const uint64_t route = active ? net::session::ConnectionGeneration() : 0;
            if (active && (!current || epoch != g_captureEpoch || route != g_captureRoute)) {
                g_captureRoute = route;
                g_captureEpoch = epoch;
                g_captureSession.store(++g_captureGeneration, std::memory_order_release);
            } else if (!active && current) {
                g_captureSession.store(0, std::memory_order_release);
            }
        }

        bool IsCopyPid(uint32_t pid);   // (below) for the [vox] line label (and hk_PlayVox)
        bool IsRemoteEnemyPid(uint32_t pid);                // (below)
        bool SkipOwnSound(uintptr_t out, uint32_t pid, uint32_t flags);   // (below)

        // the partner's copy said the partner's lines twice. Its replayed clip fires the clip's own vox (Character
        // effect handler exe+38A260 sends 'say', as for our player) and the partner's PC also forwards the line (NEVT_COOP_VOX ->
        // OnVox). host log: 18:09:59.314 OnVox plays 296FAF230BFE17E3 on the copy, 18:09:59.870 the copy's replay plays it
        // again. Each play absorbs ONE later play of the same line from the other source within kCopyDupMs: refused with 0x10,
        // exe+331620's own "nothing to play" exit (after its `and byte [ctrl+0x7C0], 0xFB`). The vox queue (exe+333E20) runs
        // each request once, so a refusal is not retried. A line the partner says twice still plays twice (4 requests, 2 plays).
        // the spawn can precede the next audio tick. Cover that gap for voice only.
        std::atomic<uint32_t> g_spawningVoicePid{0};

        std::atomic_flag g_copyPlayBusy = ATOMIC_FLAG_INIT; // held by another job thread = no de-duplication for this call
        EnemyVoxSources g_enemyVox;                         // under g_copyPlayBusy; the partner's copy too

        // exe+331620's own "nothing to play" exit
        uint32_t RefuseVox(uintptr_t ctrl)
        {
            uint8_t f = 0;
            if (SafeRW(ctrl + 0x7C0, &f, 1, false)) { f &= 0xFB; SafeRW(ctrl + 0x7C0, &f, 1, true); }
            return 0x10;
        }

        // any thread (the dialog / AI jobs): no locks, no allocations, no logging
        uint32_t __fastcall hk_PlayVox(uintptr_t ctrl, uintptr_t params, uintptr_t a3, uintptr_t a4, uintptr_t a5)
        {
            while (!g_playVoxReady.load(std::memory_order_acquire)) _mm_pause();   // a worker can enter mid-install
            // pid 0 = no speaker (an empty copy slot is 0 too)
            const uint64_t session = g_captureSession.load(std::memory_order_acquire);
            const uint32_t copyPid = (session && San(ctrl) && San(params)) ? Rd<uint32_t>(ctrl + 0x58) : 0;
            const bool copy = copyPid && (copyPid == g_spawningVoicePid.load(std::memory_order_acquire) || IsCopyPid(copyPid));
            // any line of the partner's copy, a spoken line of an enemy the other PC's AI owns: its body here and the owner's line, only the first plays
            const uint64_t enemyLine = (copy || (copyPid && IsSpokenVoxCategory(Rd<uint8_t>(params + 0x50)) && IsRemoteEnemyPid(copyPid))) ? Rd<uint64_t>(params + 0x30) : 0;
            const uint64_t enemyMs = enemyLine ? GetTickCount64() : 0;
            bool fromOwner = false;
            if (enemyLine && !g_copyPlayBusy.test_and_set(std::memory_order_acquire)) {
                fromOwner = g_enemyVox.TakeAsked(copyPid, enemyLine, enemyMs, session);
                const bool dup = g_enemyVox.IsDouble(fromOwner, copyPid, enemyLine, enemyMs, session);
                g_copyPlayBusy.clear(std::memory_order_release);
                if (dup) {
                    return RefuseVox(ctrl);
                }
            }
            const uint32_t res = g_hkVox.unsafe_call<uint32_t>(ctrl, params, a3, a4, a5);

            if (enemyLine && res < 2 && !g_copyPlayBusy.test_and_set(std::memory_order_acquire)) {
                g_enemyVox.Played(fromOwner, copyPid, enemyLine, enemyMs, session);
                g_copyPlayBusy.clear(std::memory_order_release);
            }
            if (!session || session != g_captureSession.load(std::memory_order_acquire)) return res;
            if (res < 2 && San(ctrl) && San(params) && Rd<uintptr_t>(ctrl + 0x50) != 0) {
                const uint32_t pid = Rd<uint32_t>(ctrl + 0x58);
                const uint64_t line = Rd<uint64_t>(params + 0x30);
                if (coop::ShouldCaptureVoxPlay(true, res, pid, line)) {
                    const uint64_t voice = Rd<uint64_t>(ctrl + 0x660);
                    const bool breath = line == Rd<uint64_t>(ctrl + 0x668);   // set by exe+336B20 from the body's voice
                    if (!g_voices.Push({session, line, voice, pid, breath})) g_voxFull.fetch_add(1, std::memory_order_relaxed);
                }
            }
            return res;
        }

        // ------------------------------------------------------------------ enemies by ProcessId
        // ProcessId -> enemy name (the partner's puppets left out), refreshed every 0.5 s -- and at once on a miss (at most
        // every 100 ms) for an enemy spawned since. Used by the voice lines and the sounds.
        std::unordered_map<uint32_t, StringId64> g_pidToNpc;
        float g_nextMap = 0.0f;
        float g_lastForcedRefresh = -1.0f;
        SpawnVoiceBatch g_spawnVoices;
        float g_clock = 0.0f;
        int   g_voxSent = 0, g_voxPlayed = 0, g_voxRecv = 0, g_voxBreath = 0;
        std::unordered_map<StringId64, std::pair<uint64_t, float>> g_lastLine;   // de-duplicate
        constexpr StringId64 kBuddyVoxNpc = SID("pnr-partner-companion");   // CoopVoxEvent.npc = "the sender's AI companion"

        uint32_t ProcessIdOf(uintptr_t proc)
        {
            return proc ? Rd<uint32_t>(proc + 0x94) : 0;
        }
        uint32_t LocalPlayerPid()
        {
            return ProcessIdOf(static_cast<uintptr_t>(DcManager::LookupObject(SID("player"))));
        }

        // Character vtbl+0x648 = its VoxController (exe+1D52819: call [vtbl+0x648]; then [ctrl]+0xF8 request-vox)
        uintptr_t VoxCtrlOfGuarded(uintptr_t obj)
        {
            using GetVox = uintptr_t(__fastcall*)(uintptr_t);
            const uintptr_t vt = Rd<uintptr_t>(obj);               // loads through Rd, clang's __try covers calls only
            const GetVox get = vt ? reinterpret_cast<GetVox>(Rd<uintptr_t>(vt + 0x648)) : nullptr;
            if (!get) return 0;
            __try {
                return get(obj);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }

        // a line plays only in a recording whose voice matches the speaker controller's voice SID at +0x660
        // (exe+32FAD0 -> exe+32B720 -> exe+33B8D0; no match = refusal code 0xD). The partner's copy has its own rig's voice,
        // so before it says the partner's line it gets the partner's voice. +0x58 = the speaker's ProcessId (as hk_PlayVox).
        bool SetCopyVoice(StringId64 copy, uint64_t voice)
        {
            const uintptr_t obj = static_cast<uintptr_t>(DcManager::LookupObject(copy));
            const uintptr_t ctrl = (voice && San(obj)) ? VoxCtrlOfGuarded(obj) : 0;
            if (!San(ctrl) || Rd<uint32_t>(ctrl + 0x58) != ProcessIdOf(obj)) return false;
            return SafeRW(ctrl + 0x660, &voice, sizeof voice, true);
        }

        // every living body breathes by itself on both PCs (exe+329630 asks for ctrl+0x668 again 0.15-0.4 s after the last one),
        // often in another voice per PC. Does our body of the partner's enemy? Any doubt = no, and the partner's breath plays as before.
        bool BreathIsOurs(StringId64 npc, uint64_t voice)
        {
            const uintptr_t obj = voice == kVoxBreath ? static_cast<uintptr_t>(DcManager::LookupObject(npc)) : 0;
            const uintptr_t ctrl = San(obj) ? VoxCtrlOfGuarded(obj) : 0;
            if (!San(ctrl) || Rd<uint32_t>(ctrl + 0x58) != ProcessIdOf(obj)) return false;
            return LeaveBreathToBody(voice, Rd<uint64_t>(ctrl + 0x668), Rd<uint8_t>(ctrl + 0x7C1));
        }

        OtherSoundOwners g_otherSoundOwners;
        void RefreshPidMap()
        {
            g_pidToNpc.clear();
            g_otherSoundOwners.Clear();
            for (StringId64 npc : FEDRA::GET_ALL_ENEMIES()) {
                bool puppet = false;                        // the partner's character is an NPC here too
                for (NetPlayer& p : NetPlayers::Remotes()) if (p.npcSid == npc) puppet = true;
                if (puppet) continue;
                if (const uint32_t pid = ProcessIdOf(static_cast<uintptr_t>(DcManager::LookupObject(npc)))) g_pidToNpc[pid] = npc;
            }
        }
        void MaybeRefreshPidMap()
        {
            if (g_clock < g_nextMap) return;
            g_nextMap = g_clock + 0.5f;
            RefreshPidMap();
        }
        StringId64 EnemyOfPid(uint32_t pid, bool forceOnMiss)
        {
            auto it = g_pidToNpc.find(pid);
            if (it == g_pidToNpc.end() && forceOnMiss && g_clock - g_lastForcedRefresh >= 0.1f) {
                g_lastForcedRefresh = g_clock;
                g_nextMap = g_clock + 0.5f;
                RefreshPidMap();
                it = g_pidToNpc.find(pid);
            }
            return it != g_pidToNpc.end() ? it->second : 0;
        }

        // both PCs. An enemy's line goes out from its AI owner (host: its own, client: its client-owned ones);
        // our player's lines go out with our voice SID (they were dropped: the partner never heard our pain / effort / death).
        void TickVox(bool host)
        {
            const auto session = g_captureSession.load(std::memory_order_acquire);
            const int retryCount = g_spawnVoices.Take(g_clock, g_lastForcedRefresh, session);
            if (!retryCount && !g_voices.Ready()) return;
            MaybeRefreshPidMap();
            const uint32_t localPid = LocalPlayerPid();
            const StringId64 buddy = coop::enemies::LocalBuddy();
            const uint32_t buddyPid = (buddy && ENTITY::DOES_EXIST(buddy)) ? ProcessIdOf(static_cast<uintptr_t>(DcManager::LookupObject(buddy))) : 0;
            VoxRequest r{};
            for (int i = 0; i < retryCount + kRing; ++i) {
                const bool retry = i < retryCount;
                if (retry) r = g_spawnVoices.items[i];
                else if (!g_voices.Pop(r)) break;
                if (r.session != session) continue;
                const uint32_t pid = r.pid;
                const uint64_t line = r.line, voice = r.voice;
                if (!pid || !line) continue;
                const bool player = localPid && pid == localPid;
                const bool ownBuddy = !player && buddyPid && pid == buddyPid;
                const bool copy = IsCopyPid(pid);
                if (retry && (player || ownBuddy || copy)) continue;
                const float lastScan = g_lastForcedRefresh;
                const StringId64 npc = player || copy ? 0 : (ownBuddy ? kBuddyVoxNpc : EnemyOfPid(pid, true));
                // a batch of new enemies can speak in successive frames.
                // Retry a throttled miss only, never a line already forwarded.
                if (!retry && !npc && !player && !ownBuddy && !copy &&
                    g_spawnVoices.Defer(r, g_clock, lastScan)) continue;
                if (player) {                                   // sent too (was dropped)
                    if (!voice) continue;
                    if (coop::callouts::ForwardIfWarning(line, voice)) continue;
                }
                else if (ownBuddy) { if (!voice) continue; }   // the copy needs the companion's voice
                else if (!npc || coop::enemies::IsClientOwned(npc) == host) continue;   // the other PC's AI speaks for it
                auto& last = g_lastLine[npc];                   // npc 0 = our player
                if (last.first == line && g_clock - last.second < 0.1f) continue;   // same request twice (was 1 s -- Infected click lines repeat every 0.15-0.3 s, 2 of 3 enemy lines never went out)
                last = { line, g_clock };
                CoopVoxEvent e{ npc, line, (player || ownBuddy) ? voice : r.breath ? kVoxBreath : 0 };   // breath mark
                net::session::SendEvent(NEVT_COOP_VOX, e);
                ++g_voxSent;
            }
        }

        // ------------------------------------------------------------------ attached sounds (sync)
        // SoundInitAttached(init, sound, attach, unk4, joint, mode, owner, extra) (exe+1DD7630, 8 args): footsteps, foley,
        // melee, reloads, Infected sounds (165 callers). attach / owner point to process handles (ProcessId at +8). Before
        // it returns it ORs init+0x60 with 2 (one-shot) or 1 (looping / streamed). while connected, our player's
        // one-shots (and on the host its enemies') go to the partner as NEVT_COOP_SFX, whose copy plays them with
        // play-sound-at-joint (exe+1EED490 -> the same mode-3 attached path).
        constexpr uintptr_t kRvaSoundInitAttached = 0x1DD7630;
        constexpr uint8_t kSfxSig[20] = { 0x48,0x89,0x5C,0x24,0x08,0x48,0x89,0x6C,0x24,0x10,0x48,0x89,0x74,0x24,0x18,0x48,0x89,0x7C,0x24,0x20 };

        SafetyHookInline g_hkSfx;
        std::atomic<bool> g_sfxReady{ false };
        std::atomic<bool> g_sfxCapture{ false };            // connected (host AND partner)
        // while OnSfx replays a partner sound on the game thread, that thread's next SoundInitAttached call takes
        // the sender's unk4 (play-sound-at-joint always passes 0; native animation-effect sounds pass 4)
        std::atomic<uint32_t> g_unk4Tid{ 0 };
        uint32_t g_unk4Val = 0;
        // every worker constructs its request privately. Copying a slot and checking
        // a sequence afterward raced the writer and skipped preempted workers entirely.
        std::atomic<uint32_t> g_fxFull{0}, g_layerFull{0};
        struct SfxReq {
            uint64_t session = 0;
            uint32_t attachPid = 0, ownerPid = 0, mode = 0, flags60 = 0, unk4 = 0;
            uint64_t sound = 0, joint = 0;
        };
        std::atomic<uint32_t> g_posFull{0}, g_stepFull{0};
        VoxQueue<kSfxRing, SfxReq> g_sfx;

        // set while the footstep player runs on this thread; its inner sound inits are not sent as CoopSfx then
        thread_local bool t_inFootstep = false;
        // maximum distance of the sound this thread asked for last (its definition init+0xF8, +0x14C); 0 = the game has no such sound
        thread_local float t_soundReach = 0.0f;

        // any thread: no locks, no allocations, no logging
        uintptr_t __fastcall hk_SoundInitAttached(uintptr_t init, uintptr_t sound, uintptr_t attach, uintptr_t unk4,
                                                  uintptr_t joint, uintptr_t mode, uintptr_t owner, uintptr_t extra)
        {
            const auto session = g_captureSession.load(std::memory_order_acquire);
            while (!g_sfxReady.load(std::memory_order_acquire)) _mm_pause();   // a worker can enter mid-install
            if (g_unk4Tid.load(std::memory_order_relaxed) == GetCurrentThreadId()) unk4 = g_unk4Val;
            const uintptr_t ret = g_hkSfx.unsafe_call<uintptr_t>(init, sound, attach, unk4, joint, mode, owner, extra);
            t_soundReach = Rd<float>(init + 0x244);
            if (t_inFootstep) return ret;
            if (!g_sfxCapture.load(std::memory_order_relaxed)) return ret;
            SfxReq r{};
            r.session = session;
            r.attachPid = San(attach) ? Rd<uint32_t>(attach + 8) : 0;
            r.ownerPid = San(owner) ? Rd<uint32_t>(owner + 8) : 0;
            if (!g_otherSoundOwners.Capture(r.attachPid, r.ownerPid)) return ret;
            r.flags60 = San(init) ? Rd<uint32_t>(init + 0x60) : 0;   // set by the call above
            if (!coop::IsOneShotAttachedSfx(r.flags60, static_cast<uint32_t>(mode), sound)) return ret;
            r.unk4 = static_cast<uint32_t>(unk4);
            r.sound = sound;
            r.joint = joint;
            r.mode = static_cast<uint32_t>(mode);
            if (!g_sfx.Push(r)) g_fxFull.fetch_add(1, std::memory_order_relaxed);
            return ret;
        }

        // SoundInitAtPosition(init, sound, pos, unk4, owner, extra) (exe+1DD7A00, 6 args):
        // TLOU2's surface-blend / water-depth / surface-type footstep effects call exe+1DD7A00 at the
        // character's foot world XYZ (often with owner=NULL, see exe+1C2FEAB / exe+1E78707).
        constexpr uintptr_t kRvaSoundInitAtPos = 0x1DD7A00;
        constexpr uint8_t kPosSfxSig[20] = { 0x48,0x89,0x5C,0x24,0x08,0x48,0x89,0x6C,0x24,0x10,0x48,0x89,0x74,0x24,0x18,0x48,0x89,0x7C,0x24,0x20 };

        SafetyHookInline g_hkPosSfx;
        std::atomic<bool> g_posSfxReady{ false };
        std::atomic<uint32_t> g_replayingPosTid{ 0 };       // skip our own play-sound-at-bound-frame replays
        struct PosSfxReq {
            uint64_t session = 0;
            uint32_t ownerPid = 0, flags60 = 0, unk4 = 0;
            uint64_t sound = 0;
            float    pos[3] = {};
        };
        VoxQueue<kPosSfxRing, PosSfxReq> g_posSfx;

        uintptr_t __fastcall hk_SoundInitAtPos(uintptr_t init, uintptr_t sound, uintptr_t posPtr, uintptr_t unk4,
                                               uintptr_t owner, uintptr_t extra)
        {
            const auto session = g_captureSession.load(std::memory_order_acquire);
            while (!g_posSfxReady.load(std::memory_order_acquire)) _mm_pause();
            const uint32_t tid = GetCurrentThreadId();
            const bool isReplay = (g_replayingPosTid.load(std::memory_order_relaxed) == tid);
            if (g_unk4Tid.load(std::memory_order_relaxed) == tid) unk4 = g_unk4Val;
            const uintptr_t ret = g_hkPosSfx.unsafe_call<uintptr_t>(init, sound, posPtr, unk4, owner, extra);
            t_soundReach = Rd<float>(init + 0x244);
            if (isReplay || t_inFootstep || !g_sfxCapture.load(std::memory_order_relaxed))
                return ret;
            float p[3] = {};
            if (!San(posPtr) || !SafeRW(posPtr, p, sizeof p, false)) return ret;
            PosSfxReq r{};
            r.session = session;
            r.ownerPid = San(owner) ? Rd<uint32_t>(owner + 8) : 0;
            r.flags60 = San(init) ? Rd<uint32_t>(init + 0x60) : 0;
            r.unk4 = static_cast<uint32_t>(unk4);
            r.sound = sound;
            memcpy(r.pos, p, sizeof p);
            if (!g_posSfx.Push(r)) g_posFull.fetch_add(1, std::memory_order_relaxed);
            return ret;
        }

        // ------------------------------------------------------------------ footsteps
        // Eff_Footstep(out, surf, ownerProc, pos, desc, unk4) (exe+1C30320, from the character effect handler exe+38A260):
        // surf (0x48) = surface ids +0/+8, blended sound ids +0x10/+0x18, blend +0x20, additive sound +0x38 / percentage
        // +0x40; desc (0x28) = joint id +0 / +8, volume / pitch floats +0x10..+0x1C, water depth +0x20. It spawns each
        // layer (exe+1C30650, additive exe+1C2FD00) attached to ownerProc (or at pos when it is 0) and THEN sets
        // surface-blend / water-depth / additive-percentage and two volume messages on the new sound process. Our
        // play-sound-* replays never set those, which is why the partner's footsteps stayed silent with valid handles.
        constexpr uintptr_t kRvaFootstep = 0x1C30320;
        constexpr uint8_t kFootstepSig[20] = { 0x48,0x8B,0xC4,0x55,0x53,0x56,0x57,0x41,0x54,0x41,0x55,0x41,0x56,0x41,0x57,0x48,0x8D,0x68,0xB1,0x48 };
        SafetyHookInline g_hkStep;
        std::atomic<bool> g_stepReady{ false };
        std::atomic<uint32_t> g_stepWantPid{ 0 };          // our player's ProcessId while sending, else 0
        struct StepReq {
            uint64_t session = 0;
            uint32_t unk4 = 0;
            uint8_t hasDesc = 0;
            float pos[4] = {};
            uint8_t surf[0x48] = {}, desc[0x28] = {};
        };
        constexpr uint32_t kStepRing = 32;
        VoxQueue<kStepRing, StepReq> g_step;

        // any thread (the effect jobs): no locks, no allocations, no logging. it returns its result struct by hidden
        // pointer, so rax = out on return and every caller reads [rax] (exe+38B969 -> exe+38B269): pass the original's rax back.
        uintptr_t __fastcall hk_Footstep(uintptr_t out, uintptr_t surf, uintptr_t owner, uintptr_t pos, uintptr_t desc, uint32_t unk4)
        {
            const auto session = g_captureSession.load(std::memory_order_acquire);
            while (!g_stepReady.load(std::memory_order_acquire)) _mm_pause();
            const uint32_t want = g_stepWantPid.load(std::memory_order_relaxed);
            const uint32_t pid = San(owner) ? Rd<uint32_t>(owner + 0x94) : 0;
            const bool mine = want && pid == want;
            // the whole step, not only its base layers: the additive one (exe+1C2FD00) never passes hk_AnimLayer and played
            // here on top of the owner's (host: 1152 native in 23 windows of follower steps, 726 came from the owner)
            if (!mine && SkipOwnSound(out, pid, unk4)) return out;
            const bool was = t_inFootstep;
            t_inFootstep = mine || was;
            const uintptr_t ret = g_hkStep.unsafe_call<uintptr_t>(out, surf, owner, pos, desc, unk4);
            t_inFootstep = was;
            if (!mine) return ret;
            StepReq r{};
            r.session = session;
            const bool okSurf = San(surf) && SafeRW(surf, r.surf, sizeof r.surf, false);
            const bool okPos = San(pos) && SafeRW(pos, r.pos, sizeof r.pos, false);
            r.hasDesc = (San(desc) && SafeRW(desc, r.desc, sizeof r.desc, false)) ? 1 : 0;
            r.unk4 = unk4;
            if (okSurf && okPos && !g_step.Push(r)) g_stepFull.fetch_add(1, std::memory_order_relaxed);
            return ret;
        }

        // the engine call alone, SEH-guarded: the descriptor bytes came over the network
        bool CallFootstepGuarded(uintptr_t out, uintptr_t surf, uintptr_t pos, uintptr_t desc, uint32_t unk4)
        {
            __try {
                g_hkStep.unsafe_call<uintptr_t>(out, surf, uintptr_t{ 0 }, pos, desc, unk4);
                return true;
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        // what became of the received sounds that did not play. onPurpose: our own body or object makes it here
        struct ReplayStats {
            unsigned missing = 0, dead = 0, onPurpose = 0, position = 0, invalid = 0;
            unsigned noHook = 0, guard = 0, tooFar = 0;
            SoundTally unknown, refused;
        };
        ReplayStats g_replay{};

        // game thread, right after a replay the game made no sound for
        void NoteNoSound(uint64_t sound, const Vector3& at)
        {
            const Vector3 me = LOCATOR::GET_TRANSFORM(SID("player")).Position;   // the game listens between our player and the camera
            const NoSound why = WhyNoSound(t_soundReach, std::hypot(at.x - me.x, at.y - me.y, at.z - me.z));
            if (why == NoSound::TooFar) ++g_replay.tooFar;
            else (why == NoSound::Unknown ? g_replay.unknown : g_replay.refused).Add(sound);
        }

        // game thread: run the engine's footstep player at a world position (no owner), never captured again
        bool PlayFootstepAt(const CoopFootstepEvent& e, const Vector3& at)
        {
            if (!g_hkStep) { ++g_replay.noHook; return false; }
            alignas(16) float pos[4] = { at.x, at.y, at.z, SaneNumber(e.rel[3]) ? e.rel[3] : 0.0f };
            alignas(16) uint8_t surf[0x48], desc[0x28];
            memcpy(surf, e.surf, sizeof surf);
            memcpy(desc, e.desc, sizeof desc);
            alignas(16) uint8_t out[16] = {};
            const bool was = t_inFootstep;
            t_inFootstep = true;
            g_replayingPosTid.store(GetCurrentThreadId(), std::memory_order_relaxed);
            const bool ran = CallFootstepGuarded(reinterpret_cast<uintptr_t>(out), reinterpret_cast<uintptr_t>(surf),
                reinterpret_cast<uintptr_t>(pos), e.hasDesc ? reinterpret_cast<uintptr_t>(desc) : uintptr_t{ 0 }, static_cast<uint32_t>(e.unk4));
            g_replayingPosTid.store(0, std::memory_order_relaxed);
            t_inFootstep = was;
            uint64_t proc = 0, base = 0;
            memcpy(&proc, out, sizeof proc);
            memcpy(&base, surf + 0x10, sizeof base);
            if (!ran) ++g_replay.guard;
            else if (!proc) NoteNoSound(base, at);
            return ran && proc != 0;
        }

        // ------------------------------------------------------------------ animation sound layers
        // Eff_FootstepLayer(out, sound, blend [xmm2], ownerProc, pos, desc, flags) (exe+1C30650) is THE leaf of every
        // animation sound: the effect dispatcher's generic path exe+38A1D0 (sound / weapon / hand / head effects) and each
        // layer of Eff_Footstep. With an owner it spawns the sound attached, then sends volume / pitch / surface-blend /
        // water-depth -- which a bare play-sound-* replay never did (the footstep silence). We send its arguments
        // (NEVT_COOP_ANIMSFX) and the receiver calls it with no owner at its copy. The partner copy's own calls are skipped
        // (out = {0,0}, the leaf's own "no sound" result; effect records and the dispatcher are untouched): ours replace them.
        constexpr uintptr_t kRvaAnimLayer = 0x1C30650;
        constexpr uint8_t kAnimLayerSig[16] = { 0x48,0x8B,0xC4,0x48,0x89,0x58,0x10,0x48,0x89,0x70,0x18,0x48,0x89,0x78,0x20,0x55 };
        SafetyHookInline g_hkLayer;
        std::atomic<bool> g_layerReady{ false };
        std::atomic<bool> g_layerCapture{ false };          // connected
        constexpr int kCopyPids = 2 * (kMaxNetPlayers + 1); // remote players' copies, each + its held weapon, and the partner's companion
        std::atomic<uint32_t> g_copyPid[kCopyPids];         // game thread publishes, 0 = empty
        // enemies whose AI (and so whose anim sounds) belong to the other PC; a copy walked here by npc-move-to plays
        // its own footsteps too -> doubled with the owner's NEVT_COOP_ANIMSFX steps. Game thread publishes, 0 = empty.
        constexpr int kRemoteEnemyPids = 64;
        std::atomic<uint32_t> g_remoteEnemyPid[kRemoteEnemyPids];
        // the partner's workbench objects here (its table weapon / parts props, our tools while mirrored): their
        // own anim layers are skipped like the copy's, the sender's NEVT_COOP_OBJSFX replaces them. Game thread publishes.
        std::atomic<uint32_t> g_wbMirrorPid[3];
        struct LayerReq {
            uint64_t session = 0;
            uint32_t ownerPid = 0, flags = 0;
            uint8_t  hasPos = 0;
            uint64_t sound = 0, joint = 0, name = 0;   // name = the owner's process name (proc+0xC0)
            float    blend = 0.0f, pos[3] = {}, d[5] = {};
        };
        constexpr uint32_t kLayerRing = 256;
        VoxQueue<kLayerRing, LayerReq> g_layer;

        bool IsCopyPid(uint32_t pid)
        {
            for (const auto& c : g_copyPid) if (c.load(std::memory_order_relaxed) == pid) return true;
            return false;
        }
        bool IsRemoteEnemyPid(uint32_t pid)
        {
            for (const auto& c : g_remoteEnemyPid) if (c.load(std::memory_order_relaxed) == pid) return true;
            return false;
        }
        bool IsWbMirrorPid(uint32_t pid)
        {
            for (const auto& c : g_wbMirrorPid) if (c.load(std::memory_order_relaxed) == pid) return true;
            return false;
        }

        // a sound of a body whose sounds the other PC sends: true = keep it silent here (out set to "no sound")
        bool SkipOwnSound(uintptr_t out, uint32_t pid, uint32_t flags)
        {
            if (!pid || !g_layerCapture.load(std::memory_order_relaxed)) return false;
            // flags bit 2 = a foot-effect step (exe+38E5C9 passes 4 to Eff_Footstep, which hands it to each layer)
            const bool remoteStep = (flags & 4u) && IsRemoteEnemyPid(pid);
            if (!remoteStep && !IsCopyPid(pid) && !IsWbMirrorPid(pid)) return false;   // the partner's bench objects here
            uint8_t none[12] = {};
            if (San(out)) SafeRW(out, none, sizeof none, true);
            return true;
        }

        // any thread (the effect jobs): no locks, no allocations, no logging; returns the original's rax (lesson)
        uintptr_t __fastcall hk_AnimLayer(uintptr_t out, uint64_t sound, float blend, uintptr_t owner, uintptr_t pos, uintptr_t desc, uint32_t flags)
        {
            const auto session = g_captureSession.load(std::memory_order_acquire);
            while (!g_layerReady.load(std::memory_order_acquire)) _mm_pause();
            // t_inFootstep: our own footstep (sent whole) or one of our replays
            if (t_inFootstep || !sound || !g_layerCapture.load(std::memory_order_relaxed) || !San(owner))
                return g_hkLayer.unsafe_call<uintptr_t>(out, sound, blend, owner, pos, desc, flags);
            const uint32_t pid = Rd<uint32_t>(owner + 0x94);
            if (SkipOwnSound(out, pid, flags)) return out;
            t_inFootstep = true;                            // its inner sound init is not sent bare as well
            const uintptr_t ret = g_hkLayer.unsafe_call<uintptr_t>(out, sound, blend, owner, pos, desc, flags);
            t_inFootstep = false;
            LayerReq r{};
            r.session = session;
            r.ownerPid = pid;
            r.name = Rd<uint64_t>(owner + 0xC0);            // spawn-object / spawn-weapon-process return this
            r.flags = flags;
            r.sound = sound;
            r.blend = blend;
            r.hasPos = (San(pos) && SafeRW(pos, r.pos, sizeof r.pos, false)) ? 1 : 0;
            uint64_t joint = 0;
            if (!San(desc) || !SafeRW(desc, &joint, sizeof joint, false) || !SafeRW(desc + 0x10, r.d, sizeof r.d, false)) {
                const float unset[5] = { FLT_MAX, FLT_MAX, 1.0f, 0.0f, 0.0f };
                memcpy(r.d, unset, sizeof unset);
            }
            r.joint = joint;
            if (!g_layer.Push(r)) g_layerFull.fetch_add(1, std::memory_order_relaxed);
            return ret;
        }

        // the engine call alone, SEH-guarded: the parameters came over the network
        bool CallLayerGuarded(uintptr_t out, uint64_t sound, float blend, uintptr_t pos, uintptr_t desc, uint32_t flags)
        {
            __try {
                g_hkLayer.unsafe_call<uintptr_t>(out, sound, blend, uintptr_t{ 0 }, pos, desc, flags);
                return true;
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        // game thread: one layer at a world position (no owner: SoundInitAtPosition, desc read as floats only), never captured
        bool PlayAnimLayerAt(const CoopAnimSfxEntry& e, const Vector3& at)
        {
            if (!g_hkLayer) { ++g_replay.noHook; return false; }
            alignas(16) float pos[4] = { at.x, at.y, at.z, 1.0f };
            alignas(16) uint8_t desc[0x28] = {};
            memcpy(desc + 0x10, e.d, sizeof e.d);
            alignas(16) uint8_t out[16] = {};
            const bool was = t_inFootstep;
            t_inFootstep = true;
            g_replayingPosTid.store(GetCurrentThreadId(), std::memory_order_relaxed);
            const bool ran = CallLayerGuarded(reinterpret_cast<uintptr_t>(out), e.sound, e.blend, reinterpret_cast<uintptr_t>(pos),
                reinterpret_cast<uintptr_t>(desc), e.flags);
            g_replayingPosTid.store(0, std::memory_order_relaxed);
            t_inFootstep = was;
            uint64_t proc = 0;
            memcpy(&proc, out, sizeof proc);
            if (!ran) ++g_replay.guard;
            else if (!proc) NoteNoSound(e.sound, at);
            return ran && proc != 0;
        }

        // trust boundary: network floats go straight into sound messages
        void SanitizeAnimSfx(CoopAnimSfxEntry& e)
        {
            if (!std::isfinite(e.blend)) e.blend = -1.0f;
            else e.blend = (std::min)(e.blend, 1.0f);
            for (float& v : e.d) if (!std::isfinite(v)) v = FLT_MAX;
            if (e.d[0] != FLT_MAX) e.d[0] = std::clamp(e.d[0], 0.0f, 40.0f);   // volume (10^(32/20) ~ 40 is the engine's max)
            if (e.d[1] != FLT_MAX) e.d[1] = std::clamp(e.d[1], 0.0f, 8.0f);    // pitch
            e.d[2] = e.d[2] == FLT_MAX ? 1.0f : std::clamp(e.d[2], 0.0f, 4.0f);
            e.d[3] = e.d[3] == FLT_MAX ? 0.0f : std::clamp(e.d[3], 0.0f, 1.0f);
            e.d[4] = e.d[4] == FLT_MAX ? 0.0f : std::clamp(e.d[4], 0.0f, 10.0f);  // water depth
        }

        // game thread
        constexpr int   kMaxLocalSfxPerSec = 48;            // own budget (one player peaks ~36/s)
        constexpr int   kMaxEnemySfxPerSec = 128;           // host enemies (solo peak ~108/s)
        constexpr int   kMaxSfxPerTick = 3 * kCoopSfxPerEvent;   // 3 events a tick at most
        constexpr float kMaxEnemySfxDist = 45.0f;           // host: enemies farther from the partner's copy are not sent
        constexpr float kSfxDedupSec = 0.06f;
        struct SfxDedup { StringId64 npc; uint64_t sound, joint; float at; };
        std::vector<SfxDedup> g_sfxDedup;                   // bounded at 256
        float g_sfxSecStart = 0.0f;
        int   g_sfxLocalThisSec = 0, g_sfxEnemyThisSec = 0;
        struct SfxSyncStats { int sent, skipCap, recv, okH, stepSent, stepRecv, stepOk, animSent, animRecv, animOk; };
        SfxSyncStats g_ss{};
        float g_ssNextLog = 10.0f;

        bool SfxIsDup(StringId64 npc, uint64_t sound, uint64_t joint)
        {
            g_sfxDedup.erase(std::remove_if(g_sfxDedup.begin(), g_sfxDedup.end(),
                [](const SfxDedup& d) { return g_clock - d.at >= kSfxDedupSec || g_clock < d.at; }), g_sfxDedup.end());
            for (const SfxDedup& d : g_sfxDedup)
                if (d.npc == npc && d.sound == sound && d.joint == joint) return true;
            if (g_sfxDedup.size() >= 256) g_sfxDedup.clear();
            g_sfxDedup.push_back({ npc, sound, joint, g_clock });
            return false;
        }

        void SendSfxBatch(const CoopSfxEntry* items, int n)
        {
            if (n <= 0) return;
            CoopSfxList l{};
            l.count = static_cast<uint8_t>(n);
            memcpy(l.items, items, sizeof(CoopSfxEntry) * static_cast<size_t>(n));
            net::session::SendEventRaw(NEVT_COOP_SFX, &l, static_cast<uint8_t>(CoopSfxListWireSize(n)));
        }

        void TickSfx(bool connected, bool host)
        {
            StoreChanged(g_sfxCapture, connected && g_hkSfx);
            const auto session = g_captureSession.load(std::memory_order_acquire);
            if (!g_hkSfx || !connected || !ENTITY::DOES_EXIST(SID("player"))) { g_sfx.Discard(); g_posSfx.Discard(); return; }
            if (!g_sfx.Ready() && !g_posSfx.Ready()) return;
            MaybeRefreshPidMap();     // the client classifies enemies too (owners)
            // our player, its held weapon and its backpack all count as our player's sounds
            const uintptr_t playerObj = static_cast<uintptr_t>(DcManager::LookupObject(SID("player")));
            const uint32_t localPid = ProcessIdOf(playerObj);
            const uint32_t localWeaponPid = ProcessIdOf(net::engine::GetCharacterWeaponGuarded(playerObj));
            const uint32_t localBpPid = ProcessIdOf(NetLocalBackpackObj());
            auto pidIs = [](uint32_t pid, uint32_t a, uint32_t o) { return pid && (a == pid || o == pid); };
            if (g_clock - g_sfxSecStart >= 1.0f || g_clock < g_sfxSecStart) { g_sfxSecStart = g_clock; g_sfxLocalThisSec = g_sfxEnemyThisSec = 0; }
            CoopSfxEntry batch[kMaxSfxPerTick];
            int nb = 0;
            // host: the partner's copy, for the enemy distance filter (looked up once, only if an enemy sound needs it)
            bool havePartner = false, partnerLooked = false;
            Vector3 partner{};
            SfxReq c{};
            for (uint32_t i = 0; i < kSfxRing && g_sfx.Pop(c); ++i) {
                if (c.session != session) continue;
                // our player or an enemy: either handle counts
                const bool matchPlayer = pidIs(localPid, c.attachPid, c.ownerPid);
                const bool matchWeapon = !matchPlayer && pidIs(localWeaponPid, c.attachPid, c.ownerPid);
                const bool matchBag = !matchPlayer && !matchWeapon && pidIs(localBpPid, c.attachPid, c.ownerPid);
                const bool local = matchPlayer || matchWeapon || matchBag;
                StringId64 enemyNpc = 0;
                if (!local) {
                    enemyNpc = c.attachPid ? EnemyOfPid(c.attachPid, false) : 0;
                    if (!enemyNpc && c.ownerPid) enemyNpc = EnemyOfPid(c.ownerPid, false);
                }
                if (localPid && !local && !enemyNpc) g_otherSoundOwners.Reject(c.attachPid, c.ownerPid);
                // an enemy's sound goes out from its AI owner (host: its own, client: its client-owned ones)
                const bool ownEnemy = enemyNpc != 0 && coop::enemies::IsClientOwned(enemyNpc) != host;
                if (!(local || ownEnemy)) continue;                      // send candidates only
                if (!coop::IsOneShotAttachedSfx(c.flags60, c.mode, c.sound)) continue;
                float distSq = -1.0f;                                                  // -1: unknown, allowed
                if (!local) {
                    if (!partnerLooked) {
                        partnerLooked = true;
                        for (NetPlayer& p : NetPlayers::Remotes())
                            if (p.npcSid && ENTITY::DOES_EXIST(p.npcSid)) {
                                partner = LOCATOR::GET_TRANSFORM(p.npcSid).Position;
                                havePartner = std::isfinite(partner.x) && std::isfinite(partner.y) && std::isfinite(partner.z);
                                break;
                            }
                    }
                    if (havePartner) {
                        const Vector3 e = LOCATOR::GET_TRANSFORM(enemyNpc).Position;
                        const float dx = e.x - partner.x, dy = e.y - partner.y, dz = e.z - partner.z;
                        const float d2 = dx * dx + dy * dy + dz * dz;
                        if (std::isfinite(d2)) distSq = d2;
                    }
                    if (distSq > kMaxEnemySfxDist * kMaxEnemySfxDist) continue;
                }
                const StringId64 target = local ? 0 : enemyNpc;
                const uint64_t joint = (matchWeapon || matchBag) ? 0 : c.joint;   // a weapon / bag bone is not on the partner's copy
                if (SfxIsDup(target, c.sound, joint)) continue;
                if (nb >= kMaxSfxPerTick || !coop::ShouldSendCoopSfxSplit(host || ownEnemy, local, ownEnemy, g_sfxLocalThisSec, kMaxLocalSfxPerSec,
                        g_sfxEnemyThisSec, kMaxEnemySfxPerSec, distSq, kMaxEnemySfxDist * kMaxEnemySfxDist)) {
                    ++g_ss.skipCap;
                    continue;
                }
                batch[nb++] = CoopSfxEntry{ target, c.sound, joint, static_cast<uint8_t>(c.unk4 <= 255u ? c.unk4 : 255u) };
                ++(local ? g_sfxLocalThisSec : g_sfxEnemyThisSec);
                ++g_ss.sent;
            }
            for (int i = 0; i < nb; i += kCoopSfxPerEvent) SendSfxBatch(batch + i, (std::min)(nb - i, kCoopSfxPerEvent));

            // drain SoundInitAtPosition (exe+1DD7A00) world-position footsteps near our player's feet
            if (g_hkPosSfx && g_posSfx.Ready()) {
                const Vector3 mePos = LOCATOR::GET_TRANSFORM(SID("player")).Position;
                CoopSfxEntry pbatch[kMaxSfxPerTick];
                int pnb = 0;
                PosSfxReq r{};
                for (uint32_t i = 0; i < kPosSfxRing && g_posSfx.Pop(r); ++i) {
                    if (r.session != session) continue;
                    const uint32_t ownerPid = r.ownerPid, flags60 = r.flags60, unk4 = r.unk4;
                    const uint64_t sound = r.sound;
                    float pos[3]; memcpy(pos, r.pos, sizeof pos);
                    if (!coop::IsPosSfxNearPlayerFeet(ownerPid, localPid, pos[0], pos[1], pos[2], mePos.x, mePos.y, mePos.z)) continue;
                    if (!coop::IsOneShotPosSfx(flags60, sound)) continue;
                    if (SfxIsDup(0, sound, coop::kCoopSfxPosJoint)) continue;
                    if (pnb >= kMaxSfxPerTick || g_sfxLocalThisSec >= kMaxLocalSfxPerSec) { ++g_ss.skipCap; continue; }
                    pbatch[pnb++] = CoopSfxEntry{ 0, sound, coop::kCoopSfxPosJoint, static_cast<uint8_t>(unk4 <= 255u ? unk4 : 255u) };
                    ++g_sfxLocalThisSec;
                    ++g_ss.sent;
                }
                for (int i = 0; i < pnb; i += kCoopSfxPerEvent) SendSfxBatch(pbatch + i, (std::min)(pnb - i, kCoopSfxPerEvent));
            }
        }

        void TickSfxStats()
        {
            if (g_clock < g_ssNextLog) return;
            g_ssNextLog = g_clock + 60.0f;
            const auto full = g_fxFull.exchange(0, std::memory_order_relaxed) + g_posFull.exchange(0, std::memory_order_relaxed)
                + g_stepFull.exchange(0, std::memory_order_relaxed) + g_layerFull.exchange(0, std::memory_order_relaxed)
                + g_voxFull.exchange(0, std::memory_order_relaxed);
            const auto r = std::exchange(g_replay, {});
            const SfxSyncStats s = g_ss;
            g_ss = SfxSyncStats{};
            const int voxSent = std::exchange(g_voxSent, 0), voxPlayed = std::exchange(g_voxPlayed, 0);
            const int voxRecv = std::exchange(g_voxRecv, 0), voxBreath = std::exchange(g_voxBreath, 0);
            const int sent = s.sent + s.stepSent + s.animSent, recv = s.recv + s.stepRecv + s.animRecv;
            if (sent || recv || voxSent || voxRecv || full)
                TO1_LOG("[sound] last minute: sent %d sounds (%d footsteps) and %d voice lines, %u not sent (too many at once) | received %d sounds (%d footsteps): %d played, %u too far away to hear, %u from a body that is dead or not here, %u left out on purpose, %s unknown to the game, %s REFUSED within earshot, %u broken | received %d voice lines: %d played, %d breaths left to our own bodies, %d without a speaker here\n",
                    sent, s.stepSent, voxSent, static_cast<unsigned>(full + s.skipCap), recv, s.stepRecv, s.okH + s.stepOk + s.animOk, r.tooFar, r.missing + r.dead, r.onPurpose,
                    r.unknown.Text().c_str(), r.refused.Text().c_str(), r.position + r.invalid + r.noHook + r.guard, voxRecv, voxPlayed, voxBreath, voxRecv - voxPlayed - voxBreath);
        }

        // our footsteps -> NEVT_COOP_FOOTSTEP
        void TickFootsteps(bool connected, bool player)
        {
            const auto session = g_captureSession.load(std::memory_order_acquire);

            const uint32_t localPid = player ? LocalPlayerPid() : 0;
            StoreChanged(g_stepWantPid, g_hkStep && connected ? localPid : 0);
            if (!g_hkStep || !localPid || !connected) { g_step.Discard(); return; }
            if (!g_step.Ready()) return;
            const Vector3 me = LOCATOR::GET_TRANSFORM(SID("player")).Position;
            static float s_secStart = 0.0f;
            static int s_thisSec = 0;
            if (g_clock - s_secStart >= 1.0f || g_clock < s_secStart) { s_secStart = g_clock; s_thisSec = 0; }
            StepReq r{};
            for (uint32_t i = 0; i < kStepRing && g_step.Pop(r); ++i) {
                if (r.session != session) continue;
                CoopFootstepEvent e{};
                memcpy(e.surf, r.surf, sizeof e.surf);
                memcpy(e.desc, r.desc, sizeof e.desc);
                float pos[4]; memcpy(pos, r.pos, sizeof pos);
                e.hasDesc = r.hasDesc;
                e.unk4 = static_cast<uint8_t>(r.unk4 <= 255u ? r.unk4 : 255u);
                e.rel[0] = pos[0] - me.x; e.rel[1] = pos[1] - me.y; e.rel[2] = pos[2] - me.z; e.rel[3] = pos[3];
                if (!std::isfinite(e.rel[0]) || !std::isfinite(e.rel[1]) || !std::isfinite(e.rel[2]) || std::fabs(e.rel[0]) > 3.0f || std::fabs(e.rel[1]) > 3.0f || std::fabs(e.rel[2]) > 3.0f) continue;
                if (s_thisSec >= 20) continue;           // a runner steps ~4 times a second, two layers at most
                ++s_thisSec;
                net::session::SendEventRaw(NEVT_COOP_FOOTSTEP, &e, static_cast<uint8_t>(sizeof e));
                ++g_ss.stepSent;
            }
        }

        // our anim sound layers (and those of the enemies our AI owns) -> NEVT_COOP_ANIMSFX.
        // Also publishes the copies whose own layer sounds the hook skips.
        void SendAnimBatch(const CoopAnimSfxEntry* items, int n, uint8_t evt = NEVT_COOP_ANIMSFX)   // evt
        {
            if (n <= 0) return;
            CoopAnimSfxList l{};
            l.count = static_cast<uint8_t>(n);
            memcpy(l.items, items, sizeof(CoopAnimSfxEntry) * static_cast<size_t>(n));
            net::session::SendEventRaw(evt, &l, static_cast<uint8_t>(CoopAnimSfxWireSize(n)));
        }

        // game thread: object anim sounds (TickAnimSfx dropped every owner that is neither us nor an enemy). The
        // receiver needs an object it has under the same name: our bench for our bench objects (the table weapon / parts exist
        // only here, the tools' name has a per-PC "-%d"), else the interactable we used in the last 3 s (a drawer / safe /
        // locker / map table is a level object, same name on both PCs).
        uint64_t   g_wbBench = 0;
        uint32_t   g_wbOurPid[3] = {};
        uint64_t   g_lastUse[2] = {};
        float      g_lastUseAt[2] = {};
        void NoteInteractable()
        {
            static uint64_t nextPoll = 0;
            const auto nowMs = GetTickCount64();
            if (nowMs < nextPoll) return;
            nextPoll = nowMs + 100;
            const uint64_t ia = DC::Call<"get-best-nearby-interactable">();   // exe+ACAF60: the prompted interactable's proc+0xC0
            if (!ia || ia == ~0ull) return;
            if (ia != g_lastUse[0]) { g_lastUse[1] = g_lastUse[0]; g_lastUseAt[1] = g_lastUseAt[0]; g_lastUse[0] = ia; }
            g_lastUseAt[0] = g_clock;
        }
        uint64_t ObjSfxAnchor(uint32_t pid, uint64_t name)
        {
            if (!pid) return 0;
            if (g_wbBench) for (const uint32_t p : g_wbOurPid) if (p == pid) return g_wbBench;
            if (coop::world::IsMirroredObject(name)) return 0;   // the partner's clip on our object, not our use
            for (int i = 0; i < 2; ++i) if (name && name == g_lastUse[i] && g_clock - g_lastUseAt[i] < 3.0f) return name;
            return 0;
        }

        void TickAnimSfx(bool connected, bool host, bool player)
        {
            const bool on = g_hkLayer && connected && player;
            // One writer. Do not invalidate audio worker cache lines every frame
            // for the unused tail of the suppression lists.
            static int oldCopies = 0, oldEnemies = 0;
            int k = 0;
            // the copy's held weapon -- the sender's weapon layers already arrive (localWeaponPid), so the layers of the
            // copy's own weapon (npc-fire-weapon replays, the flamethrower) would double them
            auto publishCopy = [&k](StringId64 sid) {
                const uintptr_t obj = static_cast<uintptr_t>(DcManager::LookupObject(sid));
                StoreChanged(g_copyPid[k++], ProcessIdOf(obj));
                StoreChanged(g_copyPid[k++], ProcessIdOf(net::engine::GetCharacterWeaponGuarded(obj)));
            };
            if (on) {
                if (connected)
                    for (NetPlayer& p : NetPlayers::Remotes())
                        if (k + 2 <= kCopyPids && p.npcSid) publishCopy(p.npcSid);
                if (const StringId64 bc = connected ? coop::enemies::RemoteBuddyCopy() : 0; bc && k < kCopyPids)   // the partner's companion: its owner sends its steps
                    StoreChanged(g_copyPid[k++], ProcessIdOf(static_cast<uintptr_t>(DcManager::LookupObject(bc))));   // (not its weapon: those layers are not sent)
            }
            for (int i = k; i < oldCopies; ++i) g_copyPid[i].store(0, std::memory_order_relaxed);
            oldCopies = k;
            StoreChanged(g_layerCapture, on);
            const auto session = g_captureSession.load(std::memory_order_acquire);
            if (!on) {
                for (int i = 0; i < oldEnemies; ++i) g_remoteEnemyPid[i].store(0, std::memory_order_relaxed);
                oldEnemies = 0;
                g_layer.Discard();
                return;
            }
            if (connected) MaybeRefreshPidMap();
            {
                int m = 0;                                  // the enemies the other PC's AI owns (host: client-owned; client: the rest)
                if (connected)
                    for (const auto& [pid, npc] : g_pidToNpc)
                        if (m < kRemoteEnemyPids && coop::enemies::IsClientOwned(npc) == host) StoreChanged(g_remoteEnemyPid[m++], pid);
                for (int i = m; i < oldEnemies; ++i) g_remoteEnemyPid[i].store(0, std::memory_order_relaxed);
                oldEnemies = m;
            }
            // Keep ownership suppression and the prompted object history fresh even
            // when no sound plays.
            if (connected) NoteInteractable();
            if (!g_layer.Ready()) return;
            const uintptr_t playerObj = static_cast<uintptr_t>(DcManager::LookupObject(SID("player")));
            const uint32_t localPid = ProcessIdOf(playerObj);
            const uint32_t localWeaponPid = ProcessIdOf(net::engine::GetCharacterWeaponGuarded(playerObj));
            const uint32_t localBpPid = ProcessIdOf(NetLocalBackpackObj());
            // our AI companion's steps / foley, as an enemy's of ours. The partner's copy of it only takes poses: it walked silently
            const StringId64 buddy = connected ? coop::enemies::LocalBuddy() : 0;
            const uint32_t buddyPid = (buddy && ENTITY::DOES_EXIST(buddy)) ? ProcessIdOf(static_cast<uintptr_t>(DcManager::LookupObject(buddy))) : 0;
            const Vector3 me = LOCATOR::GET_TRANSFORM(SID("player")).Position;
            if (g_clock - g_sfxSecStart >= 1.0f || g_clock < g_sfxSecStart) { g_sfxSecStart = g_clock; g_sfxLocalThisSec = g_sfxEnemyThisSec = 0; }
            bool havePartner = false, partnerLooked = false;
            Vector3 partner{};
            constexpr int kMaxPerTick = 4 * kCoopAnimSfxPerEvent;
            CoopAnimSfxEntry batch[kMaxPerTick];
            int nb = 0;
            CoopAnimSfxEntry objBatch[2 * kCoopAnimSfxPerEvent];   // NEVT_COOP_OBJSFX
            int nob = 0;
            LayerReq r{};
            for (uint32_t i = 0; i < kLayerRing && g_layer.Pop(r); ++i) {
                if (r.session != session) continue;
                const uint32_t ownerPid = r.ownerPid, flags = r.flags;
                const uint8_t hasPos = r.hasPos;
                const uint64_t sound = r.sound, joint = r.joint, name = r.name;
                const float blend = r.blend;
                float pos[3], d[5];
                memcpy(pos, r.pos, sizeof pos);
                memcpy(d, r.d, sizeof d);
                const bool local = ownerPid && (ownerPid == localPid || ownerPid == localWeaponPid || ownerPid == localBpPid);
                StringId64 enemyNpc = 0;
                if (!local && connected) {                  // host: its enemies minus the client-owned; client: its client-owned
                    enemyNpc = EnemyOfPid(ownerPid, false);
                    if (enemyNpc && coop::enemies::IsClientOwned(enemyNpc) == host) enemyNpc = 0;
                    if (ownerPid && ownerPid == buddyPid) enemyNpc = buddy;
                }
                uint64_t objAnchor = 0;
                if (!local && !enemyNpc) {
                    objAnchor = ObjSfxAnchor(ownerPid, name);
                    if (!objAnchor) continue;
                }
                Vector3 root = me;
                if (objAnchor) root = LOCATOR::GET_TRANSFORM(objAnchor).Position;
                if (enemyNpc) {
                    root = LOCATOR::GET_TRANSFORM(enemyNpc).Position;
                    if (!partnerLooked) {
                        partnerLooked = true;
                        for (NetPlayer& p : NetPlayers::Remotes())
                            if (p.npcSid && ENTITY::DOES_EXIST(p.npcSid)) {
                                partner = LOCATOR::GET_TRANSFORM(p.npcSid).Position;
                                havePartner = std::isfinite(partner.x) && std::isfinite(partner.y) && std::isfinite(partner.z);
                                break;
                            }
                    }
                    if (havePartner) {
                        const float dx = root.x - partner.x, dy = root.y - partner.y, dz = root.z - partner.z;
                        if (dx * dx + dy * dy + dz * dz > kMaxEnemySfxDist * kMaxEnemySfxDist) continue;
                    }
                }
                CoopAnimSfxEntry e{};
                e.npc = objAnchor ? objAnchor : (enemyNpc && enemyNpc == buddy) ? kBuddyVoxNpc : enemyNpc;   // the object anchor (sent as NEVT_COOP_OBJSFX)
                e.sound = sound;
                e.rel[0] = pos[0] - root.x; e.rel[1] = pos[1] - root.y; e.rel[2] = pos[2] - root.z;
                if (!hasPos || !std::isfinite(e.rel[0]) || !std::isfinite(e.rel[1]) || !std::isfinite(e.rel[2])
                    || std::fabs(e.rel[0]) > 3.0f || std::fabs(e.rel[1]) > 3.0f || std::fabs(e.rel[2]) > 3.0f) {
                    e.rel[0] = e.rel[2] = 0.0f; e.rel[1] = 0.9f;   // no usable position: mid-body
                }
                e.blend = blend;
                memcpy(e.d, d, sizeof d);
                e.flags = static_cast<uint8_t>(flags <= 255u ? flags : 255u);
                if (SfxIsDup(e.npc, sound, joint)) continue;
                if (objAnchor) {                            // object sounds share our own budget
                    if (nob >= 2 * kCoopAnimSfxPerEvent || g_sfxLocalThisSec >= kMaxLocalSfxPerSec) { ++g_ss.skipCap; continue; }
                    ++g_sfxLocalThisSec;
                    ++g_ss.animSent;
                    objBatch[nob++] = e;
                    continue;
                }
                if (nb >= kMaxPerTick || (local ? g_sfxLocalThisSec >= kMaxLocalSfxPerSec : g_sfxEnemyThisSec >= kMaxEnemySfxPerSec)) { ++g_ss.skipCap; continue; }
                ++(local ? g_sfxLocalThisSec : g_sfxEnemyThisSec);
                ++g_ss.animSent;
                batch[nb++] = e;
            }
            for (int i = 0; i < nb; i += kCoopAnimSfxPerEvent) SendAnimBatch(batch + i, (std::min)(nb - i, kCoopAnimSfxPerEvent));
            for (int i = 0; i < nob; i += kCoopAnimSfxPerEvent) SendAnimBatch(objBatch + i, (std::min)(nob - i, kCoopAnimSfxPerEvent), NEVT_COOP_OBJSFX);
        }

        // ------------------------------------------------------------------ music
        uint64_t g_previousPlaylist = 0;
        uint64_t g_hostPlaylist = 0;       // host: last sent; joined player: the host's
        float    g_nextMusic = 0.0f, g_nextResend = 0.0f;
        int      g_applyTries = 0;
        float    g_applyBackoffUntil = 0.0f;

        uint64_t CurrentPlaylist()
        {
            // only in game: the music manager may not exist on the main menu
            if (!ENTITY::DOES_EXIST(SID("player"))) return 0;
            const uint64_t r = DC::Call<"get-current-music-playlist">();
            return (r == ~0ull) ? 0 : r;   // missing native must not send ~0ull as playlist SID
        }

        void TickMusicHost()
        {
            if (g_clock < g_nextMusic) return;
            g_nextMusic = g_clock + 0.5f;
            const uint64_t pl = CurrentPlaylist();
            if (!pl) return;
            if (pl != g_hostPlaylist || g_clock >= g_nextResend) {
                g_hostPlaylist = pl;
                g_nextResend = g_clock + 5.0f;                   // again now and then (late join, a lost event)
                CoopMusicEvent e{ pl };
                net::session::SendEvent(NEVT_COOP_MUSIC, e);
            }
        }

        void TickMusicGuest()
        {
            if (!g_hostPlaylist || g_clock < g_nextMusic || !coop::IsPlacedWithHost()) return;   // his fight music, never in our Hideout
            g_nextMusic = g_clock + 1.0f;
            const uint64_t cur = CurrentPlaylist();
            const bool oursJustChanged = cur != g_previousPlaylist;
            g_previousPlaylist = cur;
            if (!ENTITY::DOES_EXIST(SID("player")) || cur == g_hostPlaylist) { g_applyTries = 0; return; }
            if (IsNrMusicStinger(cur)) return;                  // our own script's stinger: let it finish
            if (g_clock < g_applyBackoffUntil) return;
            // our director just switched (both PCs' do on the same fight start): the host's new playlist is likely on the
            // way. Forcing its old one first restarted the music twice (client: 8 "playing the host's ... (ours was X)" lines
            // right before "the host plays X"). Wait one check; a real difference is fixed 1 s later.
            if (oursJustChanged && g_applyTries == 0) return;
            // our own music director may switch back: play the host's again, but do not keep
            // restarting it if it does not take (3 tries, then wait 15 s)
            if (++g_applyTries > 3) { g_applyTries = 0; g_applyBackoffUntil = g_clock + 15.0f; return; }
            AUDIO::PLAY_MUSIC_PLAYLIST(g_hostPlaylist);
            TO1_LOG("[sound] music switched to the host's %016llX (try %d)\n", static_cast<unsigned long long>(g_hostPlaylist), g_applyTries);
        }

        // ------------------------------------------------------------------ music intensity level, both ways
        // AudioCombatLevel_Update exe+31F0B0(lvl = &exe+3549D90) runs once per audio frame (only caller exe+2B4F00, rax unused
        // after it): lvl+0 = music level from the local tension's music state (exe+1065330: 2 -> 1, 4 -> 2, 3 -> 5, else 0),
        // lvl+4 = the same from exe+10658B0, lvl+0xC bit 0 = valid. The music director reads lvl+0 (exe+31EF90, from
        // exe+1BBD850) into music+0x8C and plays playlist 8 + level of the map's music settings (exe+10634F0) with its own fades
        // and transition stingers; exe+1A94B10 drives the combat mix from both fields. The joined PC's copies run no AI, so its
        // level stayed 0 and its director kept asking for explore music against the host's playlist (2-PC: "try 3", 15 s
        // backoff). Both PCs send their raw level; the hook writes max(own, partner) after the original. The raw value is sent,
        // so there is no echo.
        constexpr uintptr_t kRvaCombatLevel = 0x31F0B0;
        constexpr uint8_t kCombatLevelSig[15] = { 0x40,0x57,0x48,0x83,0xEC,0x20,0xF6,0x41,0x0C,0x01,0x48,0x8B,0xF9,0x74,0x79 };
        SafetyHookInline g_hkLevel;
        std::atomic<bool> g_levelReady{ false };
        std::atomic<uint32_t> g_levelRaw{ 0 };              // ours before the merge, coop::PackMusicLevels layout
        std::atomic<uint32_t> g_levelMerge{ 0 };            // the partner's (bit 16 = on); the game thread publishes

        // the audio frame's thread: no locks, no allocations, no logging; rax passed through (the original is void)
        uintptr_t __fastcall hk_CombatLevel(uintptr_t lvl)
        {
            while (!g_levelReady.load(std::memory_order_acquire)) _mm_pause();
            const uintptr_t ret = g_hkLevel.unsafe_call<uintptr_t>(lvl);
            int32_t v[4];
            if (!SafeRW(lvl, v, sizeof v, false) || !(v[3] & 1)) return ret;
            g_levelRaw.store(coop::PackMusicLevels(v[0], v[1]), std::memory_order_relaxed);
            const uint32_t m = g_levelMerge.load(std::memory_order_relaxed);
            if (m & coop::kMusicLevelValid) {
                int32_t w[2];
                coop::MergeMusicLevels(v[0], v[1], m, w);
                if (w[0] != v[0] || w[1] != v[1]) SafeRW(lvl, w, sizeof w, true);
            }
            return ret;
        }

        // ------------------------------------------------------------------ spotted stinger for the partner
        // Ai_PlaySpotPlayerStinger exe+6995C0(npc, target, force, flags*): an enemy just spotted its target. The 2D stinger
        // (SoundInit2D exe+1DD72C0, sound 0xDDED8477BB675322) needs the target's record from exe+696C60, which exists only for
        // player-type processes -- a partner copy being spotted is silent on BOTH PCs. The hook notes spots of a copy (target
        // vtbl+0x18 = its handle {proc, pid}, as the original reads it) unless the NPC has the no-stinger bit (exe+4EF540:
        // npc+0x2AED bit 4); the copy's player then hears play-spot-player-stinger. All 6 callers ignore rax; passed through.
        constexpr uintptr_t kRvaSpotStinger = 0x6995C0;
        constexpr uint8_t kSpotSig[16] = { 0x48,0x89,0x5C,0x24,0x18,0x55,0x56,0x57,0x41,0x54,0x41,0x55,0x41,0x56,0x41,0x57 };
        SafetyHookInline g_hkSpot;
        std::atomic<bool> g_spotReady{ false };
        std::atomic<uint32_t> g_spotPid{ 0 };               // ProcessId of the last copy spotted here
        std::atomic<uint32_t> g_spotCount{ 0 };             // +1 per spot of a copy
        std::atomic<uint32_t> g_spotLocalPid{ 0 };          // our player's ProcessId (the game thread publishes)
        std::atomic<uint32_t> g_spotLocalCount{ 0 };        // 1 per spot of OUR player here (native stinger)

        // the engine call alone, SEH-guarded (rule: no game pointer dereferenced in here)
        uintptr_t SpotTargetHandleGuarded(uintptr_t fn, uintptr_t target, uint64_t* out)
        {
            __try {
                return reinterpret_cast<uintptr_t(__fastcall*)(uintptr_t, uint64_t*)>(fn)(target, out);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }

        // the AI perception thread: no locks, no allocations, no logging
        uintptr_t __fastcall hk_SpotStinger(uintptr_t npc, uintptr_t target, uintptr_t force, uintptr_t flags)
        {
            while (!g_spotReady.load(std::memory_order_acquire)) _mm_pause();
            const uintptr_t ret = g_hkSpot.unsafe_call<uintptr_t>(npc, target, force, flags);
            if (!San(npc) || !San(target) || (Rd<uint8_t>(npc + 0x2AED) & 0x10)) return ret;
            const uintptr_t fn = Rd<uintptr_t>(Rd<uintptr_t>(target) + 0x18);
            alignas(16) uint64_t h[2] = {};
            const uintptr_t r = San(fn) ? SpotTargetHandleGuarded(fn, target, h) : 0;
            const uint32_t pid = San(r) ? Rd<uint32_t>(r + 8) : 0;
            if (pid && pid == g_spotLocalPid.load(std::memory_order_relaxed)) g_spotLocalCount.fetch_add(1, std::memory_order_release);
            if (pid && IsCopyPid(pid) && !coop::enemies::IsFollowerPtr(npc)) {   // a follower's spot belongs to its AI owner's world
                StoreChanged(g_spotPid, pid);
                g_spotCount.fetch_add(1, std::memory_order_release);
            }
            return ret;
        }

        // ------------------------------------------------------------------ NEVT_COOP_AUDIOSTATE (game thread)
        struct AudioStateRx { bool have = false; uint16_t seq = 0; uint8_t spotSeq = 0; uint32_t level = 0; float at = -100.0f; };
        AudioStateRx g_asRx[kMaxNetPlayers];
        uint16_t g_asSeq = 0;
        uint32_t g_asSentLevel = ~0u;
        float    g_asNextSend = 0.0f;
        uint32_t g_spotSeen = 0;
        uint32_t g_spotLocalSeen = 0;
        uint8_t  g_spotSeq = 0, g_spotSlot = 0xFF;
        float    g_spotLastPlay = -100.0f;

        MusicScope g_musicScope;
        SpotCooldown<kMaxNetPlayers> g_spotCooldown;

        void ResetMusic()
        {
            g_hostPlaylist = g_previousPlaylist = 0;
            g_nextMusic = g_nextResend = g_applyBackoffUntil = 0.f;
            g_applyTries = 0;
            g_spotCooldown = {};
            g_spotSlot = 0xFF;
        }

        void CheckMusicScope()
        {
            if (g_musicScope.Change(coop::enemies::EncounterEpoch(), coop::InNoReturnHub())) ResetMusic();
        }

        // Refresh at receive time as well as tick time. DropPeer and a fresh
        // Hello can run in one poll without an intervening disconnected tick.
        void CheckAudioRoute()
        {
            static uint64_t previous = 0;
            const uint64_t route = net::session::ConnectionGeneration();
            if (route == previous) return;
            previous = route;
            for (AudioStateRx& r : g_asRx) r = {};
            g_asSentLevel = ~0u;
            StoreChanged(g_levelMerge, 0);
            g_spotSeen = g_spotCount.load(std::memory_order_acquire);
            g_spotLastPlay = -100.f;
            ResetMusic();
        }

        // the native cooldown: exe+6995C0 adds 0x384 << 32 to a clock that runs 300 << 32 a second (exe+1BBD850 scales ticks by
        // 1 / (300 * 2^32)) = 3 s
        void PlaySpotStinger()
        {
            if (g_clock >= g_spotLastPlay && g_clock - g_spotLastPlay < 3.0f) return;
            g_spotLastPlay = g_clock;
            DC::Call<"play-spot-player-stinger">();       // exe+41D700: the same 2D sound, skipped when the stinger option (+0x25) is set
        }

        void TickAudioState(bool connected)
        {
            // followers now spot our player natively (their own stinger plays): no forwarded stinger on top for 3 s
            StoreChanged(g_spotLocalPid, LocalPlayerPid());
            if (const uint32_t ls = g_spotLocalCount.load(std::memory_order_acquire); ls != g_spotLocalSeen) { g_spotLocalSeen = ls; g_spotLastPlay = g_clock; }
            const uint32_t spots = g_spotCount.load(std::memory_order_acquire);
            bool spotNew = false;
            if (spots != g_spotSeen) {
                g_spotSeen = spots;
                const uint32_t pid = g_spotPid.load(std::memory_order_relaxed);
                if (connected) {
                    for (NetPlayer& p : NetPlayers::Remotes())
                        if (pid && p.npcSid && p.netSlot >= 0 && ProcessIdOf(static_cast<uintptr_t>(DcManager::LookupObject(p.npcSid))) == pid) {
                            if (!g_spotCooldown.Allow(static_cast<unsigned>(p.netSlot), g_clock)) break;
                            ++g_spotSeq;
                            g_spotSlot = static_cast<uint8_t>(p.netSlot);
                            spotNew = true;
                            break;
                        }
                }
            }
            int32_t m0 = 0, m1 = 0;
            bool any = false;
            if (connected)
                for (const AudioStateRx& r : g_asRx)
                    if (r.have && g_clock >= r.at && g_clock - r.at < 3.0f) {   // 3 s without an update: the partner's level is dropped
                        any = true;
                        m0 = (std::max)(m0, static_cast<int32_t>(r.level & 0xFFu));
                        m1 = (std::max)(m1, static_cast<int32_t>((r.level >> 8) & 0xFFu));
                    }
            StoreChanged(g_levelMerge, any ? coop::PackMusicLevels(m0, m1) : 0u);
            if (!ENTITY::DOES_EXIST(SID("player"))) g_levelRaw.store(0, std::memory_order_relaxed);   // menus / loading: no level
            if (!connected) return;
            const uint32_t raw = g_levelRaw.load(std::memory_order_relaxed) & 0xFFFFu;
            if (raw == g_asSentLevel && !spotNew && g_clock < g_asNextSend) return;
            g_asSentLevel = raw;
            g_asNextSend = g_clock + 1.0f;
            const CoopAudioStateEvent e{ ++g_asSeq, static_cast<uint8_t>(raw & 0xFFu), static_cast<uint8_t>(raw >> 8), g_spotSeq, g_spotSlot };
            net::session::SendEvent(NEVT_COOP_AUDIOSTATE, e);
        }
    }

    void InstallVoxHook()
    {
        static bool s_done = false;
        if (s_done) return;
        s_done = true;
        const bool exe = IsExe160();
        if (exe && SigAt(kRvaPlayVox, kPlayVoxSig, sizeof kPlayVoxSig)) {
            g_hkVox = safetyhook::create_inline(reinterpret_cast<void*>(g_base + kRvaPlayVox), reinterpret_cast<void*>(hk_PlayVox));
            g_playVoxReady.store(true, std::memory_order_release);
        }
        to1log::Hook("voice lines", static_cast<bool>(g_hkVox));
        // every build (sound sync while connected); returns at once when not syncing
        if (exe && SigAt(kRvaSoundInitAttached, kSfxSig, sizeof kSfxSig)) {
            g_hkSfx = safetyhook::create_inline(reinterpret_cast<void*>(g_base + kRvaSoundInitAttached), reinterpret_cast<void*>(hk_SoundInitAttached));
            g_sfxReady.store(true, std::memory_order_release);
        }
        to1log::Hook("attached sounds", static_cast<bool>(g_hkSfx));
        if (exe && SigAt(kRvaSoundInitAtPos, kPosSfxSig, sizeof kPosSfxSig)) {
            g_hkPosSfx = safetyhook::create_inline(reinterpret_cast<void*>(g_base + kRvaSoundInitAtPos), reinterpret_cast<void*>(hk_SoundInitAtPos));
            g_posSfxReady.store(true, std::memory_order_release);
        }
        to1log::Hook("sounds in the world", static_cast<bool>(g_hkPosSfx));
        if (exe && SigAt(kRvaFootstep, kFootstepSig, sizeof kFootstepSig)) {
            g_hkStep = safetyhook::create_inline(reinterpret_cast<void*>(g_base + kRvaFootstep), reinterpret_cast<void*>(hk_Footstep));
            g_stepReady.store(true, std::memory_order_release);
        }
        to1log::Hook("footsteps", static_cast<bool>(g_hkStep));
        if (exe && SigAt(kRvaAnimLayer, kAnimLayerSig, sizeof kAnimLayerSig)) {
            g_hkLayer = safetyhook::create_inline(reinterpret_cast<void*>(g_base + kRvaAnimLayer), reinterpret_cast<void*>(hk_AnimLayer));
            g_layerReady.store(true, std::memory_order_release);
        }
        to1log::Hook("animation sounds", static_cast<bool>(g_hkLayer));
        if (exe && SigAt(kRvaCombatLevel, kCombatLevelSig, sizeof kCombatLevelSig)) {
            g_hkLevel = safetyhook::create_inline(reinterpret_cast<void*>(g_base + kRvaCombatLevel), reinterpret_cast<void*>(hk_CombatLevel));
            g_levelReady.store(true, std::memory_order_release);
        }
        to1log::Hook("combat music", static_cast<bool>(g_hkLevel));
        if (exe && SigAt(kRvaSpotStinger, kSpotSig, sizeof kSpotSig)) {
            g_hkSpot = safetyhook::create_inline(reinterpret_cast<void*>(g_base + kRvaSpotStinger), reinterpret_cast<void*>(hk_SpotStinger));
            g_spotReady.store(true, std::memory_order_release);
        }
        to1log::Hook("spotted sound", static_cast<bool>(g_hkSpot));
    }

    void NotePartnerSpawn(uint64_t sid)
    {
        const auto obj = static_cast<uintptr_t>(DcManager::LookupObject(sid));
        g_spawningVoicePid.store(ProcessIdOf(obj), std::memory_order_release);
    }

    void Tick()
    {
        // co-op clock: real time (works paused / tabbed out like the rest)
        static uint64_t s_last = GetTickCount64();
        const uint64_t now = GetTickCount64();
        g_clock += static_cast<float>(now - s_last) / 1000.0f;
        s_last = now;

        CheckAudioRoute();
        const bool connected = net::session::IsRunning() && net::session::IsConnected();
        const bool host = connected && net::session::IsHost();
        if (connected) CheckMusicScope();
        // both PCs capture (each sends what its AI / player says)
        const auto before = g_captureSession.load(std::memory_order_relaxed);
        SetCapture(connected);
        if (before != g_captureSession.load(std::memory_order_relaxed)) {
            g_pidToNpc.clear();
            g_spawnVoices.count = 0;
            g_lastForcedRefresh = -1.f;
            g_otherSoundOwners.Clear();
            g_nextMap = 0.f;
            g_lastLine.clear();
            g_sfxDedup.clear();
            g_lastUse[0] = g_lastUse[1] = 0;
            g_sfxLocalThisSec = g_sfxEnemyThisSec = 0;
            g_sfxSecStart = g_clock;
        }
        TickSfx(connected, host);                           // sync (connected)
        const bool player = connected && ENTITY::DOES_EXIST(SID("player"));
        TickFootsteps(connected, player);
        TickAnimSfx(connected, host, player);
        if (g_spawningVoicePid.load(std::memory_order_relaxed))
            g_spawningVoicePid.store(0, std::memory_order_release); // regular copy list now published
        TickSfxStats();
        TickAudioState(connected);                          // music level + spotted stinger
        if (!connected) {
            VoxRequest discarded{};
            for (int i = 0; i < kRing && g_voices.Pop(discarded); ++i) {}
            return;
        }
        TickVox(host);
        if (host) TickMusicHost();
        else TickMusicGuest();
    }

    void OnMusic(uint8_t senderSlot, const uint8_t* data, uint8_t size)
    {
        if (!data || senderSlot != 0 || net::session::IsHost() || size < sizeof(CoopMusicEvent)) return;
        CheckAudioRoute();
        CheckMusicScope();
        CoopMusicEvent e;
        memcpy(&e, data, sizeof(e));
        // a stinger is played by our own scripts at our own moment: never forced (the host's playlist stays)
        if (e.playlist && e.playlist != ~0ull && e.playlist != g_hostPlaylist && !IsNrMusicStinger(e.playlist)) {
            g_hostPlaylist = e.playlist;
            g_applyTries = 0;
            g_applyBackoffUntil = 0.0f;
            g_nextMusic = 0.0f;                                 // check right away
        }
    }

    uint64_t LocalVoice()
    {
        const uintptr_t obj = static_cast<uintptr_t>(DcManager::LookupObject(SID("player")));
        if (!San(obj)) return 0;
        const uint32_t pid = ProcessIdOf(obj);
        const uintptr_t ctrl = pid ? VoxCtrlOfGuarded(obj) : 0;
        if (!San(ctrl) || Rd<uint32_t>(ctrl + 0x58) != pid) return 0;
        const auto voice = Rd<uint64_t>(ctrl + 0x660);
        return voice == ~0ull ? 0 : voice;
    }

    bool PlayPartnerWarning(uint8_t senderSlot, uint64_t line, uint64_t voice)
    {
        if (!line || !voice || senderSlot >= kMaxNetPlayers || !net::session::IsConnected()
            || static_cast<int>(senderSlot) == net::session::MySlot()) return false;
        const StringId64 target = NetPlayers::BySlot(senderSlot).npcSid;
        if (!target || !ENTITY::DOES_EXIST(target) || DC::Call<"character-is-dead?">(target) != 0
            || DC::Call<"is-speaking?">(target) != 0 || !SetCopyVoice(target, voice)) return false;
        AUDIO::PLAY_VOICE_LINE(target, line);
        return true; // requested; the engine can still decline a take
    }

    void OnVox(uint8_t senderSlot, const uint8_t* data, uint8_t size)
    {
        if (!data || senderSlot >= kMaxNetPlayers || size < sizeof(CoopVoxEvent)) return;
        CoopVoxEvent e;
        memcpy(&e, data, sizeof(e));
        if (!e.line) return;
        ++g_voxRecv;
        // an enemy's line only from its AI owner; npc 0 = the sender's player, said by its copy here
        const bool buddy = e.npc == kBuddyVoxNpc;            // the sender's AI companion -> our copy of it
        if (e.npc && !buddy && !coop::IsFromEnemyAiOwner(net::session::IsHost(), senderSlot, coop::enemies::IsClientOwned(e.npc))) return;
        const StringId64 target = buddy ? coop::enemies::RemoteBuddyCopy() : e.npc ? e.npc : NetPlayers::BySlot(senderSlot).npcSid;
        if (!target || !ENTITY::DOES_EXIST(target)) return;
        if (DC::Call<"character-is-dead?">(target) != 0) return;
        if ((!e.npc || buddy) && !SetCopyVoice(target, e.voice)) return;   // else no recording of the line matches the copy's voice
        if (e.npc && !buddy && BreathIsOurs(target, e.voice)) { ++g_voxBreath; return; }   // ~90 % of the enemy lines sent
        if (!g_copyPlayBusy.test_and_set(std::memory_order_acquire)) {   // hk_PlayVox knows this one as the owner's
            g_enemyVox.Ask(ProcessIdOf(static_cast<uintptr_t>(DcManager::LookupObject(target))), e.line, GetTickCount64(), g_captureSession.load(std::memory_order_acquire));
            g_copyPlayBusy.clear(std::memory_order_release);
        }
        AUDIO::PLAY_VOICE_LINE(target, e.line);
        ++g_voxPlayed;
    }

    void OnSfx(uint8_t senderSlot, const uint8_t* data, uint8_t size)
    {
        if (!data || size < 1 || senderSlot >= kMaxNetPlayers) return;
        const int n = data[0];
        if (n < 1 || n > kCoopSfxPerEvent || size < CoopSfxListWireSize(n)) return;
        const bool imHost = net::session::IsHost();
        const StringId64 puppet = NetPlayers::BySlot(senderSlot).npcSid;   // the sender's character here
        for (int i = 0; i < n; ++i) {
            CoopSfxEntry e;
            memcpy(&e, data + 1 + sizeof(CoopSfxEntry) * static_cast<size_t>(i), sizeof e);
            ++g_ss.recv;
            if (!e.sound) { ++g_replay.invalid; continue; }
            // while the copy replays the partner's anim lists it already plays their clip sounds itself
            if (!e.npc && !coop::ShouldPlayRemoteLocalSfx(e.joint, NetSlotReplayedRecently(senderSlot, 500))) { ++g_replay.onPurpose; continue; }
            StringId64 target = e.npc;
            if (!target) target = puppet;                  // the sender's own sound
            else if (!coop::IsFromEnemyAiOwner(imHost, senderSlot, coop::enemies::IsClientOwned(e.npc))) { ++g_replay.onPurpose; continue; }   // from its AI owner (was host only)
            if (!target || !ENTITY::DOES_EXIST(target)) { ++g_replay.missing; continue; }
            if (DC::Call<"character-is-dead?">(target) != 0) { ++g_replay.dead; continue; }
            // replay partner world-pos footsteps (kCoopSfxPosJoint) AND anim-effect foot/body sounds
            // (unk4 == 4) in 3D world space at the partner puppet's feet with owner=0 via play-sound-at-bound-frame
            // (exe+1EED340) so c-lev-1 buddy sound attenuation / rig-joint mismatch never silences footsteps.
            if (e.unk4) { g_unk4Val = e.unk4; g_unk4Tid.store(GetCurrentThreadId(), std::memory_order_relaxed); }
            uint64_t h = 0;
            if (coop::ShouldReplaySfxAtWorldPos(e.npc, e.joint, e.unk4)) {
                const Transform pt = LOCATOR::GET_TRANSFORM(target);
                if (std::isfinite(pt.Position.x) && std::isfinite(pt.Position.y) && std::isfinite(pt.Position.z)) {
                    g_replayingPosTid.store(GetCurrentThreadId(), std::memory_order_relaxed);
                    h = DC::Call<"play-sound-at-bound-frame">(e.sound,
                        MEMORY::ALLOC_BOUND_FRAME(Vector3{ pt.Position.x, pt.Position.y + 0.05f, pt.Position.z }, pt.Rotation),
                        0ull, 0ull);
                    g_replayingPosTid.store(0, std::memory_order_relaxed);
                }
            }
            if (h == 0 || h == ~0ull) {
                const uint64_t j = (e.joint == coop::kCoopSfxPosJoint) ? 0ull : e.joint;
                h = j
                    ? DC::Call<"play-sound-at-joint">(e.sound, target, j, 0ull, 0ull)
                    : DC::Call<"play-sound-attached">(e.sound, target, 0ull, 0ull, 0ull);
                if (j && (h == 0 || h == ~0ull)) {
                    h = DC::Call<"play-sound-attached">(e.sound, target, 0ull, 0ull, 0ull);
                }
            }
            g_unk4Tid.store(0, std::memory_order_relaxed);
            if (h != 0 && h != ~0ull) ++g_ss.okH;
            else NoteNoSound(e.sound, LOCATOR::GET_TRANSFORM(target).Position);
        }
    }

    void OnFootstep(uint8_t senderSlot, const uint8_t* data, uint8_t size)
    {
        if (!data || size < sizeof(CoopFootstepEvent) || senderSlot >= kMaxNetPlayers) return;
        CoopFootstepEvent e;
        memcpy(&e, data, sizeof e);
        ++g_ss.stepRecv;
        const StringId64 puppet = NetPlayers::BySlot(senderSlot).npcSid;   // the sender's character here
        if (!puppet || !ENTITY::DOES_EXIST(puppet)) { ++g_replay.missing; return; }
        if (!std::isfinite(e.rel[0]) || !std::isfinite(e.rel[1]) || !std::isfinite(e.rel[2]) || std::fabs(e.rel[0]) > 3.0f || std::fabs(e.rel[1]) > 3.0f || std::fabs(e.rel[2]) > 3.0f) { ++g_replay.position; return; }
        const Vector3 root = LOCATOR::GET_TRANSFORM(puppet).Position;
        if (!std::isfinite(root.x) || !std::isfinite(root.y) || !std::isfinite(root.z)) { ++g_replay.position; return; }
        const bool ok = PlayFootstepAt(e, Vector3{ root.x + e.rel[0], root.y + e.rel[1], root.z + e.rel[2] });
        if (ok) ++g_ss.stepOk;
    }

    void OnAnimSfx(uint8_t senderSlot, const uint8_t* data, uint8_t size)
    {
        if (!data || size < 1 || senderSlot >= kMaxNetPlayers) return;
        const int n = data[0];
        if (n < 1 || n > kCoopAnimSfxPerEvent || size < CoopAnimSfxWireSize(n)) return;
        const bool imHost = net::session::IsHost();
        const StringId64 puppet = NetPlayers::BySlot(senderSlot).npcSid;   // the sender's character here
        for (int i = 0; i < n; ++i) {
            CoopAnimSfxEntry e;
            memcpy(&e, data + 1 + sizeof(CoopAnimSfxEntry) * static_cast<size_t>(i), sizeof e);
            ++g_ss.animRecv;
            if (!e.sound) { ++g_replay.invalid; continue; }
            // an enemy's sound comes from its AI owner: the host for its own, the client for a client-owned one
            const bool buddy = e.npc == kBuddyVoxNpc;       // the sender's AI companion -> our copy of it (an unpatched drops it)
            if (e.npc && !buddy && !coop::IsFromEnemyAiOwner(imHost, senderSlot, coop::enemies::IsClientOwned(e.npc))) { ++g_replay.onPurpose; continue; }
            const StringId64 target = buddy ? coop::enemies::RemoteBuddyCopy() : e.npc ? e.npc : puppet;
            if (!target || !ENTITY::DOES_EXIST(target)) { ++g_replay.missing; continue; }
            if (DC::Call<"character-is-dead?">(target) != 0) { ++g_replay.dead; continue; }
            if (!std::isfinite(e.rel[0]) || !std::isfinite(e.rel[1]) || !std::isfinite(e.rel[2]) || std::fabs(e.rel[0]) > 3.0f || std::fabs(e.rel[1]) > 3.0f || std::fabs(e.rel[2]) > 3.0f) { ++g_replay.position; continue; }
            const Vector3 root = LOCATOR::GET_TRANSFORM(target).Position;
            if (!std::isfinite(root.x) || !std::isfinite(root.y) || !std::isfinite(root.z)) { ++g_replay.position; continue; }
            SanitizeAnimSfx(e);
            const bool ok = PlayAnimLayerAt(e, Vector3{ root.x + e.rel[0], root.y + e.rel[1], root.z + e.rel[2] });
            if (ok) ++g_ss.animOk;
        }
    }

    // the partner's object anim sounds (its bench objects; the drawer / safe / locker / map table it used) at OUR
    // object of the same name, world position, no owner (the lesson). Its object does not animate here, so no double --
    // except a door the door sync just opened here, which plays its own sound.
    void OnObjSfx(uint8_t senderSlot, const uint8_t* data, uint8_t size)
    {
        if (!data || size < 1 || senderSlot >= kMaxNetPlayers) return;
        const int n = data[0];
        if (n < 1 || n > kCoopAnimSfxPerEvent || size < CoopAnimSfxWireSize(n)) return;
        for (int i = 0; i < n; ++i) {
            CoopAnimSfxEntry e;
            memcpy(&e, data + 1 + sizeof(CoopAnimSfxEntry) * static_cast<size_t>(i), sizeof e);
            ++g_ss.animRecv;
            if (!e.sound) { ++g_replay.invalid; continue; }
            if (!e.npc || !ENTITY::DOES_EXIST(e.npc)) { ++g_replay.missing; continue; }
            if (coop::world::IsRecentRemoteDoor(e.npc) || coop::world::IsMirroredObject(e.npc)) { ++g_replay.onPurpose; continue; }   // the clip plays here too, its sounds with it
            if (!std::isfinite(e.rel[0]) || !std::isfinite(e.rel[1]) || !std::isfinite(e.rel[2]) || std::fabs(e.rel[0]) > 3.0f || std::fabs(e.rel[1]) > 3.0f || std::fabs(e.rel[2]) > 3.0f) { ++g_replay.position; continue; }
            const Vector3 root = LOCATOR::GET_TRANSFORM(e.npc).Position;
            if (!std::isfinite(root.x) || !std::isfinite(root.y) || !std::isfinite(root.z)) { ++g_replay.position; continue; }
            SanitizeAnimSfx(e);
            const bool ok = PlayAnimLayerAt(e, Vector3{ root.x + e.rel[0], root.y + e.rel[1], root.z + e.rel[2] });
            if (ok) ++g_ss.animOk;
        }
    }

    // the partner's own music level (merged into ours by hk_CombatLevel) and its AI spotting our player's copy
    void OnAudioState(uint8_t senderSlot, const uint8_t* data, uint8_t size)
    {
        if (!data || senderSlot >= kMaxNetPlayers || size < sizeof(CoopAudioStateEvent)) return;
        CheckAudioRoute();
        CoopAudioStateEvent e;
        memcpy(&e, data, sizeof e);
        AudioStateRx& r = g_asRx[senderSlot];
        if (r.have && !coop::StatusSeqNewer(e.seq, r.seq)) return;    // a late resend (events are reliable, not ordered)
        const uint32_t level = coop::PackMusicLevels(e.level0, e.level1) & 0xFFFFu;
        const bool spot = r.have && e.spotSeq != r.spotSeq && static_cast<int>(e.spotSlot) == net::session::MySlot();
        r.have = true;
        r.seq = e.seq;
        r.spotSeq = e.spotSeq;
        r.level = level;
        r.at = g_clock;
        if (spot) PlaySpotStinger();
    }

    void SetWorkbenchObjects(uint64_t bench, const uint64_t ours[3], const uint64_t mirror[3])
    {
        auto pidOf = [](uint64_t sid) {
            return (sid && ENTITY::DOES_EXIST(sid)) ? ProcessIdOf(static_cast<uintptr_t>(DcManager::LookupObject(sid))) : 0u;
        };
        g_wbBench = bench;
        for (int i = 0; i < 3; ++i) {
            g_wbOurPid[i] = bench ? pidOf(ours[i]) : 0u;
            StoreChanged(g_wbMirrorPid[i], pidOf(mirror[i]));
        }
    }

    void Reset()
    {
        g_spawningVoicePid.store(0, std::memory_order_release);
        SetCapture(false);
        StoreChanged(g_sfxCapture, false);
        StoreChanged(g_layerCapture, false);
        StoreChanged(g_stepWantPid, 0);
        g_sfx.Discard(); g_posSfx.Discard(); g_step.Discard(); g_layer.Discard(); g_voices.Discard();
        g_pidToNpc.clear(); g_nextMap = 0.0f;
        g_spawnVoices.count = 0; g_lastForcedRefresh = -1.f;
        g_otherSoundOwners.Clear();
        g_lastUse[0] = g_lastUse[1] = 0;
        g_sfxLocalThisSec = g_sfxEnemyThisSec = 0;
        ResetMusic();
        g_musicScope = {};
        g_lastLine.clear();
        g_sfxDedup.clear();
        for (AudioStateRx& r : g_asRx) r = AudioStateRx{};
        StoreChanged(g_levelMerge, 0);
        g_asSentLevel = ~0u;
    }
}
