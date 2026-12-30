// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#pragma once

#include <cstdint>

// Psychies No Return Co-op: the Steam lobby.
//
// A friends-only Steam lobby for two says who plays together. The host opens it (the
// MULTIPLAYER menu), invites through Steam's own invite window, and a friend joins by
// accepting the invite in Steam (pop-up or chat), with "Join Game" in the friends list, or by
// being started from an invite while the game was closed ("+connect_lobby").
//
// The lobby is only the "who": the game session (net-session) still runs over Steam messages.
// The host advertises in the lobby data whether its session is up; a guest in the lobby connects
// to the lobby's owner when it is, and again if it drops while both stay in the lobby.
namespace coop::lobby {

    // Every frame, from coop::Tick. `clock` is co-op real time; the session flags describe the
    // net session (running / we host it).
    // `accept` is asked only while an accepted Steam invite waits.
    enum class Accept { Join, Later, No };
    void Tick(float clock, bool sessionRunning, bool sessionIsHost, Accept (*accept)());

    // An invite counts in the menus and in our own mode's run. In the Story or in the game's own No Return it is dropped,
    // and while something loads (no player, no menu page) it waits until we know where we are.
    inline Accept AcceptInvite(bool player, bool ourRun, bool menuPage)
    {
        return player ? (ourRun ? Accept::Join : Accept::No) : (menuPage ? Accept::Join : Accept::Later);
    }

    void Host();      // open our lobby (no-op if we already have one or are in someone else's)
    void Invite();    // Steam's invite window for our lobby; opens the lobby first if needed
    void Leave();     // leave the lobby (F6)

    bool InLobby();                  // in a lobby, ours or someone else's
    bool IsLobbyHost();              // the lobby is ours
    int  MemberCount();
    // The other player in the lobby (the friend for the host, the host for a guest); 0 while
    // nobody else is in it.
    uint64_t PartnerId();

    // Guest only: the host's Steam id when we should connect to its session now (the host's
    // session is up, ours is not, and the last try was a few seconds ago); 0 otherwise.
    uint64_t TakeConnectCue(float clock, bool playerExists = true);
    void SuppressReconnect();
    void FreshStart();
    // True once after joining someone's lobby while a session of our own was running: the caller
    // ends that session first.
    bool TakeLeaveSessionCue();

    // One short line for the status overlay ("" when there is nothing to say).
    const char* StatusLine();
}
