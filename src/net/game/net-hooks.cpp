// Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
#include "coop/enemysync.hpp"
#include "coop/coop.hpp"
#include "coop/worldsync.hpp"
#include "coop/aggro-logic.hpp"         // IsPlayerOnlyNpcFireWeapon
#include "coop/victim-hold-logic.hpp"   // RootHold
#include "coop/downed.hpp"
#include "net-hooks.hpp"
#include "net-player.hpp"
#include "net-engine.hpp"
#include "net-session.hpp"
#include "net-replication.hpp"
#include "net-patches.hpp"
#include "net-debug.hpp"
#include <intrin.h>
#include <mutex>
#include "anim.hpp"                     // NetStepRemoteRoot
#include "sid/sidbase.hpp"
#include "safe-mem.hpp"
#include "worker-actor.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>

namespace net::hooks {


    // The pinned SafetyHook patches the entry before create_inline returns. Each
    // trampoline is published once and is never unmapped on session teardown.
    static std::atomic<bool> g_mpHooksActive{false};
    template<auto& Hook, auto Callback, bool Permanent> struct HookEntry;
    template<auto& Hook, bool Permanent, typename R, typename... Args, R (*Callback)(Args...)>
    struct HookEntry<Hook, Callback, Permanent> {
        static inline std::atomic<bool> ready{false};
        static R Invoke(Args... args) {
            while (!ready.load(std::memory_order_acquire)) YieldProcessor();
            if constexpr (!Permanent) {
                if (!g_mpHooksActive.load(std::memory_order_acquire))
                    return Hook.template original<decltype(Callback)>()(args...);
            }
            return Callback(args...);
        }
    };
    template<auto& Hook, auto Callback, bool Permanent = false>
    static void InstallInline(uintptr_t address)
    {
        if (Hook) return;
        using Entry = HookEntry<Hook, Callback, Permanent>;
        Hook = safetyhook::create_inline(reinterpret_cast<void*>(address), reinterpret_cast<void*>(&Entry::Invoke));
        if (Hook) Entry::ready.store(true, std::memory_order_release);
    }

    static float Length3(const float* v)
    {
        return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    }

    static NetPlayer* RemoteByPtr(uintptr_t v)
    {
        if (!v || v < 0x10000) return nullptr;
        NetPlayer* p = NetPlayers::FromEnginePtr(v);
        return (p && !p->IsLocal()) ? p : nullptr;
    }

    static uintptr_t AttackerFromAttackInfo(uintptr_t attackInfo)
    {
        const uintptr_t handle = Rd<uintptr_t>(attackInfo + 8);
        const uintptr_t cand = handle ? Rd<uintptr_t>(handle + 8) : 0;
        uint32_t candPid = 0, infoPid = 0;   // both reads must succeed: two faults must not compare equal
        if (cand && SafeRW(cand + 148, &candPid, 4, false) && SafeRW(attackInfo + 16, &infoPid, 4, false)
            && candPid == infoPid)
            return cand;
        return 0;
    }

    // hk_Shot (OnFire exe+1182940) runs before the shot's bullet is built (OnFire -> vt+0xC68 Weapon_Fire exe+1183570
    // -> vt+0xC70 Weapon_EmitProjectile exe+118CEF0, now or later in the same weapon update), so our NEVT_FIRE_SHOT waits here
    // for its ray (hk_ShotRay). Weapon-update thread(s) + FlushPendingShot on the main tick.
    // Copy the full record under lock. Never send or invoke the game while locked.
    static std::mutex g_shotLock;
    struct ShotScope {
        uint64_t session = net::session::ConnectionGeneration();
        uint32_t epoch = coop::enemies::EncounterEpoch();
        bool Current() const {
            return session == net::session::ConnectionGeneration() && epoch == coop::enemies::EncounterEpoch();
        }
    };
    static WorkerActor g_localActor, g_remoteActor[kMaxNetPlayers], g_remoteGun[kMaxNetPlayers];
    static std::atomic<uint64_t> g_localGunId{0};
    static std::atomic<bool> g_remoteGuard[kMaxNetPlayers];
    static int WorkerSlot(uintptr_t actor, uintptr_t gun = 0)
    {
        for (int i = 0; i < kMaxNetPlayers; ++i)
            if (g_remoteActor[i].Matches(actor)) return i;
        if (gun) for (int i = 0; i < kMaxNetPlayers; ++i)
            if (g_remoteGun[i].Matches(gun)) return i;
        return -1;
    }
    struct Launch { ShotScope scope{0, 0}; uint64_t ms = 0; float vel[3]{}; };
    static Launch g_launch[kMaxNetPlayers];   // protected by g_shotLock
    static ShotScope g_pendingScope{0, 0};
    static SafetyHookMid g_hkShotRay;
    static FireShotEvent g_shotPend{};
    static uint64_t g_shotPendMs = 0;
    static std::atomic<bool> g_shotPendSet{ false };
    struct ShotRayRx { ShotScope scope{0, 0}; float o[3]; float d[3]; std::atomic<uint64_t> ms{ 0 }; };   // ms 0 = none armed
    static ShotRayRx g_shotRayArm[kMaxNetPlayers];
    static void ParkShot(const FireShotEvent& e)
    {
        FireShotEvent previous{};
        bool send;
        {
            std::lock_guard lock(g_shotLock);
            if (!g_mpHooksActive.load(std::memory_order_acquire) || !net::session::IsConnected()) return;
            const uint64_t now = GetTickCount64();
            send = g_shotPendSet.load() && now - g_shotPendMs < 500 && g_pendingScope.Current();
            if (send) previous = g_shotPend;
            g_shotPend = e;
            g_pendingScope = ShotScope{};
            g_shotPendMs = now;
            g_shotPendSet.store(true, std::memory_order_release);
        }
        if (send) net::session::SendEvent(NEVT_FIRE_SHOT, previous);
    }

    static SafetyHookMid g_hkShot;
    static void hk_Shot(SafetyHookContext& ctx)
    {
        if (!g_mpHooksActive.load(std::memory_order_acquire)) return;
        uintptr_t weapon = ctx.rdi;
        uintptr_t fireArgs = ctx.r14;
        if (!weapon || !fireArgs || !net::session::IsConnected()) return;

        const uint32_t localId = g_localActor.pid.load(std::memory_order_acquire);   // not read back from the address of the last tick
        uint32_t shooterId{};
        if (!localId || !SafeRW(fireArgs + 0x48, &shooterId, 4, false)) return;
        if (shooterId != localId) {
            // Not our shot. On the co-op host it may be an enemy firing: the partner's copy of
            // that enemy fires too (coop::enemies maps the shooter to the enemy's name).
            coop::enemies::NoteShot(shooterId);
            return;   // (a remote puppet re-firing is not an enemy and maps to nothing)
        }

        // a flamethrower fires every frame and the partner's copy must not replay it (exe+117EFA2): nothing on the
        // wire. Its damage still reaches the partner through enemy health sync (with hit reactions there).
        if (const uint64_t held = g_localGunId.load(std::memory_order_acquire); coop::IsPlayerOnlyNpcFireWeapon(held)) {
            static std::atomic<uint64_t> s_logged{0};
            if (s_logged.exchange(held) != held) {
                TO1_LOG("[combat] shots of weapon %016llX are not sent one by one (flamethrower)\n", static_cast<unsigned long long>(held));
            }
            return;
        }

        FireShotEvent evt{ 0 };
        // hk_ShotRay overwrites ori / org with the shot's exact ray (FireShotSetRay).
        if (!SafeRW(weapon + 0xF10, evt.ori, sizeof(evt.ori), false)) return;
        if (!SafeRW(weapon + 0xF20, evt.org, sizeof(evt.org), false)) return;

        if (Rd<uint8_t>(weapon + 0xF30)) {
            float launchVel[4];
            if (!SafeRW(weapon + 0xF40, launchVel, sizeof(launchVel), false)) return;
            if (std::isfinite(launchVel[0]) && std::isfinite(launchVel[1]) &&
                std::isfinite(launchVel[2]))
                memcpy(evt.launchVel, launchVel, sizeof(evt.launchVel));
        }

        if (g_hkShotRay) { ParkShot(evt); return; }   // sent by hk_ShotRay with its ray
        net::session::SendEvent(NEVT_FIRE_SHOT, evt);
    }

    // Weapon_EmitProjectile exe+118CEF0 just asked the weapon for the shot ray (118D068 call [rax+0C50h]; vt+0xC50 =
    // exe+117E2A0: origin, spread direction, aim direction) and builds the bullet (exe+11823B0 -> ProjectileBulletInstant) or the
    // arrow from them. rsi = holder, r14 = weapon, rbp+0x2C0 origin, rbp+0x2B0 spread dir (the bullet's / arrow's), rbp+0x2F0 aim
    // dir (all xyzw). Our player: the parked NEVT_FIRE_SHOT goes out with this ray. The partner's copy: its NPC aim is replaced by
    // the ray its player fired, so tracers, impacts (exe+11A7D00 runs before the friendly check in BulletHit), decals, blood,
    // glass and arrows land where they did there. Any thread; rax untouched.
    static void hk_ShotRay(SafetyHookContext& ctx)
    {
        if (!g_mpHooksActive.load(std::memory_order_acquire)) return;
        if (!net::session::IsConnected()) return;
        const uintptr_t holder = ctx.rsi;
        const auto origin = ctx.rbp + 0x2C0, spread = ctx.rbp + 0x2B0, aim = ctx.rbp + 0x2F0;
        if (g_localActor.Matches(holder)) {
            FireShotEvent evt{};
            {
                std::lock_guard lock(g_shotLock);
                if (!g_shotPendSet.exchange(false) || !g_pendingScope.Current() || GetTickCount64() - g_shotPendMs >= 1000) return;
                evt = g_shotPend;
            }
            float o[3], d[3];
            if (SafeRW(origin, o, sizeof o, false) && SafeRW(spread, d, sizeof d, false))
                FireShotSetRay(evt, o, d);
            if (!FireShotGetRay(evt, o, d)) { evt.org[3] = 0.0f; }   // not finite: no ray, the copy aims itself
            net::session::SendEvent(NEVT_FIRE_SHOT, evt);
            return;
        }
        const int slot = WorkerSlot(holder, ctx.r14);
        if (slot < 0) return;
        ShotRayRx& r = g_shotRayArm[slot];
        float o[3], d[3], current[3];
        {
            std::lock_guard lock(g_shotLock);
            const uint64_t at = r.ms.exchange(0);
            if (!at || GetTickCount64() - at > 1000 || !r.scope.Current()) return;
            memcpy(o, r.o, sizeof o);
            memcpy(d, r.d, sizeof d);
        }
        if (!SafeRW(origin, current, sizeof current, false)) return;
        const bool useOrigin = FireShotUseRayOrigin(o, current);
        if (!SafeRW(spread, d, sizeof d, true) || !SafeRW(aim, d, sizeof d, true)) return;
        if (useOrigin && !SafeRW(origin, o, sizeof o, true)) return;
    }

    void ClearPendingShot(int netSlot)
    {
        if (netSlot < 0 || netSlot >= kMaxNetPlayers) return;
        g_remoteGuard[netSlot].store(false, std::memory_order_relaxed);
        g_remoteActor[netSlot].Publish(0);
        g_remoteGun[netSlot].Publish(0);
        std::lock_guard lock(g_shotLock);
        g_launch[netSlot] = {};
        g_shotRayArm[netSlot].ms.store(0, std::memory_order_release);
    }

    void ArmShotRay(int netSlot, const FireShotEvent& e)
    {
        if (netSlot < 0 || netSlot >= kMaxNetPlayers) return;
        // Snapshot the fallback weapon only when replaying a shot, outside the lock.
        const auto actor = NetPlayers::BySlot(netSlot).Ptr();
        g_remoteActor[netSlot].Publish(actor);
        g_remoteGun[netSlot].Publish(net::engine::GetHeldFirearm(actor));
        ShotRayRx& r = g_shotRayArm[netSlot];
        float o[3], d[3];
        std::lock_guard lock(g_shotLock);
        r.scope = ShotScope{};
        auto& launch = g_launch[netSlot];
        launch = {};   // an uncharged shot supersedes any unconsumed latch
        const auto speed = Length3(e.launchVel);
        if (speed > 0.0f && speed <= 1.0e4f) {                 // an arrow flies at about 100 m/s
            launch.scope = r.scope;
            launch.ms = GetTickCount64();
            memcpy(launch.vel, e.launchVel, sizeof launch.vel);
        }
        r.ms.store(0, std::memory_order_release);
        if (!g_hkShotRay || !FireShotGetRay(e, o, d)) return;      // older sender / blocked shot: the copy aims itself
        for (int i = 0; i < 3; ++i) { r.o[i] = o[i]; r.d[i] = d[i]; }
        r.ms.store(GetTickCount64(), std::memory_order_release);
    }

