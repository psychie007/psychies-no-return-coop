// Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
#pragma once
#include <cmath>

#include <cstdint>
#include <cstddef>
#include <cstring>

#ifndef NET_PROTOCOL_HAS_STRINGID
using NetSid64 = uint64_t;
#endif

constexpr uint32_t kNetMagic = 0x4F523254;   // 'T2RO'
constexpr uint16_t kProtocolVersion = 98;   // both players need the same number: raise it when a packet changes
constexpr int      kMaxAnimCmdDwords = 1280;
constexpr int      kMaxNetPlayers = 8;   // co-op: 2 players + replay slots for streamed enemies (2..5) and melee (7)
constexpr int      kNetNameLen = 24;           // player display name
constexpr int      kNetLookLen = 40;           // look/model string ("marlene-player")
constexpr uint8_t  kInvalidSlot = 0xFF;
constexpr uint8_t  kBroadcastSlot = 0xFF;         // event target: everyone
constexpr float    kNetTimeoutSeconds = 45.0f;        // silence -> peer dropped (co-op: 45 s -- a joining partner sends nothing during a loading screen)
constexpr float    kHelloResendSeconds = 0.5f;         // client join retry
constexpr float    kJoinGiveUpSeconds = 10.0f;
constexpr float    kEventResendSeconds = 0.1f;         // reliable event retry
constexpr float    kEventExpireSeconds = 5.0f;         // give up resending after

enum class NetPacketType : uint8_t {
    Hello = 1,   // client -> host : "let me in" (HelloPayload)
    Welcome = 2,   // host -> client : "you are slot N" (RosterPayload, yourSlot set)
    Reject = 3,   // host -> client : version mismatch / server full (RejectPayload)
    Roster = 4,   // host -> all    : membership changed (RosterPayload)
    State = 5,   // both ways      : PlayerNetState (+ embedded reliable events)
    Goodbye = 6,   // either way     : clean disconnect
    AnimCmd = 7,   // both ways      : AnimCmdPayload -- the sender's captured AnimCmdList
    CoopEnemies = 8, // host -> all  : CoopEnemiesPayload -- co-op: where the host's enemies are
    CoopAlive = 9,   // host -> all  : CoopAlivePayload -- co-op: every enemy alive on the host (late-join reconcile)
    CoopEnemyAnim = 10, // both ways : CoopEnemyAnimPayload -- co-op: an enemy's animation while it reacts to our melee
    // 11 and 12 were used by older versions: do not give them to a new packet
    CoopPose = 13,      // both ways : CoopPosePayload -- co-op: the sender's finished body pose (during executions)
    CoopVictimPose = 14, // both ways : CoopVictimPosePayload -- co-op: the execution victim's pose + placement
    CoopCombatAnim = 15, // no longer sent; the number stays taken
    CoopCombatPose = 16, // host -> partner : CoopVictimPosePayload -- co-op: the finished pose + placement of an enemy fighting the partner
    CoopPoseMap = 17,   // both ways : CoopPoseMapPayload -- co-op: which joint (name hash) each CoopPose slot carries
    CoopBackpackPose = 18, // both ways : CoopBackpackPosePayload -- co-op : our off-the-back backpack's joint pose, one anim segment
    CoopGunPose = 19,   // both ways : CoopGunPosePayload -- co-op (93): the moving parts of our gun / the workbench's gun / its loose parts
};

enum class NetRejectReason : uint8_t {
    VersionMismatch = 1,
    ServerFull = 2,
};

#pragma pack(push, 1)

struct NetPacketHeader {
    uint32_t magic;        // kNetMagic
    uint16_t version;      // kProtocolVersion
    uint8_t  type;         // NetPacketType
    uint8_t  senderSlot;
    uint32_t sequence;
    uint64_t sessionNonce;
};
static_assert(sizeof(NetPacketHeader) == 20, "header layout");
// Retain the original handshake prefix so older builds can exchange version errors.
constexpr size_t kHandshakePrefix = offsetof(NetPacketHeader, sessionNonce);
constexpr size_t HeaderBytes(NetPacketType type) {
    return type == NetPacketType::Hello || type == NetPacketType::Reject ? kHandshakePrefix : sizeof(NetPacketHeader);
}
constexpr bool CurrentJoin(uint64_t expected, uint64_t received) {
    return expected != 0 && received == expected;
}

struct HelloPayload {
    uint64_t sessionNonce;          // client join ID, unchanged for retries and loading heartbeats
    char name[kNetNameLen];
    char look[kNetLookLen];
};
static_assert(sizeof(HelloPayload) == 72, "HelloPayload layout");

// Compare IDs only for the same endpoint. A retired join cannot be revived
// by a delayed retry after its Goodbye.
enum class HelloAction { Ignore, Refresh, Join };
constexpr HelloAction ClassifyHello(uint64_t incoming, uint64_t previous, bool active)
{
    if (!incoming || incoming < previous) return HelloAction::Ignore;
    if (incoming == previous) return active ? HelloAction::Refresh : HelloAction::Ignore;
    return HelloAction::Join;
}

constexpr uint8_t kTeamUnknown = 0xFF;

struct RosterEntry {
    uint8_t slot;
    uint8_t active;                 // 1 = occupied
    uint8_t team;                   // always kTeamUnknown: No Return has no teams, the byte keeps the packet layout
    char    name[kNetNameLen];
    char    look[kNetLookLen];
};
static_assert(sizeof(RosterEntry) == 67, "RosterEntry layout");

struct RosterPayload {
    uint64_t    sessionNonce;       // echo the recipient join ID on Welcome and Roster
    uint8_t     yourSlot;           // only meaningful in Welcome; kInvalidSlot otherwise
    uint8_t     count;              // entries used
    RosterEntry players[kMaxNetPlayers];
};
static_assert(sizeof(RosterPayload) == 10 + 67 * kMaxNetPlayers, "RosterPayload layout (grows with kMaxNetPlayers)");

struct RejectPayload {
    uint8_t  reason;                // NetRejectReason
    uint16_t hostVersion;
};
static_assert(sizeof(RejectPayload) == 3, "RejectPayload layout");

// Downed + revive: how the sender stands. In every State packet, so the newest counts and nothing is sent again, put in order or confirmed. All zero = not in an encounter
struct CoopDownState {
    uint8_t state;       // 0 not in an encounter, 1 up, 2 down, 3 dead
    uint8_t number;      // which down this is: +1 for every down, never 0 while down
    uint8_t secondsLeft; // for the name tag
    uint8_t shareLeft;   // left / whole, 0..255, for the ring
    uint8_t revives;     // the number of YOUR down I hold or have just finished, 0 = none
    uint8_t progress;    // 1..100 of that hold, 255 = finished
};
static_assert(sizeof(CoopDownState) == 6, "CoopDownState layout");

struct PlayerNetState {
    float posX, posY, posZ;
    float rotX, rotY, rotZ, rotW;
    uint8_t isAiming;
    uint8_t isCrouched;
    uint8_t isProne;
    uint8_t isSprinting;
    uint8_t isJumping;
    uint8_t isFiring;
    uint8_t isReloading;
    uint8_t inMelee;     // 0 no, 1 attacker, 2 defender, 3 defender in a struggle the partner can end
    uint8_t inDebugFly;
    uint8_t inBackpack;
    uint8_t healthPct;   // CoopHealthByte(health, get-object-health-percentage) -- was isMnk (never read)
    // Weapon-IK feather fade, 0..255 == 0..1. The engine's gate for two-handed weapon
    // grip IK: 0 while the weapon is stowed, ramps across draw/holster, 1 with it out.
    // Read off the local player's own arm controller (engine::GetWeaponIkFade) and
    // replayed onto the puppet as the weapon-ik-feather MASTER weight -- the puppet
    // cannot derive it itself (our replay replaces its anim-state layer walk wholesale,
    // so ND's own NPC emitter never runs and the IK is never applied).
    uint8_t weaponIk;
    uint8_t aimSideLeft;
    NetSid64 weaponId;
    NetSid64 meleeAction;
    uint32_t shotCount;
    float    health;
    float camPosX, camPosY, camPosZ;
    float camRotX, camRotY, camRotZ, camRotW;
    float    animSpine[20];
    uint8_t  flashlightOn;   // dc player-flashlight-on? (exe+AAD660); the copy gets 'spawn-flashlight / 'turn-on-flashlight
    CoopDownState down;
    uint16_t eventBytes;
    uint8_t  eventBuf[1024];
};
static_assert(offsetof(PlayerNetState, eventBuf) == 182, "PlayerNetState fixed-part layout");   // flashlightOn
static_assert(sizeof(PlayerNetState) == 1206, "PlayerNetState layout");

// the sender's health as 0..255 of ITS max (max differs per character / health upgrade, so .health alone
// cannot fill a bar). 0 = no health (dead); a living player never sends 0.
inline uint8_t CoopHealthByte(float health, float frac)
{
    if (!(health > 0.0f)) return 0;
    const float f = frac > 1.0f ? 1.0f : frac;
    const int b = f > 0.0f ? static_cast<int>(f * 255.0f + 0.5f) : 0;
    return static_cast<uint8_t>(b < 1 ? 1 : b);
}

// A number from the other PC the engine can calculate with. Finite alone is not enough: two huge ones overflow in its first
// blend, and a position that is not a number ends in its assert.
inline bool SaneNumber(float v) { return std::fabs(v) < 1.0e6f; }       // false for NaN

// The numbers of a partner's state go to the engine as positions and turns. A bad one becomes 0; the packet still counts,
// because it carries the acknowledgements.
inline void CleanNetState(PlayerNetState& st)
{
    const auto clean = [&st](size_t at, int count) {
        for (uint8_t* p = reinterpret_cast<uint8_t*>(&st) + at; count > 0; --count, p += sizeof(float)) {
            float f;
            memcpy(&f, p, sizeof f);
            if (!SaneNumber(f)) memset(p, 0, sizeof f);
        }
    };
    clean(offsetof(PlayerNetState, posX), 3 + 4);
    clean(offsetof(PlayerNetState, health), 1 + 3 + 4);              // health, camera
}

// A name from the other PC, for the screen and the log: always ended, no control characters, no text markup, only whole
// UTF-8 characters.
inline void CleanNetText(char* s, size_t cap)
{
    s[cap - 1] = 0;
    for (size_t i = 0; s[i]; ) {
        const uint8_t c = static_cast<uint8_t>(s[i]);
        size_t n = c < 0x80 ? 1 : c >= 0xC2 && c < 0xE0 ? 2 : c >= 0xE0 && c < 0xF0 ? 3 : c >= 0xF0 && c < 0xF5 ? 4 : 0;
        for (size_t k = 1; k < n; ++k) {
            if (!s[i + k]) { s[i] = 0; return; }                     // the sender's buffer cut the last character in half
            if ((static_cast<uint8_t>(s[i + k]) & 0xC0) != 0x80) n = 0;
        }
        if (n == 0) { s[i++] = '?'; continue; }
        if (c < 0x20 || c == 0x7F) s[i] = ' ';
        else if (c == '<') s[i] = '(';
        else if (c == '>') s[i] = ')';
        i += n;
    }
}

inline size_t NetStateWireSize(uint16_t eventBytes)
{
    return offsetof(PlayerNetState, eventBuf) + eventBytes;
}


