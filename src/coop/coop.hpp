// Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
#pragma once

#include "sid/sid.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// No Return co-op on top of the Twelve Weeks net code.
//
// Two players play the same run on their own machines; each sees the other as an NPC copy that
// replays their position, animation, held weapon and shots. The guest plays the host's run (seed,
// difficulty) and never saves. Enemies: coop/enemysync. Doors and pickups: coop/worldsync.
//
// Host, invite and join: the game's MULTIPLAYER menu. F6 (game window focused) leaves the session and the lobby.
namespace coop {
    std::filesystem::path GameDir();

    void Tick();                       // every frame, from NetTick
    void NotePerfTicks(int part, int64_t qpcTicks);   // NetTick's parts (0 coop::Tick, 1 session, 2 CoopTick) -> [perf-mod]
    void Notify(const char* msg, bool menuToo = false);   // short message on the co-op status line (HUD::SHOW_NOTIFICATION); menuToo: a banner while no game runs

    // kill-entity kills the process's SPAWNER's current spawn (exe+1BC40B0), not the named process.
    // When those differ (our extra copies), Begin marks the spawner multi-spawn so the engine kills the named
    // process itself; End clears it again. Begin returns nullptr when nothing was changed.
    uint8_t* KillRedirectBegin(uint64_t proc);
    void KillRedirectEnd(uint8_t* flag81);

    // NEVT_COOP_WHERE from the host: which encounter it is in, its difficulty and friendly-fire setting.
    void OnWhere(uint8_t senderSlot, const uint8_t* data, uint8_t size);

    // The playable character of the current story day ("abby" on Abby's days, else "ellie").
    const char* LocalCharacterLook();

    // Partner: in the same encounter as the host.
    bool IsPlacedWithHost();

    // No Return. InNoReturn is the rogue world. InNoReturnHub is the hideout (t2r-hub-proto).
    uint32_t NextLoadingEpoch(); // 0 = we are in the round (barrierflow.hpp)
    bool InNoReturn();
    bool RunIsCoop();                // host, or guest that took START; false = our own run / Story while in a friend's lobby
    bool InNoReturnHub();
    bool ScoreScreenPose();   // our game holds us and our companion in the bind pose, hidden: nothing to stream

    // The shared run's seed and difficulty. Seed 0 is stored as 1 (0 means "no coop seed"
    // to the set-seed hook). guestBlock arms the guest save block before run init.
    // Clear drops the seed, the difficulty, and that save block.
    uint32_t HostBoardRules();
    void ArmNoReturnSetup(uint32_t seed, uint8_t difficulty, bool guestBlock);
    void NoteGuestRunLoads(bool guestFlow);   // the run is about to load: from now on this game holds the host's run (a START alone does not)
    void ClearNoReturnSetup();
    // guest latch or borrowed-character latch on: page-rogue Resume Run must not run natively.
    bool NativeResumeBlocked();
    // exe+1E38290, WriteToGameData exe+1E3A110 and the gamedata note exe+1E39ED0 all hooked.
    bool SaveBlockReady();
    // Nothing of this game is saved right now: a guest in the host's run, or a borrowed character. Any thread.
    bool SavesBlocked();

    // Players' bullets hurt each other: the host's friendlyfire setting (sent to the partner
    // with NEVT_COOP_WHERE), off by default. Read by the bullet hook.
    bool FriendlyFire();

    // Damage routing: the puppet of `ownerSlot` was hit here (called from the damage hook, may
    // run off the game thread) -> NEVT_COOP_HURT to that player; OnHurt applies a received hit
    // to the local player.
    void OnPuppetDamaged(int ownerSlot, float amount);
    void OnHurt(uint8_t senderSlot, const uint8_t* data, uint8_t size);

