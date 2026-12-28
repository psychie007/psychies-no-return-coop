// Ported from Twelve Weeks (https://github.com/kelliex3/Twelve-Weeks, tools/ext/downed_vox.c @ a3ed041).
// Copyright (C) Kellie and the Twelve Weeks contributors. GPL-3.0 with the attribution term in NOTICE.
// Modified for Psychies No Return Co-op on 2026-12-27: two players, our own body's voice only (NEVT_COOP_VOX forwards it), DC natives. Terms for the changes: NOTICE-PSYCHIES.
//
// DOWNED + REVIVE, the ui part of coop/downed.hpp: the button, the voice, the text line. Drawn in coop.cpp. Game thread only.
#include "engine/script.hpp"
#include "coop/downed.hpp"
#include "coop/downed-hud-logic.hpp"
#include "coop/audiosync.hpp"
#include "coop/coop.hpp"
#include "log.hpp"

#include <Windows.h>

namespace coop::downed::ui {

    namespace {
        constexpr auto kPlayer = SID("player");
        float      s_clock = 0.0f;          // game seconds (stands still while paused)
        VoxCadence s_cad;
        float      s_spokeUntil = -1.0f;    // a line of ours may still play until then (TW spoke_until, 3 s)

        uint32_t Rnd()
        {
            static uint32_t s = GetTickCount();
            s = s * 1664525u + 1013904223u;
            return s >> 8;
        }

        bool KeyDown(int vk)                // only while the game window has focus
        {
            if (!(GetAsyncKeyState(vk) & 0x8000)) return false;
            DWORD pid = 0;
            if (HWND fg = GetForegroundWindow()) GetWindowThreadProcessId(fg, &pid);
            return pid == GetCurrentProcessId();
        }
    }

    void Tick(float dt)
    {
        if (dt > 0.0f && dt < 1.0f) s_clock += dt;
        const bool exists = ENTITY::DOES_EXIST(kPlayer);
        const State self = SelfState();
        if (self != State::Down || !exists || coop::RunEnds()) {
            if (self == State::Up && exists && s_spokeUntil > s_clock) DC::Call<"stop-speaking">(kPlayer);   // not when dead: it would cut the death scream
            Reset();
            return;
        }
        if (SelfRevive() > 0.0f) { s_cad = {}; return; }       // silent while he is helped up, a line that plays ends by itself
        if (!VoxDue(s_cad, s_clock, Rnd())) return;
        const bool busy = DC::BoolResult(DC::Call<"is-speaking?">(kPlayer));
        if (!busy) {
            static unsigned s_turn = 0;
            const uint64_t line = VoxLine(audio::LocalVoice(), s_turn++);
            DC::Call<"say">(kPlayer, line, 2ull, 0ull);
            s_spokeUntil = s_clock + 3.0f;
            static int s_logs = 0;
            if (s_logs < 40) { ++s_logs; TO1_LOG("[downed] we groan (%016llX)\n", static_cast<unsigned long long>(line)); }
        }
        VoxAfter(s_cad, busy, s_clock, Rnd());
    }

    // No pause test: the core skips the hold while the game stands still.
    // 'interact alone is active only on the press frame of a pad. shortcut: E is not the player's own binding, drop it once a log shows
    // that 'interact-hold answers on a keyboard.
    bool ReviveHeld()
    {
        const bool command = DC::JOYPAD_COMMAND_ACTIVE(SID("interact-hold"));
        const bool held = command || KeyDown('E');
        static bool s_seen[2] = {};         // both can come in one hold: the command may turn on later than the key
        if (held && Reviving() && !s_seen[command]) {
            s_seen[command] = true;
            TO1_LOG("[downed] the revive is held by %s\n", command ? "'interact-hold" : "the E key");
        }
        return held;
    }
    bool PullPressed() { return ReviveHeld() || DC::JOYPAD_COMMAND_ACTIVE(SID("interact")); }

    const char* TagLine(bool self)
    {
        static char s_tag[2][24];
        const bool down = (self ? SelfState() : PartnerState()) == State::Down && !coop::RunEnds();
        return TagText(s_tag[self], sizeof s_tag[0], down, self ? SelfLeft() : PartnerLeft(), self ? SelfRevive() : PartnerRevive()) ? s_tag[self] : nullptr;
    }

    void Reset()
    {
        s_cad = {};
        s_spokeUntil = -1.0f;
    }
}
