#pragma once
// Ported from Twelve Weeks (https://github.com/kelliex3/Twelve-Weeks, tools/ext/downed_vox.c @ a3ed041).
// Copyright (C) Kellie and the Twelve Weeks contributors. GPL-3.0 with the attribution term in NOTICE.
// Modified for Psychies No Return Co-op on 2026-12-27: pure helpers for coop/downed-ui.cpp, single player effort events chosen by voice. Terms for the changes: NOTICE-PSYCHIES.
//
// The text over a downed player and when he groans. Pure: psychies/tests/test_downed_hud.cpp.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include "coop/callout-logic.hpp"

namespace coop::downed::ui {

    // Whole seconds, rounded up so "1s" shows until it ends.
    inline int BleedSecs(float left) { return left > 0.0f ? static_cast<int>(std::ceil(left - 1e-4f)) : 0; }

    // The line on the name tag, the pointer and the banner. False (out untouched) when not down. During a hold the time stays in sight: it stands still.
    inline bool TagText(char* out, size_t n, bool down, float left, float revive)
    {
        if (!down) return false;
        if (revive > 0.0f) snprintf(out, n, "REVIVING %d%% (%ds)", static_cast<int>((std::min)(revive, 1.0f) * 100.0f + 0.5f), BleedSecs(left));
        else snprintf(out, n, "DOWNED %ds", BleedSecs(left));
        return true;
    }

    // from Twelve Weeks tools/ext/downed_vox.c:49-79 @ a3ed041 (dv_one): a groan every 6-11 s. Seconds; rnd = any fresh random number.
    struct VoxCadence { float next = -1.0f; };    // -1: a new down
    inline bool VoxDue(VoxCadence& c, float now, uint32_t rnd)
    {
        if (c.next < 0.0f) c.next = now + 2.6f + (rnd % 2000) * 0.001f;     // TW DV_FIRST_MS: the downing scream owns the first moments
        return now >= c.next;
    }
    // After VoxDue. busy = he is speaking, nothing was said: again in 0.7 s.
    inline void VoxAfter(VoxCadence& c, bool busy, float now, uint32_t rnd) { c.next = now + (busy ? 0.7f : 6.0f + (rnd % 5000) * 0.001f); }

    constexpr uint64_t kVoxBreathHurt = 0x5A1A4CD502A55BC5ull;   // 'vox-eff-gen-brth-fight-injrd: Bill and Marlene have no take
    constexpr uint64_t kVoxBleedOut   = 0xEBED34FEC52C7864ull;   // 'vox-eff-gen-death-bleed-out: Tommy and Joel have no take
    // say() can't tell that a take is missing, so those four always get their other line; everyone else takes turns.
    constexpr uint64_t VoxLine(uint64_t voice, unsigned turn)
    {
        using callouts::Hash;
        if (voice == Hash("tommy") || voice == Hash("joel")) return kVoxBreathHurt;
        if (voice == Hash("bill") || voice == Hash("marlene")) return kVoxBleedOut;
        return turn & 1 ? kVoxBreathHurt : kVoxBleedOut;
    }

}   // namespace coop::downed::ui
