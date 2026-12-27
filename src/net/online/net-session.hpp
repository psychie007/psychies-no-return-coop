// Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
#pragma once

#include "net-common.hpp"
#include "net-protocol.hpp"

enum class NetRole : uint8_t {
    None = 0,
    Host,
    Client
};

namespace net::session {

    void HostGame();
    void JoinGameSteam(uint64_t hostSteamId);   // co-op: join a Steam friend
    void SendCoopEnemies(const void* payload, size_t len);   // co-op: host -> partners, unreliable
    void SendCoopAlive(const void* payload, size_t len);     // co-op: host -> partners, living-enemy snapshot
    void SendCoopEnemyAnim(const void* payload, size_t len);
    void SendCoopPose(const void* payload, size_t len);
    void SendCoopPoseMap(const void* payload, size_t len);   // co-op: which joint each CoopPose slot carries
    void SendCoopBackpackPose(const void* payload, size_t len);   // co-op : our backpack's joint pose while it is off
    void SendCoopGunPose(const void* payload, size_t len);   // co-op: the moving parts of our gun
    void SendCoopVictimPose(const void* payload, size_t len);
    void SendCoopCombatPose(const void* payload, size_t len);   // co-op host: an enemy-in-combat's pose   // co-op host: the animation of the enemy fighting the partner   // co-op: our execution victim's pose to every partner   // co-op: our finished pose to every partner (executions)   // co-op: log sharing chunk / confirmation // co-op: both ways, an enemy's melee reaction animation

    void Leave();
    void LeaveInternal(bool sendGoodbye);
    void Update();

    bool     IsRunning();
    bool     TakeTimedOut();   // once after our join or our session ended on a timeout (guest)
    uint64_t ConnectionGeneration();
    uint64_t StateGeneration();   // changes when the partner may have missed state we send only once: it (re)joined, or such a message was given up
    bool     IsConnected();
    bool     IsHost();
    int      MySlot();
    float    Now();

    const char* LocalName();
    void        SetLocalName(const char* name);
    const char* LocalLook();
    void        SetLocalLook(const char* look);

    void SendEventRaw(uint8_t type, const void* data, uint8_t size, uint8_t targetSlot = kBroadcastSlot);

    template <typename T>
    inline void SendEvent(NetEventType type, const T& payload, uint8_t targetSlot = kBroadcastSlot)
    {
        static_assert(sizeof(T) <= 200, "event payload too large");
        SendEventRaw(static_cast<uint8_t>(type), &payload, static_cast<uint8_t>(sizeof(T)), targetSlot);
    }

    inline void SendEvent(NetEventType type, uint8_t targetSlot = kBroadcastSlot)
    {
        SendEventRaw(static_cast<uint8_t>(type), nullptr, 0, targetSlot);
    }

}