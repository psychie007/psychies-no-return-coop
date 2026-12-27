// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#pragma once
// what a partner copy (a puppet replay slot) animates from when no fresh list was replayed
// this frame. Pure, no game state, so it is unit-tested offline (psychies/tests/test_animbase.cpp).
//
// The fresh-list replay (and its re-acquire hysteresis) in hk_CreateAnimCmds runs first and returns
// before this is asked. Before this, a cross-rig copy (its lists are all refused at the rig gate,
// so it never gets a stamp or a last-good list) and every copy before its first list got the bind
// pose: an A-pose, and the 25 unmapped joints at bind every frame. They now get the engine's own
// animation; ApplyRxPose still writes the mapped pose over it after post-anim.
#include <cstddef>

// How long a copy may hold its last pose before a dead stream is released to native anims.
inline constexpr long kAnimStaleMs = 1500;

enum class AnimBaseAction { Hold, Native, Replay, Bind };

// The dead-slot release: the stream had an accepted list, it is stale, and the slot itself is gone.
inline bool IsAnimRelease(long rxStampMs, long ageMs, bool streamAlive)
{
    return rxStampMs != 0 && ageMs >= kAnimStaleMs && !streamAlive;
}

// replayOrExec: this frame is already owned by a replay or execution stream (keep what it emits).
// ownRig: a co-op enemy copy on its own rig. crossRig: the copy's rig differs from the sender's.
// rxStampMs: when the last list was accepted (0 = never / cleared). rxLastLen: last-good dwords.
inline AnimBaseAction DecideAnimBase(bool replayOrExec, bool ownRig, bool crossRig, long rxStampMs, long ageMs,
                                     bool streamAlive, size_t rxLastLen)
{
    if (replayOrExec) return AnimBaseAction::Hold;
    if (ownRig) return AnimBaseAction::Native;
    if (crossRig) return AnimBaseAction::Native;   // never replay a stale list latched before puppetSkel was learned
    if (IsAnimRelease(rxStampMs, ageMs, streamAlive)) return AnimBaseAction::Native;
    if (rxLastLen > 0) return AnimBaseAction::Replay;
    if (rxStampMs == 0) return AnimBaseAction::Native;
    return AnimBaseAction::Bind;   // same rig, a list was accepted but none ever replayed: fallback only
}