    void FlushPendingShot()
    {
        const auto local = NetPlayers::LocalPtr();
        g_localGunId.store(net::engine::GetPlayerWeaponId(local), std::memory_order_release);
        g_localActor.Publish(local);
        for (int i = 0; i < kMaxNetPlayers; ++i) {
            const auto& p = NetPlayers::BySlot(i);
            const auto copy = p.active && !p.IsLocal() ? p.Ptr() : 0;
            g_remoteGuard[i].store(copy != 0, std::memory_order_relaxed);
            g_remoteActor[i].Publish(copy);
        }
        if (!g_shotPendSet.load(std::memory_order_acquire)) return;
        uint64_t age;
        FireShotEvent evt{};
        {
            std::lock_guard lock(g_shotLock);
            age = GetTickCount64() - g_shotPendMs;
            if (age < 100 || !g_shotPendSet.exchange(false)) return;
            if (age >= 1000 || !g_pendingScope.Current()) return;
            evt = g_shotPend;
        }
        net::session::SendEvent(NEVT_FIRE_SHOT, evt);
    }

    // ProcessWeapon aim frame (exe+117EE70) for a holder that is not the Player. Its player argument (r8 -> rsi)
    // is CastToPlayer(owner) (exe+DA5C20), 0 for an NPC, and exe+117EFA2 reads [player+0x2F88] (the aim camera) unchecked:
    // the crash when a co-op copy fires the flamethrower (continuous-fire Update exe+11913B0, Stop exe+11900F0 ->
    // pilot fx exe+118A970, pilot update exe+1192190 all land here). With player 0, rsi now points so that [rsi+0x2F88] is
    // a stub camera whose aim point (vtable +0xD0) is 4.4 m along the weapon's own muzzle +Z (vtable +0xC58, the frame the
    // game itself puts an NPC's flame stream on); a failed read returns 0 = the game's own default (4.4 m ahead of the
    // render camera). rsi is not read again before the epilogue restores it. Worker threads: no locks / alloc / logging.
    namespace {
        struct NoAimCamera { void* const* vtbl; alignas(16) float target[4]; };
        constexpr uint32_t kNoAimSlots = 16;              // one per concurrent caller; the stub is read right after the hook
        void*        g_noAimVtbl[0xD0 / 8 + 1] = {};
        NoAimCamera  g_noAimCam[kNoAimSlots];
        NoAimCamera* g_noAimCamPtr[kNoAimSlots];          // [rsi+0x2F88] reads one of these
        std::atomic<uint32_t> g_noAimNext{ 0 };

        const float* NoAimTarget(const NoAimCamera* self) { return std::isfinite(self->target[0]) ? self->target : nullptr; }
    }
    static SafetyHookMid g_hkAimFrameNoPlayer;
    __declspec(noinline) static const float* MuzzleFrame(uintptr_t weapon, void* buf)
    {
        const auto vt = Rd<uintptr_t>(weapon);
        const auto fn = San(vt) ? Rd<uintptr_t>(vt + 0xC58) : 0;
        if (!San(fn)) return nullptr;
        using Fn = const float* (__fastcall*)(uintptr_t, void*);
        __try { return reinterpret_cast<Fn>(fn)(weapon, buf); }
        __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
    }
    static void hk_AimFrameNoPlayer(SafetyHookContext& ctx)
    {
        if (!g_mpHooksActive.load(std::memory_order_acquire)) return;
        if (ctx.rsi) return;                                // the Player: untouched
        const uint32_t i = g_noAimNext.fetch_add(1, std::memory_order_relaxed) % kNoAimSlots;
        NoAimCamera& cam = g_noAimCam[i];
        cam.target[0] = NAN;
        // rbx = the weapon (117EEB9 mov rbx, rcx); its muzzle frame virtual was called with the same arguments at 117EED9
        const uintptr_t weapon = ctx.rbx;
        alignas(16) float buf[16] = {};
        float f[8];
        const auto src = reinterpret_cast<uintptr_t>(MuzzleFrame(weapon, buf));
        if (San(src) && SafeRW(src, f, sizeof f, false)) {
            const float x = f[4], y = f[5], z = f[6], w = f[7];   // pos xyz(w), quat xyzw
            const float t[3] = { f[0] + 8.8f * (x * z + w * y), f[1] + 8.8f * (y * z - w * x), f[2] + 4.4f * (1.0f - 2.0f * (x * x + y * y)) };
            if (std::isfinite(t[0]) && std::isfinite(t[1]) && std::isfinite(t[2])) {
                cam.target[1] = t[1]; cam.target[2] = t[2]; cam.target[3] = 0.0f;
                cam.target[0] = t[0];
            }
        }
        ctx.rsi = reinterpret_cast<uintptr_t>(&g_noAimCamPtr[i]) - 0x2F88;
    }
    bool AimFrameGuardInstalled() { return g_mpHooksActive.load(std::memory_order_acquire) && g_hkAimFrameNoPlayer; }

    static SafetyHookMid g_hkFireCue;
    static void hk_FireCue(SafetyHookContext& ctx) // Allows npc puppets to play the player fire cue on their weapons, so that the player cue is heard on remote clients.
    {
        if (!g_mpHooksActive.load(std::memory_order_acquire)) return;
        if (!net::session::IsConnected()) return;
        const uintptr_t slot = ctx.rbp - 0x50;
        if (slot < 0x10000) return;
        const uintptr_t holder = Rd<uintptr_t>(slot);
        if (WorkerSlot(holder) < 0) return;   // not one of our puppets -> engine decides as normal

        ctx.rcx |= 1;   // cl = 1 -> "held by a Player" -> selects [settings+0x68], the player cue
    }

    static SafetyHookInline g_hkProjectileThrow;
    static bool __fastcall hk_ProjectileThrow(uintptr_t player, uintptr_t weapon,
        uintptr_t fromPos, uintptr_t toPos,
        uintptr_t velocity)
    {
        const bool ours = net::session::IsConnected()
            ? g_localActor.Matches(player) : player && player == NetPlayers::LocalPtr();
        if (ours && net::session::IsRunning()) {
            ProjectileThrowEvent evt{};
            if (!SafeRW(fromPos, evt.fromPos, sizeof evt.fromPos, false)
                || (toPos && !SafeRW(toPos, evt.toPos, sizeof evt.toPos, false))
                || !SafeRW(velocity, evt.vel, sizeof evt.vel, false))
                return g_hkProjectileThrow.unsafe_call<bool>(player, weapon, fromPos, toPos, velocity);
            evt.throwableSID = net::engine::GetPlayerWeaponId(player);
            net::session::SendEvent(NEVT_THROWPROJECTILE, evt);
            TO1_LOG("[throw] we threw %016llX\n", static_cast<unsigned long long>(evt.throwableSID));
        }
        return g_hkProjectileThrow.unsafe_call<bool>(player, weapon, fromPos, toPos, velocity);
    }

    // The animation graph can unload between the door hook and this optional lookup.
    // Leave the state unspecified if either graph has gone away.
    static uint64_t DoorState(uintptr_t player, uintptr_t door, uint64_t animKey)
    {
        const auto actor=Rd<uintptr_t>(player+0x1B8);
        const auto object=Rd<uintptr_t>(door+0x1B8);
        if (!San(actor) || !San(object)) return 0;
        __try {
            auto remap=GameFn<void* (__fastcall*)(uintptr_t, uint64_t*, uint64_t)>(0x1444D80);
            auto lookup=GameFn<uintptr_t(__fastcall*)(uintptr_t, void*, uint64_t)>(0x1444A80);
            uint64_t leaf=0;
            remap(actor,&leaf,animKey);
            if (!leaf) return 0;
            alignas(16) uint8_t buf[32]={};
            const auto res=lookup(object,buf,leaf);
            return San(res) && Rd<uint64_t>(res+16) ? leaf : 0;
        } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    }
    static SafetyHookInline g_hkDoorOpen;
    static void __fastcall hk_DoorOpen(uintptr_t a1, uintptr_t door, uint64_t animKey, char a4, float a5, float a6, float a7)
    {
        // Co-op: only doors the LOCAL player opens are sent (not enemies', not ones the sync
        // itself just opened here), and the host remembers them for a partner who joins late.
        const auto opener=San(a1) ? Rd<uintptr_t>(a1+8) : 0;
        const auto epoch=coop::enemies::EncounterEpoch();
        if (San(door) && net::session::IsRunning() && San(opener) && opener==NetPlayers::LocalPtr()) {
            DoorOpenEvent evt{};
            evt.doorSid=Rd<uint64_t>(door+0xC0);
            if (evt.doorSid && evt.doorSid!=~0ull && !coop::world::IsRecentRemoteDoor(evt.doorSid)) {
                evt.stateSid=DoorState(opener,door,animKey);
                TO1_LOG("[world] we opened door %016llX - the partner is told\n", static_cast<unsigned long long>(evt.doorSid));
                net::session::SendEvent(NEVT_OPEN_DOOR, LiveDoorEvent{epoch,evt});
                coop::world::NoteDoorOpened(evt);
            }
        }
        g_hkDoorOpen.unsafe_call<void>(a1, door, animKey, a4, a5, a6, a7);
    }

    static SafetyHookInline g_hkBulletHit;

    static NetPlayer* PuppetOwningHealth(uintptr_t health)
    {
        if (!health || !net::session::IsConnected()) return nullptr;
        for (NetPlayer& p : NetPlayers::Remotes()) {
            const uintptr_t npc = p.Ptr();
            if (npc && Rd<uintptr_t>(npc + 0x610) == health)   // safe Rd
                return &p;
        }
        return nullptr;
    }

    // asked for every hit, never remembered: the engine moves objects
    static bool OurHealth(uintptr_t health)
    {
        const uintptr_t me = NetPlayers::LocalPtr();
        return health && me && Rd<uintptr_t>(me + 0x610) == health;
    }

    static SafetyHookInline g_hkHealthApplyDamage;

    static SafetyHookInline g_hkCompositeMotionApply;
    static char __fastcall hk_CompositeMotionApply(uintptr_t compositeBody, uintptr_t a2, uintptr_t a3)
    {
        if (!compositeBody || Rd<uintptr_t>(compositeBody + 8) == 0)   // safe Rd
            return 0;
        if (!g_hkCompositeMotionApply) return 0;   // hooked but not yet stored (create_inline -> move): no trampoline to call
        return g_hkCompositeMotionApply.unsafe_fastcall<char>(compositeBody, a2, a3);
    }

    static SafetyHookInline g_hkAnimLayerCurInst;
    static uintptr_t __fastcall hk_AnimLayerCurInst(uintptr_t animStateLayer)
    {
        if (!animStateLayer || !g_hkAnimLayerCurInst)   // not yet stored (see hk_CompositeMotionApply)
            return 0;
        return g_hkAnimLayerCurInst.unsafe_fastcall<uintptr_t>(animStateLayer);
    }

    static SafetyHookInline g_hkJointLocator;
    static SafetyHookInline g_hkJointEval;
    static volatile long    g_dJointOob = 0;   // times a bad joint index was intercepted
    alignas(32) static float g_identityLocator[8] = { 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f };

    static inline bool JointIdxOk(uintptr_t jointCache, unsigned int idx)
    {
        if (!jointCache) return false;
        const uint64_t n = Rd<uint64_t>(jointCache + 0x48);   // safe Rd
        return n != 0 && static_cast<uint64_t>(idx) < n;
    }

    static void NoteJointOob(unsigned int idx, uintptr_t jointCache)
    {
        const long hits = _InterlockedIncrement(&g_dJointOob);
        if (hits == 1 || (hits % 600) == 0) {   // once, then ~once per 10s of a 60Hz offender
            const uint64_t n = jointCache ? Rd<uint64_t>(jointCache + 0x48) : 0;
            TO1_LOG("[engine] a read past the end of a skeleton was stopped (joint %u of %llu, %ld so far)\n", idx, static_cast<unsigned long long>(n), hits);
        }
    }

    static uintptr_t __fastcall hk_JointLocator(uintptr_t jointCache, unsigned int jointIdx, double blend)
    {
        if (!g_hkJointLocator) return reinterpret_cast<uintptr_t>(g_identityLocator);   // not yet stored (see hk_CompositeMotionApply)
        if (JointIdxOk(jointCache, jointIdx))
            return g_hkJointLocator.unsafe_fastcall<uintptr_t>(jointCache, jointIdx, blend);
        NoteJointOob(jointIdx, jointCache);
        return reinterpret_cast<uintptr_t>(g_identityLocator);
    }

    static uintptr_t __fastcall hk_JointEval(uintptr_t jointCache, unsigned int jointIdx, double blend)
    {
        if (!g_hkJointEval) return 0;   // not yet stored (see hk_CompositeMotionApply)
        if (JointIdxOk(jointCache, jointIdx))
            return g_hkJointEval.unsafe_fastcall<uintptr_t>(jointCache, jointIdx, blend);
        NoteJointOob(jointIdx, jointCache);
        return 0;
    }

