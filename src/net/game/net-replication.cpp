// Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
#include "sid/sidbase.hpp"
#include "net-replication.hpp"
#include "net-player.hpp"
#include "anim.hpp"
#include "net/anim/pose-map.hpp"
#include "safe-mem.hpp"
#include "net-engine.hpp"
#include "net-session.hpp"
#include "net-hooks.hpp"
#include "net-patches.hpp"

#include <bit>
#include <cmath>
#include <chrono>
#include <random>
#include <format>
#include <algorithm>
#include <array>
#include "net-debug.hpp"
#include "coop/coop.hpp"
#include "coop/combat-pose-logic.hpp"
#include "coop/aggro-logic.hpp"         // IsPlayerOnlyNpcFireWeapon
#include "coop/nrlook.hpp"              // ShouldStripUnarmedBow
#include "coop/enemysync.hpp"
#include "coop/worldsync.hpp"
#include "coop/lootsync.hpp"
#include "coop/callouts.hpp"
#include "coop/downed.hpp"
#include "coop/audiosync.hpp"

namespace net::replication {


    static float Lerp(float a, float b, float t) { return a + (b - a) * t; }
    static void QuatSlerp(const float a[4], const float b[4], float t, float out[4])
    {
        float dot = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
        float bx = b[0], by = b[1], bz = b[2], bw = b[3];
        if (dot < 0.0f) { dot = -dot; bx = -bx; by = -by; bz = -bz; bw = -bw; }

        if (dot > 0.9995f) {                                // nearly parallel: lerp
            out[0] = Lerp(a[0], bx, t);
            out[1] = Lerp(a[1], by, t);
            out[2] = Lerp(a[2], bz, t);
            out[3] = Lerp(a[3], bw, t);
        }
        else {
            float theta = acosf(dot);
            float sinTheta = sinf(theta);
            float wa = sinf((1.0f - t) * theta) / sinTheta;
            float wb = sinf(t * theta) / sinTheta;
            out[0] = wa * a[0] + wb * bx;
            out[1] = wa * a[1] + wb * by;
            out[2] = wa * a[2] + wb * bz;
            out[3] = wa * a[3] + wb * bw;
        }
        float len = sqrtf(out[0] * out[0] + out[1] * out[1] + out[2] * out[2] + out[3] * out[3]);
        if (len > 0.0001f) {
            out[0] /= len; out[1] /= len; out[2] /= len; out[3] /= len;
        }
    }

    bool CaptureLocalState(PlayerNetState& out)
    {
        if (!ENTITY::DOES_EXIST(SID("player")))
            return false;

        memset(&out, 0, offsetof(PlayerNetState, eventBuf));

        // A player can exist before its locator is bound. Sending the transform
        // helper's default origin here makes the remote copy jump during loading.
        const auto loc = LOCATOR::GET_LOCATOR(SID("player"));
        if (!loc || loc == ~uintptr_t{0}) return false;
        const Transform t(LOCATOR::GET_LOCATOR_POSITION(loc), LOCATOR::GET_LOCATOR_ROTATION(loc));
        const auto& q = t.Rotation;
        const float norm = q.x*q.x + q.y*q.y + q.z*q.z + q.w*q.w;
        if (!(norm > .8f && norm < 1.2f) || !std::isfinite(t.Position.x)
            || !std::isfinite(t.Position.y) || !std::isfinite(t.Position.z)) return false;
        out.posX = t.Position.x;  out.posY = t.Position.y;  out.posZ = t.Position.z;
        out.rotX = t.Rotation.x;  out.rotY = t.Rotation.y;
        out.rotZ = t.Rotation.z;  out.rotW = t.Rotation.w;

        out.isAiming = DC::Call<"player-is-aiming?">() == 1 ? 1 : 0;
        const bool down = coop::downed::SelfState() == coop::downed::State::Down;   // lying: a clip over a body the engine thinks stands
        out.isProne = (down || DC::Call<"player-is-prone?">() == 1 || DC::Call<"player-is-supine?">() == 1) ? 1 : 0;   // on the back
        if (out.isProne && (Rd<uint8_t>(NetPlayers::LocalPtr() + 0x178) & 2)) out.isProne = 2;   // accessibility "invisible while prone": enemies ignore us now
        out.isCrouched = !down && DC::Call<"player-is-crouched?">() == 1 ? 1 : 0;
        out.isSprinting = DC::JOYPAD_COMMAND_ACTIVE(SID("sprint-hold")) ? 1 : 0;
        out.isJumping = PLAYER::IS_IN_STATE(SID("Jump")) ? 1 : 0;
        out.inDebugFly = PLAYER::IS_IN_STATE(SID("DebugFly")) ? 1 : 0;
        out.inBackpack = PLAYER::IS_IN_STATE(SID("Inventory")) ? 1 : 0;
        out.isFiring = DC::Call<"player-is-firing?">() == 1 ? 1 : 0;
        out.isReloading = DC::Call<"player-is-reloading?">() == 1 ? 1 : 0;
        out.inMelee = DC::Call<"character-in-melee-attack?">(SID("player")) != 1 ? 0 : DC::Call<"character-in-melee-attack-as-defender?">(SID("player")) != 1 ? 1
            : !down && coop::downed::Struggle(coop::downed::EnemyMoveFlags()) ? 3 : 2;
        out.flashlightOn = DC::Call<"player-flashlight-on?">() == 1 ? 1 : 0;   // exe+AAD660 (VM native)

        uintptr_t local = NetPlayers::LocalPtr();
        out.weaponId = net::engine::GetPlayerWeaponId(local);
        out.weaponIk = (uint8_t)(net::engine::GetWeaponIkFade(local) * 255.0f + 0.5f);
        out.aimSideLeft = net::engine::IsAimSideSwapped(local) ? 1 : 0;
        out.meleeAction = net::engine::GetMeleeAction(local);
        out.health = ENTITY::GET_HEALTH(SID("player"));
        out.healthPct = CoopHealthByte(out.health, floatFromUint64(DC::Call<"get-object-health-percentage">(SID("player"))));

        // the partner streams the enemies in our view first
        if (uintptr_t camLoc = CAMERA::GET_CAMERA_LOCATOR()) {
            Vector3    cp = LOCATOR::GET_LOCATOR_POSITION(camLoc);
            Quaternion cr = LOCATOR::GET_LOCATOR_ROTATION(camLoc);
            out.camPosX = cp.x; out.camPosY = cp.y; out.camPosZ = cp.z;
            out.camRotX = cr.x; out.camRotY = cr.y; out.camRotZ = cr.z; out.camRotW = cr.w;
        }

        // the local player's resolved base clip + phase + spine pose.
        NetCaptureLocalAnim(out.animSpine);

        return true;
    }

