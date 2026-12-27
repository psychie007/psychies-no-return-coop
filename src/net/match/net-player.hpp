// Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
#pragma once

#include "net-common.hpp"
#include "net-protocol.hpp"
#include "net-replication.hpp"

class NetPlayer {
public:
    int   netSlot = -1;
    bool  active = false;
    bool  isLocal = false;
    char  name[kNetNameLen] = "Player";
    char  look[kNetLookLen] = "";

    bool  spawned = false;
    StringId64 npcSid = 0;

    PlayerNetState stateNew{};
    PlayerNetState stateOld{};
    bool     hasState = false;
    bool     hasSequence = false;
    uint32_t lastSequence = 0;
    float    interpTimer = 0.0f;
    float    interpDuration = 0.033f;
    float    lastPacketTime = 0.0f;
    float    shownPos[3] = {}, shownRot[4] = { 0.0f, 0.0f, 0.0f, 1.0f };   // where ApplyRemote put the copy last frame
    bool     hasShown = false;                                              //   (PushState blends on from there)

    bool     announcedSpawn = false;
    float    lastSyncedHealth = -1.0f;
    StringId64 puppetWeapon = 0;
    StringId64 puppetWeaponUpFor = 0;      // the weapon id the No Return draw check ran for
    uint64_t   puppetWeaponGiveMs = 0;     // when puppetWeapon was given (GetTickCount64)
    uint64_t   puppetWeaponLook = 0;       // the look puppetWeapon was given with (0 = without its model)
    uint64_t   puppetSpawnMs = 0;          // when the puppet spawned (for unarmed c-lev-1 bow strip)
    uint64_t   bowStripLastMs = 0;         // last unarmed bow strip attempt
    int        bowStripTries = 0;          // unarmed bow strip attempts this spawn
    StringId64 puppetModsWeapon = 0;       // weapon SID whose upgrade bytes were received
    uint64_t   puppetModsMask = 0;         // Weapon +0x878 attachment bundle bitmask
    uint8_t    puppetMods[27] = {};        // Weapon +0x848..+0x862 upgrade levels
    bool       hasPuppetMods = false;      // puppetMods holds valid bytes for puppetModsWeapon
    bool       puppetModsApplied = false;  // applied to the copy's current weapon object
    StringId64 puppetHolstered = 0;        // weapon id now on the copy's holster point (partner unarmed)
    uint8_t    flashState = 0;             // coop::nrlook::DecideCopyFlashlight state for this copy

    static constexpr int      kPingSamples = 4;
    static constexpr uint16_t kPingUnknown = 0xFFFF;
    uint16_t pingRing[kPingSamples] = { kPingUnknown, kPingUnknown, kPingUnknown, kPingUnknown };
    int      pingRingPos = 0;

    bool IsLocal() const { return isLocal; }
    bool IsActiveRemote() const { return active && !isLocal; }
    uintptr_t  Ptr() const;
    bool Exists() const { return Ptr() != 0; }
    const char* DisplayName() const { return name; }

    const PlayerNetState& State() const { return stateNew; }
    const PlayerNetState& Prev()  const { return stateOld; }
    float InterpAlpha() const;
    float SecondsSinceLastPacket(float now) const { return hasState ? (now - lastPacketTime) : 1e9f; }

    void RecordPing(uint32_t rttMs);
    int  PingMs() const;

    bool PushState(const PlayerNetState& s, uint32_t sequence, float now);

    void Spawn(Vector3 position, Quaternion rotation);
    void Despawn();

    void ResetRuntime();
};

namespace NetPlayers {

    NetPlayer& BySlot(int netSlot);
    NetPlayer* Local();
    uintptr_t  LocalPtr();
    NetPlayer* FromEnginePtr(uintptr_t playerPtr);
    int        ActiveCount();


    // Iteration over ACTIVE remotes
    struct RemoteRange {
        struct It {
            int slot;
            void Advance();
            It& operator++() { slot++; Advance(); return *this; }
            bool operator!=(const It& o) const { return slot != o.slot; }
            NetPlayer& operator*() const { return BySlot(slot); }
        };
        It begin() const { It it{ 0 }; it.Advance(); return it; }
        It end()   const { return It{ kMaxNetPlayers }; }
    };
    inline RemoteRange Remotes() { return {}; }

    // ---- session lifecycle ---------------------------------------------------
    void Reset();
    void SetupLocal(int netSlot, const char* name, const char* look);
    void ApplyRoster(const RosterPayload& roster, int mySlot);
    void OnPeerDropped(int netSlot);

    const char* DefaultLook(int netSlot);

}