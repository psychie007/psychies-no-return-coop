// Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
#pragma once

#include "net-common.hpp"

struct CoopBackMount;

namespace net::engine {

    void StopMeleeAction(StringId64 entity);

    StringId64 GetPlayerWeaponId(uintptr_t player);    // held weapon SID
    uintptr_t  GetPlayerWeapon(uintptr_t player);      // held weapon OBJECT, guarded (0 = none / fault)
    uintptr_t  GetHeldFirearm(uintptr_t process);      // puppet/NPC held firearm object
    bool       ArmLaunchVelocity(uintptr_t weapon, const float* vel3);
    StringId64 GetMeleeAction(uintptr_t player);       // current melee action SID

    bool FireAttack(uintptr_t target, uintptr_t attacker, uint64_t weapon, uint64_t ammo, float damage, bool headshot = false);
    // Co-op: an attack of `kind` (0 bullet, 1 melee -- attackInfo+0x18) credited to `identity`
    // (the engine accepts it from the player; an NPC puppet of the enemy's faction is refused),
    // coming from `posSource`'s position (the partner's puppet: the enemy reacts towards it).
    bool FireAttackEx(uintptr_t target, uintptr_t identity, uintptr_t posSource, uint64_t weapon, float damage, int kind);
    // detailed bullet attack carrying the client's real impact offset & AttackInfo hit-zone fields
    // (+0x44, +0x110..+0x15F, +0x8D0, +0x930..+0x932, +0x9B4..+0x9B5) so knee shots / staggers match.
    struct DetailedHitParams {
        float    relPos[3];
        float    hitDir[3];
        uint64_t hitPart;
        uint64_t entry40;
        uint16_t hitJointIdx;
        uint8_t  hasHitJoint;
        uint8_t  hitFlags9B4;
        uint8_t  hitFlags9B5;
        bool     hasHitRecord;
        bool     pellets;        // shotgun
    };
    bool FireAttackDetailed(uintptr_t target, uintptr_t identity, uintptr_t posSource, uint64_t weapon, float damage, const DetailedHitParams& hp);

    // Fix for puppet weapon in hands
    float GetWeaponIkFade(uintptr_t player);
    uintptr_t GetNpcWeapon(uintptr_t npc);
    StringId64 GetCharacterWeaponIdGuarded(uintptr_t character);   // vtable +0xD38 weapon -> exe+1163D80 id, guarded (0 = none / fault)
    uintptr_t GetCharacterWeaponGuarded(uintptr_t character);     // the held weapon object (vtable +0xD38), guarded (0 = none / fault)
    bool ReadWeaponModsGuarded(uintptr_t weaponObj, uint64_t expectedWeaponSid, uint8_t outMods[27], uint64_t* outMask = nullptr);    // 0x848..+0x862 + exe+1163890 bitmask
    bool ApplyWeaponModsGuarded(uintptr_t weaponObj, uint64_t expectedWeaponSid, const uint8_t mods[27], uint64_t attachMask = 0); // 0x848..+0x862 + copy +0x878 bitmask
    StringId64 GetWeaponAttachPoint(uintptr_t weaponObj);   // exe+1CD4870, SEH-guarded (0 = none / fault)
    bool IsAimSideSwapped(uintptr_t player);
    bool AttachWeaponToCorrectHand(uintptr_t character, uint64_t weaponSid, bool mirrored = false);
    // put an NPC's (partner copy's) weapon on its holster point (exe+1161F20 + exe+1160EB0 + exe+1CD2140), 0 = failed
    bool ReadBackMount(uintptr_t weapon, uintptr_t player, int slot, CoopBackMount& mount);
    StringId64 AttachBackMount(uintptr_t weapon, uintptr_t character, const CoopBackMount& mount);
    // the same for any weapon object (a holster prop) on `character`, holster slot `slot`; 0 = refused / failed
    StringId64 HolsterWeaponObject(uintptr_t weapon, uintptr_t character, int slot);
    // the same on the backpack prop `bag`, where the game hangs it while the backpack is off; 0 = this weapon stays on the body / failed
    StringId64 HangOnBackpack(uintptr_t weapon, uintptr_t bag, int slot, bool abbyRig);
    // the local player's weapons on its body other than the one in hand (ids + holster slots), count returned
    int ReadPlayerHolsteredWeapons(uintptr_t player, uint64_t* ids, uint8_t* slots, int cap, uintptr_t* objs = nullptr);   // objs
    // partner flashlight on a copy: 'spawn-flashlight / 'turn-on/off-flashlight edges + per-frame direction (exe+AAEF10)
    void DriveCopyFlashlight(StringId64 npcSid, uintptr_t npc, bool on, const float camQuat[4], uint8_t& state);
    bool SendSpawnFlashlight(StringId64 npcSid, uintptr_t npc);   // only with settings the level has (else the engine reads a null)
    // what dc wait-raycast-t would do with a kick-raycast handle this frame (it int3s on an in-range job that is not valid)
    enum RayJobStateKind { kRayGone = 0, kRayPending = 1, kRayReadable = 2, kRayInvalid = 3 };
    int RayJobState(uint64_t handle);
    bool ThrowableKnownHere(uint64_t item);   // its item + bullet defs are loaded (EmitThrown exe+11B6ED0 reads the bullet def unchecked)
}