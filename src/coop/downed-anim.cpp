// Ported from Twelve Weeks (https://github.com/kelliex3/Twelve-Weeks, tools/ext/paired.c + revive2013.c + t2r-ext.c @ a3ed041).
// Copyright (C) Kellie and the Twelve Weeks contributors. GPL-3.0 with the attribution term in NOTICE.
// Modified for Psychies No Return Co-op on 2026-12-27: retail clips on our own player only, lying still on the stomach;
// the reviver plays the helper's half alone. Terms for the changes: NOTICE-PSYCHIES.
//
// DOWNED + REVIVE, the animations (coop/downed.hpp namespace coop::downed::anim); clips and rules: downed-anims.hpp. Game thread only.
// What is asked for every frame here (no auto stand-up, camera) ends by itself some 30 ms after we stop asking, the hit suppression after 0.5 s.
#include "coop/downed.hpp"
#include "coop/downed-anims.hpp"
#include "coop/coop.hpp"
#include "coop/enemysync.hpp"
#include "coop/nrlook.hpp"
#include "engine/script.hpp"
#include "safe-mem.hpp"
#include "log.hpp"

#include <cmath>
#include <cstring>

namespace coop::downed::anim {
    namespace {
        constexpr StringId64 kPlayer = SID("player");
        constexpr uint64_t kLayer = 2;              // animate_ on the player plays on layer 2
        // maps the strafe cameras, default, combat and crouched among them, to the prone one: the engine sees a standing player under the clip.
        // The game's own player hit reaction uses it; it sits in the module of the default camera (camera.bin), so it is always loaded
        constexpr StringId64 kLyingCamera = 0x51385FFCB0EF84BDull;

        // animate_'s params: #%alloc-array 'single-frame 16 n 1, entries {int key +0, value +8}: 28 blend-in, 10 apReference BoundFrame, 58 start phase,
        // 13 how the clip moves the player: 2 = swept through his collision, with gravity (exe+CB7660). Without it he went straight through walls and was pushed out on the wrong side
        uint64_t AnimParams(float blend, float phase, uint64_t bf)
        {
            uint32_t keys[4] = { 28u, 13u, 0, 0 };
            uint64_t vals[4] = { 0, 2 };
            uint32_t n = 2;
            std::memcpy(&vals[0], &blend, sizeof blend);
            if (bf) { keys[n] = 10u; vals[n] = bf; ++n; }
            if (phase > 0.0005f) { keys[n] = 58u; std::memcpy(&vals[n], &phase, sizeof phase); ++n; }
            const uint64_t arr = MEMORY::ALLOC_ARRAY(16, n, 1);
            const uintptr_t slots = (arr && arr != ~0ull && Rd<uint32_t>(arr + 8) == n) ? Rd<uintptr_t>(arr) : 0;
            if (!slots) return 0;
            for (uint32_t i = 0; i < n; ++i) {
                const uintptr_t ent = Rd<uintptr_t>(slots + 8ull * i);
                if (!ent || !SafeRW(ent, &keys[i], sizeof keys[i], true) || !SafeRW(ent + 8, &vals[i], sizeof vals[i], true)) return 0;
            }
            return arr;
        }

        uint64_t FrameOf(const Ap& ap) { return MEMORY::ALLOC_BOUND_FRAME(Vector3(ap.x, ap.y, ap.z), Quaternion(0.0f, std::sin(ap.yaw * 0.5f), 0.0f, std::cos(ap.yaw * 0.5f))); }