constexpr int kMaxAnimCmdBytes = 4064; // keep the 20-byte join-scoped header and 11-byte prefix under 4096
struct AnimCmdPayload {
    uint32_t skelId; // sender's ArtItemSkeleton id (*(u32*)(skel+52))
    uint32_t sendMs;
    uint8_t  dictEpoch;
    uint16_t bits;
    uint8_t  data[kMaxAnimCmdBytes];
};
static_assert(offsetof(AnimCmdPayload, data) == 11, "AnimCmdPayload fixed-part layout");
static_assert(sizeof(AnimCmdPayload) == 4075, "AnimCmdPayload layout");

inline size_t NetAnimCmdWireSize(uint16_t bits)
{
    return offsetof(AnimCmdPayload, data) + ((static_cast<size_t>(bits) + 7u) / 8u);
}

constexpr size_t kPathMtuPayload = 1472;

// The numbers are the wire format: the gaps are retired events, never reuse or renumber them.
enum NetEventType : uint8_t {
    NEVT_OPEN_DOOR = 0,      // DoorOpenEvent
    NEVT_THROWPROJECTILE = 2,// ProjectileThrowEvent
    NEVT_FIRE_SHOT = 7,      // FireShotEvent
    NEVT_PING = 13,
    NEVT_COOP_ENEMY = 19,    // CoopEnemyEntry[n]     -- co-op: enemy health / death changes
    NEVT_COOP_WHERE,         // CoopWhereEvent        -- co-op: host -> partner, "this is where I am"
    NEVT_COOP_HURT,          // CoopHurtEvent         -- co-op: "your character got hit here", to its owner
    NEVT_COOP_ENEMY_FIRE,    // NetSid64              -- co-op: host -> partner, this enemy just fired
    NEVT_COOP_PICKUP,        // retired in 78 (was the name-based pickup vanish sync); kept so the numbering stays
    NEVT_COOP_TAKEN,         // retired in 78 (was its late-join list)
    NEVT_COOP_DOORS,         // CoopDoorList          -- co-op: host -> partner, doors opened so far (late join)
    NEVT_COOP_MUSIC,         // CoopMusicEvent        -- co-op: host -> partner, the music playlist playing here
    NEVT_COOP_VOX,           // CoopVoxEvent          -- co-op: host -> partner, this enemy says this line
    NEVT_COOP_HOST_DIED,     // CoopHostDiedEvent     -- co-op: host -> partner, the host died in this No Return encounter
    NEVT_COOP_ENEMY_WEAPON,  // CoopEnemyWeaponEvent  -- co-op: host -> partner, this enemy now holds this weapon
    NEVT_COOP_BACKPACK,      // CoopBackpackEvent     -- co-op: my backpack is off my back (take-off / on the ground / put-on)
    NEVT_COOP_SFX,           // CoopSfxList -- co-op : attached one-shot sounds (footsteps, foley, ...) to replay
    NEVT_COOP_WEAPON_MODS,   // CoopWeaponModsEvent -- co-op : weapon +0x848..+0x862 upgrade bytes for partner weapon visuals
    NEVT_COOP_ENEMY_HIT,     // CoopEnemyHitEvent -- co-op : client bullet hit-zone / knee-drop stagger metadata -> host
    NEVT_COOP_BUDDY,         // CoopBuddyEvent -- co-op : friendly AI companion state (No Return Ally cards)
    NEVT_COOP_FOOTSTEP,      // CoopFootstepEvent -- co-op : one footstep of the sender's character, engine arguments
    NEVT_COOP_ANIMSFX,       // CoopAnimSfxList -- co-op : animation sound layers (foley, weapon, hands, enemy steps)
    NEVT_COOP_HOLDOUT,       // CoopHoldoutEvent -- co-op : host -> partner, HOLDOUT counters of 'ss-defense-manager-1
    NEVT_COOP_LOOT,          // CoopLootList          -- co-op (78): host -> guest, SHARED LOOT layout (full list every 10 s, new pickups at once)
    NEVT_COOP_LOOT_LEFT,     // CoopLootLeftList      -- co-op (78): this host pickup was taken (amount 0) or has this much left
    NEVT_COOP_LOOT_BORN,     // CoopLootBorn          -- co-op (78): guest -> host, a pickup appeared at the guest's player (opened container)
    NEVT_COOP_LOOT_ROLL,     // CoopLootRoll          -- co-op (78): our kill's drop roll, for the partner's copy before its kill lands
    NEVT_COOP_BOSS_IGC,      // CoopBossIgcEvent -- co-op (79): either way, this boss cinematic reached its animation here
    NEVT_COOP_CAPTURE,       // CoopCaptureEvent -- co-op (79): either way, the sender's CAPTURE safe is open
    NEVT_COOP_WORKBENCH,     // CoopWorkbenchEvent -- co-op (79): I am at the hideout workbench (lamp, weapon on the table)
    NEVT_COOP_ENC_END,       // CoopEncEndEvent -- co-op (80): either way, the sender's encounter took its success path
    NEVT_COOP_ENEMY_STATUS,  // CoopEnemyStatusEvent -- co-op (80): an enemy's burning / stunned state from its AI owner
    NEVT_COOP_ENEMY_THROW,   // CoopEnemyThrowEvent -- co-op (80): the AI owner's enemy threw this (replayed on its copy)
    NEVT_COOP_FLAME,         // CoopFlameEvent -- co-op (80): my flamethrower fires / its flame balls fly
    NEVT_COOP_OBJSFX,        // CoopAnimSfxList -- co-op (80): object anim sound layers, npc = an anchor object both PCs have (bench / interactable)
    NEVT_COOP_HUNTED,        // CoopHuntedEvent -- co-op (81): host -> client, HUNTED seconds left of 'ss-survival-manager-1
    NEVT_COOP_AUDIOSTATE,    // CoopAudioStateEvent -- co-op (81): both ways, my music intensity level + "my AI spotted your copy" counter
    NEVT_COOP_WORLDOBJ,      // CoopWorldObjList -- co-op (81): either way, the clip / phase of an object the sender uses (drawer, safe, ...)
    NEVT_COOP_HOLSTER,       // CoopHolsterEvent -- co-op (81): the weapons on my body other than the one in hand
    NEVT_COOP_BUDDY_HURT,    // CoopBuddyHurtEvent -- co-op (82): either way, an enemy whose AI runs here hit my copy of YOUR companion
    NEVT_COOP_HOLDOUT_DMG,   // CoopHoldoutDmgEvent -- co-op (82): client -> host, HOLDOUT buddy HP its own manager took off (running total)
    NEVT_COOP_GORE,          // CoopGoreEvent -- co-op (82): either way, an enemy's gore pieces / limb state / corpse rest point
    NEVT_COOP_HAZARD,        // CoopHazardEvent -- co-op (82): either way, a tripwire / barrel went off here, or an ownerless projectile blast
    NEVT_COOP_HOLSTER_MODS,  // CoopHolsterModsEvent -- co-op (82): one holstered weapon's upgrade bytes + attachment mask
    NEVT_COOP_SLOWTIME,      // CoopSlowTimeEvent -- co-op (82): either way, my "slow time on headshot" modifier started / was extended
    NEVT_COOP_TIMELIMIT,     // CoopTimeLimitEvent -- co-op (82): host -> client, the "time limit" modifier timer
    NEVT_COOP_RUNDIGEST,     // CoopRunDigest -- co-op (82): either way every 2 s, what both runs must agree on
    NEVT_COOP_WAVECLOCK,     // CoopWaveClockEvent -- co-op (82): host -> client, the mode manager's wave countdown / pause / waves spawned
    NEVT_COOP_TRAPMINE,      // CoopTrapMineEvent -- co-op (83): either way, a player trap mine planted / set off on its proxy / went off / gone
    NEVT_COOP_BUDDY_FOE,     // CoopBuddyFoeEvent -- co-op (83): either way, an enemy fights the other side's character through its copy
    NEVT_COOP_PLAYER_NOISE,  // CoopPlayerNoiseEvent -- co-op (83): either way, my player's one-shot AI noises (land, evade, wade, melee, ...)
    NEVT_COOP_PAUSE,         // CoopPauseEvent -- co-op (83): either way, my game is paused (pause menu): hold yours too
    NEVT_COOP_NOISEMAKER,    // CoopNoisemakerEvent -- co-op (83): either way, my noisemaker-map card threw its bottle
    NEVT_COOP_SUPPLYDROP,    // CoopSupplyDropEvent -- co-op (84): host -> client, where the host's supply drop landed (its spawner)
    NEVT_COOP_FLAME_GROUND,  // CoopGroundFlameEvent -- co-op (84): either way, lasting ground flames my flamethrower left
    NEVT_COOP_GLASS,         // CoopGlassEvent -- co-op (84): either way, a breakable rigid body (window glass, ...) broke here
    NEVT_COOP_STARTSPOT,     // CoopStartSpotEvent -- co-op (84): host -> client, the player start spawner my mode manager picked
    NEVT_COOP_DOWNED,        // not used; the number stays so the ones after it keep theirs
    NEVT_COOP_REVIVE,        // not used, as above
    NEVT_COOP_WARNING,       // threat request or accepted warning
    NEVT_COOP_DOWNED_EXEC,   // not used, as above
    NEVT_COOP_SCORE,         // CoopScoreEvent -- co-op (93): either way, what my score script counted, or the result it scored with
};

