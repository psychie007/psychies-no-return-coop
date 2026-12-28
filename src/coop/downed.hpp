#pragma once
// DOWNED + REVIVE for two players in No Return: a killing hit puts you on the ground. There you can't move, enemies leave
// you alone and nothing hurts you, but the clock runs. Your partner holds Interact to help you up.
// An enemy that holds you in a grab you can still win: your partner presses Interact behind it and pulls it off.
// Based on Twelve Weeks by Kellie - https://github.com/kelliex3/Twelve-Weeks (GPL-3.0, see NOTICE). Rules: downed-rules.hpp.
// Copyright (C) Kellie and the Twelve Weeks contributors. Modified for Psychies No Return Co-op on 2026-12-27. Terms for the changes: NOTICE-PSYCHIES.
//   core  downed.cpp       going down (health hook), the clock, getting up, dying, our hold on the partner
//   anim  downed-anim.cpp  our own player only; the pose stream shows it on the other PC
//   ui    downed-ui.cpp    the button, voices, texts; drawn in coop.cpp
// Game thread, except what says "any thread".

#include <cstdint>
#include "coop/downed-rules.hpp"
#include "sid/sid.hpp"

namespace coop::downed {
    void  Tick(float dt);                 // every frame from coop::Tick (g_clock's delta: 0 while the game stands still)
    CoopDownState LocalState();           // for the State packet

    State SelfState();                    // any thread. Up also outside an encounter
    State PartnerState();                 // any thread. Up when unknown
    float SelfLeft();                     // seconds, 0 when not down
    float SelfShare();                    // 0..1 of the whole bleed-out
    float SelfRevive();                   // 0..1: his hold on us
    float PartnerLeft();
    float PartnerShare();
    float PartnerRevive();                // 0..1: our hold on him
    bool  Reviving();
    bool  CanStartRevive();               // the prompt shows
    StringId64 PartnerCopy();             // his body in our game, 0 = none
    StringId64 PullPrompt();              // the enemy we can pull off him now, 0 = none
    uint64_t   EnemyMoveFlags();          // attack_def +0x60 of the enemy's move on us, 0 = none

    // ---- the health hook (net-hooks.cpp), any thread
    void    NoteAttack(uint32_t kind, bool finisher);   // hk_MeleeHit: this attack on our player is being dealt; kind = AttackInfo +0x18
    void    AttackDone();                 // ... and is over
    HookAct HookHit(float amount, bool blast, bool bullet);             // our own player's health only. Absorb: amount 0. Catch: HookCatch if it left under 1
    bool    HookCatch();                  // true = we are down: put 1 health back
    void    NoteHurt();                   // our health went down past the hook (ApplyHurt's no-flinch write): ends our hold

    namespace anim {
        struct Ap;                        // downed-anims.hpp
        void OnDown();                    // onto the ground
        void TickDown(float dt, float held);   // every frame while down. held: his hold on us 0..1 (over 1 = done), 0 = nobody holds us
        void OnUp(bool low);              // low: into a crouch
        void OnDead();                    // we die on the ground
        void ReviveBegin();               // our reviver motion at his copy
        void ReviveTick();
        void ReviveEnd(bool completed);
        // Our hands on the enemy that holds him. save: we stand right for the game's own rescue; it answers that one's row in kSaves + 1 and how
        // long our intro still takes, or 0: the short pull.
        uint32_t Pull(StringId64 npc, bool save, float& left);
        bool Busy();                      // such a clip or the rise runs
        bool SavesHere();                 // the clips of the game's own rescue are loaded
        // a BoundFrame's place in the world (exe+133DB30): +0x10 parent pos, +0x20 parent quat, +0x30 local pos, +0x40 local quat
        bool ReadFrame(uint64_t bf, Ap& out);
        void Tick(float dt);              // every frame, all states: the ends of the rise and of the reviver motion
        void Reset();                     // stop everything (Hideout, level change, run over)
    }

    namespace ui {
        void  Tick(float dt);             // from DrawOverlay: voices
        bool  ReviveHeld();               // the revive button is held this frame
        bool  PullPressed();              // ... or pressed on a pad
        const char* TagLine(bool self);   // "DOWNED 23s" / "REVIVING 60% (23s)" / nullptr
        void  Reset();
    }
}