        // The clip's root at time s in ap space on our own rig. get-animation-entry (exe+187B730: object, anim, ap bound frame, mirror #f, phase,
        // channel) answers a new BoundFrame = ap * inverse(the clip's apReference at that phase), or hands back the ap on a failure.
        bool EntryInAp(const Clip& c, float s, const Ap& ap, Ap& out)
        {
            const uint64_t apBf = FrameOf(ap);
            if (!apBf || apBf == ~0ull) return false;
            const uint64_t bf = DC::Call<"get-animation-entry">(kPlayer, c.sid, apBf, 0ull, Phase(c, s), SID("apReference"));
            Ap w{};
            if (bf == apBf || !ReadFrame(bf, w)) return false;
            out = FromWorld(ap, w);
            const float h = std::sqrt(out.x * out.x + out.z * out.z);
            return h > 0.2f && h < 5.0f && std::fabs(out.y) < 1.0f;   // NaN: false
        }

        // is the clip on OUR player: asked once per encounter (Reset clears), 0 unknown, 1 yes, -1 missing
        const Clip* const kAll[] = { &kFallStand, &kFallCrouch, &kLying, &kGetUpProne, &kHelpers[0].clip, &kHelpers[1].clip, &kPull,
            &kSaves[0].intro, &kSaves[0].main, &kSaves[1].intro, &kSaves[1].main, &kSaves[2].intro, &kSaves[2].main, &kSaves[3].intro, &kSaves[3].main,
            &kSaves[4].intro, &kSaves[4].main, &kSaves[5].intro, &kSaves[5].main, &kSaves[6].intro, &kSaves[6].main, &kSaves[7].intro, &kSaves[7].main };
        constexpr int kNum = static_cast<int>(sizeof kAll / sizeof kAll[0]);
        static_assert(kNum == 7 + 2 * kSaveNum);
        int8_t g_ok[kNum] = {};

        // The clips of the game's own rescue: asked for once a second until they are here. Until then, and if they never come, the short pull.
        struct SavePaks { bool here = false; int tries = 0; float next = 0.0f; };
        SavePaks g_paks;
        void LoadSaves(float dt)
        {
            if (g_paks.here || g_paks.tries >= 60 || (g_paks.next -= dt) > 0.0f) return;
            g_paks.next = 1.0f;
            ++g_paks.tries;
            g_paks.here = true;
            for (const char* pak : kSavePaks) if (!coop::nrlook::CheckOrQueueActor(pak)) g_paks.here = false;
            if (g_paks.here || g_paks.tries == 60) TO1_LOG("[pull] the clips of the game's own rescue %s (asked %d times)\n", g_paks.here ? "are here" : "do not come: the short pull it is", g_paks.tries);
        }

        bool Ok(const Clip& c)
        {
            int i = 0;
            while (i < kNum && kAll[i] != &c) ++i;
            if (i == kNum) return false;
            if (!g_ok[i]) {
                if (!coop::InNoReturn() || coop::InNoReturnHub() || !ENTITY::DOES_EXIST(kPlayer)) return false;   // not kept: ask again later
                const float d = floatFromUint64(DC::Call<"get-animation-duration">(kPlayer, c.sid));
                g_ok[i] = ClipOk(d, c.secs) ? 1 : -1;
                TO1_LOG("[downed-anim] clip %s on our player: %.3f s (exp %.3f) %s\n", c.name, d, c.secs, g_ok[i] > 0 ? "ok" : "MISSING");
            }
            return g_ok[i] > 0;
        }

        bool Play(const Clip& c, float blend, float phase, uint64_t bf)
        {
            const uint64_t p = AnimParams(blend, phase, bf);
            if (!p) { TO1_LOG("[downed-anim] %s: param array layout mismatch -> not played\n", c.name); return false; }
            ANIMATION::ANIMATE(kPlayer, c.sid, p);
            return true;
        }
        void Stop(const Clip& c, float blend) { DC::Call<"stop-animating">(kPlayer, kLayer, blend, c.sid, 0ull); }
        void Speed(const Clip& c, float s) { DC::Call<"set-animation-speed">(kPlayer, s, kLayer, c.sid); }
        void PhaseTo(const Clip& c, float s) { DC::Call<"set-animation-phase">(kPlayer, Phase(c, s), kLayer, c.sid); }

