// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#include "coop/lobby.hpp"
#include "coop/lobbylink.hpp"
#include "coop/coop.hpp"
#include "coop/version.hpp"
#include "net-steam.hpp"
#include "net/protocol/net-protocol.hpp"   // CleanNetText
#include "log.hpp"

#include <cstdio>
#include <cstring>

namespace coop::lobby {

    namespace {
        // Lobby data keys. The mod marker keeps us out of lobbies made by anything else that
        // runs under the game's app id; the version must match on both PCs.
        constexpr const char* kModKey = "psy_mod";
        constexpr const char* kModValue = "psychies-nr-coop";
        constexpr const char* kVerKey = "psy_ver";
        constexpr const char* kSessionKey = "psy_session";   // "1" while the host's session is up
        constexpr int kMaxMembers = 2;
        constexpr float kConnectRetrySeconds = 5.0f;
        constexpr float kPollSeconds = 0.25f;

        enum class State { None, Creating, Hosting, Joining, Validating, Member };

        State    g_state = State::None;
        uint64_t g_lobby = 0;          // the lobby we are in (Hosting / Member)
        uint64_t g_call = 0;           // pending CreateLobby / JoinLobby call
        uint64_t g_joining = 0;        // the lobby we join or are in as a member
        uint64_t g_accepted = 0;       // a Steam invite accepted here, not joined yet
        uint64_t g_dropped = 0;        // a join we gave up before Steam answered: that lobby is left when it does
        uint64_t g_droppedCreate = 0;  // the same for a lobby of ours that Steam was still opening
        uint64_t g_host = 0;           // lobby owner while we are a member
        uint64_t g_partner = 0;        // the other member, for messages
        int      g_members = 0;
        int      g_advertised = -1;    // kSessionKey value last written (-1 = not yet)
        bool     g_inviteWhenOpen = false;
        bool     g_launchChecked = false;
        bool     g_leaveSessionCue = false;
        bool     g_sessionRunning = false;
        float    g_clock = 0.0f;
        float    g_nextConnect = 0.0f;
        float    g_nextPoll = 0.0f;
        bool     g_suppressReconnect = false;
        char     g_status[160] = "";
        // After LobbyEnter, the host's keys can still be empty for a moment. Validating waits
        // up to 3 s and asks Steam for them once, instead of rejecting a good lobby.
        uint64_t g_validateLobby = 0;
        float    g_validateUntil = 0.0f;
        constexpr float kValidateSeconds = 3.0f;

        // The screen shows the friend's name `a`; the log says logA instead.
        void Say(const char* fmt, const char* a = "", const char* b = "", const char* logA = nullptr)
        {
            char line[160];
            snprintf(line, sizeof(line), fmt, a, b);
            coop::Notify(line, true);
            if (logA) snprintf(line, sizeof(line), fmt, logA, b);
            TO1_LOG("[lobby] %s\n", line);
        }

        void Reset()
        {
            g_state = State::None;
            g_nextPoll = 0.0f;
            g_suppressReconnect = false;
            g_lobby = g_call = g_host = g_partner = g_joining = 0;
            g_members = 0;
            g_advertised = -1;
            g_inviteWhenOpen = false;
            g_validateLobby = 0;
            g_validateUntil = 0.0f;
        }

        // The Steam message session is shared with channel 2. Close it only once we have
        // actually left the lobby (InLobby is already false).
        void ClosePeerSession(uint64_t peer)
        {
            if (peer) net::steam::Close(peer);
        }

        uint64_t OtherMember(uint64_t lobby)
        {
            const uint64_t me = net::steam::MyId();
            const int n = net::steam::LobbyMemberCount(lobby);
            for (int i = 0; i < n; ++i) {
                const uint64_t id = net::steam::LobbyMember(lobby, i);
                if (id && id != me) return id;
            }
            return 0;
        }

        void Join(uint64_t lobby)
        {
            if (!lobby) return;
            if (lobby == g_lobby && (g_state == State::Hosting || g_state == State::Member)) {
                Say("You are already in that lobby");
                return;
            }
            uint64_t leavingPeer = 0;
            if (g_lobby || g_validateLobby) {
                leavingPeer = (g_state == State::Hosting || g_state == State::Member) ? OtherMember(g_lobby ? g_lobby : g_validateLobby) : 0;
                if (g_state == State::Member && g_host) leavingPeer = g_host;
                if (g_lobby) net::steam::LeaveLobby(g_lobby);
                else if (g_validateLobby) net::steam::LeaveLobby(g_validateLobby);
            }
            if (g_state == State::Joining) g_dropped = g_call;
            if (g_state == State::Creating) g_droppedCreate = g_call;
            Reset();
            ClosePeerSession(leavingPeer);
            if (g_sessionRunning) g_leaveSessionCue = true;   // coop ends our own session first
            g_call = net::steam::JoinLobby(lobby);
            if (!g_call) { Say("Could not join the Steam lobby"); return; }
            g_joining = lobby;
            g_state = State::Joining;
            Say("Joining your friend's lobby...");
        }