struct CoopMusicEvent { NetSid64 playlist; };
// Protocol 79 : npc 0 = the sender's own player (its copy says the line), voice = the speaker's VoxController +0x660
// voice SID that picks the line's recording (exe+32B720 / exe+33B8D0); 0 for enemy lines.
struct CoopVoxEvent   { NetSid64 npc; NetSid64 line; NetSid64 voice; };
static_assert(sizeof(CoopVoxEvent) == 24, "CoopVoxEvent layout");
// Protocol 81 : both ways, on change + every 1 s. level0 / level1 = the sender's OWN AudioCombatLevel (exe+3549D90
// +0 / +4: 0, 1, 2 or 5) before any merge; each PC's music director then runs on max(own, partner). spotSeq +1 each time the
// sender's AI spotted spotSlot's copy (exe+6995C0 plays the spotted stinger only for player targets); spotSlot 0xFF = none yet.
struct CoopAudioStateEvent { uint16_t seq; uint8_t level0; uint8_t level1; uint8_t spotSeq; uint8_t spotSlot; };
static_assert(sizeof(CoopAudioStateEvent) == 6 && sizeof(CoopAudioStateEvent) <= 200, "CoopAudioStateEvent fits kMaxEventPayload");
// Protocol 66. Both lead with the encounter epoch (the EpochOk pattern of the other enemy events).
struct CoopHostDiedEvent    { uint32_t encEpoch; uint8_t abandoned; };   // why: 0 died, 1 Abandon Run, 2 the HOLDOUT companion died
struct CoopEnemyWeaponEvent { uint32_t encEpoch; NetSid64 npc; NetSid64 weapon; };   // weapon = npc-get-weapon symbol
static_assert(sizeof(CoopHostDiedEvent) == 5, "CoopHostDiedEvent layout");
static_assert(sizeof(CoopEnemyWeaponEvent) == 20, "CoopEnemyWeaponEvent layout");
// Protocol 78 : the host's HOLDOUT state-script ints (ss-prep-defense-manager on 'ss-defense-manager-1), on
// change and once a second. The client writes total/kills into its own manager and opens its spawn gate only while
// spawned is ahead of its own count. -1 = unreadable.
struct CoopHoldoutEvent {
    uint32_t encEpoch;
    int16_t  total;          // C75D966632533F17 kill quota
    int16_t  kills;          // 76853ADC01E9E854 ('npc-died count)
    int16_t  spawned;        // darray-count 88F409F4BF0F056A (wave npcs spawned this encounter)
    int16_t  alive;          // A7085959458F9F4A defense-enemies-alive
    uint8_t  flags;          // bit0 the host's success test holds (kills >= total && alive == 0), bit1 defense-wave-active?
    int16_t  buddyHp;        // 9F2164611C211F24 = the ONE shared buddy HP pool (the host's defend-buddy HP)
    uint16_t buddyAck;       // the client's CoopHoldoutDmgEvent.total already taken off buddyHp
    uint16_t revision;       // every snapshot, including heartbeats, ordered within encEpoch
};
static_assert(sizeof(CoopHoldoutEvent) == 19, "CoopHoldoutEvent layout");
// Protocol 79 : a No Return boss cinematic (state-script process `proc`) reached its animation on the sender.
// The receiver forces its own copy of that process from its trigger-wait state into `state` (force-state-change).
struct CoopBossIgcEvent { uint32_t encEpoch; NetSid64 proc; NetSid64 state; };
static_assert(sizeof(CoopBossIgcEvent) == 20, "CoopBossIgcEvent layout");
// protocol 79. CAPTURE (card mode 3) = state script ss-siege-manager on 'ss-siege-manager-1. Its safe-opened
// bool AC80B5F4D5CFF795 is set only by its --all-- handler of event F2786D6D970855DC (the local player's safe open), and
// siege-complete-success needs it on each PC. Sent when a flag changes. 94: only an opening by hand, and which safe the host has.
struct CoopCaptureEvent {
    uint32_t encEpoch;
    uint8_t  flags;          // bit0 the sender's safe was opened by hand, bits 1-3 the host's safe + 1 (0 = not known yet)
};
static_assert(sizeof(CoopCaptureEvent) == 5, "CoopCaptureEvent layout");
// protocol 80. The sender's 'ss-encounter-manager-1 left state 'encounter on its success path (encounter-success-
// continue / -reset, wait-for-post-flow-encounter-complete, or wait-for-post-flow-run-complete with bool 'encounter-success).
// Sent once per epoch by both PCs; only the client acts on the host's (enemysync TickEncEnd), the host only logs.
struct CoopEncEndEvent {
    uint32_t encEpoch;
    uint8_t  flags;          // bit0 success; bit1 (build 14) alone and seconds earlier: the fight is won, nobody can be hurt any more
};
static_assert(sizeof(CoopEncEndEvent) == 5, "CoopEncEndEvent layout");
// protocol 81. HUNTED (card mode 1) = state script ss-survival-manager on 'ss-survival-manager-1. Its int
// 19B824F707FA6DD5 holds the seconds left ('survival-max-time at 'survival-wave-active entry, -1 per wait(1)) and its HUD
// time follows it; each PC counts its own, so a pause or the barrier head start skews the two ends. Host -> client, on
// change and once a second; the client takes the host's value (enemysync TickHuntedClient, coop::HuntedFollowSecs).
struct CoopHuntedEvent {
    uint32_t encEpoch;
    int16_t  secsLeft;       // 19B824F707FA6DD5 (-1 unreadable)
    uint8_t  flags;          // bit0 the manager is in 'survival-wave-active
};
static_assert(sizeof(CoopHuntedEvent) == 7, "CoopHuntedEvent layout");
// protocol 82. Card modifier "slow time on headshot" = state script ss-modifier-slow-time-headshot on entity
// DEF781BEA8E799AE (modifier-definitions record +0x20). The local player's headshot sets float timer 01152F25995D42D3 (start-timer =
// set-float, game seconds) and bool 4E0F68C8352AE75C; while the bool is set its update block calls set-clock-multiplier/f every frame
// (a short-lived clock request, exe+423F00), so only the shooter's game slowed. Either way, on the sender's start / extend edge; the
// receiver writes the same timer + bool into its own modifier (enemysync OnSlowTime).
struct CoopSlowTimeEvent {
    uint32_t encEpoch;
    uint16_t seq;            // grows per sender; an older one arriving late is dropped
    float    secsLeft;       // timer 01152F25995D42D3
};
static_assert(sizeof(CoopSlowTimeEvent) == 10, "CoopSlowTimeEvent layout");
// protocol 82. Card modifier "time limit" = ss-modifier-time-limit on entity 944B30354F09499F: float timer
// 2D6F1E730C9054F2 runs during each ASSAULT wave (ss-assault-manager broadcasts 8F5CDCBDED23C107 start / BDF785F17518A782 pause)
// and kills the LOCAL player at 0. Each PC ends its waves itself, so the clocks drift. Host -> client, on change (4 Hz) + 1 s.
struct CoopTimeLimitEvent {
    uint32_t encEpoch;
    float    secsLeft;       // get-float 2D6F1E730C9054F2 (0 = not started)
};
static_assert(sizeof(CoopTimeLimitEvent) == 8, "CoopTimeLimitEvent layout");
// protocol 82. Run digest (h2 P2), both ways every 2 s from coop.cpp TickRunDigest. Each PC logs every field that
// differs; heals: PRNG category 0B49458E128C35A4 catch-up and the host's difficulty, both PCs in the Hideout.
struct CoopRunDigest {
    uint16_t seq;
    uint8_t  flags;          // bit0 run-active (RogueManager +0x80), bit1 in the Hideout, bit2 custom-run seed override [exe+416EA08], bit3 a companion on the card of `index`
    uint8_t  difficulty;     // get-difficulty
    int16_t  depth;          // svar encounter-depth (exe+1049410)
    int16_t  index;          // svar encounter-index
    uint32_t primarySeed;    // RogueManager +0x72CC
    uint64_t board;          // FNV over every card: +0x00..+0x1F, +0x30..+0x43, skulls (not the per-character buddy / manual)
    uint32_t trapSeed;       // PRNG category 0B49458E128C35A4 (tripwire-map placement, encounter picks): seed +0x24
    uint16_t trapDraws;      //   its draw counter +0x38
    uint64_t unused;         // was a hash of the other categories' draws: they differ all fight long
};
static_assert(sizeof(CoopRunDigest) == 34 && sizeof(CoopRunDigest) <= 200, "CoopRunDigest layout");
// protocol 93. One encounter result for both (coop/score-logic.hpp): n in the order of coop::score::kCounters.
struct CoopScoreEvent {
    uint32_t encEpoch;
    uint16_t seq;
    uint8_t  isResult;       // 1 = the numbers the sender's script scored with: score with the same
    uint8_t  stunned;        // entries of who
    float    seconds;
    int32_t  n[24];
    uint16_t who[32];        // the enemies counted as stunned: both PCs can count the same one
};
static_assert(sizeof(CoopScoreEvent) == 172, "CoopScoreEvent layout");
// protocol 80. From the PC running the enemy's AI, on each change of bits (coop::kCoopStatus*): burning
// (npc+0x2AE9 bit7) and stunned (npc-is-stunned?, with the hit controller's stun flags +0x890 and seconds left). seq grows
// per sender; the newest wins (events are not ordered). With kCoopStatusRequest it comes from the other PC instead: its
// copy caught fire or was stunned by its throw there, the owner does that to the real enemy; or he pulls it off the player it holds:
// then stunFlags = the row of the game's own rescue + 1, above its 8 bits the number of the last pose he saw (0 = the short pull), and stunLeft = how long he still steps in (protocol 98).
struct CoopEnemyStatusEvent {
    uint32_t encEpoch;
    NetSid64 npc;
    uint16_t seq;
    uint8_t  bits;
    uint32_t stunFlags;
    float    stunLeft;
};
static_assert(sizeof(CoopEnemyStatusEvent) == 23, "CoopEnemyStatusEvent layout");
// Protocol 67 : the sender's backpack while it is off the back (ProcessBackpack active), on each active edge and
// at 20 Hz while active (nothing while worn). pos / rot = the backpack's world locator; cmds = its own AnimCmd list in
// WIRE form (clip pointers as name ids, anim-tx.cpp EncodeBackpackList). Only the first cmdCount dwords go on the wire.
constexpr int kCoopBackpackCmds = 32;
struct CoopBackpackEvent {
    uint8_t  active;
    uint8_t  lookKind;      // 0 = backpack-ellie, 1 = backpack-abby; index into coop::backpack::kBackpackLooks (12 bag looks)
    uint8_t  cmdCount;      // 0..kCoopBackpackCmds
    uint8_t  reserved;
    uint16_t seq;           // +1 per update, including worn heartbeats
    uint16_t reserved2;     // keep command words aligned
    uint32_t bpSkelId;      // the backpack's skeleton id (its list only replays onto the same skeleton)
    NetSid64 meshSid;       // the sender's worn backpack sub-mesh (player-get-backpack-mesh)
    float    pos[3];
    float    rot[4];
    uint32_t cmds[kCoopBackpackCmds];
};
constexpr size_t kCoopBackpackHeader = offsetof(CoopBackpackEvent, cmds);
static_assert(kCoopBackpackHeader == 48, "CoopBackpackEvent header layout");
static_assert(sizeof(CoopBackpackEvent) == 176 && sizeof(CoopBackpackEvent) <= 200, "CoopBackpackEvent fits kMaxEventPayload");
inline size_t CoopBackpackWireSize(int cmdCount)
{
    const int n = cmdCount < 0 ? 0 : cmdCount > kCoopBackpackCmds ? kCoopBackpackCmds : cmdCount;
    return kCoopBackpackHeader + sizeof(uint32_t) * static_cast<size_t>(n);
}
// Protocol 70 : up to 8 attached one-shot sounds per event. npc == 0: the sender's own character (played on its
// copy here); else a host enemy's name (host -> partner only). joint == 0: play-sound-attached, else play-sound-at-joint.
// Only the first count items go on the wire. unk4 = the sender's SoundInitAttached 4th argument (4 on animation-
// effect sounds such as footsteps), replayed with the same value.
struct CoopSfxEntry { NetSid64 npc; NetSid64 sound; NetSid64 joint; uint8_t unk4; };
constexpr int kCoopSfxPerEvent = 7;
struct CoopSfxList { uint8_t count; CoopSfxEntry items[kCoopSfxPerEvent]; };
static_assert(sizeof(CoopSfxEntry) == 25, "CoopSfxEntry layout");
static_assert(offsetof(CoopSfxList, items) == 1 && sizeof(CoopSfxList) == 176, "CoopSfxList layout");
static_assert(sizeof(CoopSfxList) <= 255 && sizeof(CoopSfxList) <= 200, "CoopSfxList fits the u8 event size / kMaxEventPayload");
// Protocol 76 : one footstep as the engine's footstep player exe+1C30320 got it on the sender: the 0x48-byte surface
// descriptor (surface ids, the two blended sound ids, blend, additive sound / percentage: ids and floats only) and the
// 0x28-byte footstep description (joint id, volume / pitch floats, water depth), unk4 and the foot position relative to
// the sender's character root. The receiver runs the same function at its copy's feet with no owner, so the engine sets
// surface-blend / additive-percentage / water-depth itself (a bare play-sound-* replay sent none of them: silent).
struct CoopFootstepEvent {
    float   rel[4];          // foot - root (x, y, z), w as sent to the engine
    uint8_t unk4;
    uint8_t hasDesc;         // 0: the engine got desc == nullptr
    uint8_t surf[0x48];
    uint8_t desc[0x28];
};
static_assert(sizeof(CoopFootstepEvent) == 130 && sizeof(CoopFootstepEvent) <= 200, "CoopFootstepEvent fits kMaxEventPayload");
// Protocol 77 : animation sound layers as the engine's layer player exe+1C30650 got them on the sender (owner set):
// every anim "sound-effect", weapon / hand / head effect sound and each footstep layer of an enemy. The receiver runs the
// same function with no owner at (target root + rel), so the engine sends volume / pitch / surface-blend / water-depth.
// npc == 0: the sender's own character; else an enemy the sender's AI owns (host, or a client-owned one).
struct CoopAnimSfxEntry {
    NetSid64 npc;
    NetSid64 sound;
    float    rel[3];         // sound position - target root
    float    blend;          // < 0: no surface-blend message
    float    d[5];           // descriptor +0x10 volume, +0x14 pitch, +0x18, +0x1C, +0x20 water depth (FLT_MAX = unset)
    uint8_t  flags;          // the layer's last argument (4 = foot lift, 0x10 = tagged), clamped to 255
};
constexpr int kCoopAnimSfxPerEvent = 3;
struct CoopAnimSfxList { uint8_t count; CoopAnimSfxEntry items[kCoopAnimSfxPerEvent]; };
static_assert(sizeof(CoopAnimSfxEntry) == 53, "CoopAnimSfxEntry layout");
static_assert(offsetof(CoopAnimSfxList, items) == 1 && sizeof(CoopAnimSfxList) == 160 && sizeof(CoopAnimSfxList) <= 200, "CoopAnimSfxList fits kMaxEventPayload");
inline size_t CoopAnimSfxWireSize(int count)
{
    const int n = count < 0 ? 0 : count > kCoopAnimSfxPerEvent ? kCoopAnimSfxPerEvent : count;
    return 1 + sizeof(CoopAnimSfxEntry) * static_cast<size_t>(n);
}
inline size_t CoopSfxListWireSize(int count)
{
    const int n = count < 0 ? 0 : count > kCoopSfxPerEvent ? kCoopSfxPerEvent : count;
    return 1 + sizeof(CoopSfxEntry) * static_cast<size_t>(n);
}

