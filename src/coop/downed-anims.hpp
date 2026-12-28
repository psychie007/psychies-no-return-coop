#pragma once
// Ported from Twelve Weeks (https://github.com/kelliex3/Twelve-Weeks, tools/ext/t2r-ext.c + paired.c @ a3ed041).
// Copyright (C) Kellie and the Twelve Weeks contributors. GPL-3.0 with the attribution term in NOTICE.
// Modified for Psychies No Return Co-op on 2026-12-27: retail clips only, lying still on the stomach, one clip for lying, being helped and getting up. Terms for the changes: NOTICE-PSYCHIES.
//
// DOWNED + REVIVE: the clips and the pure rules downed-anim.cpp plays them by; psychies/tests/test_downedanim.cpp. All clips are the retail game's
// own and loaded in every No Return level. Each PC plays them on ITS OWN player only; the pose stream shows them on the other PC.
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace coop::downed::anim {

    struct Clip { const char* name; uint64_t sid; float secs; };   // sid = fnv1a-64 of name, secs = (frames - 1) / 30

    // Heights from the decoded clip data on Ellie (30 frames a second; standing hips 0.94 m). Clips of her rig resolve on all 12 characters by
    // dc1/skel-retargets.bin; each one is asked for (get-animation-duration) before it is used.
    constexpr Clip kFallStand   { "ellie-death-arrow-bleed-out-stand-r-shldr",  0xBFC1155A268451FDull, 1.900f };   // f24 both knees down, f40 the body hits the ground, f57 lies
    constexpr Clip kFallCrouch  { "ellie-death-arrow-bleed-out-crouch-r-shldr", 0x24FFE5ECB06B23DFull, 1.900f };   // the same from a crouch (identical from f22)
    // The helped-up half of the cut No Return revive: f0-f75 on the stomach (hips 0.09, head 0.08), f90 head 0.30, f108 on hands and knees, f170 stands
    constexpr Clip kLying       { "t2r-ally-revive-on-stomach--ellie",          0x10368F023E15D85Bull, 9.000f };
    constexpr Clip kGetUpProne  { "ellie-prone^crouch-idle",                    0xAAE1DEDE6D9C23C0ull, 1.300f };

    // A living hold: the clip stands still (speed 0) and its phase is written every frame along fromS + spanS * (1 - cos(2 pi t / periodS)) / 2.
    // No span holds a clip effect, and a phase write sweeps no frames (exe+1631170).
    struct Live { float spanS, periodS; };
    inline float LiveS(float fromS, const Live& l, float t)
    {
        if (l.spanS == 0.0f || !(l.periodS > 0.0f) || !(t > 0.0f)) return fromS;
        return fromS + l.spanS * (0.5f - 0.5f * std::cos(6.2831853f * std::fmod(t, l.periodS) / l.periodS));
    }

    // Down: the fall until kFallS (f44: past its last sound, and nearest to the lying pose), blended into kLying. The blend is over before the
    // fall's end: an ended one-shot leaves the layer and the body stands. Then f30 <-> f60, the shoulders breathe.
    constexpr float kFallS = 1.467f, kLieBlend = 0.4f, kLieS = 1.0f;
    constexpr Live  kLieLive{ 1.0f, 6.0f };
    constexpr float kOnKneesS = 3.5f, kStandsS = 5.667f;    // from the first on getting up plays on to the second; before it he still lies

    // The REVIVER's motion: --jesse is the helper's half, --ellie the helped one's; the reviver never plays an --ellie half. Until freezeS it goes
    // down to the body, there its hands work along `live` until the hold completes, then it plays on to cutS and is cut with a blend.
    //   Walk: ap (key 10) = the victim's root, turned by SideTurn; start phase from our distance to it (the clip's walk-in)
    //   Face: ap = FaceAp (the clip's ap stands ahead of the player, turned 180 deg)
    enum class Place : uint8_t { Walk, Face };
    struct Helper { Clip clip; float freezeS, cutS; Place place; Live live; };
    constexpr Helper kHelpers[] = {
        // Dina, Jesse, Tommy, Joel, Marlene, Bill: the other half of kLying, both run on one clock (HelpedS). Held at f132, grip 4.4-5.4 s.
        // f132 <-> f126: right hand on his back, the left one and the hips heave. Cut before its walk-off.
        { { "t2r-ally-revive-on-stomach--jesse", 0xBB932AFB401260D0ull, 9.000f }, 4.400f, 5.600f, Place::Walk, { -0.200f, 1.8f } },
        // all 12: crouched, both hands 0.55 m ahead and 0.3-0.4 m high by 0.8 s (its ap 0.99 m ahead). Held past f26's grip, a tug with
        // both hands f27 <-> f33
        { { "ellie-scav-crouch-drawer-30cm-enter", 0x2D77373E7358EC00ull, 1.567f }, 0.900f, 1.300f, Place::Face, { 0.200f, 1.4f } },
    };

    // Where kLying belongs holdS into the hold: beside helper 0, who came in at clip time fromS.
    inline float HelpedS(float fromS, float holdS)
    {
        const Helper& h = kHelpers[0];
        const float t = fromS + holdS;
        return t < h.freezeS ? t : LiveS(h.freezeS, h.live, t - h.freezeS);
    }
    // kLying's time follows its target: eased, as the hold arrives in steps of 0.05 s, and never faster than kChase either way. So a hold that
    // ends early lets him sink down again.
    constexpr float kChase = 1.6f;
    inline float Follow(float at, float target, float dt)
    {
        const float d = (target - at) * (std::min)(1.0f, 8.0f * dt), most = kChase * dt;
        return at + std::clamp(d, -most, most);
    }

    // Helper 0's walk-in: its root's distance to the ap at 0 / 0.27 / 0.53 / 0.80 / 1.07 s. The start time whose distance matches ours (no long
    // slide); nearer than 0.51 m = already kneeling.
    inline float WalkInStartS(float d)
    {
        constexpr float kD[5] = { 2.55f, 1.64f, 0.97f, 0.64f, 0.51f }, kT[5] = { 0.0f, 0.27f, 0.53f, 0.80f, 1.07f };
        if (!(d < kD[0])) return 0.0f;                          // far (or NaN): from its start
        for (int i = 1; i < 5; ++i)
            if (d >= kD[i]) return kT[i - 1] + (kT[i] - kT[i - 1]) * (kD[i - 1] - d) / (kD[i - 1] - kD[i]);
        return kT[4];
    }

    // animate_ key 58 start phase of time s in clip c (0 .. 0.999)
    inline float Phase(const Clip& c, float s) { const float p = s / c.secs; return p > 0.0f ? (p < 0.999f ? p : 0.999f) : 0.0f; }

    // get-animation-duration on the body that plays it: -1.0 = not in its tables, <= 0.2 = not loaded, shorter than the clip = another one answers
    inline bool ClipOk(float dur, float secs) { return std::isfinite(dur) && dur > 0.2f && dur < 30.0f && dur >= secs - 0.1f; }

    struct Ap { float x, y, z, yaw; };
    // yaw about +Y: forward (0,0,1) -> (sin yaw, 0, cos yaw), as script.cpp GET_POSITION_IN_FRONT_OF
    inline float YawOf(float qx, float qy, float qz, float qw) { return std::atan2(2.0f * (qx * qz + qw * qy), 1.0f - 2.0f * (qx * qx + qy * qy)); }

    // |a - b| wrapped to 0..180 deg (radians in; NaN -> 180)
    inline float YawGapDeg(float a, float b)
    {
        const float d = std::fabs(std::remainder(a - b, 6.2831853f)) * 57.29578f;
        return d < 180.0f ? d : 180.0f;
    }
    // A pose p in an ap's space (p.yaw relative to the ap's) -> the world, and back. R(yaw) (x, z) = (x cos + z sin, -x sin + z cos) (YawOf).
    inline Ap ToWorld(const Ap& ap, const Ap& p)
    {
        const float s = std::sin(ap.yaw), c = std::cos(ap.yaw);
        return { ap.x + p.x * c + p.z * s, ap.y + p.y, ap.z - p.x * s + p.z * c, ap.yaw + p.yaw };
    }
    inline Ap FromWorld(const Ap& ap, const Ap& w)
    {
        const float s = std::sin(ap.yaw), c = std::cos(ap.yaw), dx = w.x - ap.x, dz = w.z - ap.z;
        return { dx * c - dz * s, w.y - ap.y, dx * s + dz * c, w.yaw - ap.yaw };
    }
    // The reviver's root at clip time s in its ap space from the decoded clip data (when get-animation-entry gives no pose): helper 0's walk-in
    // (|root| = WalkInStartS's distances, it faces the ap's yaw all clip); the Face helper at frame 0, turned to the ap.
    inline Ap StartInAp(const Helper& h, float s)
    {
        if (h.place == Place::Face) return { 0.0f, 0.0f, 0.99f, 3.1415927f };
        constexpr float kT[5] = { 0.0f, 0.27f, 0.53f, 0.80f, 1.07f }, kX[5] = { 1.78f, 1.32f, 0.91f, 0.63f, 0.49f }, kZ[5] = { -1.82f, -0.98f, -0.33f, 0.12f, 0.16f };
        if (!(s > kT[0])) return { kX[0], 0.0f, kZ[0], 0.0f };
        for (int i = 1; i < 5; ++i)
            if (s <= kT[i]) {
                const float f = (s - kT[i - 1]) / (kT[i] - kT[i - 1]);
                return { kX[i - 1] + (kX[i] - kX[i - 1]) * f, 0.0f, kZ[i - 1] + (kZ[i] - kZ[i - 1]) * f, 0.0f };
            }
        return { kX[4], 0.0f, kZ[4], 0.0f };
    }
    // Pulling an enemy off the partner: the player's half of the game's own grab of an infected from behind. Until 0.8 s he closes in by up to
    // 1.23 m, both hands ahead, then he draws back 0.31 m; cut there, before he lifts it into a human shield.
    constexpr Clip  kPull { "ellie-meatshield-inf-enter-bk--ellie", 0xDBB0C719CB0A5279ull, 1.700f };
    constexpr float kPullCut = 1.2f, kPullReach = 0.5f;
    // The start time at which the way still to go ends kPullReach before the enemy, dist away: never a shove into him. ref = the clip's apReference
    // then, seen from the player's root.
    inline float PullStart(float dist, Ap& ref)
    {
        constexpr float kX[5] = { -0.04f, -0.04f, 0.0f, 0.09f, 0.08f }, kZ[5] = { 0.38f, -0.05f, -0.42f, -0.73f, -0.85f };   // at 0 / 0.2 / 0.4 / 0.6 / 0.8 s
        const float z = std::clamp(dist - kPullReach + kZ[4], kZ[4], kZ[0]);
        int i = 1;
        while (i < 4 && z < kZ[i]) ++i;
        const float f = (kZ[i - 1] - z) / (kZ[i - 1] - kZ[i]);
        ref = { kX[i - 1] + (kX[i] - kX[i - 1]) * f, 0.0f, z, 3.02f };
        return 0.2f * (static_cast<float>(i - 1) + f);
    }
    // THE GAME'S OWN RESCUE (its module buddy-melee-struggle-saves): what its companions do when an enemy holds the player. First the rescuer alone
    // steps in (intro). Then, in one frame, two melee moves start on the PC of the held player: `foe` moves the rescuer (there his copy) and the
    // enemy, `victim` the held player. The rescuer's own PC plays main on him. loop = the struggle it belongs to.
    // loseS: from then on the struggle drains the held player to death. foeS: the enemy's half is over, one frame later the script goes on by itself.
    // wall: anchored where the held player's own move is, else where the enemy stands.
    struct Save { uint64_t loop, foe, victim; float loseS, foeS; bool wall; Clip intro, main, held, enemy; };
    constexpr Save kSaves[] = {
        { 0x5338DE5A78A316A6ull, 0xCE6E21BF9653A3C0ull, 0xD89DA21B396C586Eull, 4.333f, 1.633f, false,   // infected
          { "buddy-m-1hblade-saves-ellie-inf-open-struggle-intro--buddy-m", 0xA342451E31BC8E5Aull, 0.500f },
          { "buddy-m-1hblade-saves-ellie-inf-open-struggle--buddy-m", 0xE3D3DE040915936Bull, 1.900f },
          { "buddy-m-1hblade-saves-ellie-inf-open-struggle--ellie", 0xF7973BC3A1CAC68Cull, 1.667f },
          { "buddy-m-1hblade-saves-ellie-inf-open-struggle--inf-f", 0x435A2C69EB17AD71ull, 2.067f } },
        { 0x76883CBCE76CE9DBull, 0xD2287CDBC5A2A190ull, 0xDCACA748A1B1B4FEull, 5.000f, 1.900f, true,   // infected, against a wall
          { "buddy-m-1hblade-saves-ellie-inf-wall-struggle-intro--buddy-m", 0x1CB99FD03C3ED922ull, 0.400f },
          { "buddy-m-1hblade-saves-ellie-inf-wall-struggle--buddy-m", 0xDFC2694C721AD033ull, 2.100f },
          { "buddy-m-1hblade-saves-ellie-inf-wall-struggle--ellie", 0x2A90C90604308F74ull, 2.267f },
          { "buddy-m-1hblade-saves-ellie-inf-wall-struggle--inf-f", 0x1ECE1A247E2D2F19ull, 2.600f } },
        { 0xBC155CDD0BD80EABull, 0xAFDC42190DA9A545ull, 0xC66A9D6EF4F1B9ADull, 4.667f, 1.800f, false,   // bare hands
          { "buddy-m-1hblade-saves-ellie-npc-fist-open-struggle-intro--buddy-m", 0x7381C5B2B6F2E055ull, 0.500f },
          { "buddy-m-1hblade-saves-ellie-npc-fist-open-struggle--buddy-m", 0x30E5D85A7C24329Cull, 1.667f },
          { "buddy-m-1hblade-saves-ellie-npc-fist-open-struggle--ellie", 0xEADFD331A9A2FB07ull, 1.667f },
          { "buddy-m-1hblade-saves-ellie-npc-fist-open-struggle--npc-f", 0x7E04799D79BB76EEull, 2.000f } },
        { 0xA4E5036D7CFABF98ull, 0x6EED5216C5B69815ull, 0xA4BC13940E16137Dull, 4.667f, 2.300f, true,   // bare hands, wall
          { "buddy-m-1hblade-saves-ellie-npc-fist-wall-struggle-intro--buddy-m", 0x20FE5267F57A9601ull, 0.600f },
          { "buddy-m-1hblade-saves-ellie-npc-fist-wall-struggle--buddy-m", 0x9AB4374DF79FC7F8ull, 2.067f },
          { "buddy-m-1hblade-saves-ellie-npc-fist-wall-struggle--ellie", 0x205CB67F0006CB7Bull, 2.400f },
          { "buddy-m-1hblade-saves-ellie-npc-fist-wall-struggle--npc-f", 0xC6D5C4AA6E5A2C8Aull, 2.567f } },
        { 0xE24DBBAE20025671ull, 0x31C7D2E3790869EDull, 0x54AAF9C68531E6C5ull, 4.667f, 1.800f, false,   // a club
          { "buddy-m-1hblade-saves-ellie-npc-1hblunt-open-struggle-intro--buddy-m", 0xD258ADD9F67E8491ull, 0.500f },
          { "buddy-m-1hblade-saves-ellie-npc-1hblunt-open-struggle--buddy-m", 0x6BB1C28092133888ull, 1.667f },
          { "buddy-m-1hblade-saves-ellie-npc-1hblunt-open-struggle--ellie", 0xA1428F4E7B7A5D8Bull, 1.667f },
          { "buddy-m-1hblade-saves-ellie-npc-1hblunt-open-struggle--npc-f", 0x46369E84AFCAD37Aull, 2.000f } },
        { 0x11BB90CCD286864Eull, 0x899B1D434C4D303Dull, 0x6E3C489FED433855ull, 4.000f, 2.300f, true,   // a club, wall
          { "buddy-m-1hblade-saves-ellie-npc-1hblunt-wall-struggle-intro--buddy-m", 0x3924D97872F579EDull, 0.600f },
          { "buddy-m-1hblade-saves-ellie-npc-1hblunt-wall-struggle--buddy-m", 0x22DB750A91FD3D94ull, 2.067f },
          { "buddy-m-1hblade-saves-ellie-npc-1hblunt-wall-struggle--ellie", 0xA92D19B2BA00317Full, 2.400f },
          { "buddy-m-1hblade-saves-ellie-npc-1hblunt-wall-struggle--npc-f", 0x1597602F6D4A1516ull, 2.567f } },
        { 0xBB9D0C127D1ACAFAull, 0x77F38699840FEAEEull, 0x4271D2667E24F790ull, 4.267f, 1.800f, true,   // bare hands, over low cover
          { "buddy-m-fist-saves-ellie-npc-fist-lowcover-struggle-intro--buddy-m", 0x957EC0A0FF64AE03ull, 0.500f },
          { "buddy-m-fist-saves-ellie-npc-fist-lowcover-struggle--buddy-m", 0xC978C1D8C2202426ull, 2.033f },
          { "buddy-m-fist-saves-ellie-npc-fist-lowcover-struggle--ellie", 0xCCF115AA585775CDull, 1.967f },
          { "buddy-m-fist-saves-ellie-npc-fist-lowcover-struggle--npc-f", 0xFDF7331E44896DB0ull, 2.167f } },
        { 0xC71B1AFECD01364Bull, 0x66211FBF84E33EC4ull, 0x0394E93FBA3A3EB2ull, 4.000f, 1.800f, true,   // a club, over low cover
          { "buddy-m-fist-saves-ellie-npc-1hblunt-lowcover-struggle-intro--buddy-m", 0x8D17EFAF5804A169ull, 0.500f },
          { "buddy-m-fist-saves-ellie-npc-1hblunt-lowcover-struggle--buddy-m", 0x9F80F4F229247E80ull, 2.033f },
          { "buddy-m-fist-saves-ellie-npc-1hblunt-lowcover-struggle--ellie", 0x5C5B1BF0A839A643ull, 1.967f },
          { "buddy-m-fist-saves-ellie-npc-1hblunt-lowcover-struggle--npc-f", 0xD898891AD1FA0E62ull, 2.167f } },
    };
    constexpr int kSaveNum = static_cast<int>(sizeof kSaves / sizeof kSaves[0]);
    // what No Return loads only when a companion of that kind is there; the Abby ones are what the game takes instead on some characters
    constexpr const char* kSavePaks[] = { "anim-melee-buddy-m-1hblade-ellie-t2", "anim-melee-buddy-m-1hblade-abby-t2", "anim-melee-buddy-m-shared-t2" };
    constexpr float kSaveLead = 0.1f;      // main begins this long before the intro's end: an ended clip would let him stand up in the blend
    constexpr float kSaveEnd = 0.35f;      // main is blended out this long before its end
    constexpr float kSaveLook = 0.6f;      // main has run this long and his PC still doesn't say that the rescue runs: it doesn't
    constexpr float kSaveSpare = 0.3f;     // the other halves start at least this long before loseS
    constexpr int   kSaveHealth = 30;      // what the wait can cost him: up to 8.5 a second and single hits of 7
    // behind the joints of a grab's pose packet: the anchor (x, y, z, yaw) and a word: row + 1, and whether it runs
    constexpr int      kSaveWords = 5;
    constexpr uint32_t kSaveRuns = 0x100;
    inline int SaveRow(uint64_t loop) { for (int i = 0; i < kSaveNum; ++i) if (loop && kSaves[i].loop == loop) return i; return -1; }
    // How long the held player's PC waits: until the intro (introLeft from the press on) is over on the other PC. The request was half a ping under way.
    inline float SaveWait(const Save& s, float introLeft, int pingMs)
    {
        const float left = introLeft > 0.0f ? (std::min)(introLeft, s.intro.secs) : 0.0f;   // NaN: 0
        return (std::max)(0.0f, left - static_cast<float>((std::max)(pingMs, 0)) * 0.0005f);
    }
    // Walk: how far the ap turns off his yaw so that the walk-in begins at us. `need` would put it right there, but on a lying body the helper
    // must end at one of his sides (0 or 180 deg), not on his head or legs: at most 35 deg off a side, the blend-in takes the rest of the way.
    inline float SideTurn(float need)
    {
        const float side = std::cos(need) >= 0.0f ? 0.0f : 3.1415927f;
        return side + std::clamp(std::remainder(need - side, 6.2831853f), -0.61f, 0.61f);
    }
    // Face: he kneels toward the nearest point of the trunk (0.2 m behind his root to the shoulders, 0.4 m ahead of it), 0.4 m nearer than the
    // clip's own ap, so that the hands reach the body. (x, z) = where the reviver stands.
    inline Ap FaceAp(const Ap& body, float x, float z)
    {
        const Ap me = FromWorld(body, { x, body.y, z, 0.0f });
        const float ahead = std::clamp(me.z, -0.2f, 0.4f), yaw = std::atan2(me.x, me.z - ahead);
        return ToWorld(body, { -0.4f * std::sin(yaw), 0.0f, ahead - 0.4f * std::cos(yaw), yaw });
    }

    // What to do with the lying clip this frame. No stance is forced while it should play: a forced stance replaces the clip.
    enum class Hold : uint8_t { Keep = 0, Wait = 1, Replay = 2, Lost = 3 };
    constexpr float kLostS = 0.2f;     // off its layer this long (not a blend between two of our clips) -> replay it
    constexpr float kRetryS = 0.5f;    // at most one replay every 0.5 s
    constexpr int   kMaxReplays = 6;   // then the engine's prone, never a fight over the body
    // playing = get-animation-playing?; settled = on the ground, not swimming, not hanging: else the engine owns the body and is never fought
    inline Hold KeepHold(bool playing, bool settled, float lostS, float sinceReplayS, int replays)
    {
        if (playing) return Hold::Keep;
        if (!settled) return Hold::Wait;
        if (replays >= kMaxReplays) return Hold::Lost;
        return lostS >= kLostS && sinceReplayS >= kRetryS ? Hold::Replay : Hold::Wait;
    }

    // the blend-in from where the body stands: 0.3 s, growing with the way and the turn to the clip's first pose (1.5 m/s, 180 deg/s), at most 1 s
    inline float StartBlend(float offM, float offDeg)
    {
        return std::clamp((std::max)({ 0.3f, offM / 1.5f, offDeg / 180.0f }), 0.3f, 1.0f);
    }
}