        void PollCreate()
        {
            net::steam::LobbyCreatedResult r{};
            const int s = net::steam::PollCall(g_call, &r, sizeof(r), net::steam::kCbLobbyCreated);
            if (s == 0) return;
            const bool invite = g_inviteWhenOpen;
            if (s < 0 || r.result != net::steam::kResultOk || !r.lobby) {
                TO1_LOG("[lobby] create failed (poll %d, result %d)\n", s, r.result);
                Reset();
                Say("Could not open a Steam lobby - is Steam online?");
                return;
            }
            Reset();
            g_state = State::Hosting;
            g_lobby = r.lobby;
            g_members = 1;
            net::steam::SetLobbyData(g_lobby, kModKey, kModValue);
            net::steam::SetLobbyData(g_lobby, kVerKey, coop::version::kPsyBuild);
            if (net::steam::SetLobbyData(g_lobby, kSessionKey, "0")) g_advertised = 0;
            net::steam::SetLobbyJoinable(g_lobby, true);
            TO1_LOG("[lobby] lobby open (%s)\n", coop::version::kPsyName);
            if (invite) {
                net::steam::OpenInviteDialog(g_lobby);
                Say("Lobby open - pick a friend in Steam's invite window");
            }
            else coop::Notify("Lobby open - use INVITE on the MULTIPLAYER page");
        }

        void RejectEntered(uint64_t lobby)
        {
            net::steam::LeaveLobby(lobby);
            Reset();
        }

        void AcceptMember(uint64_t lobby)
        {
            g_validateLobby = 0;
            g_state = State::Member;
            g_lobby = lobby;
            g_host = net::steam::LobbyOwner(g_lobby);
            g_members = net::steam::LobbyMemberCount(g_lobby);
            g_suppressReconnect = false;
            g_nextConnect = g_clock;
            Say("Joined %s's lobby", net::steam::FriendName(g_host), "", "the host");
        }

        // Empty mod key: metadata has not replicated yet, so we wait. A non-empty wrong mod
        // key, a version that is present and different, or our mod key with no version at all,
        // is rejected at once. Returns true when still waiting.
        bool ConsiderEntered(uint64_t lobby)
        {
            const char* mod = net::steam::LobbyData(lobby, kModKey);
            char ver[48];   // the host's text: shown and logged below
            snprintf(ver, sizeof(ver), "%s", net::steam::LobbyData(lobby, kVerKey));
            CleanNetText(ver, sizeof(ver));
            if (mod[0] && std::strcmp(mod, kModValue) != 0) {
                TO1_LOG("[lobby] that lobby belongs to something else - left\n");
                RejectEntered(lobby);
                Say("That lobby is not a Psychies No Return Co-op lobby");
                return false;
            }
            if (ver[0] && std::strcmp(ver, coop::version::kPsyBuild) != 0) {
                TO1_LOG("[lobby] version mismatch: host %s, us %s - left\n", ver, coop::version::kPsyBuild);
                RejectEntered(lobby);
                Say("The host has %s, you have %s - both need the same version", ver, coop::version::kPsyBuild);
                return false;
            }
            if (mod[0] && !ver[0]) {
                TO1_LOG("[lobby] the lobby has our key but no version - left\n");
                RejectEntered(lobby);
                Say("The host has no version, you have %s - both need the same version", coop::version::kPsyBuild);
                return false;
            }
            if (mod[0] && ver[0]) {
                AcceptMember(lobby);
                return false;
            }
            return true;
        }

        void BeginValidate(uint64_t lobby)
        {
            g_state = State::Validating;
            g_validateLobby = lobby;
            g_validateUntil = g_clock + kValidateSeconds;
            net::steam::RequestLobbyData(lobby);
            TO1_LOG("[lobby] the lobby data is not here yet - waiting up to %.0f s\n", kValidateSeconds);
        }

        void PollValidate()
        {
            const uint64_t lobby = g_validateLobby;
            if (!lobby) { Reset(); return; }
            if (!ConsiderEntered(lobby)) return;
            if (g_clock >= g_validateUntil) {
                TO1_LOG("[lobby] the lobby data is still empty after %.0f s - left\n", kValidateSeconds);
                RejectEntered(lobby);
                Say("That lobby is not a Psychies No Return Co-op lobby");
            }
        }