        // an enemy's strike, grab or finisher plays on our body: its paired move owns it
        bool InEnemyMove()
        {
            return DC::Call<"character-in-melee-attack-as-defender?">(kPlayer) == 1 || DC::Call<"character-in-finisher?">(kPlayer) == 1;
        }

        // on the ground, not swimming, not on a ledge: else the engine moves the body, and a clip over that would hang in the air
        bool Settled()
        {
            return DC::Call<"player-on-ground?">() == 1 && DC::Call<"player-swimming?">() != 1 && DC::Call<"player-is-hanging?">(kPlayer) != 1;
        }

        // ---------------------------------------------------------------- the reviver's motion
        struct Move {
            bool on = false, frozen = false, pulling = false;
            const Helper* helper = nullptr;
            float t = 0.0f;                 // clip time at the start phase + time since (frozen time counts too)
            float liveT = 0.0f;             // since the freeze
            float pullAt = 1.0e9f;          // clip time at which the hold was complete, always past freezeS
            Ap ap{};
        };
        Move g_mv;

        bool Lying() { return DC::Call<"player-is-prone?">() == 1 || DC::Call<"player-is-supine?">() == 1; }   // the engine's own, not our clip

        // one stance call out of whatever stance the engine has him in; with no room above him he stays prone and crawls out himself.
        // forced = we asked for the prone: he may still be on his way down into it
        void Rise(bool low, bool forced)
        {
            const bool lies = Lying();
            if (lies && DC::Call<"player-can-prone-to-crouch?">() != 1) return;
            if (low || (lies && DC::Call<"player-can-prone-to-stand?">() != 1)) DC::Call<"player-force-crouch">();
            else if (lies || forced || DC::Call<"player-is-crouched?">() == 1) DC::Call<"player-force-stand">();
        }

        // ---------------------------------------------------------------- our own down
        struct Down {
            bool on = false, ticked = false;
            bool pending = true;            // the fall is still to come: an enemy's move or the engine (a drop, water) has the body
            bool prone = false;             // the engine's own prone instead of our clip
            const Clip* clip = nullptr;     // ours on the body now: the fall, then kLying
            float fallLeft = 0.0f;
            Vector3 stood{};                // where the fall began
            float at = kLieS;               // kLying's time
            float liveT = 0.0f;             // since he lies there alone
            float from = -1.0f;             // where helper 0's clip began when this hold did, < 0 = nobody holds us
            float lost = 0.0f, sinceReplay = kRetryS;
            float stands = kRetryS;         // prone: he is out of it and still for this long
            int replays = 0;
        };
        Down g_dn;
        StringId64 g_vicIgnore = 0;         // the reviver's copy our lying body ignores until we stand

        // getting up: input locked, no stance forced over the clip (that would replace it); cut at its end, then Rise
        // save: the clip is our part of the game's own rescue; wait: how long main still goes on without his PC's word that it runs
        struct GetUp { const Clip* clip = nullptr; float left = 0.0f; bool low = false; const Save* save = nullptr; StringId64 foe = 0; float wait = kSaveLook; };
        GetUp g_rise;

        void EndRise(float blend)
        {
            if (g_rise.clip && ENTITY::DOES_EXIST(kPlayer)) Stop(*g_rise.clip, blend);
            g_rise = {};
        }

        void ClearVicIgnore()
        {
            if (g_vicIgnore && ENTITY::DOES_EXIST(kPlayer)) DC::Call<"player-ignore-object-collision">(0ull);
            g_vicIgnore = 0;
        }

        StringId64 PartnerBody(const Vector3& me)
        {
            const StringId64 b = PartnerCopy();
            return b && me.distance(LOCATOR::GET_TRANSFORM(b).Position) <= kKeepRange ? b : 0;
        }

        // the row the partner's PC offers right now, 0 = none
        uint32_t Offer(Ap& ap, bool& runs)
        {
            float a[4] = {};
            const uint32_t row = coop::enemies::SaveOffer(a, runs);
            ap = { a[0], a[1], a[2], a[3] };
            return row;
        }

