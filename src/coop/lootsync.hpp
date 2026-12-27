// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#pragma once

#include <cstdint>

// SHARED LOOT: the host's toggle on the MULTIPLAYER page (coop::link::SharedLoot()). No Return
// encounters only, never the Hideout (coop::InNoReturnHub()).
//  ON : one loot layout, the host's. The host lists every live ItemPickup from the engine's own
//       registry (exe+402FEF0, filled by ItemPickup::Init exe+884C60: level pickups, encounter item
//       spawns, enemy drops, container contents). The guest keeps one of its own pickups only where
//       the host has the same item (<= 0.75 m), spawns the rest (spawn-item-pickup) and removes all
//       others. A pickup taken on either PC is removed on the other (NEVT_COOP_LOOT_LEFT). A kill sends
//       the enemy's drop roll first (NEVT_COOP_LOOT_ROLL) so the other PC's copy drops the same thing.
//  OFF: nothing is synced; each PC keeps its own pickups.
// Main thread only (coop::Tick and the event dispatch). No hooks.
namespace coop::loot {

    void Tick(float dt);                                   // every frame
    void NoteContainerOpen(float x, float y, float z);   // local interactable animation, main thread only
    void OnLocalEnemyDied(uint64_t npc);                   // enemysync: a kill made here, before it is sent
    bool DropRolled(uint64_t npc);                         // the dead enemy's drop roll can be sent now

    void OnList(uint8_t senderSlot, const uint8_t* data, uint8_t size);
    void OnLeft(uint8_t senderSlot, const uint8_t* data, uint8_t size);
    void OnBorn(uint8_t senderSlot, const uint8_t* data, uint8_t size);
    void OnRoll(uint8_t senderSlot, const uint8_t* data, uint8_t size);
}