    static constexpr float kAliveStaleSeconds = 3.0f;


    static constexpr float kPingInterval = 1.0f;
    static float           s_pingAccum = 0.0f;

    static uint32_t NowMs()
    {
        using namespace std::chrono;
        return static_cast<uint32_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
    }

    static void TickPing(float dt)
    {
        s_pingAccum += dt;
        if (s_pingAccum < kPingInterval) return;
        s_pingAccum -= kPingInterval;
        uint16_t hostPing = NetPlayer::kPingUnknown;
        if (!net::session::IsHost()) {
            const int p = NetPlayers::BySlot(0).PingMs();
            if (p >= 0) hostPing = static_cast<uint16_t>(p);
        }
        const PingEvent ping{ NowMs(), hostPing, 0 };
        net::session::SendEvent(NEVT_PING, ping);
    }

    static void AutoSpawnRemote(NetPlayer& p)
    {
        const PlayerNetState& st = p.State();

        Vector3 pos{ st.posX, st.posY, st.posZ };
        Quaternion rot{ 0, 0, 0, 1 };

        if (fabsf(pos.x) < 0.001f && fabsf(pos.y) < 0.001f && fabsf(pos.z) < 0.001f)
            pos = LOCATOR::GET_POSITION_IN_FRONT_OF(SID("player"), 5.0f);

        TO1_LOG("[partner] placing the partner's copy at %.1f %.1f %.1f\n", pos.x, pos.y, pos.z);
        p.Spawn(pos, rot);

        if (!p.announcedSpawn) {
            const std::string msg = std::format("{} connected!", p.name);
            HUD::SHOW_NOTIFICATION(msg.c_str(), 5.0f);
            p.announcedSpawn = true;
        }
    }

