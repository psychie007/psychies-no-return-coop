// Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
#pragma once

#include <cstdint>

// Music and enemy voice lines for the joined player.
//  - Music: the joined player's own music director never sees combat (their enemies are copies
//    with the AI off), so they only heard ambience. The host sends its current music playlist
//    (get-current-music-playlist) and the joined player's game plays it (play-music-stinger).
//  - Voice lines : every AI bark and dialog line goes through VoxController::PlayVoxInternalNoLock
//    (tlou-ii.exe+331620). The host hooks it, maps the speaker's ProcessId to the enemy and sends
//    (enemy, line); the joined player's copy says it.
//  - Attached sounds : SoundInitAttached (exe+1DD7630) sees every footstep / foley / melee / reload sound. While
//    connected, our player's one-shots (and on the host its enemies') go to the partner (NEVT_COOP_SFX); the partner's
//    copy of that character plays them at the same joint.
namespace coop::audio {

    void NotePartnerSpawn(uint64_t sid); // game thread, bridge to next audio tick
    void InstallVoxHook();                                 // once at startup (cheap when not hosting)
    void Tick();                                           // main thread, from Tick
    void OnMusic(uint8_t senderSlot, const uint8_t* data, uint8_t size);   // joined player
    uint64_t LocalVoice(); // zero when player or voice controller is unavailable
    bool PlayPartnerWarning(uint8_t senderSlot, uint64_t line, uint64_t voice); // true when requested
    void OnVox(uint8_t senderSlot, const uint8_t* data, uint8_t size);     // joined player
    void OnSfx(uint8_t senderSlot, const uint8_t* data, uint8_t size);     // both ways
    void OnFootstep(uint8_t senderSlot, const uint8_t* data, uint8_t size);   // both ways
    void OnAnimSfx(uint8_t senderSlot, const uint8_t* data, uint8_t size);    // both ways
    void OnObjSfx(uint8_t senderSlot, const uint8_t* data, uint8_t size);     // both ways
    void OnAudioState(uint8_t senderSlot, const uint8_t* data, uint8_t size); // both ways (music level, spotted stinger)
    // game thread (TickWorkbench): bench = our bench (0 = none); ours = our table weapon / parts / tools while we
    // use it (their anim sounds go out as NEVT_COOP_OBJSFX on the bench); mirror = the partner's bench objects here (its
    // props, our tools while mirrored): their own anim sounds are skipped, the sender's arrive instead. 0 = none.
    void SetWorkbenchObjects(uint64_t bench, const uint64_t ours[3], const uint64_t mirror[3]);
    void Reset();                                          // session ended
}
