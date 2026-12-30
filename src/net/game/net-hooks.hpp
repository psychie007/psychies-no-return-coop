// Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
#pragma once

#include "net-common.hpp"

struct CoopNoiseEntry;   // (net-protocol.hpp)
struct FireShotEvent;    // (net-protocol.hpp)

namespace net::hooks {

	void AllowReplayDamage(bool on, uintptr_t reactionOnly = 0);   // reactionOnly: the enemy whose replayed hit plays its reaction but never kills it
	void InstallMeleeHook();
	// The victim (process) of the newest melee attack the local player landed, then 0 (consumed).
	uintptr_t TakeLocalMeleeVictim();
	uint64_t  LastLocalExecutionMs();   // GetTickCount64 of our last execution / finisher hit (0 = none)
	void SetGuardedReplayEnemy(uintptr_t npc);  // co-op: the enemy replaying the partner's melee / finisher stream gets the body guards (0 = none)
	void InstallCoopHooks(bool activate = true);
	void InstallHealthHook();
	void InstallThrowHook();        // startup and solo hooks remain installed across disconnects
	void RemoveMultiplayerHooks();  // deactivate and clear session state, retaining worker trampolines
	bool AimFrameGuardInstalled();  // exe+117EFA2 NPC aim-frame guard live (npc-fire-weapon with a flamethrower is safe)
	void PublishCopyStance(int slot, uintptr_t copy, bool crouched, bool prone);   // copy 0 = none; main thread
	int  TakeLocalPlayerNoises(uintptr_t player, CoopNoiseEntry* out, int max);   // main thread; our player's one-shot AI noises since the last call
	void PostCopyNoise(uintptr_t copy, const CoopNoiseEntry& n);                  // main thread; a partner noise posted by its copy here


	struct PuppetTeleportScope {
		PuppetTeleportScope();
		~PuppetTeleportScope();
	};
	// a weapon <weaponId> this thread spawns inside the scope (npc-give-weapon, spawn-weapon-process) wears <look>
	// (0 = its art look, not THIS PC's gun skin). No-op while the co-op hooks are not installed.
	struct WeaponLookScope {
		WeaponLookScope(uint64_t weaponId, uint64_t look);
		~WeaponLookScope();
	private:
		bool* on_;
	};
	void ArmShotRay(int netSlot, const FireShotEvent& e);   // the partner's next copy shot flies this event's ray (if it has one)
	void ClearPendingShot(int netSlot);
	void FlushPendingShot();                                 // main tick; our shot whose ray never came goes out without it
}