    static void ApplyRemote(NetPlayer& p, float dt)
    {
        uintptr_t ptr = p.Ptr();
        const bool hadShown = p.hasShown;
        p.hasShown = false;                  // set again below when this frame places the copy
        if (!ptr || !p.hasState) return;

        if (!ENTITY::DOES_EXIST(p.npcSid)) { NetClearRemoteAnim(p.netSlot); return; }

        const PlayerNetState& st = p.State();
        const PlayerNetState& prev = p.Prev();

        // position / rotation interpolation
        p.interpTimer += dt;
        float a = p.InterpAlpha();
        {   // a teleport between two states snaps instead of sliding the copy across (as NetGetRemoteRoot)
            const float dx = st.posX - prev.posX, dy = st.posY - prev.posY, dz = st.posZ - prev.posZ;
            if (dx * dx + dy * dy + dz * dz > 9.0f) a = 1.0f;
        }

        auto posSane = [](const float* v) {
            return AllFinite(v, 3) &&
                v[0] > -1.0e6f && v[0] < 1.0e6f &&
                v[1] > -1.0e6f && v[1] < 1.0e6f &&
                v[2] > -1.0e6f && v[2] < 1.0e6f;
            };
        auto noteShown = [&p](const float* sp, const float* sq) {   // PushState blends on from here
            memcpy(p.shownPos, sp, sizeof p.shownPos); memcpy(p.shownRot, sq, sizeof p.shownRot); p.hasShown = true;
        };
        // Ease both changes of time base from the last displayed transform.
        // Never blend through teleports or across a newly attached puppet.
        auto placeRoot = [&](float* pos, float* rot, bool stream) {
            static posemap::RootHandoff handoff[kMaxNetPlayers];
            const uint32_t pid = Rd<uint32_t>(ptr + 0x94);
            const uintptr_t copyId = pid ? pid : ptr;        // the heap moves the copy, that is no new owner
            if (p.netSlot >= 0 && p.netSlot < kMaxNetPlayers) {
                const float x = pos[0] - p.shownPos[0], y = pos[1] - p.shownPos[1], z = pos[2] - p.shownPos[2];
                const float weight = handoff[p.netSlot].Weight(copyId, hadShown, stream, x*x + y*y + z*z, NetAnimClockMs());
                if (weight < 1.f) {
                    for (int i = 0; i < 3; ++i) pos[i] = Lerp(p.shownPos[i], pos[i], weight);
                    float blended[4];
                    posemap::NlerpShortest(p.shownRot, rot, weight, blended);
                    memcpy(rot, blended, sizeof blended);
                }
            }
            LOCATOR::SET_OBJECT_LOCATOR(p.npcSid, MEMORY::ALLOC_BOUND_FRAME(Vector3{ pos[0], pos[1], pos[2] },
                Quaternion{ rot[0], rot[1], rot[2], rot[3] }));
            noteShown(pos, rot);
        };
        float rootPos[3], rootRot[4];
        if (NetGetRemoteRoot(p.netSlot, rootPos, rootRot)) {
            // while the streamed pose drives the copy, its root comes from the same packets on the same play clock
            // (the State root: 60 Hz frame-quantized sends blended on arrival time -> 6-11 cm pops, feet sliding vs the pose)
            placeRoot(rootPos, rootRot, true);
        }
        else if (posSane(&st.posX) && IsUnitQuat(&st.rotX) &&
            posSane(&prev.posX) && IsUnitQuat(&prev.rotX)) {
            // blend prev -> newest instead of extrapolating 0.7 ahead and turning in 30 Hz steps; the root
            // now runs one interval behind like the pose stream (BlendAlpha), so the feet stop sliding / snapping
            float pos[3] = {
                Lerp(prev.posX, st.posX, a),
                Lerp(prev.posY, st.posY, a),
                Lerp(prev.posZ, st.posZ, a),
            };
            const float qa[4] = { prev.rotX, prev.rotY, prev.rotZ, prev.rotW };
            const float qb[4] = { st.rotX, st.rotY, st.rotZ, st.rotW };
            float q[4];
            QuatSlerp(qa, qb, a, q);

            placeRoot(pos, q, false);
        }

        NetApplyRemoteAnim(p.netSlot, p.npcSid, st.animSpine);
        NetSetPuppetWeaponIk(p.netSlot, st.weaponIk * (1.0f / 255.0f));
        {   // partner flashlight beam on the copy, pointed along their camera (camRot already in every state)
            const float ca[4] = { prev.camRotX, prev.camRotY, prev.camRotZ, prev.camRotW }, cb[4] = { st.camRotX, st.camRotY, st.camRotZ, st.camRotW };
            float cq[4];
            QuatSlerp(ca, cb, a, cq);   // blended as the state root is; the newest value alone stood still on every second frame
            net::engine::DriveCopyFlashlight(p.npcSid, p.Ptr(), st.flashlightOn != 0, cq, p.flashState);
        }
        if (st.health > 0.0f && st.health < 1.0e6f && st.health != p.lastSyncedHealth) {
            ENTITY::SET_HEALTH(p.npcSid, st.health);
            p.lastSyncedHealth = st.health;
        }

        // the model of the weapon in hand or the partner's gun skin came after the give: the swap branch gives it again
        if (st.weaponId != 0 && st.weaponId == p.puppetWeapon
            && coop::PartnerWeaponSpawnLook(static_cast<uint8_t>(p.netSlot), st.weaponId) != p.puppetWeaponLook) {
            p.puppetWeapon = 0;
            p.puppetWeaponUpFor = 0;
        }
        if (st.weaponId == 0 && p.puppetWeapon != 0) {
            // partner holstered their weapon -> strip it on their copy (event-driven edge).
            // on their holster point instead (back / hip); only a rig without that point still strips it
            const uintptr_t copyObj = p.Ptr();
            if (copyObj && coop::HolsterCopyWeapon(p.netSlot, copyObj)) {
                p.puppetHolstered = p.puppetWeapon;
            } else {
                DC::Call<"npc-destroy-weapon">(p.npcSid);
            }
            p.puppetWeapon = 0;
            p.puppetWeaponUpFor = 0;
            p.puppetWeaponGiveMs = 0;
            p.puppetModsApplied = false;
        }
        else if (st.weaponId != 0 && st.weaponId != p.puppetWeapon) {
            DC::Call<"npc-destroy-weapon">(p.npcSid);   // also removes a holstered one : one weapon object per copy
            const uint64_t skinLook = coop::PartnerWeaponSpawnLook(static_cast<uint8_t>(p.netSlot), st.weaponId);
            net::hooks::WeaponLookScope skin(st.weaponId, skinLook);
            DC::Call<"npc-give-weapon">(p.npcSid, st.weaponId, 999, 0x1);
            p.puppetWeapon = st.weaponId;
            p.puppetWeaponLook = skinLook;
            p.puppetHolstered = 0;
            p.puppetWeaponGiveMs = GetTickCount64();
            p.puppetModsApplied = false;
        }
        else if (st.weaponId == 0 && p.puppetHolstered != 0) {
            if (coop::PartnerWeaponSpawnLook(static_cast<uint8_t>(p.netSlot), p.puppetHolstered) != p.puppetWeaponLook) {
                DC::Call<"npc-destroy-weapon">(p.npcSid);  // the same for one put away since: TickHolsters hangs a new one there
                p.puppetHolstered = 0;
            }
            else coop::HolsterCopyWeapon(p.netSlot, p.Ptr());   // keep it on the holster (no-op while it is still there)
        }
        else if (st.weaponId == 0 && p.puppetWeapon == 0 && p.bowStripTries < 5 && coop::InNoReturn()) {
            // strip c-lev-1's starting bow if it attached a tick after spawn while unarmed.
            const uint64_t nowMs = GetTickCount64();
            const uintptr_t copyObj = p.Ptr();
            const bool hasWpn = copyObj && net::engine::GetCharacterWeaponGuarded(copyObj) != 0;
            if (coop::nrlook::ShouldStripUnarmedBow(true, 0, 0, hasWpn, nowMs, p.puppetSpawnMs, p.bowStripLastMs, p.bowStripTries)) {
                DC::Call<"npc-destroy-weapon">(p.npcSid);
                p.bowStripLastMs = nowMs;
                ++p.bowStripTries;
            }
        }

        if (st.weaponId != 0)
            net::engine::AttachWeaponToCorrectHand(p.Ptr(), st.weaponId, st.aimSideLeft != 0);

        // in No Return the partner copy (c-lev-1, script mode, blind and deaf) is given the
        // weapon but nothing ever draws it -- the same gap closed for enemy copies with
        // npc-weapon-up + npc-set-weapon-visible. Decided once per weapon id, 0.5 s after the give
        // (so "in hand" is the real state); campaign and PvP only mark the id as decided.
        if (st.weaponId != 0 && st.weaponId == p.puppetWeapon && p.puppetWeaponUpFor != st.weaponId
            && GetTickCount64() - p.puppetWeaponGiveMs >= 500) {
            p.puppetWeaponUpFor = st.weaponId;
            if (net::session::IsRunning() && coop::InNoReturn()) {
                const uint64_t inHand = DC::Call<"npc-has-weapon-in-hand?">(p.npcSid);
                const bool armed = inHand != 0 && inHand != ~0ull;
                if (!armed) {
                    // raise with the half-made gun still there, then re-give: the new gun spawns
                    // straight into the hand, whole
                    DC::Call<"npc-weapon-up">(p.npcSid);
                    DC::Call<"npc-destroy-weapon">(p.npcSid);
                    const uint64_t skinLook = coop::PartnerWeaponSpawnLook(static_cast<uint8_t>(p.netSlot), st.weaponId);
                    net::hooks::WeaponLookScope skin(st.weaponId, skinLook);
                    DC::Call<"npc-give-weapon">(p.npcSid, st.weaponId, 999, 0x1);
                    p.puppetWeaponLook = skinLook;
                    DC::Call<"npc-set-weapon-visible">(p.npcSid, 1ull);
                    p.puppetModsApplied = false;   // fresh weapon object needs upgrade bytes re-applied
                    const uint64_t after = DC::Call<"npc-has-weapon-in-hand?">(p.npcSid);
                    TO1_LOG("[partner] the copy's weapon %016llX was not in its hand - given again: %s\n",
                        static_cast<unsigned long long>(st.weaponId), (after != 0 && after != ~0ull) ? "in hand" : "STILL NOT in hand");
                }
            }
        }

        // apply partner's weapon upgrade bytes (+0x848..+0x862) + attachment bitmask (+0x878)
        if (p.hasPuppetMods && !p.puppetModsApplied && p.puppetWeapon != 0 && p.puppetWeapon == p.puppetModsWeapon) {
            const uintptr_t copyObj = p.Ptr();
            const uintptr_t copyWpn = copyObj ? net::engine::GetCharacterWeaponGuarded(copyObj) : 0;
            if (copyWpn && net::engine::ApplyWeaponModsGuarded(copyWpn, p.puppetWeapon, p.puppetMods, p.puppetModsMask)) {
                p.puppetModsApplied = true;
            }
        }

        // the moving parts of its gun
        const uintptr_t gun = st.weaponId != 0 ? net::engine::GetCharacterWeaponGuarded(p.Ptr()) : 0;
        NetShowRemoteGun(p.netSlot, 0, gun, gun ? Rd<uint64_t>(gun + 0x840) : 0);
    }