// SHARED LOOT (78, coop/lootsync). The host's live ItemPickups are the layout, each keyed by its host
// process id. Every loot event leads with the encounter epoch.
struct CoopLootEntry {
    uint32_t key;        // host ItemPickup process id (proc+0x94)
    NetSid64 item;       // item-pickup-get-item-id
    int32_t  amount;     // item-pickup-get-amount
    float    pos[3];
    float    rot[4];     // quaternion x, y, z, w
};
constexpr int kCoopLootPerEvent = 4;
constexpr uint8_t kLootListFirst = 1, kLootListLast = 2;   // chunks of one full list (flags 0 = new pickups only)
constexpr uint8_t kLootListFull = 4;                        // on EVERY chunk of a full list (coop/lootlist.hpp)
struct CoopLootList {
    uint32_t epoch;
    uint8_t  count;
    uint8_t  flags;
    uint16_t seq;        // full-list number
    CoopLootEntry items[kCoopLootPerEvent];
};
struct CoopLootLeft { uint32_t key; int32_t amount; };      // amount 0 = taken / gone, > 0 = what is left
constexpr int kCoopLootLeftPerEvent = 16;
struct CoopLootLeftList { uint32_t epoch; uint8_t count; CoopLootLeft items[kCoopLootLeftPerEvent]; };
struct CoopLootBorn { uint32_t epoch; CoopLootEntry e; };   // e.key = the guest's own process id (log only)
struct CoopLootRoll { uint32_t epoch; NetSid64 npc; uint8_t roll[24]; };   // Npc +0x76A8..+0x76BF (item, art group, amount)
static_assert(sizeof(CoopLootEntry) == 44 && sizeof(CoopLootList) == 184, "CoopLootList fits kMaxEventPayload");
static_assert(sizeof(CoopLootLeftList) == 133 && sizeof(CoopLootBorn) == 48 && sizeof(CoopLootRoll) == 36, "loot event layouts");

// Damage the partner's puppet took on this machine (an enemy shot it, mostly). The puppet itself
// takes none -- the amount is sent to the player it stands for, who takes it for real.
struct CoopHurtEvent {
    uint32_t encEpoch;
    float    amount;
    NetSid64 attacker;   // the enemy that hit the puppet (0 = unknown)
    NetSid64 weapon;     // enemy's attack weapon SID (0 = unknown -> pistol-beretta)
    uint8_t  attackKind; // 0 = bullet, 1 = melee, 0xFF = unknown
};
static_assert(sizeof(CoopHurtEvent) == 25, "CoopHurtEvent layout");

// weapon upgrade levels (+0x848..+0x862, 27 bytes) + active attachment bundle bitmask
// (uint64_t from Weapon::GetAttachmentMaskPtr exe+1163890 -> written to copy Weapon +0x878).
// Sent event-driven on weapon swap or workbench upgrade change so scopes/silencers/mods match.
constexpr size_t kCoopWeaponModBytes = 27;
struct CoopWeaponModsEvent {
    NetSid64 weaponId;
    uint64_t attachMask;
    uint8_t  mods[kCoopWeaponModBytes];
    NetSid64 look;       // protocol 84. The weapon process's look (+0x550, Weapon init exe+1164A00) = the sender's gun skin
};
static_assert(sizeof(CoopWeaponModsEvent) == 51, "CoopWeaponModsEvent layout");   // look

// protocol 79. The sender at its hideout workbench (ss-workbench on 't2r-hub-theater-workbench-1 /
// 't2r-hub-aquarium-workbench-1), on each change and at 20 Hz while active. weapon = the bench's symbol CB6967E7FD33222B
// (the weapon on the table); pos / rot = its "workbench-<art>" weapon process's world locator (+0x130 / +0x140), only
// while that weapon is out (a hidden one waits 5 m under the bench); mods / attachMask as CoopWeaponModsEvent.
// protocol 80. pos / rot (and partsPos / partsRot) are WORLD locators now (get-object-locator; +0x130 is local
// to the bench binding). How the gun and the parts move comes as CoopGunPose. parts* = the bench's parts object (ddict
// C2894D057DC747AF): look, world locator and which sub-meshes 0..31 are shown (the per-upgrade reveals are set-mesh-visible calls on it).
enum : uint8_t { kWbActive = 1, kWbLights = 2, kWbWeaponPose = 4, kWbMods = 8, kWbParts = 16 };
struct CoopWorkbenchEvent {
    uint8_t  flags;          // kWb*
    NetSid64 bench;          // the sender's bench process name
    NetSid64 weapon;         // 0 = none known
    float    pos[3];
    float    rot[4];
    uint64_t attachMask;
    uint8_t  mods[kCoopWeaponModBytes];
    NetSid64 partsLook;      // get-object-look of the parts object (kWbParts)
    float    partsPos[3];
    float    partsRot[4];
    uint32_t partsMeshMask;  // bit i = sub-mesh i shown
    uint8_t  partsMeshCount; // its sub-mesh count: the mask is applied only on the same count, <= 32
    NetSid64 look;           // protocol 84. The table weapon's look (+0x550) = the sender's gun skin (with kWbMods)
    uint16_t seq;            // orders the whole snapshot, including exits
};
static_assert(sizeof(CoopWorkbenchEvent) == 131 && sizeof(CoopWorkbenchEvent) <= 200, "CoopWorkbenchEvent fits kMaxEventPayload");
// protocol 80. An enemy whose AI runs on the sender threw something: EmitThrownProjectile exe+11B6ED0 (molotov /
// bottle / brick from the hand exe+57F0B0, bloater sac exe+5A1DF4) or EmitProjectileGrenade exe+11AC770 (grenade release
// exe+48DCE2, held grenade dropped on death exe+488E9C). kind = the projectile process type, item = the item SID; from =
// spawn point, to = target, vel = launch velocity, exactly as the engine got them. The receiver throws the same item from its
// copy of that enemy with ThrowProjectileCore exe+654CD0 (owner = the copy) and then sets vel (exe+11C7070 / exe+11C8B00).
constexpr NetSid64 kProjKindThrowable = 0xED417F0EC4A41B7Eull;   // ProjectileThrowable
constexpr NetSid64 kProjKindGrenade   = 0x496DDFD2391982C0ull;   // ProjectileGrenade (ThrowProjectileCore -> EmitProjectileGrenade)
constexpr NetSid64 kProjKindPustule   = 0x113001CE0FB65256ull;   // ProjectileInfectedPustule (bloater sac)
// protocol 81. Infected acid bursts ride NEVT_COOP_ENEMY_THROW with kind = the engine's own Infected event SID,
// handled by Infected_HandleEvent exe+59C390: 058D.. -> Infected_ExplodeAttack exe+5A0F20(inf, out, zero offset, remote 1)
// (shambler spore burst), 8ED6.. -> Infected_ExplodeDeath exe+5A12B0(inf, out, remote 1) (death cloud). item / from / to / vel = 0.
constexpr NetSid64 kInfBurstAttack    = 0x058D625242FB954Eull;
constexpr NetSid64 kInfBurstDeath     = 0x8ED6ECCD2ECDE950ull;
struct CoopEnemyThrowEvent {
    uint32_t encEpoch;
    NetSid64 npc;
    NetSid64 item;
    NetSid64 kind;
    float    from[3];
    float    to[3];
    float    vel[3];
};
static_assert(sizeof(CoopEnemyThrowEvent) == 64 && sizeof(CoopEnemyThrowEvent) <= 200, "CoopEnemyThrowEvent fits kMaxEventPayload");
inline bool CoopEnemyThrowKindOk(NetSid64 kind)
{
    return kind == kProjKindThrowable || kind == kProjKindGrenade || kind == kProjKindPustule
        || kind == kInfBurstAttack || kind == kInfBurstDeath;
}
// a throw worth sending / replaying: a known process type, a finite spawn point and velocity (EmitThrownProjectile
// int3s on a non-finite velocity at its entry). A non-finite or far target (the death drop passes FLT_MAX) becomes
// from + vel * 0.5 s, so the ballistic solver exe+119C990 in ThrowProjectileCore only ever sees finite points.
inline bool CoopEnemyThrowSanitize(CoopEnemyThrowEvent& e)
{
    if (!CoopEnemyThrowKindOk(e.kind)) return false;
    float v2 = 0.0f, d2 = 0.0f;
    bool farTo = false;
    for (int k = 0; k < 3; ++k) {
        if (!std::isfinite(e.from[k]) || !std::isfinite(e.vel[k]) || std::fabs(e.from[k]) > 1.0e5f) return false;
        v2 += e.vel[k] * e.vel[k];
        const float d = e.to[k] - e.from[k];
        if (!std::isfinite(d)) farTo = true; else d2 += d * d;
    }
    if (v2 > 100.0f * 100.0f) return false;
    if (farTo || d2 > 200.0f * 200.0f)
        for (int k = 0; k < 3; ++k) e.to[k] = e.from[k] + e.vel[k] * 0.5f;
    return true;
}