        // Our part of the game's own rescue begins: the intro from the moment that lies nearest to where we stand. 0 = it can't.
        uint32_t BeginSave(StringId64 npc, float& left)
        {
            Ap ap{};
            bool runs = false;
            const uint32_t row = Offer(ap, runs);
            if (!row || runs || !g_paks.here) return 0;
            const Save& s = kSaves[row - 1];
            if (!Ok(s.intro) || !Ok(s.main)) return 0;
            Ap end{};                                                    // main carries us up to 3 m back: there must be floor, as the game asks before its own (1722C7738618290B)
            if (!EntryInAp(s.main, s.main.secs - kSaveEnd, ap, end)) return 0;
            end = ToWorld(ap, end);
            const uint64_t spot = MEMORY::ALLOC_VECTOR(Vector3(end.x, end.y, end.z));
            if (!spot || spot == ~0ull || !DC::BoolResult(DC::Call<"is-point-on-nav-mesh?">(spot, 0.3f, 1.0f, kPlayer))) return 0;
            const Transform me = LOCATOR::GET_TRANSFORM(kPlayer);
            float at = 0.0f, off = 1.0e9f, turn = 0.0f;
            for (float x = 0.0f; x <= s.intro.secs - 0.2f; x += 0.05f) {
                Ap p{};
                if (!EntryInAp(s.intro, x, ap, p)) continue;
                p = ToWorld(ap, p);
                const float d = std::hypot(p.x - me.Position.x, p.z - me.Position.z);
                if (d < off) { off = d; at = x; turn = YawGapDeg(p.yaw, YawOf(me.Rotation.x, me.Rotation.y, me.Rotation.z, me.Rotation.w)); }
            }
            left = s.intro.secs - kSaveLead - at;
            const bool low = DC::Call<"player-is-crouched?">() == 1;
            DC::Call<"holster-player-weapon-instantly">(0.0f, 0ull);
            if (!Play(s.intro, (std::min)(0.3f, left), Phase(s.intro, at), FrameOf(ap))) return 0;
            g_rise = { &s.intro, left, low, &s, npc };
            g_vicIgnore = npc;
            TO1_LOG("[pull] the game's own rescue %u: we step in from %.2f s, %.2f m / %.0f deg from us\n", row, at, off, turn);
            return row;
        }

        // the intro, then our main clip in the moment in which his PC starts the other two halves
        void StepSave(float dt)
        {
            const Save& s = *g_rise.save;
            DC::Call<"player-ignore-object-collision">(g_rise.foe);      // each frame, as in StepMove
            Ap ap{};
            bool runs = false;
            const uint32_t row = Offer(ap, runs);
            const bool his = row && &kSaves[row - 1] == &s;
            if (g_rise.clip == &s.intro) {
                if (g_rise.left > 0.0f) return;
                if (his && Play(s.main, kSaveLead, 0.0f, FrameOf(ap))) { g_rise.clip = &s.main; g_rise.left = s.main.secs - kSaveEnd; }
                else TO1_LOG("[pull] the game's own rescue: he is not held any more\n");
                return;
            }
            if (his && runs) g_rise.wait = 0.3f;                         // his word stops before our clip does only when the rescue broke off
            else if ((g_rise.wait -= dt) <= 0.0f && g_rise.left > 0.0f) {
                TO1_LOG("[pull] the game's own rescue does not run on his PC (any more): we stop\n");
                g_rise.left = 0.0f;
            }
        }

        void StartFall()
        {
            const Clip& fall = DC::Call<"player-is-crouched?">() == 1 && Ok(kFallCrouch) ? kFallCrouch : kFallStand;
            if (Ok(fall) && Play(fall, 0.15f, 0.0f, 0)) { g_dn.clip = &fall; g_dn.fallLeft = kFallS; g_dn.stood = LOCATOR::GET_TRANSFORM(kPlayer).Position; }
            TO1_LOG("[downed-anim] down: %s\n", g_dn.clip ? fall.name : "no fall clip on our player");
        }