    // NpcManager::HideAllUninvolvedCharacters (exe+4AC6D0) itself. Two callers: the death
    // path (exe+B5DF40) and the grab-kill melee event (ProcessMeleeAction, exe+EE14FB). It hides
    // every other NPC (SID "Hide") with no un-hide, so a survived grab left enemies hidden for good.
    static SafetyHookInline g_hkHideAllUninvolved;
    static void __fastcall hk_HideAllUninvolved(uintptr_t npcMgr, uintptr_t keepChar)
    {
        if (net::session::IsConnected()) {   // was IsRunning (solo lobby too)
            return;
        }
        g_hkHideAllUninvolved.unsafe_fastcall<void>(npcMgr, keepChar);
    }

    //  PUPPET GUARDS
    static bool LivePuppet(uintptr_t npc)
    {
        if (!npc || !net::session::IsConnected()) return false;
        const int slot = WorkerSlot(npc);
        return slot >= 0 && g_remoteGuard[slot].load(std::memory_order_relaxed);
    }

    // co-op: the enemy currently replaying the partner's melee reaction / finisher stream -- held
    // where the partner's game has it, so the engine must not move it meanwhile
    static WorkerActor g_guardedReplayEnemy;
    void SetGuardedReplayEnemy(uintptr_t npc) { g_guardedReplayEnemy.Publish(npc); }
    static bool GuardedEnemy(uintptr_t npc)            // split out of Guarded
    {
        return npc && (g_guardedReplayEnemy.Matches(npc)
            // co-op enemy followers we place ourselves (combat-replayed / dogs), connected only
            || (net::session::IsConnected() && coop::enemies::IsGuardedEnemyPtr(npc)));
    }
    static bool Guarded(uintptr_t npc)
    {
        return npc && (LivePuppet(npc) || GuardedEnemy(npc));
    }

    enum GuardId {
        kGuardTeleport,
        kGuardPathTap, kGuardHandle, kGuardComposite, kGuardCount
    };
    static volatile long g_guardHits[kGuardCount] = {};

    static bool GuardHit(GuardId id, long every = 0)
    {
        const long n = _InterlockedIncrement(&g_guardHits[id]);
        return n == 1 || (every > 0 && (n % every) == 0);
    }

    static SafetyHookInline g_hkUpdateRootLocator;