// protocol 80. The sender's flamethrower (ProcessWeaponFlamethrower): firing = weapon +0xD30 != 0 (continuous
// fire start time, 0 = stopped); balls = its FlameBalls (weapon +0xD28: +0 array, +8 live count, stride 0x90: +0x00 pos,
// +0x10 vel, +0x48 serial). Sent at 20 Hz while it fires or balls fly, plus one stop event. Only balls born since the last
// event travel (every 2nd serial); alive bit i = ball (newest - i) still flies on the sender (a wall hit ends one early).
// Damage stays on the sender: flame balls are the weapon's only damage and the receiver only draws them.
enum : uint8_t { kFlameFiring = 1 };
constexpr int kCoopFlameMaxBalls = 12;
struct CoopFlameBall {
    uint8_t id;              // the ball's serial (FlameBalls +0x48), low 8 bits
    int16_t pos[3];          // cm from CoopFlameEvent.origin
    int8_t  vel[3];          // m/s (the sender's balls fly at ~50)
};
struct CoopFlameEvent {
    uint8_t  flags;          // kFlame*
    uint8_t  seq;            // +1 per event: the event channel may hand a resent one over late
    uint8_t  count;          // balls[] used
    uint8_t  newest;         // id of the sender's newest live ball
    uint32_t alive;          // bit i: ball (newest - i) is alive on the sender
    float    origin[3];
    CoopFlameBall balls[kCoopFlameMaxBalls];
};
static_assert(sizeof(CoopFlameBall) == 10 && sizeof(CoopFlameEvent) == 140 && sizeof(CoopFlameEvent) <= 200, "CoopFlameEvent fits kMaxEventPayload");
// protocol 84. A ball entry with vel {0,0,0} = that ball hit the world on the sender (only the FlameBalls world hit
// exe+114F830 zeroes a ball's velocity; they fly at ~50 m/s): pos = where it stopped. Sent once more for a ball sent before.
inline bool CoopFlameBallStopped(const CoopFlameBall& b) { return b.vel[0] == 0 && b.vel[1] == 0 && b.vel[2] == 0; }
// Protocol 81 : the sender's holstered weapons (player weapon set exe+DAA1A0: a live process, not the one in hand,
// on a holster point, a sub-mesh shown) with its inventory holster slot ([player+0x2EC8] vt+0x60). On change, again every 5 s.
constexpr int kCoopHolsterMax = 8;
// only the holster points of kMountPoints, never an arbitrary network-supplied attach SID.
// Relative to the named mount, in millimetres and the same quaternion codec as the body pose.
struct CoopBackMount {
    uint32_t rotation;
    int16_t mm[3];
    uint8_t point, reserved;
};
static_assert(sizeof(CoopBackMount) == 12);
struct CoopHolsterEvent {
    uint8_t  seq;                       // +1 per update: a late resent one (older) is dropped
    uint8_t  count;                     // 0..kCoopHolsterMax
    uint8_t  slot[kCoopHolsterMax];     // Weapon_GetHolsterFor slot (exe+1161F20 4th argument)
    uint8_t  legStrap;                  // the leg holster on the sender's body: 0 = not known (was padding), 1 = hidden, 2 = shown
    uint8_t  pad[5];
    NetSid64 weapon[kCoopHolsterMax];
    CoopBackMount mount[kCoopHolsterMax];
};
static_assert(offsetof(CoopHolsterEvent, weapon) == 16 && sizeof(CoopHolsterEvent) == 176 && sizeof(CoopHolsterEvent) <= 200, "CoopHolsterEvent fits kMaxEventPayload");
// protocol 82. One weapon of the sender's holster list: its upgrade bytes (+0x848..+0x862) and attachment mask, read
// from that weapon process like CoopWeaponModsEvent. Sent when a weapon first shows in the list or its bytes change.
struct CoopHolsterModsEvent {
    uint16_t seq;                       // +1 per event: a late resent one (older) for the same weapon is dropped
    NetSid64 weaponId;
    uint64_t attachMask;
    uint8_t  mods[kCoopWeaponModBytes];
    NetSid64 look;                      // protocol 84. That weapon process's look (+0x550) = the sender's gun skin
};
static_assert(offsetof(CoopHolsterModsEvent, mods) == 18 && sizeof(CoopHolsterModsEvent) == 53 && sizeof(CoopHolsterModsEvent) <= 200, "CoopHolsterModsEvent fits kMaxEventPayload");
// protocol 82. An enemy's gore from EITHER PC (gore lands where the shot hit, not where the AI runs): the piece SIDs of
// character+0x1A40 (14 areas {u16 mask, u16 level} + 16 piece SIDs at +0x1A78) the other PC may lack, the Infected limb state
// (npc+0x4B40, 1 = legless) and, once per corpse from the AI owner, its ragdoll body 0 rest point. Wire = offsetof(piece) + 8 * count.
constexpr int kCoopGoreMaxPieces = 16;
constexpr uint8_t kCoopGoreRest = 0x01;   // flags: rest[] is valid
constexpr uint8_t kCoopGorePlayer = 0x02; // flags: the sender's own player died with this gore: npc unused, applied to its copy
constexpr int kCoopGoreArmorShift = 2, kCoopGoreArmorMax = 6;   // flags bits 2..7: helmet / armour piece i came off on the sender
struct CoopGoreEvent {
    uint32_t encEpoch;
    NetSid64 npc;
    uint8_t  limb;           // npc+0x4B40 (Infected only, else 0)
    uint8_t  flags;          // kCoopGoreRest
    uint8_t  count;          // piece[] used
    uint8_t  level[14];      // the sender's area levels (log only; 3 = severed)
    float    rest[3];        // ragdoll body 0 (exe+1C0CE30) when kCoopGoreRest
    uint16_t severe;         // bit i = piece[i] was severed (an area at level 3) on the sender
    NetSid64 piece[kCoopGoreMaxPieces];
};
static_assert(offsetof(CoopGoreEvent, piece) == 43 && sizeof(CoopGoreEvent) == 171 && sizeof(CoopGoreEvent) <= 200, "CoopGoreEvent fits kMaxEventPayload");
inline size_t CoopGoreWireSize(int count)
{
    const int n = count < 0 ? 0 : count > kCoopGoreMaxPieces ? kCoopGoreMaxPieces : count;
    return offsetof(CoopGoreEvent, piece) + sizeof(NetSid64) * static_cast<size_t>(n);
}
inline size_t CoopFlameWireSize(int count)
{
    const int n = count < 0 ? 0 : count > kCoopFlameMaxBalls ? kCoopFlameMaxBalls : count;
    return offsetof(CoopFlameEvent, balls) + sizeof(CoopFlameBall) * static_cast<size_t>(n);
}
inline bool CoopFlameBallAlive(uint8_t newest, uint32_t alive, uint8_t id)
{
    const uint8_t age = static_cast<uint8_t>(newest - id);
    return age < 32 && ((alive >> age) & 1u) != 0;
}
inline int16_t CoopFlameCm(float meters)
{
    const float cm = meters * 100.0f;
    if (std::isnan(cm)) return 0;
    return static_cast<int16_t>(cm > 32767.0f ? 32767.0f : cm < -32767.0f ? -32767.0f : cm);
}
inline int8_t CoopFlameMps(float v)
{
    if (std::isnan(v)) return 0;
    return static_cast<int8_t>(v > 127.0f ? 127.0f : v < -127.0f ? -127.0f : v);
}

// real bullet impact location & AttackInfo hit-zone metadata captured in hk_CoopBulletHit
// on the client so knee shots / limb staggers / headshots reproduce the same reaction on the host.
constexpr uint8_t kCoopHitRecord = 0x01, kCoopHitPellets = 0x02;   // CoopEnemyHitEvent.hitFlags
struct CoopEnemyHitEvent {
    NetSid64 npc;            // enemy entity name hash
    NetSid64 weapon;         // client's actual weapon SID
    float    damage;         // actual bullet damage (for knee-drop / stagger thresholds)
    float    relPos[3];      // impact position relative to enemy root (clamped to +/-3 m)
    float    hitDir[3];      // impact normal / shot direction (AttackInfo +0x130)
    uint64_t hitPart;        // AttackInfo +0x8D0
    uint64_t entry40;        // AttackInfo +0x150
    uint16_t hitJointIdx;    // AttackInfo +0x930
    uint8_t  hasHitJoint;    // AttackInfo +0x932
    uint8_t  hitFlags9B4;    // AttackInfo +0x9B4 (headshot / limb / stagger flags)
    uint8_t  hitFlags9B5;    // AttackInfo +0x9B5
    uint8_t  hitFlags;       // kCoopHitRecord: the hit record at +0x110 is valid (+0x44 > 0); kCoopHitPellets: shotgun (+0x9A0 == 3)
};
static_assert(sizeof(CoopEnemyHitEvent) == 66, "CoopEnemyHitEvent layout");

// No Return friendly AI companion (Dina, Yara, Jesse, Joel, Tommy, Manny, Mel, Lev) state.
// Sent bidirectionally so both players see each other's companion via c-lev-1 + Look2 + 30 Hz CoopCombatPose,
// and know when an enemy is grappling the partner's companion (disables conflicting paired melee).
struct CoopBuddyEvent {
    NetSid64 buddySid;       // 0 = no living companion
    NetSid64 lookSid;        // companion's Look2 SID (get-object-look / obj+0x180)
    NetSid64 weaponSid;      // companion's weapon SID (npc-get-weapon)
    uint8_t  flags;          // bit0=alive, bit1=weaponInHand, bit2=hasMeleeWeapon, bit3=inPairedMelee
};
static_assert(sizeof(CoopBuddyEvent) == 25, "CoopBuddyEvent layout");
// an enemy whose AI runs on the sender hit the sender's copy of the receiver's companion (health hook on the
// copy). The receiver lands it on its real companion through the engine attack path, credited to its own copy of that enemy.
struct CoopBuddyHurtEvent {
    uint32_t encEpoch;
    NetSid64 attacker;       // the enemy (same name on both PCs)
    NetSid64 weapon;         // AttackInfo +0x20 (0 = unknown -> pistol-beretta)
    float    damage;         // the amount the copy's health component was asked to take
    uint8_t  attackKind;     // AttackInfo +0x18: 0 bullet, 1 melee, 2 explosion, 3 gas, 4 fire
};
static_assert(sizeof(CoopBuddyHurtEvent) == 25, "CoopBuddyHurtEvent layout");
// client -> host, the HP points the client's own HOLDOUT manager took off its own defended buddy this
// encounter (running total, so a late / repeated event adds nothing); the host takes the new part off the shared pool.
struct CoopHoldoutDmgEvent { uint32_t encEpoch; uint16_t total; };
static_assert(sizeof(CoopHoldoutDmgEvent) == 6, "CoopHoldoutDmgEvent layout");

// Where the host is, every 2 s while a partner is connected: the partner is "placed" once both are in the same encounter.
struct CoopWhereEvent {
    NetSid64 node;           // task's parent node, e.g. SID("find-nora")
    NetSid64 task;           // task name,          e.g. SID("nor-scar-forest-combat")
    float    pos[3], rot[4]; // these and life: not used any more, always 0 (the packet keeps its size)
    uint32_t life;
    uint8_t  difficulty;     // the host's get-difficulty; the partner plays on the same one
    uint8_t  flags;          // kCoopWhereFriendlyFire: the host's friendly-fire setting, for both
};
static_assert(sizeof(CoopWhereEvent) == 50, "CoopWhereEvent layout");
constexpr uint8_t kMaxDifficulty = 5;   // the game's own set-difficulty stores any number unchecked
constexpr uint8_t kCoopWhereFriendlyFire = 0x01;