        void StartLying()
        {
            g_dn.clip = &kLying; g_dn.lost = 0.0f;
            Play(kLying, kLieBlend, Phase(kLying, g_dn.at), 0);
        }

        // The engine's own prone. Only after the fall: at once it would skip the clip. Put back when he is out of it and still for a moment, never
        // while a drop carries him.
        void KeepProne(float dt)
        {
            if (Lying()) { g_dn.stands = 0.0f; return; }
            g_dn.stands = Settled() ? g_dn.stands + dt : 0.0f;
            if (g_dn.stands < 0.3f) return;
            g_dn.stands = 0.0f;
            DC::Call<"player-force-prone">();
        }
        void GoProne(const char* why)
        {
            g_dn.prone = true;
            TO1_LOG("[downed-anim] the engine's own prone: %s\n", why);
        }

        void EndMove(bool abort, const char* why)
        {
            if (!g_mv.on) return;
            if (ENTITY::DOES_EXIST(kPlayer)) {
                if (abort) Stop(g_mv.helper->clip, 0.3f);
                DC::Call<"player-ignore-object-collision">(0ull);
            }
            TO1_LOG("[downed-anim] reviver half %s ended at %.2f s: %s\n", g_mv.helper->clip.name, g_mv.t, why);
            g_mv = Move{};
        }

        // hold the hands-on frame until the hold completes, run the pull, cut before its walk-off
        void StepMove(float dt)
        {
            if (!g_mv.on) return;
            const Helper& h = *g_mv.helper;
            g_mv.t += dt;
            if (g_mv.t > h.cutS + 30.0f) { EndMove(true, "no hold end"); return; }   // never a stuck move (the lock below)
            // the clip shares the body with live input after the hold too; the lists of one frame add up (exe+158B950), so the hold's button stays live
            DC::Call<"joypad-disable-all-commands-except">(SID("camera"), SID("pause"));
            DC::Call<"player-ignore-object-collision">(PartnerCopy());    // each frame: the sweep of a clip with an apReference ends by emptying it (exe+1D3B650)
            if (g_mv.t < g_mv.pullAt) {
                if (g_mv.t < h.freezeS) return;
                if (!g_mv.frozen) { Speed(h.clip, 0.0f); g_mv.frozen = true; g_mv.liveT = 0.0f; }
                else { g_mv.liveT += dt; PhaseTo(h.clip, LiveS(h.freezeS, h.live, g_mv.liveT)); }
            } else if (g_mv.t < g_mv.pullAt + h.cutS - h.freezeS) {
                if (g_mv.pulling) return;
                g_mv.pulling = true;
                const Vector3 me = LOCATOR::GET_TRANSFORM(kPlayer).Position;
                TO1_LOG("[downed-anim] reviver half at the pull (%.2f s): %.2f m from its ap (helper 0: ~0.75, the other ~1.1)\n", g_mv.t,
                    me.distance(Vector3(g_mv.ap.x, g_mv.ap.y, g_mv.ap.z)));
                Speed(h.clip, 1.0f);
                g_mv.frozen = false;
            } else {
                Stop(h.clip, 0.4f);
                EndMove(false, "pull done");
            }
        }
    }

    // ------------------------------------------------------------------ down
    void OnDown()
    {
        EndMove(true, "we went down");
        EndRise(0.1f);
        g_dn = Down{};
        if (!ENTITY::DOES_EXIST(kPlayer)) return;
        g_dn.on = true;
        DC::Call<"character-abort-additive-hit-reaction">(kPlayer, 0.1f);   // the downing hit's own flinch
    }

