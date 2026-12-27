// Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
#include "net-player.hpp"
#include "net-engine.hpp"
#include "net-hooks.hpp"
#include "anim.hpp"        // NetClearRemoteAnim -- the clear-then-kill lifetime contract
#include "net-debug.hpp"
#include "net-replication.hpp"
#include "net-common.hpp"
#include "coop/coop.hpp"
#include "coop/audiosync.hpp"
#include "coop/combat-pose-logic.hpp"   // ClearBuddyFlagByte
#include "safe-mem.hpp"

#include <algorithm>
#include <chrono>
#include <format>
#include <string>

#undef max

static constinit NetPlayer g_players[kMaxNetPlayers];

static NetPlayer* Players() { return g_players; }

static void EnsureInit()
{
    static bool done = false;
    if (done) return;
    for (int i = 0; i < kMaxNetPlayers; i++)
        g_players[i].netSlot = i;
    done = true;
}

uintptr_t NetPlayer::Ptr() const
{
    if (isLocal)
        return static_cast<uintptr_t>(DcManager::LookupObject(SID("player")));
    if (!spawned || !npcSid)
        return 0;
    return static_cast<uintptr_t>(DcManager::LookupObject(npcSid));
}

float NetPlayer::InterpAlpha() const
{
    return (interpDuration > 0.0f)
        ? fminf(interpTimer / interpDuration, 1.0f)
        : 1.0f;
}


bool NetPlayer::PushState(const PlayerNetState& s, uint32_t sequence, float now)
{
    if (hasSequence) {
        int32_t delta = static_cast<int32_t>(sequence - lastSequence);
        if (delta <= 0) {
            if (delta > -1024)
                return false;
            lastSequence = sequence;
            stateOld = s;
            stateNew = s;
            stateNew.eventBytes = 0;
            interpTimer = 0.0f;
            lastPacketTime = now;
            hasState = true;
            return true;
        }
    }
    lastSequence = sequence;
    hasSequence = true;

    stateOld = stateNew;
    if (hasShown) {   // blend on from where the copy IS -- a packet before the last blend ended, or two in one frame, popped it
        stateOld.posX = shownPos[0]; stateOld.posY = shownPos[1]; stateOld.posZ = shownPos[2];
        stateOld.rotX = shownRot[0]; stateOld.rotY = shownRot[1]; stateOld.rotZ = shownRot[2]; stateOld.rotW = shownRot[3];
    }
    stateNew = s;
    stateNew.eventBytes = 0;

    interpTimer = 0.0f;
    if (lastPacketTime > 0.0f) {
        float measured = fminf(fmaxf(now - lastPacketTime, 0.008f), 0.2f);
        interpDuration = interpDuration * 0.8f + measured * 0.2f;
    }
    lastPacketTime = now;
    hasState = true;
    return true;
}

static constexpr uintptr_t kPathfindRequestHandle = 0x74F8;
static constexpr uint32_t kRvaPathfindManager = 0x93BD110;
static constexpr uint32_t kRvaPathfindManagerRemoveRequest = 0x1CE2320;

static void InvalidatePathfindHandle(uintptr_t npc)
{
    if (!npc) { TO1_LOG("[NAV] pathfind-handle init skipped: no process yet\n"); return; }
    uint32_t& handle = *reinterpret_cast<uint32_t*>(npc + kPathfindRequestHandle);
    if (static_cast<uint16_t>(handle) != 0xFFFF) {
        static auto removeRequest = GameFn<void(__fastcall*)(uintptr_t, const uint32_t*)>(kRvaPathfindManagerRemoveRequest);
        removeRequest(g_base + kRvaPathfindManager, &handle);
    }
    handle = 0xFFFFFFFF;
}