    // the ground point / normal the engine's root update keeps per NPC (+1C80 / +1C90, last +1CA0 / +1CB0, rates +1CC0 /
    // +1CD0) set to where the copy stands, as the engine itself does it (exe+1D59315..1D59391). Only the root update refreshes them, so a
    // copy we place ourselves kept the floor its AI last ran on, and the first update after its death put the body on that floor (5 m down).
    static coop::RootHold g_rootHold;                  // keyed by ProcessId (was the address)
    static void SeatGround(uintptr_t npc, const float* pos)
    {
        float g[21] = { pos[0], pos[1], pos[2], pos[3], 0.0f, 1.0f, 0.0f, 0.0f, pos[0], pos[1], pos[2], pos[3], 0.0f, 1.0f, 0.0f, 0.0f };
        SafeRW(npc + 0x1C80, g, sizeof g, true);       // 0x54 bytes: +1C80 .. +1CD3
    }
    // Its base animation can hold a place too: s_idle, the state a copy without AI stands in, the spot and facing of its last npc-teleport-to.
    // Placing the copy moved the body only, so the first engine root update after our hold took it back there (0.4 to 31 m, again on every update).
    // The engine moves that place along with a character it moves (exe+1D588BF..1D588E6), so we do; a place is moved, never added.
    static bool __fastcall MoveAnimPlace(uintptr_t inst, uintptr_t layer, uintptr_t frame)
    {
        return !(Rd<uint8_t>(inst + 0x1B5) & 2) || GameFn<bool(__fastcall*)(uintptr_t, uintptr_t, uintptr_t)>(0x1D5B020)(inst, layer, frame);
    }
    static void SeatAnim(uintptr_t npc, bool thrown)
    {
        __try {
            const uintptr_t anim = GameFn<uintptr_t(__fastcall*)(uintptr_t)>(0x1B01FD0)(npc);
            const uintptr_t base = anim ? GameFn<uintptr_t(__fastcall*)(uintptr_t)>(0x14440D0)(anim) : 0;
            if (!base) return;
            GameFn<void(__fastcall*)(uintptr_t, uintptr_t, uintptr_t)>(0x1606170)(base, reinterpret_cast<uintptr_t>(&MoveAnimPlace), npc + 0x100);
            // thrown all the same: by a reaction / transition that counts from where it began. The engine's own switch for that (exe+C08C25..C08C38)
            if (thrown) GameFn<void(__fastcall*)(uintptr_t)>(0x1670CF0)(base);
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    // Did an engine root update throw a copy we placed until a moment ago? (health int +0x610 -> +0x40; ragdoll +0x898 -> +0x140 -> on byte +0x44)
    static bool ThrownFromHold(uintptr_t npc, float d2)
    {
        // our Rat King cinematics jump the boss to their own spot on purpose (the death one 0.45 s after our last hold, and
        // it is dead 2 frames later): held back, the finisher played without it in place for 2.5 s
        if (coop::enemies::BossIgcActive()) return false;
        const uintptr_t health = Rd<uintptr_t>(npc + 0x610), comp = Rd<uintptr_t>(npc + 0x898);
        const uintptr_t ctrl = comp ? Rd<uintptr_t>(comp + 0x140) : 0;
        const bool dead = health && Rd<int>(health + 0x40) < 1;
        const uint32_t pid = Rd<uint32_t>(npc + 0x94);
        return pid && g_rootHold.Recent(pid, GetTickCount64(), dead) && coop::StaleRootStep(d2, dead && !(ctrl && Rd<uint8_t>(ctrl + 0x44)));
    }

    static void __fastcall hk_UpdateRootLocator(uintptr_t npc)
    {
        // (co-op enemy followers on their own locomotion are NOT pinned: they walk with npc-move-to.
        // the combat-replayed / dog followers we place ourselves are, through Guarded.)
        if (Guarded(npc)) {
            float frame[8]{};
            if (!SafeRW(npc + 0x130, frame, sizeof frame, false)
                || (NetStepRemoteRoot(WorkerSlot(npc), frame) && !SafeRW(npc + 0x130, frame, sizeof frame, true))
                || !SafeRW(npc + 0x1E20, frame, sizeof frame, true)) return;
            if (GuardedEnemy(npc)) {
                SeatGround(npc, frame);
                SeatAnim(npc, false);
                if (const uint32_t pid = Rd<uint32_t>(npc + 0x94)) g_rootHold.Note(pid, GetTickCount64());
            }
            return;
        }
        // diagnostic for bodies that jump metres right after death ([fling]): does the engine's own root update do it?
        float was[20]{}, b[3]{};                       // the whole bound frame, +0x100 local and +0x130 world (0x50 bytes, as exe+133DA80)
        const float* const a = was + 12;               // world position
        const bool read = SafeRW(npc + 0x100, was, sizeof was, false);
        g_hkUpdateRootLocator.unsafe_fastcall<void>(npc);
        if (!read || !SafeRW(npc + 0x130, b, sizeof b, false)) return;
        const float dx = b[0] - a[0], dy = b[1] - a[1], dz = b[2] - a[2], d2 = dx * dx + dy * dy + dz * dz;
        // a copy we placed until a moment ago (killed / its grab stream over) stays where the player saw it: an update that
        // moves it metres at once used an old place. Only the locator is put back: animation, pose and ragdoll run on untouched.
        const bool held = !(d2 <= 0.35f * 0.35f) && ThrownFromHold(npc, d2) && SafeRW(npc + 0x100, was, sizeof was, true);
        if (held) { SeatGround(npc, a); SeatAnim(npc, true); }
        static std::atomic<int> s_jumps{ 0 };
        static std::atomic<uintptr_t> s_last{ 0 };     // one line per body, not one per held update
        if ((held || d2 > 4.0f) && d2 < 1.0e8f && s_last.exchange(npc, std::memory_order_relaxed) != npc && s_jumps.fetch_add(1, std::memory_order_relaxed) < 100)
            TO1_LOG("[enemies] the game moved a body %.1f m in one step (from %.1f %.1f %.1f)%s\n",
                std::sqrt(d2), a[0], a[1], a[2], held ? " - put back" : "");
    }

    static SafetyHookInline g_hkTeleportToBoundFrame;
    // not thread_local: the engine's own teleport waits for anim jobs (exe+1D58840 -> 1D8A760 -> 1BA17B0 -> 1238C50), the
    // fiber can come back on another OS thread and the scope left +1 / -1 behind, so a later scope read 0 and blocked our own teleport.
    // shortcut: while our teleport waits, an engine teleport of any copy passes too; key it on the npc if that ever shows.
    static std::atomic<int> g_puppetTeleportAllowed{ 0 };

    static void __fastcall hk_TeleportToBoundFrame(uintptr_t npc, uintptr_t bf,
        uint32_t a3, char a4, uint8_t a5)
    {
        if (!g_puppetTeleportAllowed.load(std::memory_order_acquire)) {
            if (Guarded(npc)) {
                if (GuardHit(kGuardTeleport, 60))
                    TO1_LOG("[partner] the game tried to move the copy away - stopped\n");
                return;
            }
        }
        g_hkTeleportToBoundFrame.unsafe_fastcall<void>(npc, bf, a3, a4, a5);
    }

    PuppetTeleportScope::PuppetTeleportScope() { g_puppetTeleportAllowed.fetch_add(1, std::memory_order_acq_rel); }
    PuppetTeleportScope::~PuppetTeleportScope() { g_puppetTeleportAllowed.fetch_sub(1, std::memory_order_acq_rel); }

    // Weapon_SpawnCore exe+115E610(info) -> the weapon process (every caller reads rax: returned as is). Weapon init
    // exe+1164A00 spawns with look = info+0x50, its art look (art def exe+1163AA0 +0x38) when 0, and keeps it at +0x550.
    // spawn-weapon-process / -attached put THIS PC's gun skin there (remap [exe+93A0C48] vt+0x70, no player argument),
    // npc-give-weapon (exe+4F2CE0) leaves 0. Inside a WeaponLookScope (game thread) the partner's look goes there instead.
    static SafetyHookInline g_hkWeaponSpawnCore;
    static thread_local uint64_t t_wlookWeapon = 0, t_wlookLook = 0;
    static thread_local bool t_wlookOn = false;
    static uintptr_t __fastcall hk_WeaponSpawnCore(uintptr_t info)
    {
        if (t_wlookOn && San(info) && Rd<uint64_t>(info + 0xB0) == t_wlookWeapon) Wr<uint64_t>(info + 0x50, t_wlookLook);
        return g_hkWeaponSpawnCore.unsafe_fastcall<uintptr_t>(info);
    }
    WeaponLookScope::WeaponLookScope(uint64_t weaponId, uint64_t look) : on_(&t_wlookOn) { t_wlookWeapon = weaponId; t_wlookLook = look; *on_ = weaponId != 0; }
    WeaponLookScope::~WeaponLookScope() { *on_ = false; }   // the thread that began it: a spawn can come back on another one

    static SafetyHookInline g_hkNpcLegIkMode;

    static int __fastcall hk_NpcLegIkMode(uintptr_t legMod, float* outBlendTime)
    {
        uintptr_t npc = 0;
        if (legMod) {
            const uintptr_t h = Rd<uintptr_t>(legMod + 0x38);
            const uint32_t  id = Rd<uint32_t>(legMod + 0x40);
            if (h && id) {
                const uintptr_t owner = Rd<uintptr_t>(h + 8);
                if (owner && Rd<uint32_t>(owner + 0x94) == id) npc = owner;
            }
        }

        if (Guarded(npc)) {
            if (outBlendTime) Wr<float>(reinterpret_cast<uintptr_t>(outBlendTime), 0.2f);   // the engine's default, 0x1406A31C0
            return 0;
        }
        return g_hkNpcLegIkMode.unsafe_fastcall<int>(legMod, outBlendTime);
    }
    static SafetyHookInline g_hkNpcFootPlantParams;

    static uintptr_t __fastcall hk_NpcFootPlantParams(uintptr_t out, uintptr_t npc)
    {
        if (out && Guarded(npc)) {
            float params[5] = { 0.0f, 0.2f, 0.0f, 0.0f, 0.05f };
            if (!SafeRW(out, params, sizeof params, true)) return 0;
            return out;
        }
        return g_hkNpcFootPlantParams.unsafe_fastcall<uintptr_t>(out, npc);
    }

    //  ENGINE VALIDITY GUARDS
    static SafetyHookInline g_hkApproxPathUsesTap;

    static __int64 __fastcall hk_ApproxPathUsesTap(uintptr_t mgr, int16_t* handle,
        uintptr_t navHandle, uint8_t* outUsesTap)
    {
        bool bad = (!mgr || !handle);
        if (!bad) {
            uintptr_t mask = 0;
            int16_t h = 0;
            if (!SafeRW(mgr + 0x20, &mask, sizeof mask, false)) bad = true;
            else if (mask < 0x10000ull || mask > 0x7FFFFFFFFFFFull) bad = true;
            else if (!SafeRW(reinterpret_cast<uintptr_t>(handle), &h, sizeof h, false)) bad = true;
            else if (h < 0 && static_cast<uint16_t>(h) != 0xFFFF) bad = true;
        }

        if (bad) {
            if (GuardHit(kGuardPathTap, 300))
                TO1_LOG("[engine] a path check on missing data was stopped\n");
            return 0;
        }
        return g_hkApproxPathUsesTap.unsafe_fastcall<__int64>(mgr, handle, navHandle, outUsesTap);
    }

    static SafetyHookInline g_hkCompositeBindPhysFx;

    static void __fastcall hk_CompositeBindPhysFx(uintptr_t composite)
    {
        if (!composite || !g_hkCompositeBindPhysFx) return;   // not yet stored (see hk_CompositeMotionApply)

        const uint32_t  count   = Rd<uint32_t>(composite + 20);     // numBodies (safe Rd)
        const uint32_t  cap     = Rd<uint32_t>(composite + 24);     // maxBodies
        const uintptr_t records = Rd<uintptr_t>(composite + 216);
        const uintptr_t bodies  = Rd<uintptr_t>(composite + 96);
        const uintptr_t joints  = Rd<uintptr_t>(composite + 224);

        // joints == 0 already makes the whole loop body a no-op (0x141E0796C).
        if (count && joints) {
            const char* why = nullptr;
            uint32_t    badIndex = 0;

            if (!records)         why = "record array is null";
            else if (!bodies)     why = "body array is null";
            else if (count > cap || count > 1024u) why = "numBodies exceeds maxBodies / limit";   // cap walk
            else {
                for (uint32_t i = 0; i < count; ++i) {
                    uint16_t r = 0;
                    if (!SafeRW(bodies + 272ull * i + 134, &r, sizeof r, false)) { why = "unreadable body record"; badIndex = i; break; }
                    if (r >= cap) { why = "recordIndex out of range"; badIndex = r; break; }
                }
            }

            if (why) {
                if (GuardHit(kGuardComposite, 100))
                    TO1_LOG("[engine] a body part effect with bad data was stopped: %s (%u of %u, index %u)\n", why, count, cap, badIndex);
                return;
            }
        }

        g_hkCompositeBindPhysFx.unsafe_fastcall<void>(composite);
    }

    static SafetyHookInline g_hkHandleResolve;

    static uintptr_t __fastcall hk_HandleResolve(const uint32_t* handle)
    {
        if (handle) {
            uint32_t hval = 0;
            if (!SafeRW(reinterpret_cast<uintptr_t>(handle), &hval, sizeof hval, false) || hval > 0x1FFFu) {   // safe Rd
                if (GuardHit(kGuardHandle, 500))
                    TO1_LOG("[engine] a hit without a body part was ignored, this is harmless (%u)\n", hval);
                return 0;
            }
        }
        return g_hkHandleResolve.unsafe_fastcall<uintptr_t>(handle);
    }

    static bool g_installed = false;   // game thread only

    static SafetyHookMid g_hkWeapon_EmitProjectile;
    static void hkWeapon_EmitProjectile(SafetyHookContext& ctx)
    {
        if (!g_mpHooksActive.load(std::memory_order_acquire)) return;
        const uintptr_t weapon = ctx.rcx;
        const uintptr_t owner = ctx.rdx;
        if (weapon < 0x10000 || !net::session::IsConnected()) return;

        const int slot = WorkerSlot(owner, weapon);
        if (slot < 0) return;
        Launch launch;
        {
            std::lock_guard lock(g_shotLock);
            launch = g_launch[slot];
            g_launch[slot] = {};
        }
        if (!launch.ms || GetTickCount64() - launch.ms > 1000 || !launch.scope.Current()) return;
        if (net::engine::ArmLaunchVelocity(weapon, launch.vel))
            TO1_LOG("[combat] the partner shoots an arrow (%.1f m/s)\n", Length3(launch.vel));
    }

    static SafetyHookInline g_hkSpawnProjectile;
    static void __fastcall hk_SpawnProjectile(uintptr_t weapon, uintptr_t spawnInfo, uintptr_t* outProcess)
    {
        g_hkSpawnProjectile.unsafe_fastcall<void>(weapon, spawnInfo, outProcess);
        const auto projectile = Rd<uintptr_t>(reinterpret_cast<uintptr_t>(outProcess));
        if (!San(weapon) || !San(projectile)) return;
        // connected = what the last tick published, never read back from the address our player had then
        const bool connected = net::session::IsConnected();
        const uintptr_t local = connected ? 0 : NetPlayers::LocalPtr();
        const uint32_t localPid = connected ? g_localActor.pid.load(std::memory_order_acquire) : Rd<uint32_t>(local + 0x94);
        uint32_t owner = 0;
        const bool mine = localPid && SafeRW(weapon + 0xDB0 + 0x48, &owner, 4, false) && owner == localPid;
        if (!mine) return;
        // co-op: something our character spawned (arrow, trap mine, ...) -> placed-item sync
        coop::NoteLocalProjectileSpawn(connected ? g_localGunId.load(std::memory_order_acquire) : net::engine::GetPlayerWeaponId(local), projectile);
    }

    // enemy throws. EmitThrownProjectile exe+11B6ED0 (molotov / bottle / brick from an NPC hand exe+57F0B0, bloater
    // sac exe+5A1DF4, DC throw-projectile exe+654ED1) and EmitProjectileGrenade exe+11AC770 (NPC grenade release exe+48DCE2,
    // held grenade dropped on death exe+488E9C, DC throw-grenade exe+654E3A). Both return the new projectile in rax and
    // ThrowProjectileCore reads it (exe+654E3F / exe+654ED9): the hooks return the trampoline's rax. Capture only (no log);
    // enemysync decides on the game thread whether this PC owns the thrower's AI.
    static SafetyHookInline g_hkEmitThrown;
    static SafetyHookInline g_hkEmitGrenade;
    // exe+488C20(npc) = an enemy hit in the middle of a throw drops its live grenade. The engine names whoever hit it as the thrower.
    static SafetyHookInline g_hkDropGrenade;
    static thread_local uintptr_t t_dropper = 0;
    static void __fastcall hk_DropGrenade(uintptr_t npc)
    {
        t_dropper = npc;
        g_hkDropGrenade.unsafe_fastcall<void>(npc);
        t_dropper = 0;
    }
    static void NoteThrowCapture(uintptr_t thrower, uint64_t kind, uint64_t item, const float* from, const float* to, const float* vel)
    {
        if (!thrower || !from || !vel || !net::session::IsConnected()) return;
        if (g_localActor.Matches(thrower) || WorkerSlot(thrower) >= 0) return;   // players go through NEVT_THROWPROJECTILE
        coop::enemies::EnemyThrowCapture c{};
        c.kind = kind;
        c.item = item;
        if (!SafeRW(thrower + 0x94, &c.pid, 4, false) || !c.pid) return;
        if (!SafeRW(reinterpret_cast<uintptr_t>(from), c.from, sizeof c.from, false)
            || !SafeRW(reinterpret_cast<uintptr_t>(vel), c.vel, sizeof c.vel, false)) return;
        if (!to || !SafeRW(reinterpret_cast<uintptr_t>(to), c.to, sizeof c.to, false))
            c.to[0] = c.to[1] = c.to[2] = 3.0e38f;   // CoopEnemyThrowSanitize turns a far target into from + vel * 0.5 s
        coop::enemies::NoteEnemyThrow(c);
    }
    static uintptr_t __fastcall hk_EmitThrown(uint64_t kind, uintptr_t thrower, const float* spawn, const float* target,
        const float* vel, uint64_t alias, uint64_t item, uint64_t a8, uintptr_t a9, uint64_t a10, uint64_t a11, uint64_t a12, uint64_t a13)
    {
        const uintptr_t proc = g_hkEmitThrown.unsafe_fastcall<uintptr_t>(kind, thrower, spawn, target, vel, alias, item, a8, a9, a10, a11, a12, a13);
        if (proc && CoopEnemyThrowKindOk(kind)) NoteThrowCapture(thrower, kind, item, spawn, target, vel);
        // an ownerless DC-thrown bottle = the noisemaker-map card modifier (our replay has the copy as thrower)
        if (proc && !thrower && kind == kProjKindThrowable && item == SID("bottle") && net::session::IsConnected())
            coop::NoteOwnerlessBottle(spawn, target, vel);
        return proc;
    }
    static uintptr_t __fastcall hk_EmitGrenade(uintptr_t thrower, const float* spawn, const float* target, uintptr_t targetObj,
        float a5, float a6, const float* vel, uint64_t alias, uint64_t a9, uint64_t item, uint64_t a11, uint64_t a12, float a13)
    {
        // our copy of an enemy whose AI runs on the other PC throws no grenade of its own (held-grenade death drop; not the
        // bombs-on-death card, which has no thrower): the owner's is replayed here. All callers take 0: exe+654E3F returns it,
        // exe+488EA1 and exe+48DCE7 ignore rax.
        const uintptr_t dropper = net::session::IsConnected() ? t_dropper : 0;
        if (dropper && WorkerSlot(thrower) >= 0) thrower = dropper;   // the partner's copy would throw a harmless one
        if (coop::enemies::MuteCopyGrenade(dropper ? dropper : thrower)) return 0;
        const uintptr_t proc = g_hkEmitGrenade.unsafe_fastcall<uintptr_t>(thrower, spawn, target, targetObj, a5, a6, vel, alias, a9, item, a11, a12, a13);
        if (proc) NoteThrowCapture(dropper ? dropper : thrower, kProjKindGrenade, item, spawn, target, vel);
        return proc;
    }

    // Infected acid bursts. Infected_ExplodeAttack exe+5A0F20 (inf, out*, offset*, remote) = a shambler's spore burst;
    // Infected_ExplodeDeath exe+5A12B0 (inf, out*, remote) = the death cloud. remote != 0 = the replay from Infected_HandleEvent
    // exe+59C390 (ours included): not captured. Callers ignore rax; it is passed through anyway. Capture only (no log).
    static SafetyHookInline g_hkInfBurstAttack;
    static SafetyHookInline g_hkInfBurstDeath;
    static void NoteInfBurst(uintptr_t inf, uint64_t kind)
    {
        if (!inf || !net::session::IsConnected()) return;
        coop::enemies::EnemyThrowCapture c{};
        c.kind = kind;                                     // item / from / to / vel stay 0; the AI-owner rule is applied on the game thread
        if (!SafeRW(inf + 0x94, &c.pid, 4, false) || !c.pid) return;
        coop::enemies::NoteEnemyThrow(c);
    }
    static uintptr_t __fastcall hk_InfBurstAttack(uintptr_t inf, void* out, const float* offset, uint8_t remote)
    {
        const uintptr_t r = g_hkInfBurstAttack.unsafe_fastcall<uintptr_t>(inf, out, offset, remote);
        if (!remote) NoteInfBurst(inf, kInfBurstAttack);
        return r;
    }
    static uintptr_t __fastcall hk_InfBurstDeath(uintptr_t inf, void* out, uint8_t remote)
    {
        if (!remote) coop::enemies::MuteCopyDeathBurst(inf);   // before the blast exists
        const uintptr_t r = g_hkInfBurstDeath.unsafe_fastcall<uintptr_t>(inf, out, remote);
        if (!remote) NoteInfBurst(inf, kInfBurstDeath);
        return r;
    }

    // Co-op subset: only the puppet / engine-validity guards the remote-player puppet needs to
    // replay animation safely. Everything that changes campaign rules (death skip, crafting
    // page, shoulder swap, sprint override, melee/damage routing, HUD overlay) stays off, and
    // every hook here passes straight through for anything that is not a live puppet.
    // Co-op damage routing: a partner's puppet never takes damage on this machine. Whatever hit
    // it (enemy fire on the host, mostly) is sent to the player it stands for, who takes it for
    // real (coop::OnHurt there). The engine still gets the call, with 0 damage.
    // AllowReplayDamage: the health object of the enemy hit for its reaction only (0 = none). Not thread_local: the attack call
    // waits for engine jobs (exe+504470 -> 1BA17B0 -> 1238C50) and can go on on another OS thread, as in g_puppetTeleportAllowed.
    static std::atomic<uintptr_t> g_reactionOnlyHealth{ 0 };
    static char __fastcall hk_CoopHealthApplyDamage(uintptr_t health, float amount,
        char a3, char a4, char a5, char a6)   // a4 blast, a6 bullet
    {
        using coop::downed::HookAct;
        if (amount > 0.0f) {
            if (NetPlayer* puppet = PuppetOwningHealth(health)) {
                coop::OnPuppetDamaged(puppet->netSlot, amount);
                amount = 0.0f;
            }
            else if (coop::enemies::OnRemoteBuddyCopyDamaged(health, amount))   // the partner's companion copy -> the partner
                amount = 0.0f;
            else if (const HookAct act = OurHealth(health) ? coop::downed::HookHit(amount, a4 != 0, a6 != 0) : HookAct::Through; act != HookAct::Through) {
                if (act == HookAct::Catch) {   // the engine decides what is deadly; put back to 1 before any caller asks whether we are dead
                    const char r = g_hkHealthApplyDamage.unsafe_fastcall<char>(health, amount, a3, a4, a5, a6);
                    if (Rd<int32_t>(health + 0x40) < 1 && coop::downed::HookCatch()) Wr<int32_t>(health + 0x40, 1);
                    return r;
                }
                amount = 0.0f;
            }
            // if this blow kills a guarded follower on either peer, release the root-locator
            // guard BEFORE the engine's death/ragdoll transition runs so nothing flings the corpse.
            else if (health) {
                const int32_t hp = Rd<int32_t>(health + 0x40);
                if (health == g_reactionOnlyHealth.load(std::memory_order_relaxed)) amount = coop::ReactionOnlyDamage(static_cast<float>(hp), amount);
                if (hp > 0 && amount >= static_cast<float>(hp))
                    coop::enemies::ClearGuardedEnemyByHealth(health);
            }
        }
        return g_hkHealthApplyDamage.unsafe_fastcall<char>(health, amount, a3, a4, a5, a6);
    }

    // Co-op bullet impacts: a partner's puppet re-fires every shot its player makes (NEVT_FIRE_SHOT
    // -> npc-fire-weapon) so it is seen and heard. Those bullets are real in this world, but the
    // damage they stand for is already synced by the shooter's own game (enemy sync / hurt
    // events), so a bullet whose attacker is a puppet lands with 0 damage: impact FX, no hit.
    static std::atomic<bool> g_allowReplayDamage{ false };
    void AllowReplayDamage(bool on, uintptr_t reactionOnly)
    {
        g_allowReplayDamage.store(on, std::memory_order_relaxed);
        g_reactionOnlyHealth.store(on && reactionOnly ? Rd<uintptr_t>(reactionOnly + 0x610) : 0, std::memory_order_relaxed);
    }

    static void __fastcall hk_CoopBulletHit(uintptr_t ctx, uintptr_t victim, uintptr_t attackInfo, char flags)
    {
        coop::enemies::LocalBulletHitCapture cap{};   // victimPid 0 = nothing to send
        if (attackInfo && net::session::IsConnected()) {
            const uintptr_t attacker = AttackerFromAttackInfo(attackInfo);
            const bool ours = g_localActor.Matches(attacker);
            const int victimSlot = WorkerSlot(victim);
            // a partner's puppet, or (on the guest) an enemy copy firing what the host's enemy fired
            const bool replayed = attacker && (WorkerSlot(attacker) >= 0 || coop::enemies::IsFollowerPtr(attacker));
            // friendly fire off (the default): our own bullet hitting the partner's puppet does
            // no damage, so no hurt event is sent to the partner
            const bool friendly = attacker && victim && ours && victimSlot >= 0
                && !coop::FriendlyFire();
            // our bullet on the partner's companion copy: no hit, like on a real buddy
            const bool ownOnBuddyCopy = attacker && ours && coop::enemies::IsRemoteBuddyCopyPtr(victim);
            // an enemy's bullet on a partner's puppet: remember who fired it, so the hurt event
            // can name the enemy and the partner's game can check it really had a clear shot
            if (attacker && victim && !replayed && !ours) {
                if (victimSlot >= 0) {
                    if (const uint32_t pid = Rd<uint32_t>(attacker + 0x94)) coop::NotePuppetShotBy(victimSlot, pid);
                }
            }
            // our own bullet hit an enemy -> capture real hit-zone / knee impact metadata
            // from AttackInfo so the peer that owns this enemy's AI plays the exact same knee-drop / stagger reaction.
            if (attacker && victim && ours
                && victim != attacker && victimSlot < 0) {
                const uint32_t victimPid = Rd<uint32_t>(victim + 0x94);
                const float dmg = Rd<float>(attackInfo + 0x40);
                if (victimPid && dmg > 0.0f && dmg < 5000.0f) {
                    cap.victimPid = victimPid;
                    cap.weapon = Rd<uint64_t>(attackInfo + 0x20);
                    cap.damage = dmg;
                    const uint32_t hc = Rd<uint32_t>(attackInfo + 0x44);
                    cap.hitFlags = (hc > 0 ? kCoopHitRecord : 0) | (Rd<uint32_t>(attackInfo + 0x9A0) == 3 ? kCoopHitPellets : 0);
                    float hitPos[3] = {}, vPos[3] = {}, hDir[3] = {};
                    if (SafeRW(victim + 0x130, vPos, sizeof vPos, false)
                        && SafeRW(attackInfo + (hc > 0 ? 0x110 : 0x910), hitPos, sizeof hitPos, false)) {
                        for (int k = 0; k < 3; ++k) {
                            const float d = hitPos[k] - vPos[k];
                            cap.relPos[k] = std::isfinite(d) ? (std::max)(-3.0f, (std::min)(3.0f, d)) : 0.0f;
                        }
                    }
                    if (hc > 0 && SafeRW(attackInfo + 0x130, hDir, sizeof hDir, false)) {
                        for (int k = 0; k < 3; ++k)
                            cap.hitDir[k] = std::isfinite(hDir[k]) ? hDir[k] : 0.0f;
                    }
                    cap.entry40     = hc > 0 ? Rd<uint64_t>(attackInfo + 0x150) : 0;
                    cap.hitPart     = Rd<uint64_t>(attackInfo + 0x8D0);
                    cap.hitJointIdx = Rd<uint16_t>(attackInfo + 0x930);
                    cap.hasHitJoint = Rd<uint8_t>(attackInfo + 0x932);
                    cap.hitFlags9B4 = Rd<uint8_t>(attackInfo + 0x9B4);
                }
            }
            if ((replayed && !g_allowReplayDamage.load(std::memory_order_relaxed)) || friendly || ownOnBuddyCopy)
                Wr<float>(attackInfo + 64, 0.0f);   // AttackInfo damage
        }
        g_hkBulletHit.unsafe_fastcall<void>(ctx, victim, attackInfo, flags);
        // read after the call: the engine rolls this shot's stun inside it (+0x9B5 bit 3 -> reaction type 0x200, exe+701610).
        // Read before, the partner's bullets never stunned an enemy whose AI runs on the other PC (0 of 147 sent hits had the bit).
        if (cap.victimPid) {
            cap.hitFlags9B5 = Rd<uint8_t>(attackInfo + 0x9B5);
            coop::enemies::NoteLocalBulletHit(cap);
        }
    }

    // the arrow contact exe+1197B90 asks exe+AFA310 "does it stick in the player" before the damage above and never checks
    // the shooter's side: the partner's replayed bow shot could impale us (prompt, 10 HP every 5 s). Enemy copies keep it: that is how a guest gets one.
    static SafetyHookInline g_hkArrowStick;
    static char __fastcall hk_ArrowStick(uintptr_t ctrl, uintptr_t attackInfo)
    {
        const uintptr_t attacker = attackInfo && net::session::IsConnected() ? AttackerFromAttackInfo(attackInfo) : 0;
        if (attacker && (WorkerSlot(attacker) >= 0 || coop::enemies::IsRemoteBuddyCopyPtr(attacker))) return 0;
        return g_hkArrowStick.unsafe_fastcall<char>(ctrl, attackInfo);
    }

    // Attack dispatch: who hit whom.
    static SafetyHookInline g_hkMeleeHit;
    static std::atomic<uintptr_t> g_lastMeleeVictim{ 0 };
    static std::atomic<uint64_t>  g_lastExecutionMs{ 0 };
    uint64_t LastLocalExecutionMs() { return g_lastExecutionMs.load(); }
    uintptr_t TakeLocalMeleeVictim() { return g_lastMeleeVictim.exchange(0); }
    // an explosion (attack kind 2, ExplAttackInfo exe+3DBB90), gas (3) or fire (4, dc npc-deal-flame-damage
    // exe+634770) whose attacker is a copy that replayed the partner's enemy throw: dropped whole (no damage, no ignite, no
    // reaction) -- the owner's real projectile hurts our player's puppet there and OnPuppetDamaged relays it.
    static bool SkipReplayedThrowAttack(uintptr_t ai, uintptr_t victim)
    {
        if (!ai || g_allowReplayDamage.load(std::memory_order_relaxed) || !net::session::IsConnected()) return false;
        const uint32_t kind = Rd<uint32_t>(ai + 0x18);
        if (!((kind == 2 || kind == 3 || kind == 4) && coop::enemies::IsThrowReplayAttacker(AttackerFromAttackInfo(ai)))) return false;
        // its fire / gas is real for victims of this world (not a follower copy, not the partner's puppet)
        const bool ours = victim && !RemoteByPtr(victim) && !coop::enemies::IsFollowerPtr(victim);
        if (coop::ReplayThrowAttackDropped(kind, Rd<uint64_t>(ai + 0x20), true, ours)) return true;
        return false;
    }

    // a blast, or a thrown bottle / brick (kind 0, projectile type 4: comes straight to the dispatch, never through hk_CoopBulletHit)
    static bool BlastOrThrown(uintptr_t ai)
    {
        const uint32_t kind = Rd<uint32_t>(ai + 0x18);
        return kind == 2 || (kind == 0 && Rd<uint32_t>(ai + 0x9A0) == 4);
    }

    // What a blast does to its victim (from exe+3DC460): the row of the explosion's table for the victim's class. The partner's copy
    // is a buddy (10 at most), so a tripwire or a bomb here did 1 to 2.5 to a partner it would have hurt for up to 150. Asked for our
    // own player instead: his row, rings and difficulty.
    static SafetyHookInline g_hkBlastDamage;
    static void __fastcall hk_BlastDamage(float* out, uintptr_t victim, uintptr_t def, uintptr_t table, float dist)
    {
        if (net::session::IsConnected() && RemoteByPtr(victim)) {
            const uintptr_t me = NetPlayers::LocalPtr(), players = def ? Rd<uintptr_t>(def + 0x40) : 0;
            if (me && players) { victim = me; table = players; }
        }
        g_hkBlastDamage.unsafe_fastcall<void>(out, victim, def, table, dist);
    }

    // The AI gives one enemy at a time the role "advance" and one "flank", the farthest one first. A copy (its AI is off) measures to OUR
    // player, so it often got the place and did nothing with it. Copies are left out of these two; attack places still count them.
    static SafetyHookInline g_hkRoleFilter;
    static uint64_t __fastcall hk_RoleFilter(uintptr_t coordinator, uintptr_t npc, uint64_t role, uint64_t* out)
    {
        const uint64_t r = g_hkRoleFilter.unsafe_fastcall<uint64_t>(coordinator, npc, role, out);   // always: it fills *out
        const bool ofTwo = role == 0x21B06238FC4153DDull || role == 0xBEBA0BD0CBFA9676ull;
        return !(r & 0xFF) && ofTwo && coop::enemies::IsFollowerPtr(npc) ? 1 : r;
    }

    // a blast (kind 2) from the partner's replayed throw (net-replication throws it from the copy) on OUR player is
    // dropped whole -- the thrower's PC relays its real blast on our puppet (OnPuppetDamaged). Our own blast on the partner's
    // puppet follows the bullet rule: friendly fire off = no hit, no hurt event. Without this the partner took it twice.
    static bool SkipCoopBlast(uintptr_t ai, uintptr_t victim)
    {
        if (!ai || !victim || g_allowReplayDamage.load(std::memory_order_relaxed) || !net::session::IsConnected()) return false;
        if (!BlastOrThrown(ai)) return false;
        const uintptr_t attacker = AttackerFromAttackInfo(ai);
        const uintptr_t local = NetPlayers::LocalPtr();
        if (!attacker || !local) return false;
        return (victim == local && RemoteByPtr(attacker)) || (attacker == local && RemoteByPtr(victim) && !coop::FriendlyFire());
    }

    // the same replayed blast on everything else here (enemies, buddies): the thrower's PC reports its real blast as
    // absolute health (enemysync TickDamage -> OnEvent keeps the lower), so whichever blast landed second took the damage again
    // (open #2). Bullet rule (hk_CoopBulletHit): impact and reaction stay, damage 0 -- the engine's own no-damage explosion
    // (Expl_3DCA30, flag +0x240 bit 0x40) writes AttackInfo +0x40 = 0 the same way.
    // The bombs-on-death card's bomb has no thrower and lies on both PCs: here it hurts only what is ours.
    static void ZeroCoopBlastDamage(uintptr_t ai, uintptr_t victim)
    {
        if (!ai || g_allowReplayDamage.load(std::memory_order_relaxed) || !net::session::IsConnected()) return;
        if (!BlastOrThrown(ai)) return;
        const bool theirs = Rd<uint64_t>(ai + 0x20) == 0x51F309AB9D13A384ull
            && (RemoteByPtr(victim) || coop::enemies::IsRemoteBuddyCopyPtr(victim) || coop::enemies::IsFollowerPtr(victim));
        if (theirs || RemoteByPtr(AttackerFromAttackInfo(ai))) Wr<float>(ai + 0x40, 0.0f);
    }

    // the partner's fire on our player (flames its copy owns here: its flamethrower ground fire, its replayed molotov).
    static bool SkipPartnerFireOnUs(uintptr_t ai, uintptr_t victim)
    {
        if (!ai || !victim || g_allowReplayDamage.load(std::memory_order_relaxed) || !net::session::IsConnected()) return false;
        if (victim != NetPlayers::LocalPtr()) return false;
        uint32_t kind = 0;
        uint64_t weapon = 0;
        if (!SafeRW(ai + 0x18, &kind, 4, false) || !SafeRW(ai + 0x20, &weapon, 8, false)) return false;
        const uintptr_t attacker = AttackerFromAttackInfo(ai);
        return coop::PartnerFireOnUsDropped(kind, weapon, true, attacker && RemoteByPtr(attacker), coop::FriendlyFire());
    }

    static __int64 __fastcall hk_MeleeHit(uintptr_t ai, uintptr_t victim)
    {
        if (SkipReplayedThrowAttack(ai, victim)) return 0;   // AttackDispatch exe+395360 is void (+ victim)
        if (SkipCoopBlast(ai, victim)) return 0;
        if (SkipPartnerFireOnUs(ai, victim)) return 0;
        ZeroCoopBlastDamage(ai, victim);
        if (ai && victim && !g_allowReplayDamage.load(std::memory_order_relaxed)) {
            const uint32_t kind = Rd<uint32_t>(ai + 0x18);
            const uintptr_t local = NetPlayers::LocalPtr();
            const uintptr_t attacker = AttackerFromAttackInfo(ai);
            // capture any enemy attack (bullet OR melee) landing on a remote partner's puppet so
            // OnPuppetDamaged forwards the real attacker, weapon SID, and attackKind to the client.
            // A blast always: a tripwire has no attacker, and went out as the bullet of the enemy noted before it.
            if (NetPlayer* rp = RemoteByPtr(victim)) {
                if (kind == 2 || (attacker && attacker != local)) {
                    const uint32_t enemyPid = attacker ? Rd<uint32_t>(attacker + 0x94) : 0u;
                    const uint64_t weapon = Rd<uint64_t>(ai + 0x20);
                    const uint8_t k = static_cast<uint8_t>(kind <= 254u ? kind : 254u);
                    coop::NotePuppetAttackedBy(rp->netSlot, enemyPid, k, weapon);
                }
                if (kind == 2) {                           // relayed here, the copy itself takes nothing: up to 150 would tear it apart
                    const float d = Rd<float>(ai + 0x40);
                    if (d > 0.0f) { coop::OnPuppetDamaged(rp->netSlot, d); Wr<float>(ai + 0x40, 0.0f); }
                }
            }
            // who hit the partner's companion copy (the health hook relays the damage); our own player: no hit
            if (coop::enemies::IsRemoteBuddyCopyPtr(victim)) {
                if (attacker && attacker == local) Wr<float>(ai + 0x40, 0.0f);   // the message copies the attack info after this
                else coop::enemies::NoteRemoteBuddyCopyAttack(attacker ? Rd<uint32_t>(attacker + 0x94) : 0u,
                    static_cast<uint8_t>(kind <= 254u ? kind : 254u), Rd<uint64_t>(ai + 0x20));
            }
            if (kind == 1 && local && attacker == local) {
                g_lastMeleeVictim.store(victim);
                // an execution / finisher / stealth kill (15000 damage seen, a normal swing does 10-50): stream our pose for a while
                if (Rd<float>(ai + 0x40) >= 1000.0f) g_lastExecutionMs.store(GetTickCount64());
            }
            // a thrown bottle / brick (exe+11C8D40, exe+11C90B0) comes straight here, never through hk_CoopBulletHit
            if (kind == 0 && local && attacker == local && Rd<uint32_t>(ai + 0x9A0) == 4)
                coop::enemies::NoteLocalThrowHit(Rd<uint32_t>(victim + 0x94));
        }
        if (!ai || !victim || victim != NetPlayers::LocalPtr()) return g_hkMeleeHit.unsafe_fastcall<__int64>(ai, victim);
        // the health hook sees only an amount: tell it what hits us. +0x97B bit 0 = a finisher (exe+EDB610, melee only)
        const uint32_t kind = Rd<uint32_t>(ai + 0x18);
        coop::downed::NoteAttack(kind, kind == 1 && (Rd<uint8_t>(ai + 0x97B) & 1));
        const __int64 r = g_hkMeleeHit.unsafe_fastcall<__int64>(ai, victim);
        coop::downed::AttackDone();
        return r;
    }

    void InstallMeleeHook()
    {
        static bool done = false;
        if (done) return;
        done = true;
        InstallInline<g_hkMeleeHit, hk_MeleeHit, true>(g_base + 0x395360);
        to1log::Hook("melee hits", static_cast<bool>(g_hkMeleeHit));
    }

    // The health damage hook alone (co-op damage routing, guest no-death). Idempotent.
    void InstallHealthHook()
    {
        if (g_hkHealthApplyDamage) return;
        InstallInline<g_hkHealthApplyDamage, hk_CoopHealthApplyDamage, true>(g_base + 0x1FEB9A0);
        to1log::Hook("damage", static_cast<bool>(g_hkHealthApplyDamage));
    }

    // The throw hook alone (startup: throws are logged by item name even without a session;
    // sending to the partner only happens in one). Idempotent.
    void InstallThrowHook()
    {
        // and the projectile-spawn hook: placed items (trap mines) do not go through the throw path
        if (!g_hkSpawnProjectile) {
            InstallInline<g_hkSpawnProjectile, hk_SpawnProjectile, true>(g_base + 0x118F920);
            to1log::Hook("thrown items (spawn)", static_cast<bool>(g_hkSpawnProjectile));
        }
        if (g_hkProjectileThrow) return;
        InstallInline<g_hkProjectileThrow, hk_ProjectileThrow, true>(g_base + 0x0DC38E0);
        to1log::Hook("thrown items", static_cast<bool>(g_hkProjectileThrow));
    }

    // the partner copy's stance as the engine sees it. Npc::IsCrouched exe+47FAC0 ([npc+0x1DD4] demeanor == 3 or
    // cover) and Npc::IsProne exe+47FB30 (demeanor == 4) are NPC vtable slots +0xB58 / +0xB70 (shared by every NPC class); a copy
    // is posed by replay and never changes demeanor, so enemies judged a crouched / prone partner as standing. Consumers:
    // AiVision target rays exe+5DB230 (target vt+0xB70), AI target flags exe+6E0F10 (crouch 4 / prone 8), posture vt+0xE30
    // exe+1CE70E0 -> character snapshot exe+1CEB9B0. Published on the main thread (CoopTick), read on AI job threads.
    static std::atomic<uint8_t>   g_copyStance[kMaxNetPlayers];   // bit0 crouched, bit1 prone
    // the copy's process id: CoopTick (the only clearer) stops while the partner is gone or our player is loading,
    // and the copy's memory goes to the next NPC spawned -- that NPC then answered with the partner's last stance
    static WorkerActor g_copyStanceOf[kMaxNetPlayers];   // the id alone (was address and id)
    // enemy HEARING of the partner. A real player posts the player movement noise 0xB1AD73909357F21C (kind 4) every
    // frame (Player per-frame exe+B0E390 -> AiSoundEventMgr_Post exe+6CB5F0(type, &pos, &{ref,pid}, 1.0f, 0)); an NPC copy only
    // posts the NPC movement noise 0x77E7756CD557B406 (Npc vt+0x5F8 exe+506FC0), whose radius is 0 in every noise map of
    // audio-gameplay.bin (default, clicker, runner, 8E1ACA9A, BCEC2F07): the partner walked and ran in silence for the AI.
    // The copy now posts the player's noise from its own position, instigator = the copy (main thread; the manager locks).
    static bool     g_canPostCopyNoise = false;   // exe+6CB5F0 / exe+133DB30 retail bytes matched (InstallCoopHooks)
    static void PostCopyMoveNoise(uintptr_t copy)   // main thread (PublishCopyStance)
    {
        constexpr uint64_t kPlayerMoveNoise = 0xB1AD73909357F21CULL;
        if (!g_mpHooksActive.load(std::memory_order_acquire) || !g_canPostCopyNoise || !copy) return;
        if (coop::downed::PartnerState() == coop::downed::State::Down) return;   // he lies still
        struct { uint64_t ref; uint32_t pid; uint32_t pad; } h{};   // the engine's process handle {[obj+0x80], [obj+0x94]}
        alignas(16) float loc[8] = {};
        if (!SafeRW(copy + 0x80, &h.ref, 8, false) || !SafeRW(copy + 0x94, &h.pid, 4, false) || !h.ref || !h.pid) return;
        const float* p = GameFn<const float* (__fastcall*)(uintptr_t, float*)>(0x133DB30)(copy + 0x100, loc);   // BoundFrame world locator
        if (!p || !std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2])) return;
        GameFn<void(__fastcall*)(uint64_t, const float*, const void*, float, uint64_t)>(0x6CB5F0)(kPlayerMoveNoise, p, &h, 1.0f, 0ull);
    }
    void PublishCopyStance(int slot, uintptr_t copy, bool crouched, bool prone)
    {
        if (slot < 0 || slot >= kMaxNetPlayers) return;
        // the copy's own crawl demeanor (index 4): exe+1D504E0's check -- count +0x1E60, defs +0x1E68
        uint32_t n = 0; uint64_t def = 0;
        const bool crawl = copy && prone && SafeRW(copy + 0x1E60, &n, 4, false) && n > 4
            && SafeRW(copy + 0x1E68 + 4 * 8, &def, 8, false) && def != 0;
        g_copyStance[slot].store(coop::CopyStanceBits(crouched, prone, crawl), std::memory_order_relaxed);
        g_copyStanceOf[slot].Publish(copy);
        PostCopyMoveNoise(copy);   // every frame while the copy is live
    }
    static int CopyStance(uintptr_t ch)   // -1 = not a partner copy
    {
        for (int i = 0; i < kMaxNetPlayers; ++i)
            if (g_copyStanceOf[i].Matches(ch)) return g_copyStance[i].load(std::memory_order_relaxed);   // same process, not a new one at its address
        return -1;
    }
    static SafetyHookInline g_hkNpcIsCrouched, g_hkNpcIsProne;
    static char __fastcall hk_NpcIsCrouched(uintptr_t ch)
    {
        const int s = CopyStance(ch);
        return s >= 0 ? static_cast<char>((s & 1) != 0) : g_hkNpcIsCrouched.unsafe_fastcall<char>(ch);
    }
    static char __fastcall hk_NpcIsProne(uintptr_t ch)
    {
        const int s = CopyStance(ch);
        return s >= 0 ? static_cast<char>((s & 2) != 0) : g_hkNpcIsProne.unsafe_fastcall<char>(ch);
    }
    // the per-listener audibility test exe+5C4540 (r12 = sound event, r14 = listening NPC) casts the event's instigator
    // with BuddyNpc_Cast exe+57CB60 (class id exe+3DB0568) at exe+5C46CC. A buddy instigator is heard only when the listener
    // already knows the LOCAL player (perception [npc+0x3038] entry, vt+0x188) or within 0.9 m, and only if the buddy AI gate
    // exe+5AF1B0 ([buddy+0x3610]) allows it. The partner copy is spawned from the c-lev-1 buddy spawner, so every noise it makes
    // (movement, its replayed gunshots, a bottle it threw if the copy is the instigator) was filtered like a buddy's. For the copy
    // the cast result is cleared: the normal NPC path runs (exe+5C4796; the 0x9FC buddy bit is already cleared in encounters).
    // AI job threads: no locks / logging.
    static SafetyHookMid g_hkHearBuddyCast;
    static void hk_HearBuddyCast(SafetyHookContext& ctx)
    {
        if (!g_mpHooksActive.load(std::memory_order_acquire)) return;
        if (!ctx.rax || CopyStance(ctx.rax) < 0) return;
        ctx.rax = 0;
    }

