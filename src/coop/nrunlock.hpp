// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#pragma once

#include <cstdint>

// every No Return character is selectable while a run is being set up from the MULTIPLAYER page,
// and only then. Nothing is written: stat-value? answers 1 for the 10 character unlock stats while the window is
// open (see nrunlock-logic.hpp). Closed from the run commit (PushNext(9)) until the player exists, in a run, and
// outside the flow. Saves / trophies / skin-seen for a run with a borrowed character: coop/nrgate.
namespace coop::nrunlock {
    void Update(bool inPnrFlow, bool inWorld, bool reachedRun = false);   // mpmenu, every frame and when the flow starts / ends; + reachedRun
    void OnRunLoad();                                  // right before PushNext(9) really loads the run
    bool Active();                                     // the override is on now
    uint64_t StatValue(uint64_t key, uint64_t value);  // the stat-value? hook: the answer a script gets
    bool RealUnlocked(int charId);                     // the save's own answer for a menu id 0..11 (never overridden)
    bool RefuseLoad(int32_t pending, bool daily);      // F3: override off and pending (RogueRunInfo+0x1C) really locked; + daily
}