void NetPlayer::Spawn(Vector3 position, Quaternion rotation)
{
    if (isLocal) {
        TO1_LOG("[NetPlayer] Spawn() called on local player\n");
        return;
    }
    EnsureInit();

    // Co-op: campaign levels have no MP client spawner, so coop::SpawnPartnerNpc borrows an
    // NPC spawner from the loaded level (multispawn forced on for the one call) and spawns the
    // partner's look straight at their reported position.
    // Campaign: both players share this story day's character.
    // No Return: wear the look this player chose.
    const char* wear = (coop::InNoReturn() && look[0]) ? look : coop::LocalCharacterLook();
    StringId64 npc = coop::SpawnPartnerNpc(position, rotation, wear);
    if (!npc) {
        TO1_LOG("[partner] the partner's copy is not there yet (the lines above say why)\n");
        return;
    }
    npcSid = npc;
    coop::audio::NotePartnerSpawn(npc);
    spawned = true;
    lastSyncedHealth = -1.0f;
    puppetWeapon = 0;
    puppetWeaponUpFor = 0;
    puppetWeaponGiveMs = GetTickCount64();
    puppetSpawnMs = puppetWeaponGiveMs;
    bowStripLastMs = 0;
    bowStripTries = 0;
    puppetModsApplied = false;
    puppetHolstered = 0;
    flashState = 0;

    DC::Call<"npc-set-script-mode">(npc, 0x2, 0x1); // disable npc ai

    DC::Call<"npc-set-ragdoll-allowed">(npc, 1ull, 0ull);
    // Co-op: enemies must see and fight the partner, so the puppet is NOT hidden from the AI
    // (Twelve Weeks set npc-set-ignore + set-object-invisible-to-ai). Hits on it are routed to
    // the partner by the co-op damage hook (hk_CoopHealthApplyDamage).
    DC::Call<"npc-enable-hit-reactions">(npc, 0ull);
    DC::Call<"npc-enable-stun">(npc, 0ull);
    DC::Call<"npc-enable-dodges">(npc, 0ull);
    DC::Call<"npc-set-blind">(npc, 1ull);
    DC::Call<"npc-set-deaf">(npc, 1ull);
    DC::Call<"npc-set-allow-adjust-to-other-chars">(npc, 0ull);


    // Player faction, not Buddy: TLOU2's enemies deliberately never notice buddies (stealth
    // design), but they hunt anything on the player's side.
    NPC::SET_FACTION_ID(npc, Faction::Player);

    // the AI must see and target the partner copy: no ignore / invisibility left from the spawner
    DC::Call<"npc-set-ignore">(npc, 0ull);
    DC::Call<"set-object-invisible-to-ai">(npc, 0ull);
    DC::Call<"set-invisible-to-npcs">(npc, 0ull);
    // No Return's c-lev-1 is a buddy spawner: npc+0x9FC bit 0x02 (isBuddy, dc npc-is-buddy? exe+63EC30) stays
    // set after the faction change, and enemies barely aggro on a buddy. Clear it in an encounter.
    if (coop::InNoReturn() && !coop::InNoReturnHub()) {
        const uintptr_t obj = Ptr();
        uint8_t before = 0;
        if (obj && SafeRW(obj + 0x9FC, &before, 1, false)) Wr<uint8_t>(obj + 0x9FC, coop::ClearBuddyFlagByte(before));
    }

    InvalidatePathfindHandle(Ptr());

        net::hooks::PuppetTeleportScope allow;   // ours, not the engine's fall watchdog
        DC::Call<"npc-teleport-to">(npc, MEMORY::ALLOC_BOUND_FRAME(position, rotation));

    // Co-op: no MP loadouts -- the puppet starts with whatever the partner reports holding
    // (ApplyRemote keeps it in step afterwards). Strip c-lev-1's starting bow first.
    const StringId64 spawnWeapon = hasState ? State().weaponId : 0;
    puppetWeapon = spawnWeapon;
    if (spawnWeapon) {
        DC::Call<"npc-destroy-weapon">(npc);
        puppetWeaponLook = coop::PartnerWeaponSpawnLook(static_cast<uint8_t>(netSlot), spawnWeapon);   // its gun skin
        net::hooks::WeaponLookScope skin(spawnWeapon, puppetWeaponLook);
        DC::Call<"npc-give-weapon">(npc, spawnWeapon, 999, 0x1);
        net::engine::AttachWeaponToCorrectHand(Ptr(), spawnWeapon);
    }
    else if (coop::InNoReturn()) {
        DC::Call<"npc-destroy-weapon">(npc);
    }

    TO1_LOG("[partner] the copy is here (%016llX)\n", static_cast<unsigned long long>(npc));
}

void NetPlayer::Despawn()
{
    if (!isLocal && spawned && npcSid) {
        TO1_LOG("[partner] the copy is removed (%016llX)\n", static_cast<unsigned long long>(npcSid));
        NetClearRemoteAnim(netSlot);
        NetSetSlotStreamAlive(netSlot, false);
        ENTITY::KILL_ENTITY(npcSid);
    }
    spawned = false;
    npcSid = 0;
    ResetRuntime();
}

void NetPlayer::ResetRuntime()
{
    stateNew = {};
    stateOld = {};
    hasState = false;
    hasSequence = false;
    lastSequence = 0;
    interpTimer = 0.0f;
    interpDuration = 0.033f;
    lastPacketTime = 0.0f;
    hasShown = false;
    announcedSpawn = false;
    lastSyncedHealth = -1.0f;
    puppetWeapon = 0;
    puppetWeaponUpFor = 0;
    puppetSpawnMs = 0;
    bowStripLastMs = 0;
    bowStripTries = 0;
    puppetModsWeapon = 0;
    puppetModsMask = 0;
    hasPuppetMods = false;
    puppetModsApplied = false;
    puppetHolstered = 0;
    flashState = 0;
    net::hooks::ClearPendingShot(netSlot);
    for (int i = 0; i < kPingSamples; ++i) pingRing[i] = kPingUnknown;
    pingRingPos = 0;
}

void NetPlayer::RecordPing(uint32_t rttMs)
{
    pingRing[pingRingPos] = static_cast<uint16_t>((std::min)(rttMs, static_cast<uint32_t>(kPingUnknown - 1)));
    pingRingPos = (pingRingPos + 1) % kPingSamples;
}