    // our player's one-shot AI noises (player-land-medium exe+DE4F57, evade exe+DBBFE2, wade-land exe+E08DE8, impact
    // exe+DD0CC2, the melee / stealth-kill posts in exe+EDA170 / exe+EE1030, ...) all go through AiSoundEventMgr_PostNoise exe+6CB5F0 with
    // our player as the instigator; the partner's copy never posts them, so enemies the other PC runs never heard the partner land, evade,
    // wade or fight. 6CB5F0 is void (no caller reads rax). Every caller passes through; only a pid compare runs for foreign posts (AI
    // job threads too). A post by our player is parked in a lock-free slot (claim 0 -> busy, fill, publish the type), drained on the main
    // thread (TakeLocalPlayerNoises). Installed after the prologue check of 6CB5F0 (that check reads the retail bytes).
    static SafetyHookInline g_hkPostNoise;
    static std::atomic<uint32_t> g_noisePlayerPid{ 0 };
    constexpr int kNoiseSlots = 8;
    constexpr uint64_t kNoiseBusy = ~0ull;
    static std::atomic<uint64_t> g_noiseType[kNoiseSlots];
    static CoopNoiseEntry g_noiseData[kNoiseSlots];
    static uint64_t g_noiseGeneration[kNoiseSlots]{};   // published by g_noiseType
    // rax passed through (rule): exe+DE4F57 / exe+923CA1 call 6CB5F0 right before their own ret, so their callers get its rax
    static uintptr_t __fastcall hk_PostNoise(uint64_t type, const float* pos, const uint8_t* inst, float loud, uint64_t flags)
    {
        if (coop::world::InGlassReplay()) return 0;        // the partner's glass broken here: no second AI noise
        const uint32_t me = g_noisePlayerPid.load(std::memory_order_relaxed);
        float xyz[3];
        if (me && pos && inst && Rd<uint32_t>(reinterpret_cast<uintptr_t>(inst) + 8) == me && CoopIsForwardedNoise(type)
            && SafeRW(reinterpret_cast<uintptr_t>(pos), xyz, sizeof xyz, false)) {   // handle {ref, pid}
            const auto generation = net::session::ConnectionGeneration();
            for (int i = 0; i < kNoiseSlots; ++i) {
                uint64_t cur = g_noiseType[i].load(std::memory_order_relaxed);
                if (cur == type) break;                    // this one is already waiting
                if (cur != 0 || !g_noiseType[i].compare_exchange_strong(cur, kNoiseBusy, std::memory_order_acq_rel)) continue;
                g_noiseGeneration[i] = generation;
                g_noiseData[i] = CoopNoiseEntry{ type, { xyz[0], xyz[1], xyz[2] }, loud, static_cast<uint32_t>(flags) };
                g_noiseType[i].store(type, std::memory_order_release);
                break;
            }
        }
        return g_hkPostNoise.unsafe_fastcall<uintptr_t>(type, pos, inst, loud, flags);   // was void
    }
    int TakeLocalPlayerNoises(uintptr_t player, CoopNoiseEntry* out, int max)
    {
        g_noisePlayerPid.store(player && g_hkPostNoise ? Rd<uint32_t>(player + 0x94) : 0u, std::memory_order_relaxed);
        static uint64_t s_type[8] = {}, s_ms[8] = {};      // at most one post of a type every 60 ms (a held noise is not a stream; shots of an automatic gun come 80 ms apart)
        const uint64_t now = GetTickCount64();
        int n = 0;
        for (int i = 0; i < kNoiseSlots; ++i) {
            const uint64_t t = g_noiseType[i].load(std::memory_order_acquire);
            if (t == 0 || t == kNoiseBusy) continue;
            const CoopNoiseEntry v = g_noiseData[i];
            const auto generation = g_noiseGeneration[i];
            g_noiseType[i].store(0, std::memory_order_release);
            if (generation != net::session::ConnectionGeneration()) continue;
            int k = 0;
            for (int j = 1; j < 8; ++j) if (s_type[j] == t || (s_type[k] != t && s_ms[j] < s_ms[k])) k = j;   // its entry, else the oldest
            if (s_type[k] == t && now - s_ms[k] < 60) continue;
            s_type[k] = t;
            s_ms[k] = now;
            if (out && n < max) out[n++] = v;
        }
        return n;
    }
    void PostCopyNoise(uintptr_t copy, const CoopNoiseEntry& n)
    {
        if (!g_mpHooksActive.load(std::memory_order_acquire) || !g_canPostCopyNoise || !copy) return;
        struct { uint64_t ref; uint32_t pid; uint32_t pad; } h{};   // as PostCopyMoveNoise
        alignas(16) float loc[8] = {};
        if (!SafeRW(copy + 0x80, &h.ref, 8, false) || !SafeRW(copy + 0x94, &h.pid, 4, false) || !h.ref || !h.pid) return;
        const float* p = GameFn<const float* (__fastcall*)(uintptr_t, float*)>(0x133DB30)(copy + 0x100, loc);
        if (!p) return;
        alignas(16) const float at[4] = { n.pos[0], n.pos[1], n.pos[2], p[3] };   // where the partner made it (same world on both PCs)
        GameFn<void(__fastcall*)(uint64_t, const float*, const void*, float, uint64_t)>(0x6CB5F0)(n.type, at, &h, n.loud, n.flags);
    }