    void TickDown(float dt, float held)
    {
        if (!ENTITY::DOES_EXIST(kPlayer)) return;
        g_dn.ticked = true;
        DC::Call<"player-disable-auto-stand-up">();
        DC::Call<"player-disable-push-by-npc">();
        if (InEnemyMove()) {                                    // it began before we went down: a clip would lie over it, so he falls after it
            if (g_dn.clip) Stop(*g_dn.clip, 0.1f);
            g_dn = Down{};
            g_dn.on = g_dn.ticked = true;
            return;
        }
        // the damage is the health hook's; these keep the reactions to it off the body
        DC::Call<"player-disable-flinches">();
        DC::Call<"player-disable-near-miss-reactions">();
        DC::Call<"player-suppress-hit">(0.5f);
        DC::Call<"player-suppress-full-body-hit">(0.5f);
        DC::Call<"camera-set-overlay">(kLyingCamera);
        if (!(held > 0.0f)) { ClearVicIgnore(); g_dn.from = -1.0f; }
        else if (!g_vicIgnore) {
            const Vector3 me = LOCATOR::GET_TRANSFORM(kPlayer).Position;
            g_vicIgnore = PartnerBody(me);
            if (g_vicIgnore) DC::Call<"player-ignore-object-collision">(g_vicIgnore);   // his copy kneels at our side: it must not shove us
            if (g_dn.from < 0.0f) g_dn.from = WalkInStartS(g_vicIgnore ? me.distance(LOCATOR::GET_TRANSFORM(g_vicIgnore).Position) : 0.0f);
        }
        if (g_dn.pending) {
            if (!Settled()) return;
            g_dn.pending = false;
            if (Lying()) GoProne("he lay already");
            else StartFall();
            return;
        }
        if (g_dn.prone) { KeepProne(dt); return; }
        if (g_dn.fallLeft > 0.0f && (g_dn.fallLeft -= dt) > 0.0f) return;
        if (g_dn.clip != &kLying) {
            if (g_dn.clip) TO1_LOG("[downed-anim] he lies %.2f m from where he stood (nothing in the way: about 0.76)\n", LOCATOR::GET_TRANSFORM(kPlayer).Position.distance(g_dn.stood));
            if (Ok(kLying)) StartLying();
            else GoProne("no lying clip on our player");
            return;
        }
        const bool playing = DC::Call<"get-animation-playing?">(kPlayer, kLying.sid, kLayer) == 1;
        g_dn.lost = playing ? 0.0f : g_dn.lost + dt;
        g_dn.sinceReplay += dt;
        switch (KeepHold(playing, playing || Settled(), g_dn.lost, g_dn.sinceReplay, g_dn.replays)) {
        case Hold::Replay:
            ++g_dn.replays; g_dn.sinceReplay = 0.0f;
            TO1_LOG("[downed-anim] the lying clip is put back (%d of %d)\n", g_dn.replays, kMaxReplays);
            StartLying();
            return;
        case Hold::Lost: g_dn.clip = nullptr; GoProne("the lying clip does not stay"); return;
        case Hold::Wait: return;
        case Hold::Keep: break;
        }
        g_dn.liveT = held > 0.0f ? 0.0f : g_dn.liveT + dt;
        g_dn.at = Follow(g_dn.at, held > 0.0f ? HelpedS(g_dn.from, (std::min)(held, 1.0f) * kReviveSeconds) : LiveS(kLieS, kLieLive, g_dn.liveT), dt);
        Speed(kLying, 0.0f);
        PhaseTo(kLying, g_dn.at);
    }