int NetPlayer::PingMs() const
{
    uint16_t best = kPingUnknown;
    for (int i = 0; i < kPingSamples; ++i)
        best = (std::min)(best, pingRing[i]);
    return best == kPingUnknown ? -1 : static_cast<int>(best);
}

namespace NetPlayers {

    NetPlayer& BySlot(int netSlot)
    {
        EnsureInit();
        if (netSlot < 0) netSlot = 0;
        if (netSlot >= kMaxNetPlayers) netSlot = kMaxNetPlayers - 1;
        return Players()[netSlot];
    }

    NetPlayer* Local()
    {
        EnsureInit();
        for (int i = 0; i < kMaxNetPlayers; i++)
            if (Players()[i].active && Players()[i].isLocal)
                return &Players()[i];
        return nullptr;
    }

    uintptr_t LocalPtr()
    {
        if (NetPlayer* l = Local())
            return l->Ptr();
        return static_cast<uintptr_t>(DcManager::LookupObject(SID("player")));  // pre-session
    }

    NetPlayer* FromEnginePtr(uintptr_t playerPtr)
    {
        if (!playerPtr) return nullptr;
        EnsureInit();
        for (int i = 0; i < kMaxNetPlayers; i++) {
            NetPlayer& p = Players()[i];
            if (!p.active) continue;
            if (p.Ptr() == playerPtr)
                return &p;
        }
        return nullptr;
    }

    int ActiveCount()
    {
        EnsureInit();
        int n = 0;
        for (int i = 0; i < kMaxNetPlayers; i++)
            if (Players()[i].active) n++;
        return n;
    }

    void RemoteRange::It::Advance()
    {
        while (slot < kMaxNetPlayers && !BySlot(slot).IsActiveRemote())
            slot++;
    }

    void Reset()
    {
        EnsureInit();
        for (int i = 0; i < kMaxNetPlayers; i++) {
            NetPlayer& p = Players()[i];
            if (p.IsActiveRemote() && p.spawned)
                p.Despawn();
            p.active = false;
            p.isLocal = false;
            p.spawned = false;
            p.ResetRuntime();
        }
    }

    void SetupLocal(int netSlot, const char* localName, const char* localLook)
    {
        EnsureInit();
        NetPlayer& p = BySlot(netSlot);
        p.active = true;
        p.isLocal = true;
        p.spawned = true;
        strncpy_s(p.name, localName && localName[0] ? localName : "Player", _TRUNCATE);
        strncpy_s(p.look, localLook ? localLook : "", _TRUNCATE);
    }

    void ApplyRoster(const RosterPayload& roster, int mySlot)
    {
        EnsureInit();
        for (uint8_t i = 0; i < roster.count && i < kMaxNetPlayers; i++) {
            RosterEntry e = roster.players[i];
            if (e.slot >= kMaxNetPlayers) continue;
            CleanNetText(e.name, kNetNameLen);
            CleanNetText(e.look, kNetLookLen);
            NetPlayer& p = BySlot(e.slot);

            bool wasActive = p.active;
            bool nowActive = e.active != 0;
            bool isMe = (e.slot == mySlot);

            const bool continuing = wasActive && nowActive && !isMe;
            const bool occupantChanged = continuing && strncmp(p.name, e.name, kNetNameLen) != 0;
            const bool lookChanged = continuing && strncmp(p.look, e.look, kNetLookLen) != 0;

            if (nowActive) {
                strncpy_s(p.name, e.name, _TRUNCATE);
                strncpy_s(p.look, e.look, _TRUNCATE);
            }

            p.isLocal = isMe;
            if (isMe) {
                p.active = true;
                p.spawned = true;
                continue;
            }

            if (wasActive && !nowActive) {
                TO1_LOG("[net] the partner left the session\n");
                const std::string msg = std::format("{} disconnected", p.name);
                HUD::SHOW_NOTIFICATION(msg.c_str(), 5.0f);
                p.Despawn();
                p.active = false;
            }
            else if (!wasActive && nowActive) {
                TO1_LOG("[net] the partner is in the session (character \"%s\")\n", to1log::LookText(p.look));
                p.active = true;
                p.ResetRuntime();
            }
            else {
                p.active = nowActive;
                if (occupantChanged || (lookChanged && p.spawned)) {
                    TO1_LOG("[net] the partner's character is now \"%s\"\n", to1log::LookText(p.look));
                    const bool announced = !occupantChanged && p.announcedSpawn;
                    p.Despawn();
                    p.announcedSpawn = announced;
                }
            }
        }
    }

    void OnPeerDropped(int netSlot)
    {
        NetPlayer& p = BySlot(netSlot);
        if (!p.active || p.isLocal) return;
        TO1_LOG("[net] the partner is out of the session\n");
        const std::string msg = std::format("{} disconnected", p.name);
        HUD::SHOW_NOTIFICATION(msg.c_str(), 5.0f);
        p.Despawn();
        p.active = false;
    }

    const char* DefaultLook(int) { return "scar-male-13"; }

}
