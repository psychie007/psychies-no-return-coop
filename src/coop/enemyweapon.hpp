// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#pragma once

#include <cstdint>

#include "coop/pidtrack.hpp"

// a follower (the partner's copy of a host enemy) is given the host enemy's weapon with
// npc-give-weapon (exe+63D050), which fails when the copy already holds that id. So the decision
// is made once per weapon id -- never a retry loop -- and only a real new object (a different
// ProcessId) needs it again. Pure, offline-tested (psychies/tests/test_pose.cpp).
namespace coop::enemyweapon {

    // A decision is due: the host's enemy holds a weapon that was not decided for yet.
    inline bool GiveDue(uint64_t hostWeapon, uint64_t givenWeapon) { return hostWeapon != 0 && givenWeapon != hostWeapon; }

    // Makes the one decision for hostWeapon. True = run npc-give-weapon (the copy holds something else).
    inline bool DecideGive(uint64_t hostWeapon, uint64_t& givenWeapon, uint64_t currentWeapon)
    {
        givenWeapon = hostWeapon;
        return currentWeapon != hostWeapon;
    }

    // Verdict::Replaced (a new game object) needs its weapon again; heap compaction never does.
    inline void OnPidVerdict(coop::pidtrack::Verdict v, uint64_t& givenWeapon)
    {
        if (v == coop::pidtrack::Verdict::Replaced) givenWeapon = 0;
    }
}