    // status effects on characters.
    // (1) A partner's puppet is an NPC: with its buddy bit cleared in encounters a fire attack ran the NPC burn script
    // on it (Character_StartBurnFx exe+520BE0 / the smoulder variant exe+520E80, from the attack path exe+498B75 / 498B8C):
    // flames and NPC screams on a player who never burns here (the player class's is-on-fire, vt+0xBC8 exe+3F2610, is always
    // false). Refused for puppets. The callers ignore rax (exe+498B7A / 59C655 / 3EF0F7 / 534B5A); it is passed through anyway.
    static SafetyHookInline g_hkStartBurnFx, g_hkStartSmoulderFx;
    static uintptr_t __fastcall hk_StartBurnFx(uintptr_t ch, uint64_t hitLoc, float amount)
    {
        if (net::session::IsConnected() && WorkerSlot(ch) >= 0) return 0;
        return g_hkStartBurnFx.unsafe_fastcall<uintptr_t>(ch, hitLoc, amount);
    }
    static uintptr_t __fastcall hk_StartSmoulderFx(uintptr_t ch, uint64_t hitLoc, float amount)
    {
        if (net::session::IsConnected() && WorkerSlot(ch) >= 0) return 0;
        return g_hkStartSmoulderFx.unsafe_fastcall<uintptr_t>(ch, hitLoc, amount);
    }
    // (2) PostAttackMessage exe+3951F0(attackInfo, victim process): the queued 'Attack of every burn / standing-in-fire /
    // spore-cloud tick (exe+35FF40 from the NPC update, npc-deal-flame-damage exe+634770 = the burn script's final 999).
    // On a copy whose AI the other PC runs such a tick lands with 0 damage (the ignite bits +0x8A8 stay): the owner's own
    // ticks reach the copy through the health sync, and two parallel damage streams fed each other hit reactions.
    static SafetyHookInline g_hkPostAttack;
    // merge: also hook of this function (one hook): a replayed enemy throw's fire / gas from a copy is dropped
    // whole (no caller reads rax: exe+3600AC ... 114EFDA).
    static uintptr_t __fastcall hk_PostAttack(uintptr_t ai, uintptr_t victim)
    {
        if (SkipReplayedThrowAttack(ai, victim)) return 0;   // victim
        if (SkipCoopBlast(ai, victim)) return 0;
        if (SkipPartnerFireOnUs(ai, victim)) return 0;   // PostAttack rax unused by its callers
        if (ai && victim && net::session::IsConnected()) {
            uint32_t kind = 0;
            uint64_t weapon = 0;
            if (SafeRW(ai + 0x18, &kind, 4, false) && SafeRW(ai + 0x20, &weapon, 8, false)
                && coop::IsCopyHazardTick(kind, weapon) && coop::enemies::IsFollowerPtr(victim))
                Wr<float>(ai + 0x40, 0.0f);   // the message copies the attack info after this
            // the partner's puppet too: the same fire / gas exists in the partner's world and hurts the partner there
            // (replayed throws, mirrored rain + clouds); a >= 1 tick relayed from here was a second hit
            else if (coop::IsCopyHazardTick(kind, weapon) && WorkerSlot(victim) >= 0) {
                Wr<float>(ai + 0x40, 0.0f);
            }
        }
        return g_hkPostAttack.unsafe_fastcall<uintptr_t>(ai, victim);
    }