    // Co-op frame: spawn the partner once their state
    // arrives, replay position/animation/weapon onto it.
    // Co-op puppet recovery. A level reload (ours: destroys our copy of the partner with the
    // old level; theirs: they go silent on a loading screen and come back with a new player and
    // a new animation stream) used to leave the partner invisible for good, because a puppet is
    // only spawned when we believe there is none.
    // chest height of the partner's copy for the outline ray: a prone body lies ~0.3 m up (1.2 m cleared low cover)
    static float CopyChestY(NetPlayer& p) { return p.State().isProne ? 0.4f : 1.2f; }

    static void DropPuppet(NetPlayer& p, const char* why)
    {
        TO1_LOG("[partner] the copy is removed: %s - it comes back\n", why);
        NetClearRemoteAnim(p.netSlot);                     // clear-then-kill: the anim job must not touch it
        if (p.npcSid && ENTITY::DOES_EXIST(p.npcSid)) ENTITY::KILL_ENTITY(p.npcSid);
        p.npcSid = 0;
        p.spawned = false;
        p.puppetWeapon = 0;
    }

    void CoopTick(float dt)
    {
        net::hooks::FlushPendingShot();
        // Round-trip time to the partner, once a second (Twelve Weeks' NEVT_PING); shown on the
        // co-op status line and in the [net] line once a minute.
        TickPing(dt);
        uint32_t stanceSeen = 0;                                  // slots whose copy stance was published this frame
        for (NetPlayer& p : NetPlayers::Remotes()) {
            // the "silent (loading screen) and is back" respawn is gone: it compared the co-op-frozen match clock
            // (NowSec stays 0) with the session clock and never ran; a loading partner is never silent (SendPhase repeats its last state)
            if (p.spawned && !p.Exists()) DropPuppet(p, "its entity is gone (level reload)");

            NetSetSlotStreamAlive(p.netSlot,
                p.spawned && p.hasState &&
                p.SecondsSinceLastPacket(net::session::Now()) < kAliveStaleSeconds);   // session clock, as lastPacketTime (NowSec is frozen in co-op)

            if (!p.spawned && p.hasState && coop::CanSpawnPartner()) {
                // in the Hideout, wait while the partner still reports their encounter position (they are
                // loading out of it). No spawn attempt is made, so there is no retry backoff either.
                static bool s_hubDeferLogged[kMaxNetPlayers] = {};
                bool defer = false;
                if (coop::InNoReturnHub()) {
                    const PlayerNetState& st = p.State();
                    const Vector3 lp = LOCATOR::GET_TRANSFORM(SID("player")).Position;
                    const float localPos[3] = { lp.x, lp.y, lp.z };
                    const float remotePos[3] = { st.posX, st.posY, st.posZ };
                    defer = !coop::PartnerCoordsNearHub(localPos, remotePos);
                    if (defer && !s_hubDeferLogged[p.netSlot]) {
                        const float dx = localPos[0] - remotePos[0], dy = localPos[1] - remotePos[1], dz = localPos[2] - remotePos[2];
                        TO1_LOG("[partner] waiting with the copy: the partner is still %.0f m away (loading out of the encounter)\n",
                            std::sqrt(dx * dx + dy * dy + dz * dz));
                    }
                }
                s_hubDeferLogged[p.netSlot] = defer;          // logged once per wait; cleared once near / spawning
                if (!defer) {
                    AutoSpawnRemote(p);
                    coop::OnPartnerSpawnAttempt(p.spawned);
                }
            }

            if (p.spawned && p.hasState && p.netSlot >= 0 && p.netSlot < kMaxNetPlayers) {
                const uintptr_t cp = p.Ptr();
                const PlayerNetState& st = p.State();
                net::hooks::PublishCopyStance(p.netSlot, cp, st.isCrouched != 0, st.isProne != 0);
                if (cp) stanceSeen |= 1u << p.netSlot;
                if (const bool hide = st.isProne == 2; cp && ((Rd<uint8_t>(cp + 0x178) & 2) != 0) != hide) {   // asked of the copy itself: a new one is right too
                    const uint64_t on = hide;
                    DC::Call<"set-invisible-to-npcs">(p.npcSid, on);
                    DC::Call<"set-inaudible-to-npcs">(p.npcSid, on);
                    DC::Call<"set-unsmellable-to-npcs">(p.npcSid, on);
                }
            }
            if (p.spawned && p.npcSid && p.netSlot >= 0 && p.netSlot < kMaxNetPlayers && p.Exists()) {   // the partner outlined
                static bool s_outlined[kMaxNetPlayers] = {};   // through walls like HOLDOUT's defended buddy (character-highlight exe+D39210)
                // mode 0 is drawn whether or not a wall is in front (exe+1358C90 sorts it into its own no-depth-test set), so
                // the outline shows only while a camera -> partner chest ray (our player ignored) is blocked well before the partner.
                static uint64_t s_ray[kMaxNetPlayers] = {};
                static int s_rayAge[kMaxNetPlayers] = {}, s_hiddenVotes[kMaxNetPlayers] = {};
                const int sl = p.netSlot;
                // host crash 2026-12-14 (dump: exe+2048E28 int3, ASSERT pJob->IsValid() in dc_wait-raycast-t, called from here).
                // While the game clock is stopped (our scale-0 hold / pause) the engine neither runs nor flips ray jobs; ~160 kicks piled
                // into one buffer and the first wait after resume read an unrun job. No ray while stopped; drop the one in flight.
                if (TIME::IS_GAME_PAUSED()) s_ray[sl] = 0;
                else if (!s_ray[sl]) {
                    const uint64_t cam = DC::Call<"camera-through-reticle-locator">();
                    const uint64_t pl = DC::Call<"get-object-locator">(p.npcSid);
                    const uint64_t up = MEMORY::ALLOC_VECTOR({ 0.0f, CopyChestY(p), 0.0f });
                    const uint64_t to = (DC::BoolResult(pl) && DC::BoolResult(up)) ? DC::Call<"offset-locator">(pl, up) : 0;
                    s_ray[sl] = (DC::BoolResult(cam) && DC::BoolResult(to)) ? DC::Call<"kick-raycast">(cam, to, SID("player"), 6919ull) : 0;   // coop.cpp kLosRayMask
                    if (s_ray[sl] == ~0ull) s_ray[sl] = 0;
                    s_rayAge[sl] = 0;
                }
                // a ray result lives one frame only: wait-raycast-t exe+2048C60 reads the PREVIOUS frame's ring (exe+2049780 flips and
                // frees it every frame) and returns 0 for any other handle, so the read at age 2 always got 0 and never voted hidden
                else if (++s_rayAge[sl] >= 1) {
                    const int rs = net::engine::RayJobState(s_ray[sl]);   // never wait on a job the engine would assert on
                    const uint64_t raw = rs == net::engine::kRayReadable ? DC::Call<"wait-raycast-t">(s_ray[sl]) : 0;
                    if (raw != 0) {                            // a miss is -1.0f (0xBF800000), 0 = not readable this frame
                        bool hidden = false;
                        if (raw != ~0ull && !(raw & 0x80000000ull)) {   // t >= 0: something was hit
                            const auto loc = LOCATOR::GET_CAST_LOCATOR(s_ray[sl]);
                            Vector3 hp{}, pp{};
                            if (LOCATOR::TRY_GET_LOCATOR_POSITION(loc, hp) &&
                                LOCATOR::TRY_GET_LOCATOR_POSITION(LOCATOR::GET_LOCATOR(p.npcSid), pp)) {
                                const float dx = hp.x - pp.x, dy = hp.y - (pp.y + CopyChestY(p)), dz = hp.z - pp.z;
                                hidden = dx * dx + dy * dy + dz * dz > 0.8f * 0.8f;   // nearer: the partner's own body
                            }
                        }
                        s_hiddenVotes[sl] = hidden ? (std::min)(s_hiddenVotes[sl] + 1, 3) : (std::max)(s_hiddenVotes[sl] - 1, 0);
                        s_ray[sl] = 0;
                    }
                    else if (s_rayAge[sl] >= 3 || rs == net::engine::kRayGone || rs == net::engine::kRayInvalid) s_ray[sl] = 0;   // expired unread: kick a new one
                }
                const bool want = s_hiddenVotes[sl] >= 2 || (s_outlined[sl] && s_hiddenVotes[sl] > 0);
                if (want) { NPC::HIGHLIGHT(p.npcSid, 1.0f, 1.0f, 1.0f, 0.66f); s_outlined[sl] = true; }
                else if (s_outlined[sl]) { NPC::HIGHLIGHT(p.npcSid, 0.0f, 0.0f, 0.0f, 0.0f); s_outlined[sl] = false; }
            }
            if (p.spawned && p.Exists())
                ApplyRemote(p, dt);
        }
        for (int i = 0; i < kMaxNetPlayers; ++i)   // no stale copy pointer (left / despawned / dead partner)
            if (!(stanceSeen & (1u << i))) net::hooks::PublishCopyStance(i, 0, false, false);
        {   // our player's one-shot AI noises (land, evade, wade, melee, ...) -> the partner's copy of us posts them
            const uintptr_t me = static_cast<uintptr_t>(DcManager::LookupObject(SID("player")));
            CoopNoiseEntry nz[kCoopNoisePerEvent];
            const int got = net::hooks::TakeLocalPlayerNoises(me, nz, kCoopNoisePerEvent);
            if (got > 0 && me && coop::InNoReturn() && net::session::IsConnected()) {
                const Vector3 mp = LOCATOR::GET_TRANSFORM(SID("player")).Position;
                CoopPlayerNoiseEvent e{};
                for (int i = 0; i < got; ++i) {
                    const float dx = nz[i].pos[0] - mp.x, dy = nz[i].pos[1] - mp.y, dz = nz[i].pos[2] - mp.z;
                    if (dx * dx + dy * dy + dz * dz <= 9.0f && CoopNoiseOk(nz[i])) e.e[e.count++] = nz[i];   // body noises only (a thrown item's impact is posted by its replay)
                }
                if (e.count) net::session::SendEventRaw(NEVT_COOP_PLAYER_NOISE, &e, static_cast<uint8_t>(1 + e.count * sizeof(CoopNoiseEntry)));
            }
        }

        // No ApplyWeaponSkeleton here: it rewrote player+0x608 (the character-type override the
        // game sets once at spawn) every frame, flipping a No Return character's type on draw /
        // holster (the host's input lock).
        coop::enemies::Tick(dt);
    }