// Co-op enemy sync. Both machines run the same chapter, so level enemies carry the same
// entity name (spawner hash) on both. Each side reports its enemies' health drops and deaths;
// each peer sums fresh damage from the other side and applies explicit deaths.
struct CoopEnemyEntry {
    NetSid64 npc;            // entity name hash, e.g. SID("npc-glt-combat-forest-5")
    float    health;
    uint8_t  dead;
    float    damageTotal;    // cumulative local HP loss, excluding mirrored reactions, per enemy and epoch
};
static_assert(sizeof(CoopEnemyEntry) == 17, "CoopEnemyEntry layout");
constexpr int kCoopEnemyPerEvent = 11;      // 4-byte epoch + 11 * 17 = 191 B

// Host-authoritative enemy positions (unreliable, newest wins, ~15 Hz). The partner turns each
// listed enemy into a follower: its own AI is switched off and it moves to these positions.
struct CoopEnemyState {
    NetSid64 npc;            // entity name hash
    float    pos[3];
    float    yaw;            // radians around +Y
    uint8_t  flags;          // bit0 = dead on the host, bit1 = weapon in hand, bit2-4 = alert level on partner, bit5 = stunned, bit6 = client-owned AI, bit7 = has melee weapon
};
static_assert(sizeof(CoopEnemyState) == 25, "CoopEnemyState layout");
constexpr int kMaxCoopEnemyStates = 48;     // 2 + 48 * 25 = 1202 B
struct CoopEnemiesPayload {
    uint16_t       count;
    CoopEnemyState enemies[kMaxCoopEnemyStates];
};

// Every enemy alive on the host, sent with NEVT_COOP_WHERE every 2 s. A partner that joined
// late (or walked into a trigger the host has not) reconciles against it: enemies the host
// does not have are removed, enemies only the host has are spawned from the same-named spawner.
// Co-op: the animation of an enemy reacting to a melee hit we landed, for ~2 s after the hit,
// so the partner's copy plays the same reaction (whatever weapon / move caused it). The list
// is the anim codec's RAW form (no shared dictionary); spine = spinea..neck local quats.
struct CoopEnemyAnimPayload {
    NetSid64 npc;
    uint32_t seq;            // per stream, for the receiver's anim sequence gate
    uint32_t skelId;         // the enemy's rig; the receiver's copy must match
    uint32_t sendMs;
    float    spine[20];
    float    pos[3];         // the enemy's placement on the sender (a finisher moves it next to the attacker)
    float    rot[4];
    uint16_t bits;
    uint8_t  data[kMaxAnimCmdBytes];
};
constexpr size_t kCoopEnemyAnimHeader = offsetof(CoopEnemyAnimPayload, data);
constexpr size_t kCoopEnemyAnimMaxWire = 3900;   // session buffers hold 4 KB

// Pose streaming (executions): the sender's finished joint rotations (post-anim local quats, as
// int16 x 4) plus the root joint's translation; the receiver writes them onto the sender's copy.
constexpr int kCoopPoseJoints = 160;
// Pose joint rotations on the wire (protocol 63): "smallest three" -- the largest component is
// dropped (rebuilt from unit length, made positive: q and -q are the same rotation), the other
// three go as 10 bits each in [-1/sqrt2, 1/sqrt2], plus its 2-bit index. 4 bytes a joint instead
// of 8, ~0.1 deg; the receivers' interpolation already picks the near hemisphere per joint.
inline uint32_t PackPoseQuat(const float* in)
{
    float q[4] = { in[0], in[1], in[2], in[3] };
    float len2 = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
    if (!(len2 > 1.0e-8f) || !std::isfinite(len2)) { q[0] = q[1] = q[2] = 0.0f; q[3] = 1.0f; len2 = 1.0f; }
    const float inv = 1.0f / std::sqrt(len2);
    int big = 0;
    for (int i = 0; i < 4; ++i) { q[i] *= inv; if (std::fabs(q[i]) > std::fabs(q[big])) big = i; }
    const float sgn = q[big] < 0.0f ? -1.0f : 1.0f;
    uint32_t out = static_cast<uint32_t>(big) << 30;
    int shift = 20;
    for (int i = 0; i < 4; ++i) {
        if (i == big) continue;
        float v = q[i] * sgn * 1.41421356f;                       // -> [-1, 1]
        v = v < -1.0f ? -1.0f : (v > 1.0f ? 1.0f : v);
        out |= static_cast<uint32_t>(std::lround((v * 0.5f + 0.5f) * 1023.0f)) << shift;
        shift -= 10;
    }
    return out;
}
inline void UnpackPoseQuat(uint32_t p, float* q)
{
    const int big = static_cast<int>(p >> 30);
    int shift = 20;
    float sum = 0.0f;
    for (int i = 0; i < 4; ++i) {
        if (i == big) continue;
        const float v = ((static_cast<float>((p >> shift) & 1023u) / 1023.0f) * 2.0f - 1.0f) * 0.70710678f;
        q[i] = v; sum += v * v;
        shift -= 10;
    }
    q[big] = std::sqrt(sum < 1.0f ? 1.0f - sum : 0.0f);
    const float len = std::sqrt(sum + q[big] * q[big]);
    if (len > 1.0e-6f) for (int i = 0; i < 4; ++i) q[i] /= len;
}

// Protocol 65: poses are joint-NAME mapped. CoopPoseMap says which joint each q[i] belongs to
// (FNV-1a 64 of the joint name, so rigs with different joint orders / counts still line up); the
// receiver builds its own joint-name map onto the puppet. One datagram, sent on connect, when the
// sender's skeleton changes, and about once a second while a pose stream runs.
struct CoopPoseMapPayload {
    uint32_t skelId;               // the sender's skeleton; CoopPose.skelId must match it
    uint16_t count;                // entries used in jointSids (<= kCoopPoseJoints)
    uint16_t t0Pos;                // which entry carries t0 (the pelvis / root translation), < count
    float    bindRootY;            // protocol 66: the sender rig's bind-pose joint-0 height (0 = unknown)
    NetSid64 jointSids[kCoopPoseJoints];
};
constexpr size_t kCoopPoseMapHeader = offsetof(CoopPoseMapPayload, jointSids);
inline size_t CoopPoseMapWireSize(int count) { return kCoopPoseMapHeader + sizeof(NetSid64) * static_cast<size_t>(count); }

constexpr uint8_t kCoopPoseFlagExecution = 0x01;   // the sender is in an execution / grab (a raw pose is then fresh for 250 ms only)
constexpr uint8_t kCoopPoseFlagMapped = 0x02;      // q[i] is the joint named by the CoopPoseMap entry i (else joints 0..count-1)

struct CoopPosePayload {
    uint32_t seq;
    uint32_t skelId;         // the sender's skeleton (matches a CoopPoseMap)
    uint16_t count;          // joints in q (up to kCoopPoseJoints)
    uint8_t  flags;          // kCoopPoseFlag*
    uint8_t  pad;
    float    t0[3];          // the t0Pos joint's translation (pelvis)
    uint32_t sendMs;         // the sender's clock (NetFrameClockMs): the receiver's playout clock runs on it
    float    rootPos[3];     // the sender's root (player locator) when this pose went out
    uint32_t rootRot;        // its rotation, PackPoseQuat
    uint32_t q[kCoopPoseJoints];   // PackPoseQuat (protocol 63)
};

// The victim of the sender's execution / stealth grab: its finished pose and where it is, so the
// receiver's copy of that enemy moves with the attacker instead of dropping dead at the start.
// Protocol 98: a grab may carry downed::anim::kSaveWords words more behind q[count]: the rescue the partner can start (downed-anims.hpp).
struct CoopVictimPosePayload {
    uint32_t encEpoch;
    NetSid64 npc;
    uint32_t seq;
    float    pos[3];
    float    rot[4];
    uint16_t count;
    uint16_t pad;            // combat pose: low 16 bits of the sender's NetAnimClockMs; victim pose: bit 0 = a death / execution
    float    t0[3];
    uint32_t q[kCoopPoseJoints];   // PackPoseQuat (protocol 63)
};
static_assert(sizeof(NetPacketHeader)+sizeof(CoopVictimPosePayload)<=kPathMtuPayload);
static_assert(sizeof(CoopPoseMapPayload) == 12 + sizeof(NetSid64) * kCoopPoseJoints, "CoopPoseMapPayload layout");
static_assert(offsetof(CoopPoseMapPayload, bindRootY) == 8 && kCoopPoseMapHeader == 12, "CoopPoseMap header: bindRootY rides in it");
static_assert(sizeof(CoopPosePayload) == 44 + sizeof(uint32_t) * kCoopPoseJoints, "CoopPosePayload layout");   // 24 -> 44
static_assert(sizeof(NetPacketHeader) + sizeof(CoopPoseMapPayload) == 1312, "CoopPoseMap datagram: 20 + 12 + 160 * 8");
static_assert(sizeof(NetPacketHeader) + sizeof(CoopPoseMapPayload) <= kPathMtuPayload, "CoopPoseMap must fit one datagram");
static_assert(sizeof(NetPacketHeader) + sizeof(CoopPosePayload) <= kPathMtuPayload, "CoopPose must fit one datagram");

// Protocol 68 : the sender's backpack local joint pose while it is off, one packet per anim segment, sent with each
// NEVT_COOP_BACKPACK update. The receiver's prop takes it only on frames where the AnimCmd list was declined (its clips are
// not resident there). Only the first count entries of q go on the wire.
// Protocol 69 : up to 240 joints (Ellie's bag has 238, Abby's 182); CoopPose keeps kCoopPoseJoints = 160.
constexpr int kBpPoseSegs = 2;
constexpr int kBpPoseJoints = 240;
struct CoopBackpackPosePayload {
    uint32_t bpSkelId;       // the sender's backpack skeleton (only a prop of the same skeleton takes the pose)
    uint32_t sendMs;
    uint16_t seq;
    uint8_t  seg;            // anim segment, < kBpPoseSegs
    uint8_t  count;          // joints in q, 1..kBpPoseJoints
    float    t0[3];          // the segment's first joint's local translation
    uint32_t q[kBpPoseJoints];     // PackPoseQuat, the segment's local joints 0..count-1
};
static_assert(offsetof(CoopBackpackPosePayload, q) == 24 && sizeof(CoopBackpackPosePayload) == 24 + 4 * kBpPoseJoints, "CoopBackpackPosePayload layout");
static_assert(sizeof(CoopBackpackPosePayload) == 984, "CoopBackpackPosePayload is 984 B at 240 joints");
static_assert(kBpPoseJoints <= 255, "CoopBackpackPosePayload.count is a uint8_t");
static_assert(sizeof(NetPacketHeader) + sizeof(CoopBackpackPosePayload) <= kPathMtuPayload, "CoopBackpackPose must fit one datagram");