    // severed gore on the other PC. (1) Gore_BuildPieceState exe+3BCA40(piece, curState, def, region, outState, severe,
    // headKind): a piece def without area masks gets level severe + 2; Gore_SpawnPiece exe+3C1C90 (spawn-gore-piece, our receiver)
    // passes severe 0 = a severed head arrives mangled (level 2). The receiver asks for 1 once (TakeGoreForceSevere). Callers
    // exe+3BAB87 / 3BADD3 / 3BB018 test al: rax is passed through. (2) Gore_Apply exe+3BE960(out, req, character, mode, attack,
    // lookNow, outPtr): the severed pieces of every applied request are noted for the sender (a severed limb's piece is dropped
    // from character+0x1A40 by GoreState_Normalize exe+3B9230 in this call). Callers read out, not rax; passed through anyway.
    static SafetyHookInline g_hkGoreBuildPiece, g_hkGoreApply;
    static uintptr_t __fastcall hk_GoreBuildPiece(uint64_t piece, uintptr_t cur, uintptr_t def, uintptr_t region, uintptr_t out, uint8_t severe, uint8_t headKind)
    {
        if (!severe && coop::enemies::TakeGoreForceSevere()) severe = 1;
        return g_hkGoreBuildPiece.unsafe_fastcall<uintptr_t>(piece, cur, def, region, out, severe, headKind);
    }
    static uintptr_t __fastcall hk_GoreApply(uintptr_t out, uintptr_t req, uintptr_t ch, uint8_t mode, uintptr_t attack, uint8_t lookNow, uintptr_t outPtr)
    {
        uint8_t st[0xB8];
        const uint32_t generation = coop::enemies::GoreGeneration();
        const bool note = mode && ch && req && net::session::IsConnected() && SafeRW(req + 0x20, st, sizeof st, false) && coop::GoreSevereSlots(st) != 0;
        const uintptr_t r = g_hkGoreApply.unsafe_fastcall<uintptr_t>(out, req, ch, mode, attack, lookNow, outPtr);
        if (note) coop::enemies::NoteGoreApplied(ch, st, generation);
        return r;
    }