    template <typename T>
    static bool ReadPod(const uint8_t* data, uint8_t size, T& out)
    {
        if (size < sizeof(T)) return false;
        memcpy(&out, data, sizeof(T));
        return true;
    }

    void HandleNetEvent(uint8_t senderSlot, uint8_t type, const uint8_t* data, uint8_t size)
    {
        if (senderSlot >= kMaxNetPlayers) return;
        NetPlayer& sender = NetPlayers::BySlot(senderSlot);

        switch (static_cast<NetEventType>(type)) {

        case NEVT_OPEN_DOOR: {
            LiveDoorEvent live{};
            if (!ReadPod(data,size,live) || live.encEpoch!=coop::enemies::EncounterEpoch()) break;
            const auto& evt=live.door;
            coop::world::ReceiveDoor(evt);
            break;
        }

        case NEVT_THROWPROJECTILE: {
            ProjectileThrowEvent evt;
            if (!ReadPod(data, size, evt)) break;
            coop::enemies::NotePartnerShot(static_cast<uint8_t>(senderSlot));
            if (!net::engine::ThrowableKnownHere(evt.throwableSID)) {   // its bullet def is read unchecked at exe+11B75B0
                static int s_unk = 0;
                if (++s_unk <= 16) TO1_LOG("[throw] the partner threw %016llX: not loaded here - skipped\n", static_cast<unsigned long long>(evt.throwableSID));
                break;
            }
            // non-finite physics coordinates assert int3 inside engine throw / velocity apply
            // (and a huge one overflows there), so the limits of CoopNoisemakerOk, with room for a faster throw
            bool throwFinite = true;
            for (int i = 0; i < 3; ++i)
                throwFinite &= std::fabs(evt.fromPos[i]) <= 1.0e5f && std::fabs(evt.toPos[i]) <= 1.0e5f && std::fabs(evt.vel[i]) <= 1.0e4f;
            if (!throwFinite) break;

            uint64_t fromVec = MEMORY::ALLOC_VECTOR({ evt.fromPos[0], evt.fromPos[1], evt.fromPos[2] });
            uint64_t toVec = MEMORY::ALLOC_VECTOR({ evt.toPos[0],  evt.toPos[1],  evt.toPos[2] });

            // thrown from the sender's copy (owner = copy) so its blast names the copy as attacker and SkipCoopBlast
            // (net-hooks.cpp) can drop it on our player; dc throw-projectile exe+651100 throws OWNERLESS (owner 0 at exe+6511CB).
            const uintptr_t throwCopy = sender.npcSid ? static_cast<uintptr_t>(DcManager::LookupObject(sender.npcSid)) : 0;
            uintptr_t copyProj = 0;
            if (throwCopy) {   // ThrowProjectileCore exe+654CD0, same call as enemysync's enemy-throw replay
                alignas(16) float from4[4] = { evt.fromPos[0], evt.fromPos[1], evt.fromPos[2], 1.0f };
                alignas(16) float to4[4] = { evt.toPos[0], evt.toPos[1], evt.toPos[2], 1.0f };
                copyProj = GameFn<uintptr_t(__fastcall*)(const float*, const float*, uint64_t, uint64_t, float, uintptr_t)>(0x654CD0)(from4, to4, evt.throwableSID, kProjKindThrowable, -1.0f, throwCopy);
            }
            uint64_t projectileSID = copyProj ? 1 : DC::Call<"throw-projectile">(fromVec, toVec, evt.throwableSID, -1.0f);   // old ownerless path only without a copy
            {
                static long s_logged = 0;
                if (++s_logged <= 400) {
                    TO1_LOG("[throw] the partner threw %016llX -> thrown here: %s\n",
                        static_cast<unsigned long long>(evt.throwableSID), projectileSID ? "yes" : "FAILED");
                }
            }

            uintptr_t projectile = copyProj ? copyProj : DcManager::LookupObject(projectileSID);
            if (projectile) {
                auto getPhysics = GameFn<uintptr_t(__fastcall*)(uint64_t)>(0x11C7070);
                auto applyVel = GameFn<void(__fastcall*)(uintptr_t, float*)>(0x11C8B00);
                if (uintptr_t phys = getPhysics(projectile)) {
                    alignas(16) float vel[4] = { evt.vel[0], evt.vel[1], evt.vel[2], 0.0f };
                    applyVel(phys, vel);
                }
            }
            break;
        }

        case NEVT_FIRE_SHOT: {
            FireShotEvent evt;
            if (!ReadPod(data, size, evt)) break;
            coop::enemies::NotePartnerShot(static_cast<uint8_t>(senderSlot));   // its hits need no extra reaction
            const int exists = sender.npcSid ? (int)ENTITY::DOES_EXIST(sender.npcSid) : 0;
            if (sender.npcSid && exists) {
                // a copy holding a player-only fire weapon (flamethrower) must not fire it: exe+117EFA2 crash
                const uint64_t heldHere = net::engine::GetCharacterWeaponIdGuarded(sender.Ptr());
                const uint64_t playerOnly = coop::IsPlayerOnlyNpcFireWeapon(sender.puppetWeapon) ? sender.puppetWeapon
                    : coop::IsPlayerOnlyNpcFireWeapon(heldHere) ? heldHere : 0;
                if (playerOnly) {
                    static uint64_t s_skipLogged[kMaxNetPlayers] = {};
                    if (senderSlot < kMaxNetPlayers && s_skipLogged[senderSlot] != playerOnly) {
                        s_skipLogged[senderSlot] = playerOnly;
                        TO1_LOG("[partner] their weapon %016llX can only be fired by a player: the copy here leaves its shots out\n",
                            static_cast<unsigned long long>(playerOnly));
                    }
                    break;
                }
                net::hooks::ArmShotRay(static_cast<int>(senderSlot), evt);   // the copy's shot flies the sender's ray
                DC::Call<"npc-fire-weapon">(sender.npcSid, 0ull, 0ull);
                NetNoteRemoteShot(static_cast<int>(senderSlot));
            }
            break;
        }

        case NEVT_PING: {
            PingEvent evt;
            if (!ReadPod(data, size, evt)) { TO1_LOG("[net] an answer-time packet of %u bytes was unreadable\n", size); break; }
            if (!evt.reply) {
                evt.reply = 1;
                net::session::SendEvent(NEVT_PING, evt, senderSlot);
                break;
            }
            const int32_t rttMs = static_cast<int32_t>(NowMs() - evt.sendMs);
            if (rttMs < 0) break;
            sender.RecordPing(static_cast<uint32_t>(rttMs));
            break;
        }

        case NEVT_COOP_ENEMY:
            coop::enemies::OnEvent(senderSlot, data, size);
            break;
        case NEVT_COOP_WHERE:
            coop::OnWhere(senderSlot, data, size);
            break;
        case NEVT_COOP_HURT:
            coop::OnHurt(senderSlot, data, size);
            break;
        case NEVT_COOP_ENEMY_FIRE:
            coop::enemies::OnEnemyFire(senderSlot, data, size);
            break;
        case NEVT_COOP_LOOT:                               // SHARED LOOT (78)
            coop::loot::OnList(senderSlot, data, size);
            break;
        case NEVT_COOP_LOOT_LEFT:
            coop::loot::OnLeft(senderSlot, data, size);
            break;
        case NEVT_COOP_LOOT_BORN:
            coop::loot::OnBorn(senderSlot, data, size);
            break;
        case NEVT_COOP_LOOT_ROLL:
            coop::loot::OnRoll(senderSlot, data, size);
            break;
        case NEVT_COOP_DOORS:
            coop::world::OnDoors(senderSlot, data, size);
            break;
        case NEVT_COOP_MUSIC:
            coop::audio::OnMusic(senderSlot, data, size);
            break;
        case NEVT_COOP_VOX:
            coop::audio::OnVox(senderSlot, data, size);
            break;
        case NEVT_COOP_SFX:
            coop::audio::OnSfx(senderSlot, data, size);
            break;
        case NEVT_COOP_FOOTSTEP:
            coop::audio::OnFootstep(senderSlot, data, size);
            break;
        case NEVT_COOP_ANIMSFX:
            coop::audio::OnAnimSfx(senderSlot, data, size);
            break;
        case NEVT_COOP_OBJSFX:
            coop::audio::OnObjSfx(senderSlot, data, size);
            break;
        case NEVT_COOP_AUDIOSTATE:
            coop::audio::OnAudioState(senderSlot, data, size);
            break;
        case NEVT_COOP_WORLDOBJ:
            coop::world::OnWorldObj(senderSlot, data, size);
            break;
        case NEVT_COOP_SUPPLYDROP:
            coop::world::OnSupplyDrop(senderSlot, data, size);
            break;
        case NEVT_COOP_HOST_DIED:
            coop::OnHostDied(senderSlot, data, size);
            break;
        case NEVT_COOP_ENEMY_WEAPON:
            coop::enemies::OnEnemyWeapon(senderSlot, data, size);
            break;
        case NEVT_COOP_HOLDOUT:
            coop::enemies::OnHoldout(senderSlot, data, size);
            break;
        case NEVT_COOP_BOSS_IGC:
            coop::enemies::OnBossIgc(senderSlot, data, size);
            break;
        case NEVT_COOP_CAPTURE:
            coop::enemies::OnCapture(senderSlot, data, size);
            break;
        case NEVT_COOP_ENC_END:
            coop::enemies::OnEncEnd(senderSlot, data, size);
            break;
        case NEVT_COOP_HUNTED:
            coop::enemies::OnHunted(senderSlot, data, size);
            break;
        case NEVT_COOP_SLOWTIME:
            coop::enemies::OnSlowTime(senderSlot, data, size);
            break;
        case NEVT_COOP_WAVECLOCK:
            coop::enemies::OnWaveClock(senderSlot, data, size);
            break;
        case NEVT_COOP_TIMELIMIT:
            coop::enemies::OnTimeLimit(senderSlot, data, size);
            break;
        case NEVT_COOP_RUNDIGEST:
            coop::OnRunDigest(senderSlot, data, size);
            break;
        case NEVT_COOP_SCORE:
            coop::OnPartnerScore(senderSlot, data, size);
            break;
        case NEVT_COOP_PAUSE:
            coop::OnPartnerPause(senderSlot, data, size);
            break;
        case NEVT_COOP_STARTSPOT:
            coop::OnPartnerStartSpot(senderSlot, data, size);
            break;
        case NEVT_COOP_WARNING:
            coop::callouts::OnWarning(senderSlot, data, size);
            break;
        case NEVT_COOP_NOISEMAKER: {                       // the partner's noisemaker-map bottle, thrown here from its copy
            CoopNoisemakerEvent e;
            if (!ReadPod(data, size, e) || !CoopNoisemakerOk(e) || !e.encEpoch || e.encEpoch != coop::enemies::EncounterEpoch()) break;
            // never ownerless: an ownerless bottle here would be captured and sent back (net-hooks.cpp hk_EmitThrown)
            const uintptr_t copy = (sender.npcSid && ENTITY::DOES_EXIST(sender.npcSid)) ? static_cast<uintptr_t>(DcManager::LookupObject(sender.npcSid)) : 0;
            if (!copy || !net::engine::ThrowableKnownHere(SID("bottle"))) break;
            alignas(16) float from4[4] = { e.from[0], e.from[1], e.from[2], 1.0f };
            alignas(16) float to4[4] = { e.to[0], e.to[1], e.to[2], 1.0f };
            const uintptr_t proj = GameFn<uintptr_t(__fastcall*)(const float*, const float*, uint64_t, uint64_t, float, uintptr_t)>(0x654CD0)(from4, to4, SID("bottle"), kProjKindThrowable, -1.0f, copy);
            if (proj) {
                if (const uintptr_t phys = GameFn<uintptr_t(__fastcall*)(uint64_t)>(0x11C7070)(proj)) {
                    alignas(16) float vel[4] = { e.vel[0], e.vel[1], e.vel[2], 0.0f };
                    GameFn<void(__fastcall*)(uintptr_t, float*)>(0x11C8B00)(phys, vel);
                }
            }
            // the modifier's own 'distraction (ss-modifier-noisemaker-map lambda 1F90), instigated by the partner's copy (heard since an earlier build)
            DC::Call<"audio-gameplay-event">(SID("distraction"), MEMORY::ALLOC_VECTOR({ e.from[0], e.from[1], e.from[2] }), sender.npcSid);
            static int s_nmLogs = 0;
            if (++s_nmLogs <= 400) TO1_LOG("[noisemaker] partner's bottle at %.1f %.1f %.1f -> thrown here from its copy: %s\n", e.to[0], e.to[1], e.to[2], proj ? "yes" : "FAILED");
            break;
        }
        case NEVT_COOP_ENEMY_THROW:
            coop::enemies::OnEnemyThrow(senderSlot, data, size);
            break;
        case NEVT_COOP_BACKPACK:
            coop::OnPartnerBackpack(senderSlot, data, size);
            break;
        case NEVT_COOP_WORKBENCH:
            coop::OnPartnerWorkbench(senderSlot, data, size);
            break;
        case NEVT_COOP_ENEMY_STATUS:
            coop::enemies::OnEnemyStatus(senderSlot, data, size);
            break;
        case NEVT_COOP_FLAME:
            coop::OnPartnerFlame(senderSlot, data, size);
            break;
        case NEVT_COOP_FLAME_GROUND:
            coop::OnPartnerGroundFlame(senderSlot, data, size);
            break;
        case NEVT_COOP_HOLSTER:
            coop::OnPartnerHolster(senderSlot, data, size);
            break;
        case NEVT_COOP_GORE:
            coop::enemies::OnEnemyGore(senderSlot, data, size);
            break;
        case NEVT_COOP_HAZARD:
            coop::world::OnHazard(senderSlot, data, size);
            break;
        case NEVT_COOP_TRAPMINE:
            coop::world::OnTrapMine(senderSlot, data, size);
            break;
        case NEVT_COOP_GLASS:
            coop::world::OnGlass(senderSlot, data, size);
            break;
        case NEVT_COOP_HOLSTER_MODS:
            coop::OnPartnerHolsterMods(senderSlot, data, size);
            break;
        case NEVT_COOP_WEAPON_MODS:
            if (size >= sizeof(CoopWeaponModsEvent) && senderSlot < kMaxNetPlayers) {
                CoopWeaponModsEvent evt{};
                memcpy(&evt, data, sizeof(evt));
                NetPlayer& p = NetPlayers::BySlot(senderSlot);
                p.puppetModsWeapon = evt.weaponId;
                p.puppetModsMask = evt.attachMask;
                memcpy(p.puppetMods, evt.mods, kCoopWeaponModBytes);
                p.hasPuppetMods = (evt.weaponId != 0);
                coop::NotePartnerWeaponLook(senderSlot, evt.weaponId, evt.look);   // its gun skin
                p.puppetModsApplied = false;
            }
            break;
        case NEVT_COOP_ENEMY_HIT:
            coop::enemies::OnEnemyHit(senderSlot, data, size);
            break;
        case NEVT_COOP_BUDDY:
            coop::enemies::OnBuddyEvent(senderSlot, data, size);
            break;
        case NEVT_COOP_BUDDY_HURT:
            coop::enemies::OnBuddyHurt(senderSlot, data, size);
            break;
        case NEVT_COOP_HOLDOUT_DMG:
            coop::enemies::OnHoldoutDmg(senderSlot, data, size);
            break;
        case NEVT_COOP_BUDDY_FOE:
            coop::enemies::OnBuddyFoe(senderSlot, data, size);
            break;
        case NEVT_COOP_PLAYER_NOISE: {                     // the partner's one-shot AI noises, its copy here as the instigator
            CoopPlayerNoiseEvent e{};
            if (size < 1 || !sender.spawned || !sender.Exists() || !coop::InNoReturn()) break;
            memcpy(&e, data, (std::min<size_t>)(size, sizeof(e)));
            const int n = (std::min)(static_cast<int>(e.count), static_cast<int>((size - 1) / sizeof(CoopNoiseEntry)));
            for (int i = 0; i < n && i < kCoopNoisePerEvent; ++i)
                if (CoopNoiseOk(e.e[i])) net::hooks::PostCopyNoise(sender.Ptr(), e.e[i]);
            break;
        }

        default:
            break;
        }
    }

    void ResetRuntime()
    {
        s_pingAccum = 0.0f;
        net::patch::FlushMaterialPatchQueue();
    }

}