// Protocol 93: the joints of a gun that stand away from its rest pose (net/anim/gun-pose.hpp). Only the first count of j go on the wire.
constexpr int kGunKinds  = 3;    // 0 the gun in the hand, 1 the gun on the workbench, 2 the loose parts beside it
constexpr int kGunJoints = 48;   // the game's own clips move at most 37 at once; a bow moves up to 53 and is left out
struct CoopGunJoint {
    uint8_t  joint;
    uint8_t  scale;          // x 32: the clips use 0, 1, 2 and 4
    int16_t  t[3];           // half millimetres, up to 16 m: parts nobody should see are parked that far away
    uint32_t q;              // PackPoseQuat
};
struct CoopGunPosePayload {
    uint32_t sendMs;         // the time of the body pose sent with it
    uint64_t id;             // weapon id, kind 2: the parts' look
    uint32_t skelId;
    uint8_t  kind;
    uint8_t  count;
    CoopGunJoint j[kGunJoints];
};
static_assert(sizeof(CoopGunJoint) == 12 && sizeof(CoopGunPosePayload) == 18 + 12 * kGunJoints, "CoopGunPosePayload layout");
static_assert(sizeof(NetPacketHeader) + sizeof(CoopGunPosePayload) <= kPathMtuPayload, "CoopGunPose must fit one datagram");

struct CoopAliveEntry {
    NetSid64 npc;
    float    pos[3];
};
static_assert(sizeof(CoopAliveEntry) == 20, "CoopAliveEntry layout");
constexpr int kMaxCoopAlive = 190;          // 2 + 190 * 20 = 3802 B (session buffers hold 4 KB)
struct CoopAlivePayload {
    uint16_t       count;
    CoopAliveEntry enemies[kMaxCoopAlive];
};

struct ProjectileThrowEvent {
    float    fromPos[3];
    float    toPos[3];
    float    vel[3];
    NetSid64 throwableSID;
};
static_assert(sizeof(ProjectileThrowEvent) == 44, "ProjectileThrowEvent layout");


struct DoorOpenEvent {
    NetSid64 doorSid;
    NetSid64 stateSid;
};
static_assert(sizeof(DoorOpenEvent) == 16, "DoorOpenEvent layout");
struct LiveDoorEvent { uint32_t encEpoch; DoorOpenEvent door; };
static_assert(sizeof(LiveDoorEvent)==20);

constexpr int kCoopDoorsPerEvent = 12;      // 6 + 12 * 16 = 198 B (NEVT_COOP_DOORS)
struct CoopDoorList {
    uint32_t      epoch;
    uint8_t       world; // 0 campaign, 1 hideout, 2 encounter
    uint8_t       count;
    DoorOpenEvent doors[kCoopDoorsPerEvent];
};
static_assert(sizeof(CoopDoorList)==198);
constexpr int DoorListSize(int count) { return 6 + 16*count; }
constexpr bool DoorListMatches(const CoopDoorList& l, int size, uint8_t world, uint32_t epoch) {
    return l.count && l.count<=kCoopDoorsPerEvent && size==DoorListSize(l.count) &&
           l.world==world && l.epoch==epoch && (world!=2 || epoch);
}

struct FireShotEvent {
    float ori[4];
    float org[4];
    float launchVel[3];
};
static_assert(sizeof(FireShotEvent) == 44, "FireShotEvent layout");
// ori / org (sent since the start, never read before) carry the shot's exact bullet ray, taken where
// Weapon_EmitProjectile exe+118CEF0 got it from the weapon (vt+0xC50 = exe+117E2A0 in every gun vtable): ori xyz = origin,
// org xyz = unit direction, org[3] = kFireShotRayMark (older builds sent weapon +0xF20 there, a rotation: |w| <= 1).
// The receiver's copy fires along it, so tracers, impacts, decals, blood, glass and arrows land where they did on the sender.
constexpr float kFireShotRayMark = 4096.0f;
constexpr float kFireShotRayMaxOffset = 4.0f;   // metres: a copy farther than this from the sender's origin keeps its own
inline void FireShotSetRay(FireShotEvent& e, const float o[3], const float d[3])
{
    for (int i = 0; i < 3; ++i) { e.ori[i] = o[i]; e.org[i] = d[i]; }
    e.ori[3] = 0.0f;
    e.org[3] = kFireShotRayMark;
}
inline bool FireShotGetRay(const FireShotEvent& e, float o[3], float d[3])
{
    if (e.org[3] != kFireShotRayMark) return false;
    float len2 = 0.0f;
    for (int i = 0; i < 3; ++i) {
        if (!std::isfinite(e.ori[i]) || !std::isfinite(e.org[i]) || std::fabs(e.ori[i]) > 1.0e5f) return false;
        len2 += e.org[i] * e.org[i];
    }
    if (!(len2 > 0.25f && len2 < 4.0f)) return false;
    const float inv = 1.0f / std::sqrt(len2);
    for (int i = 0; i < 3; ++i) { o[i] = e.ori[i]; d[i] = e.org[i] * inv; }
    return true;
}
inline bool FireShotUseRayOrigin(const float rayO[3], const float copyO[3])
{
    float d2 = 0.0f;
    for (int i = 0; i < 3; ++i) d2 += (rayO[i] - copyO[i]) * (rayO[i] - copyO[i]);
    return d2 <= kFireShotRayMaxOffset * kFireShotRayMaxOffset;   // NaN: false
}

struct PingEvent {
    uint32_t sendMs;
    uint16_t hostPingMs;
    uint8_t  reply;
};
static_assert(sizeof(PingEvent) == 7, "PingEvent layout");

// an interactable object's animate_ clip (drawer / cabinet / locker / safe) as the sender's object plays it.
// Live: count 1, at 10 Hz while it moves; flags kCoopWorldObjFinal = its last pose (hold it). The host also resends every
// final pose it knows every 10 s with kCoopWorldObjList (late join / lost events).
struct CoopWorldObjAnim {
    NetSid64 obj;          // the object's name (level objects: same on both PCs)
    NetSid64 anim;
    float    phase;        // 0..1
    uint16_t seq;          // the sender's clip start counter: a new value = restart the clip
    uint8_t  flags;
    uint16_t revision; // phase update within a clip, including the final pose
};
static_assert(sizeof(CoopWorldObjAnim) == 25, "CoopWorldObjAnim layout");
constexpr uint8_t kCoopWorldObjFinal = 1, kCoopWorldObjList = 2;
constexpr int kCoopWorldObjPerEvent = 7;    // 5 + 7 * 25 = 180 B
struct CoopWorldObjList {
    uint32_t encEpoch;
    uint8_t          count;
    CoopWorldObjAnim items[kCoopWorldObjPerEvent];
};
static_assert(sizeof(CoopWorldObjList) == 180 && sizeof(CoopWorldObjList) <= 200, "CoopWorldObjList fits kMaxEventPayload");
inline size_t CoopWorldObjWireSize(int count)
{
    const int n = count < 0 ? 0 : count > kCoopWorldObjPerEvent ? kCoopWorldObjPerEvent : count;
    return 5 + sizeof(CoopWorldObjAnim) * static_cast<size_t>(n);
}

// ASSAULT / CAPTURE / HUNTED count down to each wave in their own manager (1 s steps) and pause that count
// while the LOCAL player is at a workbench or in the player menu (20 s pause budget per encounter), so the two PCs spawned
// the same wave up to 20 s apart. Host -> client, on change and once a second; the client takes the host's count and pause
// and goes at once when the host already spawned the wave (enemysync TickWaveClockClient, coop::WaveClockFollow).
struct CoopWaveClockEvent {
    uint32_t encEpoch;
    uint8_t  mode;           // 1 ASSAULT 'ss-assault-manager-1, 2 CAPTURE 'ss-siege-manager-1, 3 HUNTED 'ss-survival-manager-1 (4 Brewery hard assault, 5 HOLDOUT prep, 0xF0 arcade lightning flash: wave = flash count)
    uint8_t  phase;          // 0 other, 1 counting down to the next wave (preparation / recovery), 2 wave active, 3 escape countdown (hard assault)
    uint8_t  wave;           // int 72E01BEEBCB61949: waves spawned so far
    uint8_t  seq;            // +1 per send; the receiver keeps the newest (events are not ordered)
    int16_t  secs;           // countdown seconds left in phase 1 (-1 otherwise)
    uint8_t  flags;          // bit0 the countdown is paused (the sender's player at a workbench / in the player menu); bit1 the sender's own player is at a workbench / in the player menu (client -> host too)
    uint8_t  budget;         // pause budget seconds left
};
static_assert(sizeof(CoopWaveClockEvent) == 12 && sizeof(CoopWaveClockEvent) <= 200, "CoopWaveClockEvent layout");


// protocol 82. Traps + hazards. The HOST's world owns every tripwire bomb and exploding barrel / gas tank blast: a
// client's own one is made harmless at once (tripwire: the engine's silent detonation +0x619; barrel: no Explosion_Spawn) and
// reported; the host then sets off its own (real blast, it hurts the client through the client's copy) and reports its own to
// the client (silent / barrel removed + effects). kCoopHazardFx = an ownerless projectile blast (pustule / molotov rain card
// modifiers), effects only on the other PC. obj = the object's name (level / spawner objects: same on both PCs), def = the
// explosion definition, pos = where it went off on the sender.
enum : uint8_t { kCoopHazardTripwire = 1, kCoopHazardBarrel = 2, kCoopHazardFx = 3 };
struct CoopHazardEvent {
    uint32_t encEpoch;
    uint8_t  kind;
    uint8_t  flags;        // 0 (reserved)
    NetSid64 obj;          // 0 for kCoopHazardFx
    NetSid64 def;
    float    pos[3];
};
static_assert(sizeof(CoopHazardEvent) == 34 && sizeof(CoopHazardEvent) <= 200, "CoopHazardEvent fits kMaxEventPayload");
inline bool CoopHazardOk(const CoopHazardEvent& e)
{
    if (e.kind < kCoopHazardTripwire || e.kind > kCoopHazardFx || !e.def || (e.kind != kCoopHazardFx && !e.obj)) return false;
    for (float v : e.pos) if (!std::isfinite(v) || std::fabs(v) > 1.0e5f) return false;
    return true;
}

// protocol 83. Player trap mines. The PLANTER's mine is the only real one; the other PC gets a proxy (dc
// spawn-trap-mine owned by the planter's copy, so its blast is harmless there: SkipCoopBlast / ZeroCoopBlastDamage).
// op 1 planted (planter -> all), op 2 the proxy's fuse started / it blew up (-> the planter only: its real mine goes off at
// once), op 3 the real mine went off (planter -> all: the proxy goes off, or effects where none exists), op 4 the real mine
// vanished without a blast (proxy removed), op 5 somebody picked the proxy up (-> the planter only: its real mine goes).
// mineId = the planter's own number for the mine (op 2 and 5 name the receiver's).
enum : uint8_t { kCoopTrapMinePlant = 1, kCoopTrapMineTrigger = 2, kCoopTrapMineBoom = 3, kCoopTrapMineGone = 4, kCoopTrapMineTaken = 5 };
struct CoopTrapMineEvent {
    uint32_t encEpoch;
    uint8_t  op;
    uint8_t  flags;        // 0 (reserved)
    uint16_t mineId;
    NetSid64 bullet;       // op 1: the mine's projectile def (+0x768) = spawn-trap-mine's first argument
    NetSid64 expl;         // its explosion def (bullet def +0xA0): effects where no proxy exists
    float    pos[3];       // where it is / went off on the sender
    float    rot[4];       // op 1: its planted rotation (+0x16E0, xyzw)
};
static_assert(sizeof(CoopTrapMineEvent) == 52 && sizeof(CoopTrapMineEvent) <= 200, "CoopTrapMineEvent fits kMaxEventPayload");
inline bool CoopTrapMineOk(const CoopTrapMineEvent& e)
{
    if (e.op < kCoopTrapMinePlant || e.op > kCoopTrapMineTaken || !e.mineId || (e.op == kCoopTrapMinePlant && !e.bullet)) return false;
    for (float v : e.pos) if (!std::isfinite(v) || std::fabs(v) > 1.0e5f) return false;
    float n = 0.0f;
    for (float v : e.rot) { if (!std::isfinite(v)) return false; n += v * v; }
    return e.op != kCoopTrapMinePlant || (n > 0.5f && n < 1.5f);   // a proxy needs a real rotation
}