    void InstallCoopHooks(bool activate)
    {
        if (g_installed) {
            if (activate) g_mpHooksActive.store(true, std::memory_order_release);
            return;
        }
        g_installed = true;

        to1log::InstallCrashLog();                     // again, in case the game set its own filter after ours
        InstallHealthHook();
        // puppets never run the NPC burn script; copies take no hazard damage-over-time (owner's ticks are synced)
        InstallInline<g_hkStartBurnFx, hk_StartBurnFx>(g_base + 0x520BE0);
        InstallInline<g_hkStartSmoulderFx, hk_StartSmoulderFx>(g_base + 0x520E80);
        InstallInline<g_hkPostAttack, hk_PostAttack>(g_base + 0x3951F0);
        to1log::Hook("burning and hazards", g_hkStartBurnFx && g_hkStartSmoulderFx && g_hkPostAttack);
        {   // partner copy crouch / prone for enemy perception (retail 1.6.0 bytes checked first)
            static const uint8_t kCrouchSig[9] = { 0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9 };
            static const uint8_t kProneSig[11] = { 0x83, 0xB9, 0xD4, 0x1D, 0x00, 0x00, 0x04, 0x0F, 0x94, 0xC0, 0xC3 };
            uint8_t a[sizeof(kCrouchSig)] = {}, b[sizeof(kProneSig)] = {};
            if (SafeRW(g_base + 0x47FAC0, a, sizeof(a), false) && std::memcmp(a, kCrouchSig, sizeof(a)) == 0
                && SafeRW(g_base + 0x47FB30, b, sizeof(b), false) && std::memcmp(b, kProneSig, sizeof(b)) == 0) {
                InstallInline<g_hkNpcIsCrouched, hk_NpcIsCrouched>(g_base + 0x47FAC0);
                InstallInline<g_hkNpcIsProne, hk_NpcIsProne>(g_base + 0x47FB30);
            }
            to1log::Hook("the partner's stance for enemies", g_hkNpcIsCrouched && g_hkNpcIsProne);
        }
        {   // partner copy heard by enemies (retail 1.6.0 bytes checked first)
            static const uint8_t kHearSig[13] = { 0xE8, 0x8F, 0x84, 0xFB, 0xFF, 0x48, 0x89, 0x44, 0x24, 0x40, 0x48, 0x85, 0xC0 };   // call 57CB60; mov [rsp+40],rax; test rax,rax
            static const uint8_t kPostSig[9] = { 0x48, 0x83, 0xEC, 0x68, 0xC4, 0xC1, 0x78, 0x10, 0x08 };
            static const uint8_t kLocSig[10] = { 0x48, 0x89, 0x5C, 0x24, 0x18, 0x57, 0x48, 0x83, 0xEC, 0x50 };
            uint8_t a[sizeof(kHearSig)] = {}, b[sizeof(kPostSig)] = {}, c[sizeof(kLocSig)] = {};
            if (SafeRW(g_base + 0x5C46CC, a, sizeof(a), false) && std::memcmp(a, kHearSig, sizeof(a)) == 0)
                g_hkHearBuddyCast = safetyhook::create_mid(reinterpret_cast<void*>(g_base + 0x5C46D1), hk_HearBuddyCast);
            g_canPostCopyNoise = SafeRW(g_base + 0x6CB5F0, b, sizeof(b), false) && std::memcmp(b, kPostSig, sizeof(b)) == 0
                && SafeRW(g_base + 0x133DB30, c, sizeof(c), false) && std::memcmp(c, kLocSig, sizeof(c)) == 0;
            to1log::Hook("enemies hear the partner", g_hkHearBuddyCast && g_canPostCopyNoise);
            if (g_canPostCopyNoise && !g_hkPostNoise)      // after the prologue check above (it reads the retail bytes)
                InstallInline<g_hkPostNoise, hk_PostNoise>(g_base + 0x6CB5F0);
            to1log::Hook("the partner's noises", static_cast<bool>(g_hkPostNoise));
        }
        {   // severed gore (retail 1.6.0 prologues checked first)
            static const uint8_t kBuildSig[16] = { 0x4C, 0x8B, 0xDC, 0x53, 0x57, 0x41, 0x54, 0x41, 0x55, 0x48, 0x81, 0xEC, 0x18, 0x01, 0x00, 0x00 };
            static const uint8_t kApplySig[16] = { 0x4C, 0x8B, 0xDC, 0x53, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x81 };
            uint8_t a[16] = {}, b[16] = {};
            if (SafeRW(g_base + 0x3BCA40, a, sizeof a, false) && std::memcmp(a, kBuildSig, sizeof a) == 0
                && SafeRW(g_base + 0x3BE960, b, sizeof b, false) && std::memcmp(b, kApplySig, sizeof b) == 0) {
                InstallInline<g_hkGoreBuildPiece, hk_GoreBuildPiece>(g_base + 0x3BCA40);
                InstallInline<g_hkGoreApply, hk_GoreApply>(g_base + 0x3BE960);
            }
            to1log::Hook("severed limbs", g_hkGoreBuildPiece && g_hkGoreApply);
        }

        // Player gunshot sync (Twelve Weeks' PvP shot path): capture our shots, replay the
        // partner's on its puppet (with the player fire sound and bow launch speed), and make
        // the replayed bullets harmless here (hk_CoopBulletHit).
        g_hkShot = safetyhook::create_mid(reinterpret_cast<void*>(g_base + 0x1182D5B), hk_Shot);
        g_hkFireCue = safetyhook::create_mid(reinterpret_cast<void*>(g_base + 0x1184462), hk_FireCue);
        g_hkWeapon_EmitProjectile = safetyhook::create_mid(reinterpret_cast<void*>(g_base + 0x118CEF0), hkWeapon_EmitProjectile);
        {   // exact shot ray; retail 1.6.0 bytes checked first (call [rax+0C50h]; xor edx,edx; lea rcx,[r14+0CE0h])
            static const uint8_t kRaySig[15] = { 0xFF, 0x90, 0x50, 0x0C, 0x00, 0x00, 0x33, 0xD2, 0x49, 0x8D, 0x8E, 0xE0, 0x0C, 0x00, 0x00 };
            uint8_t have[sizeof(kRaySig)] = {};
            g_shotPendSet.store(false, std::memory_order_relaxed);
            if (SafeRW(g_base + 0x118D068, have, sizeof(have), false) && std::memcmp(have, kRaySig, sizeof(have)) == 0)
                g_hkShotRay = safetyhook::create_mid(reinterpret_cast<void*>(g_base + 0x118D06E), hk_ShotRay);
            to1log::Hook("exact shot line", static_cast<bool>(g_hkShotRay));
        }
        InstallInline<g_hkBulletHit, hk_CoopBulletHit>(g_base + 0x11A0280);
        InstallInline<g_hkArrowStick, hk_ArrowStick>(g_base + 0xAFA310);
        // NPC-safe aim frame (a co-op copy firing the partner's flamethrower); retail 1.6.0 bytes checked first
        {
            static const uint8_t kAimCamSig[16] = { 0x48, 0x8B, 0x8E, 0x88, 0x2F, 0x00, 0x00, 0x48, 0x8B, 0x01, 0xFF, 0x90, 0xD0, 0x00, 0x00, 0x00 };
            g_noAimVtbl[0xD0 / 8] = reinterpret_cast<void*>(&NoAimTarget);
            for (uint32_t i = 0; i < kNoAimSlots; ++i) { g_noAimCam[i].vtbl = g_noAimVtbl; g_noAimCamPtr[i] = &g_noAimCam[i]; }
            uint8_t have[sizeof(kAimCamSig)] = {};
            if (SafeRW(g_base + 0x117EFA2, have, sizeof(have), false) && std::memcmp(have, kAimCamSig, sizeof(have)) == 0)
                g_hkAimFrameNoPlayer = safetyhook::create_mid(reinterpret_cast<void*>(g_base + 0x117EFA2), hk_AimFrameNoPlayer);
            to1log::Hook("the partner's flamethrower", static_cast<bool>(g_hkAimFrameNoPlayer));
        }
        InstallInline<g_hkDoorOpen, hk_DoorOpen>(g_base + 0xB63250);   // co-op door sync
        // Thrown items (bottles, bricks, molotovs, pipe / smoke / stun bombs): our throws go to the
        // partner (NEVT_THROWPROJECTILE), whose game throws the same item from the same spot with
        // the same velocity (net-replication, "throw-projectile"). Twelve Weeks' own throw sync.
        InstallThrowHook();
        // enemy throws (capture) + the replayed throw's explosion / gas / fire made harmless here
        InstallInline<g_hkEmitThrown, hk_EmitThrown>(g_base + 0x11B6ED0);
        InstallInline<g_hkEmitGrenade, hk_EmitGrenade>(g_base + 0x11AC770);
        to1log::Hook("enemy throws", g_hkEmitThrown && g_hkEmitGrenade);
        {   // retail 1.6.0 prologue checked first
            static const uint8_t kDropSig[16] = { 0x4C, 0x8B, 0xDC, 0x55, 0x53, 0x41, 0x56, 0x49, 0x8D, 0x6B, 0xD8, 0x48, 0x81, 0xEC, 0x10, 0x01 };
            uint8_t have[sizeof(kDropSig)] = {};
            if (SafeRW(g_base + 0x488C20, have, sizeof(have), false) && std::memcmp(have, kDropSig, sizeof(have)) == 0)
                InstallInline<g_hkDropGrenade, hk_DropGrenade>(g_base + 0x488C20);
            to1log::Hook("grenade dropped by an enemy", static_cast<bool>(g_hkDropGrenade));
        }
        {   // partner gun skins (WeaponLookScope); retail 1.6.0 prologue checked first
            static const uint8_t kSpawnCoreSig[16] = { 0x48, 0x89, 0x5C, 0x24, 0x10, 0x57, 0x48, 0x81, 0xEC, 0x50, 0x02, 0x00, 0x00, 0x48, 0x8B, 0x05 };
            uint8_t have[sizeof(kSpawnCoreSig)] = {};
            if (SafeRW(g_base + 0x115E610, have, sizeof(have), false) && std::memcmp(have, kSpawnCoreSig, sizeof(have)) == 0)
                InstallInline<g_hkWeaponSpawnCore, hk_WeaponSpawnCore>(g_base + 0x115E610);
            to1log::Hook("the partner's weapon skins", static_cast<bool>(g_hkWeaponSpawnCore));
        }
        {   // blasts on the partner's copy, and the two roles; retail 1.6.0 prologues checked first
            static const uint8_t kBlastSig[16] = { 0x40, 0x53, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x70, 0x48 };
            static const uint8_t kRoleSig[16] = { 0x40, 0x53, 0x56, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x49, 0x8B, 0xF1, 0x49, 0x8B, 0xD8, 0x48, 0x8B };
            uint8_t a[16] = {}, b[16] = {};
            if (SafeRW(g_base + 0x3DE060, a, sizeof a, false) && std::memcmp(a, kBlastSig, sizeof a) == 0)
                InstallInline<g_hkBlastDamage, hk_BlastDamage>(g_base + 0x3DE060);
            to1log::Hook("blasts on the partner", static_cast<bool>(g_hkBlastDamage));
            if (SafeRW(g_base + 0x68BA90, b, sizeof b, false) && std::memcmp(b, kRoleSig, sizeof b) == 0)
                InstallInline<g_hkRoleFilter, hk_RoleFilter>(g_base + 0x68BA90);
            to1log::Hook("enemies advance and flank", static_cast<bool>(g_hkRoleFilter));
        }
        InstallInline<g_hkInfBurstAttack, hk_InfBurstAttack>(g_base + 0x5A0F20);
        InstallInline<g_hkInfBurstDeath, hk_InfBurstDeath>(g_base + 0x5A12B0);
        to1log::Hook("infected bursts", g_hkInfBurstAttack && g_hkInfBurstDeath);
        to1log::Hook("shots", g_hkShot && g_hkFireCue && g_hkWeapon_EmitProjectile && g_hkBulletHit);

        InstallInline<g_hkCompositeMotionApply, hk_CompositeMotionApply>(g_base + 0x1E0D600);
        InstallInline<g_hkAnimLayerCurInst, hk_AnimLayerCurInst>(g_base + 0x1601830);
        g_dJointOob = 0;
        InstallInline<g_hkJointLocator, hk_JointLocator>(g_base + 0x1353B80);
        InstallInline<g_hkJointEval, hk_JointEval>(g_base + 0x1353420);

        for (int i = 0; i < kGuardCount; ++i) g_guardHits[i] = 0;
        InstallInline<g_hkUpdateRootLocator, hk_UpdateRootLocator>(g_base + 0x1D59650);
        InstallInline<g_hkTeleportToBoundFrame, hk_TeleportToBoundFrame>(g_base + 0x1D58840);
        InstallInline<g_hkNpcLegIkMode, hk_NpcLegIkMode>(g_base + 0x6A3170);
        InstallInline<g_hkNpcFootPlantParams, hk_NpcFootPlantParams>(g_base + 0x4FC3A0);
        InstallInline<g_hkApproxPathUsesTap, hk_ApproxPathUsesTap>(g_base + 0x1CDE8F0);
        InstallInline<g_hkCompositeBindPhysFx, hk_CompositeBindPhysFx>(g_base + 0x1E078E0);
        InstallInline<g_hkHandleResolve, hk_HandleResolve>(g_base + 0x15F9980);

        // hook HideAllUninvolvedCharacters itself (covers the death path exe+B5DF40, which only
        // tail-jumps here, and the grab-kill melee event exe+EE14FB). Retail 1.6.0 prologue checked first.
        {
            static const uint8_t kHideAllSig[36] = {
                0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x48, 0x89, 0x7C, 0x24, 0x18, 0x55, 0x41, 0x54,
                0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x8D, 0x6C, 0x24, 0x90, 0x48, 0x81, 0xEC, 0x70, 0x01, 0x00, 0x00 };
            uint8_t have[sizeof(kHideAllSig)] = {};
            if (SafeRW(g_base + 0x4AC6D0, have, sizeof(have), false) && std::memcmp(have, kHideAllSig, sizeof(have)) == 0)
                InstallInline<g_hkHideAllUninvolved, hk_HideAllUninvolved>(g_base + 0x4AC6D0);
            else
                to1log::Hook("enemies stay visible in grabs", false);
        }

        to1log::Hook("the partner's copy", g_hkCompositeMotionApply && g_hkAnimLayerCurInst && g_hkJointLocator && g_hkJointEval && g_hkUpdateRootLocator
            && g_hkTeleportToBoundFrame && g_hkNpcLegIkMode && g_hkNpcFootPlantParams);
        to1log::Hook("engine guards", g_hkApproxPathUsesTap && g_hkCompositeBindPhysFx && g_hkHandleResolve);
        to1log::HookSummary();
        if (activate) g_mpHooksActive.store(true, std::memory_order_release);
    }

    void RemoveMultiplayerHooks()
    {
        if (!g_mpHooksActive.exchange(false, std::memory_order_acq_rel)) return;
        g_guardedReplayEnemy.Publish(0);
        g_allowReplayDamage.store(false, std::memory_order_relaxed);
        {
            std::lock_guard lock(g_shotLock);
            g_shotPendSet.store(false, std::memory_order_relaxed);
        }
        g_localActor.Publish(0);
        g_localGunId.store(0, std::memory_order_relaxed);
        for (int i = 0; i < kMaxNetPlayers; ++i) {
            ClearPendingShot(i);
            g_copyStanceOf[i].Publish(0);
        }
        g_noisePlayerPid.store(0, std::memory_order_relaxed);
        for (auto& t : g_noiseType) {
            auto state = t.load(std::memory_order_acquire);
            if (state != kNoiseBusy) t.compare_exchange_strong(state, 0, std::memory_order_acq_rel);
        }

    }

}
