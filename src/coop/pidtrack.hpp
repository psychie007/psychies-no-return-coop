// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
// ============================================================================
//  pidtrack.hpp -- is this game object still the same entity? (pure logic, no engine access)
//
//  The engine's heap compaction MOVES a game object (its pointer changes) but the entity keeps its
//  ProcessId (obj + 0x94). A real respawn / checkpoint reload makes a new object with a NEW ProcessId.
//  Pointer compares alone took every compaction for a respawn (30+ false "was replaced" take-overs,
//  60+ wiped combat poses). Callers: enemysync (followers, combat poses), see Follower / TickCombatStream.
// ============================================================================
#pragma once
#include <cstdint>

namespace coop::pidtrack {

enum class Verdict : uint8_t {
    Same,       // same pointer: nothing to do
    Relocated,  // new pointer, same ProcessId: the object moved -> just follow the pointer, keep every state
    Replaced,   // new pointer, different ProcessId: a real new entity -> reset
    Unknown,    // new pointer and a ProcessId could not be read (0): the caller decides (legacy: replaced)
};

inline Verdict Classify(uintptr_t oldPtr, uint32_t oldPid, uintptr_t newPtr, uint32_t newPid)
{
    if (!newPtr || !oldPtr || newPtr == oldPtr) return Verdict::Same;
    if (!oldPid || !newPid) return Verdict::Unknown;
    return oldPid == newPid ? Verdict::Relocated : Verdict::Replaced;
}

// an engine worker's own object against the key our last tick stored. The heap moves objects at the end of a frame (exe+14476D0),
// after our tick: in the next frame's anim jobs the object has a new address, the same ProcessId and the same FgAnimData. An address-only
// match lost that whole frame (the partner's copy showed its bind pose for one frame, the "ghost"). An id is never handed out twice
// (exe+133ECB0 counts up) and is 0 from the kill on, so another object at our old address never matches.
enum class Hit : uint8_t {
    No,
    Same,       // same address
    Moved,      // the heap moved it since our tick
    Lost,       // our process, but neither the address nor the anim data: not proven to be the same body, left alone
};
struct Ident { uintptr_t ac = 0, fg = 0; uint32_t pid = 0; };
inline Hit Match(const Ident& key, const Ident& live)
{
    if (!key.ac || !live.ac || key.pid != live.pid) return Hit::No;
    if (key.ac == live.ac) return Hit::Same;
    if (!key.pid) return Hit::No;                          // no id on either side: the address is all there is
    return key.fg && key.fg == live.fg ? Hit::Moved : Hit::Lost;
}

}   // namespace coop::pidtrack