    void OnUp(bool low)
    {
        const Down d = g_dn;
        g_dn = Down{};
        if (!ENTITY::DOES_EXIST(kPlayer)) return;
        if (d.clip == &kLying && d.at >= kOnKneesS) {           // helped up, or as good as: his half plays on
            Speed(kLying, 1.0f);
            g_rise = { &kLying, kStandsS - d.at, low };
        }
        else if (d.clip == &kLying && Ok(kGetUpProne) && Play(kGetUpProne, 0.3f, 0.0f, 0)) g_rise = { &kGetUpProne, kGetUpProne.secs, low };
        else {                                                  // still falling, or in the engine's prone: its own stance change is enough
            if (d.clip) Stop(*d.clip, 0.4f);
            ClearVicIgnore();
            Rise(low, d.prone);
        }
        TO1_LOG("[downed-anim] up from %.2f s: %s, then %s\n", d.at, g_rise.clip ? g_rise.clip->name : d.prone ? "out of the engine's prone" : "no clip", low ? "crouch" : "stand");
    }

    void OnDead()
    {
        EndMove(true, "we die");
        EndRise(0.1f);
        ClearVicIgnore();
        // from the ground slowly: the engine's death starts from a standing body
        if (g_dn.clip && ENTITY::DOES_EXIST(kPlayer)) Stop(*g_dn.clip, 0.8f);
        g_dn = Down{};
    }

    // ------------------------------------------------------------------ revive
    void ReviveBegin()
    {
        EndMove(true, "a new hold");
        if (g_rise.clip == &kPull || g_rise.save) { EndRise(0.1f); ClearVicIgnore(); }     // its end would force a stance over the hold
        if (!ENTITY::DOES_EXIST(kPlayer)) return;
        const Helper* h = nullptr;
        for (const Helper& x : kHelpers) if (Ok(x.clip)) { h = &x; break; }
        const Transform me = LOCATOR::GET_TRANSFORM(kPlayer);
        const StringId64 body = PartnerBody(me.Position);
        if (!h || !body) return;                                // ReviveTick crouches
        Move m;
        m.on = true; m.helper = h;
        const Transform b = LOCATOR::GET_TRANSFORM(body);
        const Ap his{ b.Position.x, b.Position.y, b.Position.z, YawOf(b.Rotation.x, b.Rotation.y, b.Rotation.z, b.Rotation.w) };
        const float dx = me.Position.x - his.x, dz = me.Position.z - his.z;
        const bool walk = h->place == Place::Walk;
        m.ap = walk ? his : FaceAp(his, me.Position.x, me.Position.z);
        if (walk) m.t = WalkInStartS(std::sqrt(dx * dx + dz * dz));
        Ap p{};                                                 // the clip's root at m.t, in ap space
        const bool native = EntryInAp(h->clip, m.t, m.ap, p);
        if (!native) p = StartInAp(*h, m.t);
        if (walk) m.ap.yaw = his.yaw + SideTurn(std::atan2(dx, dz) - std::atan2(p.x, p.z) - his.yaw);
        const Ap start = ToWorld(m.ap, p);
        const uint64_t bf = FrameOf(m.ap);
        g_mv = m;
        DC::Call<"holster-player-weapon-instantly">(0.0f, 0ull);
        DC::Call<"player-ignore-object-collision">(body);
        const float off = std::sqrt((me.Position.x - start.x) * (me.Position.x - start.x) + (me.Position.z - start.z) * (me.Position.z - start.z));
        const float dyaw = YawGapDeg(start.yaw, YawOf(me.Rotation.x, me.Rotation.y, me.Rotation.z, me.Rotation.w));
        if (!Play(h->clip, StartBlend(off, dyaw), Phase(h->clip, m.t), bf)) { EndMove(false, "params"); return; }
        TO1_LOG("[downed-anim] reviver half %s from %.2f s, held at %.2f s, start pose %.2f m / %.0f deg from us (%s), ap %.0f deg off his yaw\n",
            h->clip.name, m.t, h->freezeS, off, dyaw, native ? "get-animation-entry" : "clip data", YawGapDeg(m.ap.yaw, his.yaw));
    }

    void ReviveTick()                                           // the move's own clock runs in Tick, also after the hold
    {
        if (!g_mv.on) DC::Call<"player-force-crouch">();        // no clip: down to him all the same
    }