        void PollJoin()
        {
            net::steam::LobbyEnterResult r{};
            const int s = net::steam::PollCall(g_call, &r, sizeof(r), net::steam::kCbLobbyEnter);
            if (s == 0) return;
            g_call = 0;
            if (s < 0 || r.response != net::steam::kEnterSuccess || !r.lobby) {
                TO1_LOG("[lobby] join failed (poll %d, response %u)\n", s, r.response);
                Reset();
                Say("Could not join - the lobby is full or closed");
                return;
            }
            if (ConsiderEntered(r.lobby)) BeginValidate(r.lobby);
        }

        // the member questions wait for the Steam client (b486: 0.08 ms every frame, once 16.5 ms): four times a second is enough
        bool PollDue()
        {
            if (g_clock < g_nextPoll) return false;
            g_nextPoll = g_clock + kPollSeconds;
            return true;
        }

        void TickHosting(bool sessionRunning, bool sessionIsHost)
        {
            int n = PollDue() ? net::steam::LobbyMemberCount(g_lobby) : g_members;
            if (n < g_members && sessionRunning && coop::link::Heard()) n = g_members;   // Steam's servers dropped us for a moment, the partner still talks to us
            if (n != g_members) {
                const uint64_t other = OtherMember(g_lobby);
                if (n > g_members && other) Say("%s joined your lobby", net::steam::FriendName(other), "", "the partner");
                else if (n < g_members && g_partner) Say("%s left your lobby", net::steam::FriendName(g_partner), "", "the partner");
                g_members = n;
                g_partner = other;
                net::steam::SetLobbyJoinable(g_lobby, n < kMaxMembers);
            }
            const int up = (sessionRunning && sessionIsHost) ? 1 : 0;
            if (up != g_advertised && net::steam::SetLobbyData(g_lobby, kSessionKey, up ? "1" : "0"))
                g_advertised = up;
        }

        void TickMember()
        {
            if (!PollDue()) return;
            const uint64_t owner = net::steam::LobbyOwner(g_lobby);
            const int n = net::steam::LobbyMemberCount(g_lobby);
            // When the host leaves, Steam hands the lobby to us: that is the host gone.
            if (!owner || owner == net::steam::MyId() || n <= 1) {
                if (g_sessionRunning && coop::link::Heard()) return;   // as in TickHosting
                const char* name = net::steam::FriendName(g_host);
                const uint64_t peer = g_host;
                TO1_LOG("[lobby] the host is gone (%d in the lobby)\n", n);
                net::steam::LeaveLobby(g_lobby);
                Reset();
                ClosePeerSession(peer);
                Say("%s closed the lobby", name, "", "the host");
                return;
            }
            g_host = owner;
            g_members = n;
        }
    }

    void Tick(float clock, bool sessionRunning, bool sessionIsHost, Accept (*accept)())
    {
        g_clock = clock;
        g_sessionRunning = sessionRunning;
        if (!net::steam::LobbiesAvailable()) return;

        if (!g_launchChecked) {
            g_launchChecked = true;
            if (const uint64_t l = net::steam::LaunchLobby()) Join(l);
        }
        if (const uint64_t l = net::steam::TakeJoinRequest()) g_accepted = l;
        if (const Accept a = g_accepted ? accept() : Accept::Later; a != Accept::Later) {
            const uint64_t l = g_accepted;
            g_accepted = 0;
            TO1_LOG("[lobby] a Steam invite was accepted%s\n", a == Accept::Join ? "" : " outside our mode: ignored");
            if (a == Accept::Join) Join(l);
        }
        if (g_dropped) {
            net::steam::LobbyEnterResult r{};
            if (const int s = net::steam::PollCall(g_dropped, &r, sizeof(r), net::steam::kCbLobbyEnter)) {
                g_dropped = 0;
                if (s > 0 && r.response == net::steam::kEnterSuccess && r.lobby && r.lobby != g_joining) net::steam::LeaveLobby(r.lobby);
            }
        }
        if (g_droppedCreate) {
            net::steam::LobbyCreatedResult r{};
            if (const int s = net::steam::PollCall(g_droppedCreate, &r, sizeof(r), net::steam::kCbLobbyCreated)) {
                g_droppedCreate = 0;
                if (s > 0 && r.result == net::steam::kResultOk && r.lobby) net::steam::LeaveLobby(r.lobby);
            }
        }

        switch (g_state) {
        case State::Creating:   PollCreate(); break;
        case State::Joining:    PollJoin(); break;
        case State::Validating: PollValidate(); break;
        case State::Hosting:    TickHosting(sessionRunning, sessionIsHost); break;
        case State::Member:     TickMember(); break;
        default: break;
        }
    }