// an enemy whose AI runs on the sender fights the receiver's side through a copy (enemysync FoeSide). kind
// kCoopFoeTakeIt (host -> client): I delegated this enemy to you because it fought your companion's copy here: point it at the real
// one. kind kCoopFoeGiveBack (client -> host): an enemy you delegated to me fights your companion's (who kCoopFoeCompanion) or your
// player's (kCoopFoePlayer) copy here: take it back.
enum : uint8_t { kCoopFoeTakeIt = 1, kCoopFoeGiveBack = 2 };
enum : uint8_t { kCoopFoeCompanion = 1, kCoopFoePlayer = 2 };
struct CoopBuddyFoeEvent {
    uint32_t encEpoch;
    NetSid64 npc;          // the enemy (same name on both PCs)
    uint8_t  kind;
    uint8_t  who;
};
static_assert(sizeof(CoopBuddyFoeEvent) == 14, "CoopBuddyFoeEvent layout");

// AI noises our player posted (AiSoundEventMgr_PostNoise exe+6CB5F0, instigator = our player) within 3 m of it, for
// the partner's copy of us to post at the same spot. Not the per-frame move noise (posted for every copy) and not gunshots (the
// copy's replayed shot posts weapon-fire itself).
struct CoopNoiseEntry {
    NetSid64 type;         // noise settings type SID (player-land-medium 18A03DF4144E5BD6, wade-land 202C6A8A1DC0C164, ...)
    float    pos[3];
    float    loud;         // the post's loudness (xmm3)
    uint32_t flags;        // the post's flags (low 32 bits of the 5th argument)
};
static_assert(sizeof(CoopNoiseEntry) == 28, "CoopNoiseEntry layout");
constexpr int kCoopNoisePerEvent = 6;
struct CoopPlayerNoiseEvent {
    uint8_t        count;
    CoopNoiseEntry e[kCoopNoisePerEvent];
};
static_assert(sizeof(CoopPlayerNoiseEvent) == 1 + 6 * 28 && sizeof(CoopPlayerNoiseEvent) <= 200, "CoopPlayerNoiseEvent fits kMaxEventPayload");
inline bool CoopIsForwardedNoise(uint64_t type)
{
    return type != 0 && type != 0xB1AD73909357F21CULL       // player move (PostCopyMoveNoise)
        && type != 0x77E7756CD557B406ULL                    // NPC move
        && type != 0x3F4D6C8ACAE0D628ULL && type != 0x0AFB7CD9DFBC4B3EULL && type != 0x603671B8787C6F33ULL;   // gunshots
}
inline bool CoopNoiseOk(const CoopNoiseEntry& n)
{
    if (!CoopIsForwardedNoise(n.type) || !std::isfinite(n.loud) || n.loud < 0.0f || n.loud > 100.0f) return false;
    for (float v : n.pos) if (!std::isfinite(v) || std::fabs(v) > 1.0e5f) return false;
    return true;
}

// protocol 83. Shared pause: each PC sends its own pause state on change + every 500 ms while paused; the newest seq
// wins (events are not ordered). The other PC holds its game clock (set-clock-multiplier/f 0, the encounter barrier's freeze).
struct CoopPauseEvent { uint16_t seq; uint8_t paused; uint8_t menu; };  // former reserved byte confirms native menu
static_assert(sizeof(CoopPauseEvent) == 4, "CoopPauseEvent layout");
// protocol 83. The noisemaker-map card modifier throws an ownerless 'bottle near its OWN player (dc throw-projectile
// exe+651100 -> ThrowProjectileCore exe+654CD0 owner 0 -> EmitThrownProjectile exe+11B6ED0) and posts audio-gameplay-event
// 'distraction at it. from / to / vel exactly as the engine got them; the receiver throws the same bottle from the sender's
// copy and posts the distraction with the copy as instigator.
struct CoopNoisemakerEvent { uint32_t encEpoch; float from[3]; float to[3]; float vel[3]; };
static_assert(sizeof(CoopNoisemakerEvent) == 40 && sizeof(CoopNoisemakerEvent) <= 200, "CoopNoisemakerEvent fits kMaxEventPayload");
inline bool CoopNoisemakerOk(const CoopNoisemakerEvent& e)
{
    for (int i = 0; i < 3; ++i) {
        if (!std::isfinite(e.from[i]) || !std::isfinite(e.to[i]) || !std::isfinite(e.vel[i])) return false;
        if (std::fabs(e.from[i]) > 1.0e5f || std::fabs(e.to[i]) > 1.0e5f || std::fabs(e.vel[i]) > 100.0f) return false;
    }
    return true;
}

// protocol 84. Supply drop (ss-assault-lockbox-1 'spawn-lockbox): seq = the drop's number in this encounter (1, 2,
// ...), spawner = the script's pick (symbol 8524AE8220210629), look = the box look it spawned (9EA1FD70DC57F29F), alt = its
// 2A1B9B88C8D20AF8 flag (open clip / loot offsets). The client moves its box with the same number to that spawner.
struct CoopSupplyDropEvent { uint32_t encEpoch; uint16_t seq; uint8_t alt; uint8_t reserved; NetSid64 spawner; NetSid64 look; };
static_assert(sizeof(CoopSupplyDropEvent) == 24, "CoopSupplyDropEvent layout");
inline bool CoopSupplyDropOk(const CoopSupplyDropEvent& e)
{
    return e.encEpoch != 0 && e.seq != 0 && e.alt <= 1 && e.spawner != 0 && e.spawner != ~0ull && e.look != ~0ull;
}

// protocol 84. Lasting ground flames the sender's flamethrower left in its flames list (FlameMgr exe+3D49FE0, records
// written only by dc add-flame exe+3990B0: +0x00 bound frame, +0x58 expiry, +0x68 owner handle, +0x78 5th argument, +0x80 flame
// def). The receiver adds each with add-flame, owned by the sender's copy. Wire = 5 + 26 * count.
constexpr int kCoopGroundFlameMax = 7;
struct CoopGroundFlame {
    float    pos[3];         // Flame_GetPos exe+399AC0
    NetSid64 def;            // flame-damage-settings SID (record +0x80)
    uint32_t arg;            // add-flame's 5th argument (record +0x78)
    uint16_t lifeCs;         // seconds left on the sender x 100
};
struct CoopGroundFlameEvent {
    uint32_t        encEpoch;
    uint8_t         count;
    CoopGroundFlame flame[kCoopGroundFlameMax];
};
static_assert(sizeof(CoopGroundFlame) == 26 && sizeof(CoopGroundFlameEvent) == 187 && sizeof(CoopGroundFlameEvent) <= 200, "CoopGroundFlameEvent fits kMaxEventPayload");
inline size_t CoopGroundFlameWireSize(int count)
{
    const int n = count < 0 ? 0 : count > kCoopGroundFlameMax ? kCoopGroundFlameMax : count;
    return offsetof(CoopGroundFlameEvent, flame) + sizeof(CoopGroundFlame) * static_cast<size_t>(n);
}
inline bool CoopGroundFlameOk(const CoopGroundFlame& f)
{
    if (f.def == 0 || f.lifeCs == 0 || f.lifeCs > 1500) return false;   // the sender sends 10..14.5 s
    for (int i = 0; i < 3; ++i) if (!std::isfinite(f.pos[i]) || std::fabs(f.pos[i]) > 1.0e5f) return false;
    return true;
}

// protocol 84. Every rigid-body break (window glass, breakable props) goes through BodyBreak exe+20FCBC0(ctx {body,
// root body, count}, hit 0x48 B) -> bool, from the 5 break entries exe+1E7ACB0 (bullets / throws, threshold), 1E7AD70 (all),
// 1E7AE70 (impulse), 1E7B060 (at a point, scripted), 1E7EB54. The owner (body +0x68, live handle) sends 'breakable-collapsed /
// EB8BD55B5BFFE666 itself. Level objects carry the same name (+0xC0) and the same body list (+0x258 -> +0x60, 0x110 B each) on
// both PCs; the receiver re-runs BodyBreak on its body of that index with the same hit (pos, dir, strength), attacker cleared.
struct CoopGlassEvent {
    uint32_t encEpoch;
    uint16_t body;         // index in the owner's rigid-body list
    uint16_t flags;        // 0 (reserved)
    NetSid64 obj;          // the owner process name (+0xC0)
    float    objPos[3];    // the owner's position (bound frame +0x100): same-name sanity check (3 m)
    uint8_t  hit[64];      // the engine's hit +0x00..+0x3F (pos, dir, strength, flags) as BodyBreak got it
};
static_assert(sizeof(CoopGlassEvent) == 92 && sizeof(CoopGlassEvent) <= 200, "CoopGlassEvent fits kMaxEventPayload");
constexpr uint32_t kCoopGlassBodyStride = 0x110;
constexpr uint32_t kCoopGlassMaxBodies = 4096;
// index of a body in its owner's list (array base, count), -1 when it is not one of them
inline int CoopGlassBodyIndex(uint64_t body, uint64_t arr, uint32_t count)
{
    if (!arr || body < arr || count > kCoopGlassMaxBodies || (body - arr) % kCoopGlassBodyStride) return -1;
    const uint64_t i = (body - arr) / kCoopGlassBodyStride;
    return i < count ? static_cast<int>(i) : -1;
}
inline bool CoopGlassOk(const CoopGlassEvent& e)
{
    if (!e.obj || e.body >= kCoopGlassMaxBodies) return false;
    float v[9];
    memcpy(v, e.objPos, 12);
    memcpy(v + 3, e.hit, 12);              // hit pos
    memcpy(v + 6, e.hit + 16, 12);         // hit dir
    for (float f : v) if (!std::isfinite(f) || std::fabs(f) > 1.0e5f) return false;
    constexpr int kStrength[] = { 0x20, 0x30, 0x34, 0x38, 0x3C };
    for (const int at : kStrength) {   // the strengths (+0x24 = flags)
        float f;
        memcpy(&f, e.hit + at, 4);
        if (!std::isfinite(f)) return false;
    }
    return true;
}
// protocol 84. Each mode manager picks the player start with group-random 4FC62CD876345934 (the GLOBAL unseeded
// generator) over its 'rogue-player-spawner list and keeps it in its symbol F58E5C89DCE15BD9: the players started apart. The
// host sends its pick (on the pick + every 2 s for 30 s); the client stands beside it (coop.cpp TickStartSpot).
struct CoopStartSpotEvent { uint32_t encEpoch; NetSid64 spawner; NetSid64 manager; };
static_assert(sizeof(CoopStartSpotEvent) == 20, "CoopStartSpotEvent layout");
inline bool CoopStartSpotOk(const CoopStartSpotEvent& e)
{
    return e.encEpoch != 0 && e.spawner != 0 && e.spawner != ~0ull && e.manager != 0 && e.manager != ~0ull;
}

#pragma pack(pop)