    void ReviveEnd(bool completed)
    {
        if (!g_mv.on) return;
        if (!completed) { EndMove(true, "hold stopped"); return; }
        g_mv.pullAt = g_mv.t;                                   // the pull runs on in Tick
    }

    bool ReadFrame(uint64_t bf, Ap& out)
    {
        float f[16];
        if (!bf || bf == ~0ull || !SafeRW(bf + 0x10, f, sizeof f, false)) return false;
        const Quaternion pq(f[4], f[5], f[6], f[7]), q = pq * Quaternion(f[12], f[13], f[14], f[15]);
        const Vector3 pos = Vector3(f[0], f[1], f[2]) + pq.rotate(Vector3(f[8], f[9], f[10]));
        const float n = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
        out = { pos.x, pos.y, pos.z, YawOf(q.x, q.y, q.z, q.w) };
        return n > 0.9f && n < 1.1f && std::isfinite(out.x) && std::isfinite(out.y) && std::isfinite(out.z) && std::isfinite(out.yaw);
    }

    bool SavesHere() { return g_paks.here; }
    bool Busy() { return g_rise.clip != nullptr; }

    uint32_t Pull(StringId64 npc, bool save, float& left)
    {
        if (g_mv.on || g_rise.clip || !Settled()) return 0;
        if (save) if (const uint32_t row = BeginSave(npc, left)) return row;
        if (!Ok(kPull)) return 0;                                           // without the clip the enemy lets go all the same
        const Vector3 me = LOCATOR::GET_TRANSFORM(kPlayer).Position, e = LOCATOR::GET_TRANSFORM(npc).Position;
        const float dx = e.x - me.x, dz = e.z - me.z;
        Ap ref{};
        const float at = PullStart(std::sqrt(dx * dx + dz * dz), ref);
        const Ap ap = ToWorld({ me.x, me.y, me.z, std::atan2(dx, dz) }, ref);
        const uint64_t bf = FrameOf(ap);
        const bool low = DC::Call<"player-is-crouched?">() == 1;
        DC::Call<"holster-player-weapon-instantly">(0.0f, 0ull);
        if (Play(kPull, 0.15f, Phase(kPull, at), bf)) g_rise = { &kPull, kPullCut - at, low };     // Tick locks the input, ends the clip and gives the stance back
        return 0;
    }

    void Tick(float dt)
    {
        LoadSaves(dt);
        const bool ownMelee = (g_rise.clip == &kPull || g_rise.save) && DC::Call<"character-in-melee-attack?">(kPlayer) == 1;    // the same button can start a grab of our own
        if (((g_mv.on || g_rise.clip) && InEnemyMove()) || ownMelee) {      // a grab or strike during the pull or the rise: the same rule as on the ground
            EndMove(true, "an enemy's move has us");
            EndRise(0.1f);
            ClearVicIgnore();
            return;
        }
        if (g_dn.on && !g_dn.ticked) TickDown(dt, 0.0f);         // the run is lost and nobody ticks our down any more: he lies on till the end
        g_dn.ticked = false;
        StepMove(dt);
        if (g_rise.left <= 0.0f) return;
        g_rise.left -= dt;
        if (g_rise.save) StepSave(dt);
        if (g_rise.left > 0.0f) { DC::Call<"joypad-disable-all-commands-except">(SID("camera"), SID("pause")); return; }
        const bool low = g_rise.low;
        EndRise(0.35f);
        ClearVicIgnore();
        Rise(low, false);
    }

    void Reset()
    {
        EndMove(true, "reset");
        EndRise(0.35f);
        ClearVicIgnore();
        if (g_dn.clip && ENTITY::DOES_EXIST(kPlayer)) Stop(*g_dn.clip, 0.2f);
        if (g_dn.prone && ENTITY::DOES_EXIST(kPlayer)) Rise(false, true);
        g_dn = Down{};
        std::memset(g_ok, 0, sizeof g_ok);
        g_paks = {};
    }
}
