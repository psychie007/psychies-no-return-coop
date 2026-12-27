// Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
#pragma once

#include <cstdint>

struct DoorOpenEvent;

// M3 world sync: doors. (Pickups: coop/lootsync, SHARED LOOT. With it off each PC keeps its own
// pickups, so the old name-based pickup vanish sync is gone.)
//  - Doors: a door the LOCAL player opens -> NEVT_OPEN_DOOR (Twelve Weeks' event), the other
//    machine opens it with the engine's open-door event.
//  - Late join: the host keeps every opened door and sends the list every 10 s
//    (NEVT_COOP_DOORS); the partner applies it once placed.
namespace coop::world {

    void Tick(float dt);                                   // every frame while connected
    void Reset();                                          // session start / end

    void OnDoors(uint8_t senderSlot, const uint8_t* data, uint8_t size);

    // Doors: the host records every door opened by either player (late-join list); a door
    // opened here by the sync must not be sent back (the engine reports it as opened by us).
    void NoteDoorOpened(const DoorOpenEvent& e);
    void ReceiveDoor(const DoorOpenEvent& e);
    void MarkRemoteDoor(uint64_t doorSid);
    bool IsRecentRemoteDoor(uint64_t doorSid);

    // drawers / cabinets / lockers / safes -- the clip the object plays when one player uses it is played on
    // the other PC's object of the same name (NEVT_COOP_WORLDOBJ); doors an enemy opens go out as NEVT_OPEN_DOOR too.
    void InstallHooks();                                   // once, at init: animate_ native + door-opened site
    void OnWorldObj(uint8_t senderSlot, const uint8_t* data, uint8_t size);
    bool IsMirroredObject(uint64_t sid);                   // animated here by the sync in the last 5 s (its own clip sounds play)

    // tripwire bombs / exploding barrels (the host's blast is the only real one) and ownerless projectile blasts
    // (pustule / molotov rain: effects on the other PC) -- NEVT_COOP_HAZARD. Hooks installed by InstallHooks.
    void OnHazard(uint8_t senderSlot, const uint8_t* data, uint8_t size);

    // player trap mines -- the planter's mine is real, the other PC shows a harmless proxy owned by the planter's
    // copy; a proxy set off by that PC's enemy / shot sets off the real one, the real blast sets off the proxy
    // (NEVT_COOP_TRAPMINE). Hooks (Plant exe+11CB7D0, throwable Explode exe+11C6420) installed by InstallHooks.
    void OnTrapMine(uint8_t senderSlot, const uint8_t* data, uint8_t size);

    // supply drop (ss-assault-lockbox-1, ASSAULT / CAPTURE / HUNTED): each PC's script puts it at the nearest hidden
    // spawner > 10 m from ITS OWN player; the host's pick arrives here (NEVT_COOP_SUPPLYDROP) and our box goes there.
    void OnSupplyDrop(uint8_t senderSlot, const uint8_t* data, uint8_t size);
    // breakable glass / rigid bodies -- a body that broke on one PC breaks on the other (NEVT_COOP_GLASS). Hook
    // (BodyBreak exe+20FCBC0) installed by InstallHooks. InGlassReplay: this thread is breaking the partner's body right now
    // (net-hooks hk_PostNoise posts no second AI noise for it).
    void OnGlass(uint8_t senderSlot, const uint8_t* data, uint8_t size);
    bool InGlassReplay();
}
