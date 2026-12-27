// Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
#include "net-engine.hpp"
#include "coop/backpack-logic.hpp"
#include "coop/aggro-logic.hpp"     // HitTravelDir
#include "net-player.hpp"
#include "net-patches.hpp"
#include "net-debug.hpp"
#include "safe-mem.hpp"
#include "coop/nrlook.hpp"   // DecideCopyFlashlight

#include <cmath>

namespace net::engine {

    void StopMeleeAction(StringId64 entity)
    {
        StringId64 currentMeleeAction = MELEE::GET_CURRENT_MELEE_ACTION(entity);
        if (currentMeleeAction != 0)
            DC::Call<"stop-melee-action">(entity);
    }

    static uintptr_t GuardedWeaponIdPtr(uintptr_t weapon, char* tmp24);
    StringId64 GetPlayerWeaponId(uintptr_t playerPtr)
    {
        const auto weapon = GetPlayerWeapon(playerPtr);
        if (!San(weapon)) return 0;
        char tmp[24]{};
        const auto result = GuardedWeaponIdPtr(weapon, tmp);
        return San(result) ? Rd<uint64_t>(result) : 0;
    }

    // GetPlayerWeaponId's first two steps, guarded -- [player+0x2F60] with Rd,
    // then exe+BDC1F0 under SEH (no game pointer is dereferenced inside the __try).
    uintptr_t GetPlayerWeapon(uintptr_t playerPtr)
    {
        const uintptr_t v3 = playerPtr ? Rd<uintptr_t>(playerPtr + 12128) : 0;
        if (!San(v3)) return 0;
        const auto getWeapon = GameFn<uintptr_t(__fastcall*)(uintptr_t)>(0xBDC1F0);
        __try { return getWeapon(v3); }
        __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    }

    __declspec(noinline) static uintptr_t HeldAt(uintptr_t list, int i)
    {
        const auto get = GameFn<uintptr_t(__fastcall*)(uintptr_t, int)>(0x1E236A0);
        __try { return get(list, i); }
        __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    }
    __declspec(noinline) static uintptr_t ReadObject(uintptr_t (__fastcall* get)(uintptr_t), uintptr_t obj)
    {
        if (!San(obj) || !San(reinterpret_cast<uintptr_t>(get))) return 0;
        __try { return get(obj); }
        __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    }

    uintptr_t GetHeldFirearm(uintptr_t process)
    {
        if (!San(process)) return 0;

        const uintptr_t list = Rd<uintptr_t>(process + 0x3020);
        if (!San(list)) return 0;

        const uint32_t count = Rd<uint32_t>(list + 0xA0);
        if (!count || count > 64) return 0;

        auto asWeapon = GameFn<uintptr_t(__fastcall*)(uintptr_t)>(0x1160970);
        auto isFirearm = GameFn<uintptr_t(__fastcall*)(uintptr_t)>(0x11619F0);

        for (uint32_t i = 0; i < count; ++i) {
            const uintptr_t held = HeldAt(list, static_cast<int>(i));
            if (!held) continue;
            const uintptr_t weapon = ReadObject(asWeapon, held);
            if (San(weapon) && ReadObject(isFirearm, weapon)) return weapon;
        }
        return 0;
    }

    bool ArmLaunchVelocity(uintptr_t weapon, const float* vel3)
    {
        if (!weapon || !vel3) return false;

        float lenSq = 0.0f;
        for (int i = 0; i < 3; ++i) {
            if (!std::isfinite(vel3[i])) return false;
            lenSq += vel3[i] * vel3[i];
        }
        if (!std::isfinite(lenSq) || lenSq <= 0.0f) return false;

        alignas(16) float vel[4] = { vel3[0], vel3[1], vel3[2], 0.0f };
        return San(weapon) && SafeRW(weapon + 0xF40, vel, sizeof vel, true)
            && Wr<uint8_t>(weapon + 0xF30, 1);
    }

    StringId64 GetMeleeAction(uintptr_t playerPtr)
    {
        if (playerPtr == 0) return 0;
        uintptr_t vtable = Rd<uintptr_t>(playerPtr);
        auto getMeleeAction = reinterpret_cast<uintptr_t(__fastcall*)(uintptr_t)>(
            Rd<uintptr_t>(vtable + 3728));
        uintptr_t result = ReadObject(getMeleeAction, playerPtr);
        if (!result) return 0;

        auto getSymbol = GameFn<uintptr_t(__fastcall*)(uintptr_t)>(0xEDE220);
        return Rd<uint64_t>(ReadObject(getSymbol, result));
    }