    // This run is lost on this PC or will be in a moment, our own player may stand on: nothing may kill him now, a second
    // 'player-died counts the run twice. Game thread.
    bool RunEnds();
    // NEVT_COOP_HOST_DIED from the host -> the client's player is killed in the same
    // No Return encounter (coop/nrdeath.hpp; applied on the game thread next tick).
    void OnHostDied(uint8_t senderSlot, const uint8_t* data, uint8_t size);
    // NEVT_COOP_BACKPACK -- the partner's backpack is off its back: hide it on the copy, show a prop where it is
    void OnPartnerBackpack(uint8_t senderSlot, const uint8_t* data, uint8_t size);
    // NEVT_COOP_WORKBENCH -- the partner is at its hideout workbench: light our bench lamp, show its table weapon
    void OnPartnerWorkbench(uint8_t senderSlot, const uint8_t* data, uint8_t size);
    // NEVT_COOP_FLAME -- the partner's flamethrower: its copy fires it (loop sound, stream fx), its balls are drawn
    bool PartnerFlameRecent(uint8_t senderSlot);
    void OnPartnerFlame(uint8_t senderSlot, const uint8_t* data, uint8_t size);
    // NEVT_COOP_HOLSTER -- the weapons on the partner's body: one holster prop each on its copy
    StringId64 HolsterCopyWeapon(int slot, uintptr_t copy);
    void OnPartnerHolster(uint8_t senderSlot, const uint8_t* data, uint8_t size);
    // NEVT_COOP_HOLSTER_MODS -- upgrades (scope, stock, ...) of one holstered weapon: applied to its holster prop
    void OnPartnerHolsterMods(uint8_t senderSlot, const uint8_t* data, uint8_t size);
    // the partner's gun skins. Note: the look its weapon process <weaponId> has (+0x550; NEVT_COOP_WEAPON_MODS /
    // _HOLSTER_MODS / _WORKBENCH). PartnerWeaponSpawnLook (game thread): the look to spawn that weapon with here. 0 = its model is not
    // loaded on this PC yet (requested): spawn it all the same, it still fires, and again when this changes, or it stays invisible.
    void NotePartnerWeaponLook(uint8_t slot, uint64_t weaponId, uint64_t look);
    uint64_t PartnerWeaponSpawnLook(uint8_t slot, uint64_t weaponId);
    // a companion's guns are packed with that companion's own level (pak68.txt t2r-<name>-buddy), which only the PC with its card
    // loads. False = the model is not here yet and was queued: ask again. Game thread.
    bool WeaponArtReady(uint64_t weaponId);
    // NEVT_COOP_RUNDIGEST -- the partner's run digest (coop.cpp TickRunDigest compares and heals)
    void OnRunDigest(uint8_t senderSlot, const uint8_t* data, uint8_t size);
    // NEVT_COOP_SCORE -- what the partner's score script counted, or the result it scored with (coop.cpp TickScore)
    void OnPartnerScore(uint8_t senderSlot, const uint8_t* data, uint8_t size);
    // NEVT_COOP_PAUSE -- the partner's pause state (our clock is held while it is paused, coop.cpp TickSharedPause)
    void OnPartnerPause(uint8_t senderSlot, const uint8_t* data, uint8_t size);
    // EmitThrownProjectile hook (any thread): an ownerless DC-thrown bottle (noisemaker-map) -> NEVT_COOP_NOISEMAKER
    void NoteOwnerlessBottle(const float* from, const float* to, const float* vel);
    // NEVT_COOP_FLAME_GROUND -- lasting ground flames the partner's flamethrower left: added here, owned by its copy
    void OnPartnerGroundFlame(uint8_t senderSlot, const uint8_t* data, uint8_t size);
    // NEVT_COOP_STARTSPOT -- the host's player start spawner (coop.cpp TickStartSpot puts the client beside it)
    void OnPartnerStartSpot(uint8_t senderSlot, const uint8_t* data, uint8_t size);

    void OnPartnerPose(uint8_t senderSlot, const uint8_t* data, size_t size);   // CoopPose packet
    void OnPartnerPoseMap(uint8_t senderSlot, const uint8_t* data, size_t size);   // CoopPoseMap packet
    void OnPartnerBackpackPose(uint8_t senderSlot, const uint8_t* data, size_t size);   // CoopBackpackPose packet
    void OnPartnerGunPose(uint8_t senderSlot, const uint8_t* data, size_t size);   // CoopGunPose packet
    void NoteLocalProjectileSpawn(uint64_t itemSid, uintptr_t process);   // spawn hook: our character spawned a projectile
    void NotePuppetShotBy(int slot, uint32_t enemyProcessId);   // bullet hook: an enemy's bullet hit this slot's puppet
    void NotePuppetAttackedBy(int slot, uint32_t enemyProcessId, uint8_t attackKind, uint64_t weaponSid);   // attack dispatch hook (melee + bullet)
    void TickPartnerAnimDiag();        // main thread, from Tick: partner copy clip / replay problems to the log

    // Partner puppet spawn gate: false while the level is not ready or a recent attempt
    // failed (retries every few seconds instead of every frame).
    bool CanSpawnPartner();
    void OnPartnerSpawnAttempt(bool ok);

    // Spawn the partner puppet with `look` at the given frame from an NPC spawner borrowed
    // from the loaded campaign level. 0 on failure (the log says why).
    StringId64 SpawnPartnerNpc(const Vector3& pos, const Quaternion& rot, const char* look);
    // spawn an extra c-lev-1 copy (with kMultiSpawn set) for a partner's No Return AI companion
    // (Yara's Lev, Dina, Jesse, etc.) so it never collides with c-lev-1 or the partner player puppet.
    StringId64 SpawnExtraBuddyCopy(const Vector3& pos, const Quaternion& rot, uint64_t lookSid);
}
