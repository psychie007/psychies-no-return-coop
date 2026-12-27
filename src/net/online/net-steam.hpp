// Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
#pragma once

#include <cstdint>

// Steam peer-to-peer for co-op, through the game's own steam_api64.dll (the game has already
// initialised Steam; nothing extra is installed or launched). ISteamNetworkingMessages picks a
// direct connection or a Valve relay, so nobody has to forward ports or know an IP address.
//
// A session with a user is opened implicitly by sending to them, so both sides "ping" the
// other first (see coop.cpp): the host pings every friend who is in this game, a joiner pings
// back, and from then on the two exchange the normal net protocol on channel 0.
namespace net::steam {

    bool Available();                     // exports resolved and the interfaces exist (lazy init)
    uint64_t MyId();
    const char* MyName();
    const char* FriendName(uint64_t id);


    // Unreliable, no Nagle, auto-restart broken sessions. Returns true when Steam accepted it.
    bool Send(uint64_t to, const void* data, int len, int channel);
    // Reliable and in order (Steam resends until it arrives), auto-restart broken sessions.
    bool SendReliable(uint64_t to, const void* data, int len, int channel);
    // One message from `channel`; returns its length (copied up to cap) or -1 if none.
    int Recv(int channel, void* buf, int cap, uint64_t* from);
    void DrainChannel(int channel);
    void Close(uint64_t peer);
    bool SessionStatusLine(uint64_t peer, char* buf, size_t cap);   // Steam's ping / quality / queue / route (false = no session)
    int SessionState(uint64_t peer);      // Steam's connection state with `peer` (3 = connected), -1 = unknown
    int LastSendResult();                 // EResult of the last failed Send (-1: Steam not ready / bad args)

    constexpr int kChannelGame = 0;       // net protocol packets
    constexpr int kChannelLink = 2;       // Psychies: the MULTIPLAYER page's link between lobby members

    // ---- Steam lobbies (Psychies No Return Co-op) --------------------------------------------
    // A friends-only Steam lobby says who plays together and carries Steam's own invites and the
    // friends list's "Join Game"; the game session itself still runs over the messages above.
    // Lobby calls are asynchronous: they return a call handle that PollCall checks each frame.
    // Everything here is a no-op / 0 when the lobby exports are missing (LobbiesAvailable false).
    bool LobbiesAvailable();
    uint64_t CreateLobby(int maxMembers);          // call handle for LobbyCreatedResult, 0 on failure
    uint64_t JoinLobby(uint64_t lobby);            // call handle for LobbyEnterResult, 0 on failure
    // 1 = finished (result copied to `out`), 0 = still running, -1 = failed or unknown call.
    int PollCall(uint64_t call, void* out, int size, int callbackId);
    void LeaveLobby(uint64_t lobby);
    uint64_t LobbyOwner(uint64_t lobby);
    int LobbyMemberCount(uint64_t lobby);
    uint64_t LobbyMember(uint64_t lobby, int index);
    bool SetLobbyData(uint64_t lobby, const char* key, const char* value);
    const char* LobbyData(uint64_t lobby, const char* key);   // "" when unset
    bool SetLobbyJoinable(uint64_t lobby, bool joinable);
    // Ask Steam to refresh this lobby's metadata. Optional export: false when it is missing.
    // A join can land before the host's keys have replicated; the caller retries LobbyData.
    bool RequestLobbyData(uint64_t lobby);
    bool OverlayEnabled();
    bool OpenInviteDialog(uint64_t lobby);         // Steam's own "invite friends" window for the lobby
    // An invite accepted (or "Join Game" clicked in the friends list) while the game runs: the
    // lobby id, once; 0 when none is waiting. Filled by a Steam callback on the game's thread.
    uint64_t TakeJoinRequest();
    // Steam started the game from an invite ("+connect_lobby <id>" on the command line): the
    // lobby id, once; 0 otherwise.
    uint64_t LaunchLobby();

    // Steamworks callback ids and results (Windows packing, 8-byte aligned).
    constexpr int kCbGameLobbyJoinRequested = 333;
    constexpr int kCbNetworkingMessagesSessionRequest = 1251;   // SteamNetworkingMessagesSessionRequest_t
    constexpr int kCbLobbyEnter = 504;
    constexpr int kCbLobbyCreated = 513;
    constexpr int kResultOk = 1;                   // EResult k_EResultOK
    constexpr int kEnterSuccess = 1;               // k_EChatRoomEnterResponseSuccess
    constexpr int kLobbyFriendsOnly = 1;           // k_ELobbyTypeFriendsOnly
    struct LobbyCreatedResult { int32_t result; uint32_t pad; uint64_t lobby; };   // LobbyCreated_t
    struct LobbyEnterResult {                                                     // LobbyEnter_t
        uint64_t lobby; uint32_t permissions; uint8_t locked; uint8_t pad[3]; uint32_t response; uint32_t pad2;
    };
    static_assert(sizeof(LobbyCreatedResult) == 16 && sizeof(LobbyEnterResult) == 24);
}