    void Host()
    {
        if (!net::steam::LobbiesAvailable()) { Say("Steam lobbies are not available"); return; }
        switch (g_state) {
        case State::Hosting: case State::Creating: return;
        case State::Member: case State::Joining: case State::Validating:
            Say("You are in a friend's lobby - leave the MULTIPLAYER page first");
            return;
        default: break;
        }
        g_call = net::steam::CreateLobby(kMaxMembers);
        if (!g_call) { Say("Could not open a Steam lobby"); return; }
        g_state = State::Creating;
        TO1_LOG("[lobby] opening a lobby\n");
    }

    void Invite()
    {
        if (!net::steam::LobbiesAvailable()) { Say("Steam lobbies are not available"); return; }
        if (!net::steam::OverlayEnabled()) {
            Say("Turn on the Steam overlay to invite (Steam > Settings > In game)");
            return;
        }
        if (g_state == State::Hosting && net::steam::LobbyMemberCount(g_lobby) < 1) {   // Steam's servers lost our lobby: a new one
            net::steam::LeaveLobby(g_lobby);
            Reset();
        }
        switch (g_state) {
        case State::Hosting:
            if (g_members >= kMaxMembers) { Say("Your lobby is full"); return; }
            net::steam::OpenInviteDialog(g_lobby);
            TO1_LOG("[lobby] invite window opened\n");
            return;
        case State::Creating:
            g_inviteWhenOpen = true;
            return;
        case State::Member: case State::Joining: case State::Validating:
            Say("Only the host invites");
            return;
        default:
            Host();
            if (g_state == State::Creating) g_inviteWhenOpen = true;
            return;
        }
    }

    void Leave()
    {
        if (g_state == State::None) return;
        const uint64_t peer = (g_state == State::Hosting) ? g_partner : ((g_state == State::Member) ? g_host : 0);
        const uint64_t lobby = g_lobby ? g_lobby : g_validateLobby;
        if (lobby) net::steam::LeaveLobby(lobby);
        TO1_LOG("[lobby] we left\n");
        if (g_state == State::Joining) g_dropped = g_call;
        if (g_state == State::Creating) g_droppedCreate = g_call;
        Reset();
        ClosePeerSession(peer);
        coop::Notify("Left the lobby");
    }

    bool InLobby() { return g_state == State::Hosting || g_state == State::Member; }
    bool IsLobbyHost() { return g_state == State::Hosting; }
    int MemberCount() { return InLobby() ? g_members : 0; }

    uint64_t PartnerId()
    {
        if (g_state == State::Hosting) return g_members >= 2 ? g_partner : 0;
        if (g_state == State::Member) return g_host;
        return 0;
    }

    void SuppressReconnect()
    {
        if (g_state == State::Member) g_suppressReconnect = true;
    }

    void FreshStart()
    {
        g_suppressReconnect = false;
        g_nextConnect = g_clock;
    }

    uint64_t TakeConnectCue(float clock, bool playerExists)
    {
        if (g_state != State::Member || !g_host || g_sessionRunning) return 0;
        if (!g_suppressReconnect && (!playerExists || clock < g_nextConnect)) return 0;
        const char* advertised = net::steam::LobbyData(g_lobby, kSessionKey);
        if (!advertised) return 0;
        if (std::strcmp(advertised, "0") == 0) { g_suppressReconnect = false; return 0; }
        if (!playerExists || g_suppressReconnect || std::strcmp(advertised, "1") != 0) return 0;
        g_nextConnect = clock + kConnectRetrySeconds;
        TO1_LOG("[lobby] the host's session is up - connecting\n");
        return g_host;
    }

    bool TakeLeaveSessionCue()
    {
        const bool cue = g_leaveSessionCue;
        g_leaveSessionCue = false;
        return cue;
    }

    const char* StatusLine()
    {
        switch (g_state) {
        case State::Creating: return "lobby: opening...";
        case State::Joining: case State::Validating: return "lobby: joining...";
        case State::Hosting:
            if (g_members >= 2 && g_partner)
                snprintf(g_status, sizeof(g_status), "lobby: %s is here", net::steam::FriendName(g_partner));
            else
                snprintf(g_status, sizeof(g_status), "lobby: open, waiting for a friend");
            return g_status;
        case State::Member:
            snprintf(g_status, sizeof(g_status), "lobby: in %s's lobby", net::steam::FriendName(g_host));
            return g_status;
        default: return "";
        }
    }
}