    // an AV swallowed inside the attack dispatch leaves the engine mid-message (the [crash] filter never
    // sees it) and the game dies later somewhere else: name the first one. Cold path, exceptions only.
    static int AttackFaultFilter(EXCEPTION_POINTERS* ep)
    {
        static volatile long s_logged = 0;
        if (ep && ep->ExceptionRecord && _InterlockedExchange(&s_logged, 1) == 0) {
            const EXCEPTION_RECORD& er = *ep->ExceptionRecord;
            TO1_LOG("[crash] survived: exception %08lX at exe+%llX while a hit was applied (data %016llX)\n", er.ExceptionCode,
                static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(er.ExceptionAddress) - g_base),
                static_cast<unsigned long long>(er.NumberParameters >= 2 ? er.ExceptionInformation[1] : 0));
        }
        return EXCEPTION_EXECUTE_HANDLER;
    }

    bool FireAttack(uintptr_t target, uintptr_t attacker, uint64_t weapon, uint64_t ammo, float damage, bool headshot)
    {
        if (!target || !attacker) return false;

        auto ctor = (uintptr_t(__fastcall*)(uintptr_t, int))(g_base + 0x394C10);
        auto fire = (uint8_t(__fastcall*)(uintptr_t, uintptr_t))(g_base + 0x395360);

        uint8_t* ai = (uint8_t*)calloc(1, 2700);
        if (!ai) return false;
        ctor((uintptr_t)ai, 0);  // 0 = bullet

        *(uintptr_t*)(ai + 8) = Rd<uintptr_t>(attacker + 128);  // attacker handle (safe Rd/SafeRW)
        *(uint32_t*)(ai + 16) = Rd<uint32_t>(attacker + 148);   // attacker instance
        *(uint64_t*)(ai + 32) = weapon;
        *(uint64_t*)(ai + 40) = ammo;
        *(float*)(ai + 64) = damage;
        if (!SafeRW(target + 256, ai + 272, 80, false) || !SafeRW(target + 256, ai + 2272, 80, false)
            || !SafeRW(attacker + 256, ai + 2384, 80, false)) { free(ai); return false; }
        *(uint32_t*)(ai + 2464) = 1;       // projectile type
        *(uint64_t*)(ai + 2472) = weapon;
        *(uint8_t*)(ai + 2484) = headshot ? 0x01 : 0x00;

        uint8_t result = 0;
        __try { result = fire((uintptr_t)ai, target); }
        __except (AttackFaultFilter(GetExceptionInformation())) {}

        free(ai);
        return result != 0;
    }

    // 0x120 is where the engine reads the hit's travel direction (exe+701610); the 80-byte copy of the victim's frame left
    // its parent's place there (0,0,0), so every replayed bullet / kill reacted as if shot along world +X (exe+600210 turns the body to it).
    static void SetAttackTravelDir(uint8_t* ai, uintptr_t posSource, const float hit[3])
    {
        float from[3], dir[4] = {};
        if (SafeRW(posSource + 0x130, from, sizeof from, false) && coop::HitTravelDir(from, hit, dir)) memcpy(ai + 0x120, dir, sizeof dir);
    }

    // The attack dispatch (0x395360) wraps the attack info in an "Attack" event and sends it to
    // the victim at once. Its return value is NOT "accepted": a test (M3.10) showed
    // Twelve Weeks' bullet layout returning 0 while the enemy took the damage and played its hit
    // reaction. Callers judge an attack by the victim's health. A melee attack modelled field by
    // field on real ones (victim pointers, melee flags at 0x8A8) crashed the game; dropped.
    //   kind 0  Twelve Weeks' FireAttack layout (bullet)   -- lands, with a hit reaction
    //   kind 1  the same layout as a melee attack           -- ran without crashing in co-op
    //                                                          (M3.9); whether it lands: test
    bool FireAttackEx(uintptr_t target, uintptr_t identity, uintptr_t posSource, uint64_t weapon, float damage, int kind)
    {
        if (!target || !identity) return false;
        if (!posSource) posSource = identity;

        auto ctor = (uintptr_t(__fastcall*)(uintptr_t, int))(g_base + 0x394C10);
        auto fire = (uint8_t(__fastcall*)(uintptr_t, uintptr_t))(g_base + 0x395360);

        uint8_t* ai = (uint8_t*)calloc(1, 2700);
        if (!ai) return false;
        ctor((uintptr_t)ai, kind);                                // attack kind at +0x18

        *(uintptr_t*)(ai + 8) = Rd<uintptr_t>(identity + 128);    // attacker handle (safe Rd/SafeRW)
        *(uint32_t*)(ai + 16) = Rd<uint32_t>(identity + 148);     // attacker instance
        *(uint64_t*)(ai + 32) = weapon;
        *(float*)(ai + 64) = damage;
        if (!SafeRW(target + 256, ai + 272, 80, false) || !SafeRW(target + 256, ai + 2272, 80, false)
            || !SafeRW(posSource + 256, ai + 2384, 80, false)) { free(ai); return false; }
        // bullets only: with a direction a replayed melee hit would start to play the engine's melee reaction (exe+605F30), never tried yet
        if (float at[3]; kind == 0 && SafeRW(target + 0x130, at, sizeof at, false)) { at[1] += 1.2f; SetAttackTravelDir(ai, posSource, at); }
        *(uint32_t*)(ai + 2464) = kind == 0 ? 1 : 0;             // projectile type (bullets only)
        *(uint64_t*)(ai + 2472) = weapon;

        uint8_t result = 0;
        __try { result = fire((uintptr_t)ai, target); }
        __except (AttackFaultFilter(GetExceptionInformation())) {}

        free(ai);
        return result != 0;
    }

    // bullet attack with real impact position & AttackInfo hit-zone metadata (knee/limb/head).
    bool FireAttackDetailed(uintptr_t target, uintptr_t identity, uintptr_t posSource, uint64_t weapon, float damage, const DetailedHitParams& hp)
    {
        if (!target || !identity) return false;
        if (!posSource) posSource = identity;

        auto ctor = (uintptr_t(__fastcall*)(uintptr_t, int))(g_base + 0x394C10);
        auto fire = (uint8_t(__fastcall*)(uintptr_t, uintptr_t))(g_base + 0x395360);

        uint8_t* ai = (uint8_t*)calloc(1, 2700);
        if (!ai) return false;
        ctor((uintptr_t)ai, 0);                                   // 0 = bullet

        *(uintptr_t*)(ai + 8) = Rd<uintptr_t>(identity + 128);    // attacker handle (safe Rd/SafeRW)
        *(uint32_t*)(ai + 16) = Rd<uint32_t>(identity + 148);     // attacker instance
        *(uint64_t*)(ai + 32) = weapon;
        *(float*)(ai + 64) = damage;
        *(uint32_t*)(ai + 0x44) = hp.hasHitRecord ? 1u : 0u;      // hitCount so exe+39588B reads +0x110

        if (!SafeRW(target + 256, ai + 272, 80, false) || !SafeRW(target + 256, ai + 2272, 80, false)
            || !SafeRW(posSource + 256, ai + 2384, 80, false)) { free(ai); return false; }

        // Place impact at targetPos + relPos (safe finite check) in both +0x110 (hit record) and +0x910 (transform pos)
        float tPos[3] = {};
        if (SafeRW(target + 0x130, tPos, sizeof tPos, false)
            && std::isfinite(tPos[0]) && std::isfinite(tPos[1]) && std::isfinite(tPos[2])
            && std::isfinite(hp.relPos[0]) && std::isfinite(hp.relPos[1]) && std::isfinite(hp.relPos[2])) {
            const float wx = tPos[0] + hp.relPos[0];
            const float wy = tPos[1] + hp.relPos[1];
            const float wz = tPos[2] + hp.relPos[2];
            if (hp.hasHitRecord) {
                float hitPos4[4] = { wx, wy, wz, 1.0f };
                memcpy(ai + 0x110, hitPos4, sizeof hitPos4);
                if (std::isfinite(hp.hitDir[0]) && std::isfinite(hp.hitDir[1]) && std::isfinite(hp.hitDir[2])) {
                    float dir4[4] = { hp.hitDir[0], hp.hitDir[1], hp.hitDir[2], 0.0f };
                    memcpy(ai + 0x130, dir4, sizeof dir4);
                }
                *(uint64_t*)(ai + 0x150) = hp.entry40;
            }
            float impactPos3[3] = { wx, wy, wz };
            memcpy(ai + 0x910, impactPos3, sizeof impactPos3);
            SetAttackTravelDir(ai, posSource, impactPos3);
        }

        *(uint64_t*)(ai + 0x8D0) = hp.hitPart;
        *(uint16_t*)(ai + 0x930) = hp.hitJointIdx;
        *(uint8_t*)(ai + 0x932)  = hp.hasHitJoint;
        *(uint32_t*)(ai + 2464)  = hp.pellets ? 3 : 1;            // projectile type: 3 shotgun pellets (exe+1157322), 1 bullet
        *(uint64_t*)(ai + 2472)  = weapon;
        *(uint8_t*)(ai + 0x9B4)  = hp.hitFlags9B4;
        *(uint8_t*)(ai + 0x9B5)  = hp.hitFlags9B5;

        uint8_t result = 0;
        __try { result = fire((uintptr_t)ai, target); }
        __except (AttackFaultFilter(GetExceptionInformation())) {}

        free(ai);
        return result != 0;
    }

    // (A melee attack built by hand that names a real melee move -- +0x968 -- crashed the game
    // twice, M3.15 / M3.16: the victim's melee path needs per-swing objects that only exist
    // during a real swing. Partner melee is replayed through the victim's animation instead.)

    // Fix for puppet weapon in hands

    float GetWeaponIkFade(uintptr_t player)
    {
        if (!player) return 0.0f;
        const uintptr_t ctrl = Rd<uintptr_t>(player + 0x2FC8);
        if (!ctrl) return 0.0f;
        const uintptr_t vt = Rd<uintptr_t>(ctrl);
        if (!vt) return 0.0f;
        const uintptr_t fn = Rd<uintptr_t>(vt + 0x238);
        if (!fn) return 0.0f;

        float f;
        __try { f = reinterpret_cast<float(__fastcall*)(uintptr_t)>(fn)(ctrl); }
        __except (EXCEPTION_EXECUTE_HANDLER) { return 0.0f; }
        if (!(f > 0.0f)) return 0.0f;      // also rejects NaN
        return (f > 1.0f) ? 1.0f : f;
    }

    namespace {
        struct ProcessRef { uintptr_t handle; uint32_t instanceId; uint32_t pad; };

        using AttachFn = char(__fastcall*)(uintptr_t obj, const char* file, int line,
            const char* func, const ProcessRef* parent,
            StringId64 attachPoint, const float* offsetXform);

        StringId64 CurrentAttachPoint(uintptr_t obj)
        {
            if (!obj) return 0;
            static auto getAp = GameFn<uint64_t * (__fastcall*)(uintptr_t, uint64_t*)>(0x1CD4870);
            uint64_t sid = 0;
            getAp(obj, &sid);
            return sid;
        }
    }

    StringId64 GetWeaponAttachPoint(uintptr_t weaponObj)
    {
        if (!weaponObj) return 0;
        __try { return CurrentAttachPoint(weaponObj); }
        __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    }

    uintptr_t GetNpcWeapon(uintptr_t npc)
    {
        if (!npc) return 0;
        const uintptr_t vt = Rd<uintptr_t>(npc);
        if (!vt) return 0;
        const uintptr_t fn = Rd<uintptr_t>(vt + 0xD38);
        if (!fn) return 0;
        return ReadObject(reinterpret_cast<uintptr_t(__fastcall*)(uintptr_t)>(fn), npc);
    }

    // the held weapon's id of a character (an NPC copy too), every game read guarded: Rd for the vtable slot,
    // SEH around each engine call (no raw game-pointer deref inside the __try), Rd for the id it points at.
    // One guarded call per helper (two in one function would look like SafeRW to the .pdata shape check).
    __declspec(noinline) static uintptr_t GuardedWeaponOf(uintptr_t character, uintptr_t fn)
    {
        __try { return reinterpret_cast<uintptr_t(__fastcall*)(uintptr_t)>(fn)(character); }
        __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    }
    __declspec(noinline) static uintptr_t GuardedWeaponIdPtr(uintptr_t weapon, char* tmp24)
    {
        const auto getWeaponId = GameFn<uintptr_t(__fastcall*)(uintptr_t, char*)>(0x1163D80);
        __try { return getWeaponId(weapon, tmp24); }
        __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    }
    uintptr_t GetCharacterWeaponGuarded(uintptr_t character)
    {
        if (!San(character)) return 0;
        const uintptr_t vt = Rd<uintptr_t>(character);
        const uintptr_t fn = San(vt) ? Rd<uintptr_t>(vt + 0xD38) : 0;
        if (!San(fn)) return 0;
        const uintptr_t weapon = GuardedWeaponOf(character, fn);
        return San(weapon) ? weapon : 0;
    }
    StringId64 GetCharacterWeaponIdGuarded(uintptr_t character)
    {
        const uintptr_t weapon = GetCharacterWeaponGuarded(character);
        if (!weapon) return 0;
        char tmp[24] = {};
        const uintptr_t idPtr = GuardedWeaponIdPtr(weapon, tmp);
        return San(idPtr) ? Rd<uint64_t>(idPtr) : 0;
    }

    bool IsAimSideSwapped(uintptr_t player)
    {
        // Player::GunSide, DWORD at 0x4820. 1 = default, 0 = swapped.
        uint32_t side = 1;
        return San(player) && SafeRW(player + 0x4820, &side, sizeof side, false) && side == 0;
    }

    bool AttachWeaponToCorrectHand(uintptr_t character, uint64_t weaponSid, bool mirrored)
    {
        if (!character || !weaponSid) return false;

        const uintptr_t weapon = GetNpcWeapon(character);
        if (!weapon) return false;

        static auto getArmIndex = GameFn<bool(__fastcall*)(uint64_t, uintptr_t)>(0x1161390);
        static auto weaponAnimType = GameFn<uint32_t(__fastcall*)(uintptr_t)>(0x1163A40);

        bool wantRight = getArmIndex(weaponSid, 0);

        if (mirrored && weaponAnimType(weapon) == 1)
            wantRight = !wantRight;

        const StringId64 want = wantRight ? SID("rightHand") : SID("leftHand");

        if (CurrentAttachPoint(weapon) == want) return true;

        const ProcessRef owner{
            Rd<uintptr_t>(character + 0x80),
            Rd<uint32_t>(character + 0x94), 0 };
        if (!owner.handle || !owner.instanceId) return false;

        alignas(16) static const float kIdentityXform[8] = { 0, 0, 0, 0, 0, 0, 0, 1.0f };

        static auto attach = GameFn<AttachFn>(0x1CD2140);
        const bool ok = attach(weapon, "", 0, "", &owner,
            want, kIdentityXform) != 0;
        if (!ok) {
            static uint32_t fails = 0;
            if ((fails++ % 120) == 0)
                TO1_LOG("[wpn] re-parent of %016llX to %s hand FAILED (%u)\n",
                    static_cast<unsigned long long>(weaponSid),
                    wantRight ? "right" : "left", fails);
        }
        return ok;
    }

    // holster the copy's weapon the way the engine does for NPCs (exe+9105C0, the remote-character holster path, calls the
    // same three): Weapon_GetHolsterFor(weapon, info, character, slot 0) -- for a non-player it takes the art def's default holster
    // set +0x150 (the player cast exe+DA5C20 is null) -- info+8 = holster attach point, info+0x20 = offset; WeaponHolster_GetOffset
    // turns it into the attach xform; Attachable_AttachTo re-parents. One SEH-guarded engine call per helper (see GuardedWeaponOf).
    __declspec(noinline) static bool GuardedHolsterInfo(uintptr_t weapon, uint8_t* info, uintptr_t character, int slot)
    {
        const auto getHolster = GameFn<void(__fastcall*)(uintptr_t, uint8_t*, uintptr_t, int)>(0x1161F20);
        __try { getHolster(weapon, info, character, slot); return true; }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    }
    __declspec(noinline) static bool GuardedHolsterXform(uint8_t* info, float* xf, uintptr_t character)
    {
        const auto getOffset = GameFn<float*(__fastcall*)(uint8_t*, float*, uintptr_t)>(0x1160EB0);
        __try { getOffset(info, xf, character); return true; }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    }
    __declspec(noinline) static bool GuardedAttach(uintptr_t obj, const ProcessRef* owner, StringId64 point, const float* xf)
    {
        const auto attach = GameFn<AttachFn>(0x1CD2140);
        __try { return attach(obj, "", 0, "", owner, point, xf) != 0; }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    }
    // use the actual player's art profile (+0x158 can differ from the NPC +0x150)
    // and inventory slot. During a swap, only accept the profile that matches the visible mount.
    bool ReadBackMount(uintptr_t weapon, uintptr_t player, int slot, CoopBackMount& mount)
    {
        mount = {};
        if (!San(weapon) || !San(player) || slot < 0 || slot >= 8) return false;
        const auto point = GetWeaponAttachPoint(weapon);
        if (!coop::backpack::MountPointIndex(point)) return false;
        alignas(16) uint8_t info[0xC0] = {};
        alignas(16) float xf[8] = {};
        if (!GuardedHolsterInfo(weapon, info, player, slot)) return false;
        StringId64 expected = 0;
        std::memcpy(&expected, info + 8, sizeof expected);
        if (expected != point || !GuardedHolsterXform(info, xf, player)) return false;
        mount = coop::backpack::EncodeBackMount(point, xf);
        return mount.point != 0;
    }
    StringId64 AttachBackMount(uintptr_t weapon, uintptr_t character, const CoopBackMount& mount)
    {
        if (!San(weapon) || !San(character)) return 0;
        alignas(16) float xf[8] = {};
        const StringId64 point = coop::backpack::DecodeBackMount(mount, xf);
        if (!point) return 0;
        const ProcessRef owner{ Rd<uintptr_t>(character + 0x80), Rd<uint32_t>(character + 0x94), 0 };
        if (!owner.handle || !owner.instanceId) return 0;
        return GuardedAttach(weapon, &owner, point, xf) ? point : 0;
    }
    StringId64 HolsterWeaponObject(uintptr_t weapon, uintptr_t character, int slot)
    {
        if (!San(weapon) || !San(character)) return 0;
        alignas(16) uint8_t info[0xC0] = {};       // GetHolsterFor writes 0xAC bytes
        if (!GuardedHolsterInfo(weapon, info, character, slot)) return 0;
        StringId64 point = 0;
        std::memcpy(&point, info + 8, sizeof point);
        if (!point) return 0;
        if (GetWeaponAttachPoint(weapon) == point) return point;   // already there (called every frame while holstered)
        alignas(16) float xf[8] = { 0, 0, 0, 0, 0, 0, 0, 1.0f };
        if (!GuardedHolsterXform(info, xf, character)) return 0;
        const ProcessRef owner{ Rd<uintptr_t>(character + 0x80), Rd<uint32_t>(character + 0x94), 0 };
        if (!owner.handle || !owner.instanceId) return 0;
        return GuardedAttach(weapon, &owner, point, xf) ? point : 0;   // unknown point on this rig: AttachTo refuses (exe+15F5200)
    }

    __declspec(noinline) static int GuardedFindJoint(uintptr_t obj, StringId64 joint)
    {
        const auto find = GameFn<int(__fastcall*)(uintptr_t, StringId64)>(0x1B01BE0);
        __try { return find(obj, joint); }
        __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
    }
    // The game's own backpack class makes these hooks in code (exe+1159600). Our prop is a plain attachable, its hook table
    // [obj+0x1F0] { room, count, entries } is empty (ProcessBackpack itself crashes on our spawn block, see EnsureBackpackProp)
    static bool GiveBackpackHooks(uintptr_t bag)
    {
        struct alignas(64) Hook { float xf[8] = { 0, 0, 0, 0, 0, 0, 0, 1.0f }; StringId64 point = 0; uint64_t held = 0; int16_t joint = 0; };   // exe+15F4B50
        static_assert(sizeof(Hook) == 0x40);
        static constexpr StringId64 kHooks[][2] = {
            { SID("targRifle"), SID("rifle_attach") }, { SID("targRifle2"), SID("rifle2_attach") }, { SID("targBow"), SID("bow_attach") },
            { 0x315FA66618719A30ull, SID("one_hand_attach_machete") }, { 0x1E76AB0896D6EC54ull, SID("one_hand_attach_hatchet") },
            { 0xE12A18ABC1B7A537ull, SID("one_hand_attach_axe") }, { 0xFAD1A2ABD0278BB4ull, SID("one_hand_attach_bat") },
            { 0x88A86B68CAF9C67Dull, SID("one_hand_attach_pipe") } };
        const uintptr_t table = Rd<uintptr_t>(bag + 0x1F0);
        if (!San(table)) return false;
        if (Rd<uint32_t>(table + 4)) return true;   // it has them
        Hook* h = nullptr;
        uint32_t n = 0;
        for (const auto& [point, joint] : kHooks)
            if (const int j = GuardedFindJoint(bag, joint); j >= 0) {   // Abby's bag has no joint for a bow: that stays on the body
                // never freed: a killed prop can read it for another frame. The heap move leaves pointers outside its block alone (exe+15F6720)
                if (!h) h = new Hook[std::size(kHooks)];
                h[n].point = point;
                h[n++].joint = static_cast<int16_t>(j);
            }
        return n && Wr(table + 8, h) && Wr(table, n) && Wr(table + 4, n);
    }
    // exe+AFC740: long guns and bows sit straight on their hook, a melee weapon's holster entry names hook and offset; the rest stays on the body
    StringId64 HangOnBackpack(uintptr_t weapon, uintptr_t bag, int slot, bool abbyRig)
    {
        const uint64_t id = Rd<uint64_t>(weapon + 0x840);
        const uintptr_t def = id ? static_cast<uintptr_t>(DC::Call<"lookup-weapon-art-def">(id, 1ull)) : 0;   // 1 = 0 for an unknown id
        alignas(16) float xf[8] = { 0, 0, 0, 0, 0, 0, 0, 1.0f };
        StringId64 hook = 0;
        switch (Rd<uint32_t>(def + 0x2C)) {                        // exe+1163A40
        case 2: case 3: hook = slot == 1 ? SID("targRifle2") : SID("targRifle"); break;
        case 8: hook = SID("targBow"); break;
        case 6: case 7: {
            uintptr_t set = abbyRig ? Rd<uintptr_t>(def + 0x158) : 0;   // exe+1162DF0
            if (!set) set = Rd<uintptr_t>(def + 0x150);
            const uintptr_t entry = Rd<uintptr_t>(set + (slot == 1 ? 0x58 : 0x50));
            hook = Rd<StringId64>(entry + 0x68);
            if (hook && !SafeRW(entry + 0x70, xf, sizeof xf, false)) return 0;
        }
        }
        const ProcessRef owner{ Rd<uintptr_t>(bag + 0x80), Rd<uint32_t>(bag + 0x94), 0 };
        if (!hook || !owner.handle || !owner.instanceId) return 0;
        const bool ok = GiveBackpackHooks(bag) && GuardedAttach(weapon, &owner, hook, xf);
        static uint32_t s_logged = 0;
        if (s_logged != owner.instanceId) {                        // once per backpack prop
            s_logged = owner.instanceId;
            TO1_LOG("[backpack] the partner's %016llX hangs on its taken-off backpack: %s\n", static_cast<unsigned long long>(id), ok ? "yes" : "NO");
        }
        return ok ? hook : 0;
    }

    // Player_GetWeaponSet exe+DAA1A0(player) = [player+0x2EC8] vt+0x1D0 -> { u32 count; entries at +8 }, 0x38 B each:
    // +0 weapon id, +0x28 process handle {ptr, pid} (PlayerWeaponSet_FindByWeaponId exe+AB6D20). The holster slot is the
    // inventory's [player+0x2EC8] vt+0x60(inv, weapon) (PlayerWeapons exe+BDD45B passes it to Weapon_GetHolsterFor).
    __declspec(noinline) static uintptr_t GuardedWeaponSet(uintptr_t player)
    {
        const auto getSet = GameFn<uintptr_t(__fastcall*)(uintptr_t)>(0xDAA1A0);
        __try { return getSet(player); }
        __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    }
    __declspec(noinline) static int GuardedHolsterSlot(uintptr_t inv, uintptr_t fn, uintptr_t weapon)
    {
        __try { return reinterpret_cast<int(__fastcall*)(uintptr_t, uintptr_t)>(fn)(inv, weapon); }
        __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    }
    int ReadPlayerHolsteredWeapons(uintptr_t player, uint64_t* ids, uint8_t* slots, int cap, uintptr_t* objs)
    {
        const uintptr_t inv = San(player) ? Rd<uintptr_t>(player + 0x2EC8) : 0;
        const uintptr_t set = San(inv) ? GuardedWeaponSet(player) : 0;
        const uint32_t count = San(set) ? Rd<uint32_t>(set) : 0;
        const uintptr_t arr = count ? Rd<uintptr_t>(set + 8) : 0;
        if (!San(arr) || count > 64) return 0;
        const uintptr_t slotFn = Rd<uintptr_t>(Rd<uintptr_t>(inv) + 0x60);
        const uintptr_t held = GetPlayerWeapon(player);
        int n = 0;
        for (uint32_t i = 0; i < count && n < cap; ++i) {
            const uintptr_t e = arr + 0x38ull * i;
            const uint64_t id = Rd<uint64_t>(e);
            const uintptr_t h = Rd<uintptr_t>(e + 0x28);
            const uint32_t pid = Rd<uint32_t>(e + 0x30);
            const uintptr_t w = (id && San(h) && pid) ? Rd<uintptr_t>(h + 8) : 0;
            if (!San(w) || Rd<uint32_t>(w + 0x94) != pid || w == held) continue;
            // a holster point: not a hand, not the two points the inventory parks a weapon in the backpack on (exe+BDD3D0:
            // targSpinePropAnim, 10543230A643F79E)
            const StringId64 pt = GetWeaponAttachPoint(w);
            if (!pt || pt == SID("rightHand") || pt == SID("leftHand") || pt == SID("targSpinePropAnim") || pt == 0x10543230A643F79Eull) continue;
            const uintptr_t mc = Rd<uintptr_t>(w + 0x1B0);   // MeshComponent: a sub-mesh with a visible-layer byte +0x384 set
            const uint32_t subs = San(mc) ? Rd<uint32_t>(mc + 0x14) : 0;
            const uintptr_t sm = subs ? Rd<uintptr_t>(mc + 8) : 0;
            bool shown = false;
            for (uint32_t k = 0; San(sm) && k < subs && k < 32 && !shown; ++k) shown = Rd<uint8_t>(sm + 0x390ull * k + 0x384) != 0;
            if (!shown) continue;
            const int sl = San(slotFn) ? GuardedHolsterSlot(inv, slotFn, w) : 0;
            ids[n] = id;
            slots[n] = static_cast<uint8_t>(sl >= 0 && sl < 8 ? sl : 0);
            if (objs) objs[n] = w;   // the weapon process (its upgrade bytes for the partner)
            ++n;
        }
        return n;
    }

    // Fl_SetDirOverride exe+AAEF10 (light, const vec4* dir, float blend; -1 = the value exe+90D430 uses for remote
    // characters) sets g_FlashlightTable[i]+0x60 and flag 0x20 for one frame -> called every frame while on.
    __declspec(noinline) static bool GuardedFlashDir(uintptr_t light, const float* dir4)
    {
        const auto setDir = GameFn<void(__fastcall*)(uintptr_t, const float*, float)>(0xAAEF10);
        __try { setDir(light, dir4, -1.0f); return true; }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    }
    // host crash 2026-12-14 14:01 (dump: AV exe+1357759 <- Character_SpawnFlashlight exe+50B2EB <- Npc handler exe+49686E).
    // 'spawn-flashlight without a settings arg picks them by the buddy bit (+0x9FC & 2: 125A98770FDF00B4, else DA5B3C5BDA25B3A5) and
    // exe+1357750 reads through a null when the level does not have them. Send only settings the lookup knows; else no light.
    __declspec(noinline) static bool FlashSettingsKnown(uint64_t def)
    {
        __try { return GameFn<uintptr_t(__fastcall*)(uint64_t)>(0x1356D60)(def) != 0; }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    }
    bool SendSpawnFlashlight(StringId64 npcSid, uintptr_t npc)
    {
        constexpr uint64_t kBuddy = 0x125A98770FDF00B4ull, kOther = 0xDA5B3C5BDA25B3A5ull;
        if (!npcSid || !npc) return false;
        // exe+50B220 does a SECOND unchecked exe+1357750 lookup (exe+50B3C9, def D740EDC54DF2192D) when the settings have +0x84
        // set and the holder's weapon (vt+0xD38) answers vt+0xBB0 false -> same null read as. Spawn only when that def is loaded too.
        if (!FlashSettingsKnown(0xD740EDC54DF2192Dull)) {
            static int s_wlogs = 0;
            if (s_wlogs < 8) { ++s_wlogs; TO1_LOG("[flashlight] this level has no weapon flashlight data - the partner's light stays off\n"); }
            return false;
        }
        const bool buddy = (Rd<uint8_t>(npc + 0x9FC) & 2) != 0;
        const uint64_t dflt = buddy ? kBuddy : kOther, alt = buddy ? kOther : kBuddy;
        if (FlashSettingsKnown(dflt)) { DC::Call<"send-event">(SID("spawn-flashlight"), npcSid); return true; }
        if (FlashSettingsKnown(alt)) { DC::Call<"send-event">(SID("spawn-flashlight"), npcSid, MEMORY::NEW_BOXED_VALUE(BoxedValueType::kSymbol, alt)); return true; }
        static int s_logs = 0;
        if (s_logs < 8) { ++s_logs; TO1_LOG("[flashlight] this level has no flashlight settings - the partner's light stays off\n"); }
        return false;
    }
    // dc wait-raycast-t exe+2048C60 reads the previous ring ((cur-1)&1; start/count exe+958A040/958A048, cur exe+958A050,
    // slots exe+95893C0 [2][200]); out of range = script error + 0 (benign); in range = slot vt[0] -> job, then ASSERT
    // (job+0x34 & 0x80000) && RayJob_IsValid exe+1CA3C70 -> int3 (the crash). Same checks here, read-only, so callers never wait on a bad job.
    __declspec(noinline) static uintptr_t GuardedRayJobOf(uintptr_t slotObj, uintptr_t fn)
    {
        __try { return reinterpret_cast<uintptr_t(__fastcall*)(uintptr_t)>(fn)(slotObj); }
        __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    }
    __declspec(noinline) static bool GuardedRayJobValid(uintptr_t job)
    {
        __try { return GameFn<bool(__fastcall*)(uintptr_t)>(0x1CA3C70)(job); }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    }
    int RayJobState(uint64_t handle)
    {
        const uint32_t h = static_cast<uint32_t>(handle);
        if (!h) return kRayGone;
        const uint32_t cur = Rd<uint32_t>(g_base + 0x958A050) & 1, prev = (cur - 1) & 1;
        const uint32_t cs = Rd<uint32_t>(g_base + 0x958A040 + 4ull * cur), cn = Rd<uint32_t>(g_base + 0x958A048 + 4ull * cur);
        const uint32_t ps = Rd<uint32_t>(g_base + 0x958A040 + 4ull * prev), pn = Rd<uint32_t>(g_base + 0x958A048 + 4ull * prev);
        if (h >= cs && h - cs < cn) return kRayPending;   // kicked this frame: readable next frame
        if (h < ps || h - ps >= pn || h - ps >= 200) return kRayGone;
        const uintptr_t slot = Rd<uintptr_t>(g_base + 0x95893C0 + 8ull * (200ull * prev + (h - ps)));
        const uintptr_t fn = San(slot) ? Rd<uintptr_t>(Rd<uintptr_t>(slot)) : 0;
        const uintptr_t job = San(fn) ? GuardedRayJobOf(slot, fn) : 0;
        if (!San(job) || !(Rd<uint32_t>(job + 0x34) & 0x80000) || !GuardedRayJobValid(job)) return kRayInvalid;
        return kRayReadable;
    }
    // ThrowProjectileCore exe+654CD0 refuses an unknown item (ItemDef_Lookup exe+1163DA0 null-checked) but its bullet
    // (idef+0x28 ? *(idef+0x28) : item) is read later by ProjectileCore_GetBulletDef exe+11A2CC0 = exe+1357750, unchecked.
    __declspec(noinline) static uintptr_t GuardedItemDef(uint64_t item)
    {
        __try { return GameFn<uintptr_t(__fastcall*)(uint64_t)>(0x1163DA0)(item); }
        __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    }
    bool ThrowableKnownHere(uint64_t item)
    {
        const uintptr_t idef = item ? GuardedItemDef(item) : 0;
        if (!San(idef)) return false;
        const uintptr_t pp = Rd<uintptr_t>(idef + 0x28);
        const uint64_t bullet = pp ? (San(pp) ? Rd<uint64_t>(pp) : 0) : item;
        return bullet && FlashSettingsKnown(bullet);   // FlashSettingsKnown = guarded DcDef_LookupSlot exe+1356D60 != 0
    }
    void DriveCopyFlashlight(StringId64 npcSid, uintptr_t npc, bool on, const float camQuat[4], uint8_t& state)
    {
        if (!npcSid) return;
        const uint8_t act = coop::nrlook::DecideCopyFlashlight(on, state);
        if (act & coop::nrlook::kCopyFlashSpawn) SendSpawnFlashlight(npcSid, npc);   // default = the player's settings [exe+4103B28]
        if (act & coop::nrlook::kCopyFlashOn) DC::Call<"send-event">(SID("turn-on-flashlight"), npcSid);
        if (act & coop::nrlook::kCopyFlashOff) DC::Call<"send-event">(SID("turn-off-flashlight"), npcSid);
        if (!on || !camQuat || !San(npc)) return;
        const float ql = camQuat[0] * camQuat[0] + camQuat[1] * camQuat[1] + camQuat[2] * camQuat[2] + camQuat[3] * camQuat[3];
        if (!(ql > 0.9f && ql < 1.1f)) return;
        // 0x3E40 = the light's process handle on every NPC class (exe+50B220 writes it, vt+0x1650 exe+4FC300 reads it);
        // +0xC2C0, read before, exists only on the multiplayer NetCharacter, so the copy's light never got a direction
        struct { uintptr_t ptr; uint32_t pid; uint32_t pad; } h{};
        if (!SafeRW(npc + 0x3E40, &h, sizeof h, false) || !San(h.ptr) || !h.pid) return;
        const uintptr_t light = Rd<uintptr_t>(h.ptr + 8);
        if (!San(light) || Rd<uint32_t>(light + 0x94) != h.pid) return;
        // exe+50B220 asks for point 1A33E05C37F252B6, which player looks do not have: the light then hangs on the copy's
        // origin, at the feet. Put it where the game puts the player's own (exe+AFC975).
        if (!GetWeaponAttachPoint(light)) {
            alignas(16) const float xf[8] = { 0, 0, 0, 0, 0, 0, 0, 1.0f };
            const ProcessRef owner{ Rd<uintptr_t>(npc + 0x80), Rd<uint32_t>(npc + 0x94), 0 };
            if (owner.handle && owner.instanceId) GuardedAttach(light, &owner, SID("flashlightAttach"), xf);
        }
        alignas(16) float d[4] = { 0, 0, 0, 0 };
        coop::nrlook::CopyFlashlightDir(camQuat[0], camQuat[1], camQuat[2], camQuat[3], d);
        GuardedFlashDir(light, d);
    }

    // weapon upgrade levels live at Weapon +0x848..+0x862 (27 bytes; Weapon +0x840 = weaponSid).
    // The attachment-bone evaluator (exe+1164228) reads *Weapon::GetAttachmentMaskPtr(w) (exe+1163890):
    // for the local player's weapon it returns a pointer into the player's global upgrade table; for an NPC /
    // partner copy weapon it returns &weapon[+0x878]. All reads/writes go through SafeRW.
    static bool AttachmentMaskFnOk()
    {
        static int s_ok = -1;
        if (s_ok >= 0) return s_ok == 1;
        static const uint8_t kSig[20] = {
            0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10,
            0x48, 0x89, 0x74, 0x24, 0x18, 0x57, 0x48, 0x83, 0xEC, 0x40
        };
        uint8_t have[sizeof kSig] = {};
        s_ok = (SafeRW(g_base + 0x1163890, have, sizeof have, false) && std::memcmp(have, kSig, sizeof kSig) == 0) ? 1 : 0;
        return s_ok == 1;
    }

    bool ReadWeaponModsGuarded(uintptr_t weaponObj, uint64_t expectedWeaponSid, uint8_t outMods[27], uint64_t* outMask)
    {
        if (outMask) *outMask = 0;
        if (weaponObj < 0x10000 || !expectedWeaponSid || !outMods) return false;
        uint64_t sid = 0;
        if (!SafeRW(weaponObj + 0x840, &sid, sizeof sid, false) || sid != expectedWeaponSid) return false;
        if (!SafeRW(weaponObj + 0x848, outMods, 27, false)) return false;
        if (outMask && AttachmentMaskFnOk()) {
            using GetMaskPtrFn = uintptr_t(__fastcall*)(uintptr_t);
            const uintptr_t pMask = reinterpret_cast<GetMaskPtrFn>(g_base + 0x1163890)(weaponObj);
            uint64_t mask = 0;
            if (pMask >= 0x10000 && SafeRW(pMask, &mask, sizeof mask, false))
                *outMask = mask;
        }
        return true;
    }

    bool ApplyWeaponModsGuarded(uintptr_t weaponObj, uint64_t expectedWeaponSid, const uint8_t mods[27], uint64_t attachMask)
    {
        if (weaponObj < 0x10000 || !expectedWeaponSid || !mods) return false;
        uint64_t sid = 0;
        if (!SafeRW(weaponObj + 0x840, &sid, sizeof sid, false) || sid != expectedWeaponSid) return false;
        uint8_t cur[27] = {};
        uint64_t curMask = 0;
        const bool sameMods = SafeRW(weaponObj + 0x848, cur, 27, false) && std::memcmp(cur, mods, 27) == 0;
        const bool sameMask = SafeRW(weaponObj + 0x878, &curMask, sizeof curMask, false) && curMask == attachMask;
        if (sameMods && sameMask) return true;
        bool ok = true;
        if (!sameMods) {
            uint8_t buf[27];
            std::memcpy(buf, mods, 27);
            ok = SafeRW(weaponObj + 0x848, buf, 27, true) && ok;
        }
        if (!sameMask) {
            uint64_t m = attachMask;
            ok = SafeRW(weaponObj + 0x878, &m, sizeof m, true) && ok;
        }
        return ok;
    }
}