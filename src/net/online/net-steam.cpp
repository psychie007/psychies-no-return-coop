// Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
#include "net-steam.hpp"
#include "net-protocol.hpp"   // CleanNetText
#include "coop/lobby.hpp"
#include "log.hpp"

#include <windows.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace net::steam {

    namespace {
        void InitLobbies(HMODULE m);   // below: the lobby half (Psychies), optional
        using fn_Iface        = void* (*)();
        using fn_GetName      = const char* (*)(void*);
        using fn_GetSteamID   = uint64_t (*)(void*);
        using fn_FriendName   = const char* (*)(void*, uint64_t);
        using fn_AppId        = uint32_t (*)(void*);
        using fn_IdentSet     = void (*)(void*, uint64_t);
        using fn_IdentGet     = uint64_t (*)(const void*);
        using fn_SendToUser   = int (*)(void*, const void*, const void*, uint32_t, int, int);
        using fn_RecvOnChan   = int (*)(void*, int, void**, int);
        using fn_CloseSession = bool (*)(void*, const void*);
        using fn_AcceptSession = bool (*)(void*, const void*);
        using fn_MsgRelease   = void (*)(void*);
        using fn_InitRelay    = void (*)(void*);
        using fn_RegisterCb   = void (*)(void*, int);
        using fn_SessionInfo  = int (*)(void*, const void*, void*, void*);   // GetSessionConnectionInfo

        struct Api {
            bool ok = false;
            bool loggedDll = false, loggedExports = false, loggedIface = false;
            uint64_t lastTry = 0;          // GetTickCount64 of the last attempt; retry at most once a second
            void* friends = nullptr; void* user = nullptr; void* msgs = nullptr; void* utils = nullptr;
            fn_GetName GetPersonaName = nullptr;
            fn_GetSteamID GetSteamID = nullptr;
            fn_FriendName GetFriendPersonaName = nullptr;
            fn_AppId GetAppID = nullptr;
            fn_IdentSet IdentSet = nullptr;
            fn_IdentGet IdentGet = nullptr;
            fn_SendToUser SendToUser = nullptr;
            fn_RecvOnChan RecvOnChannel = nullptr;
            fn_CloseSession CloseSession = nullptr;
            fn_AcceptSession AcceptSession = nullptr;
            fn_MsgRelease MsgRelease = nullptr;
            fn_SessionInfo SessionInfo = nullptr;   // optional ([net-steam])
            uint32_t appId = 0;
        };
        Api g;

        // SteamNetworkingIdentity is a 136-byte blob; SetSteamID64 fills it.
        struct Ident { uint8_t raw[136]; };
        Ident MakeIdent(uint64_t id) { Ident i{}; g.IdentSet(i.raw, id); return i; }

        constexpr int kSendFlags = 1 | 32;          // UnreliableNoNagle | AutoRestartBrokenSession

        template <typename T> T Sym(HMODULE m, const char* n) { return reinterpret_cast<T>(GetProcAddress(m, n)); }

        class SessionRequestCallback {
        public:
            virtual void Run(void* param) { Take(param); }
            virtual void Run(void* param, bool, uint64_t) { Take(param); }
            virtual int GetCallbackSizeBytes() { return 136; }   // SteamNetworkingIdentity
            uint8_t flags = 0;
            int id = kCbNetworkingMessagesSessionRequest;
        private:
            static void Take(void* param)
            {
                if (!param || !g.AcceptSession || !g.msgs || !g.IdentGet) return;
                const uint64_t id = g.IdentGet(param);
                if (!id) return;
                // Only the partner in our lobby. Steam repeats the request while the other side keeps sending, and our own link greets
                // a new partner (which opens the session too), so asking a moment before the lobby shows it costs nothing.
                if (id != coop::lobby::PartnerId()) {
                    static uint64_t s_declined = 0;
                    if (s_declined != id) TO1_LOG("[steam] a connection request was declined (not the partner in our lobby)\n");
                    s_declined = id;
                    return;
                }
                g.AcceptSession(g.msgs, param);
                TO1_LOG("[steam] connection request from the partner accepted\n");
            }
        };
        SessionRequestCallback g_sessionCb;
        bool g_sessionCbOn = false;

        bool Init()
        {
            if (g.ok) return true;
            // steam_api64 is loaded by the game after our DLL. A failed attempt must not stick:
            // interfaces often come up a moment later. At most one try per second.
            const uint64_t now = GetTickCount64();
            if (g.lastTry && now - g.lastTry < 1000) return false;
            g.lastTry = now ? now : 1;

            HMODULE m = GetModuleHandleA("steam_api64.dll");
            if (!m) {
                if (!g.loggedDll) { g.loggedDll = true; TO1_LOG("[steam] steam_api64.dll is not loaded (will retry)\n"); }
                return false;
            }

            auto Friends = Sym<fn_Iface>(m, "SteamAPI_SteamFriends_v017");
            auto User    = Sym<fn_Iface>(m, "SteamAPI_SteamUser_v023");
            auto Msgs    = Sym<fn_Iface>(m, "SteamAPI_SteamNetworkingMessages_SteamAPI_v002");
            auto Utils   = Sym<fn_Iface>(m, "SteamAPI_SteamUtils_v010");
            auto NUtils  = Sym<fn_Iface>(m, "SteamAPI_SteamNetworkingUtils_SteamAPI_v004");
            auto InitRelay = Sym<fn_InitRelay>(m, "SteamAPI_ISteamNetworkingUtils_InitRelayNetworkAccess");
            g.GetPersonaName      = Sym<fn_GetName>(m, "SteamAPI_ISteamFriends_GetPersonaName");
            g.GetSteamID          = Sym<fn_GetSteamID>(m, "SteamAPI_ISteamUser_GetSteamID");
            g.GetFriendPersonaName= Sym<fn_FriendName>(m, "SteamAPI_ISteamFriends_GetFriendPersonaName");
            g.GetAppID            = Sym<fn_AppId>(m, "SteamAPI_ISteamUtils_GetAppID");
            g.IdentSet            = Sym<fn_IdentSet>(m, "SteamAPI_SteamNetworkingIdentity_SetSteamID64");
            g.IdentGet            = Sym<fn_IdentGet>(m, "SteamAPI_SteamNetworkingIdentity_GetSteamID64");
            g.SendToUser          = Sym<fn_SendToUser>(m, "SteamAPI_ISteamNetworkingMessages_SendMessageToUser");
            g.RecvOnChannel       = Sym<fn_RecvOnChan>(m, "SteamAPI_ISteamNetworkingMessages_ReceiveMessagesOnChannel");
            g.CloseSession        = Sym<fn_CloseSession>(m, "SteamAPI_ISteamNetworkingMessages_CloseSessionWithUser");
            g.AcceptSession       = Sym<fn_AcceptSession>(m, "SteamAPI_ISteamNetworkingMessages_AcceptSessionWithUser");
            g.MsgRelease          = Sym<fn_MsgRelease>(m, "SteamAPI_SteamNetworkingMessage_t_Release");
            g.SessionInfo         = Sym<fn_SessionInfo>(m, "SteamAPI_ISteamNetworkingMessages_GetSessionConnectionInfo");

            if (!Friends || !User || !Msgs || !Utils || !g.GetPersonaName || !g.GetSteamID ||
                !g.GetFriendPersonaName || !g.GetAppID ||
                !g.IdentSet || !g.IdentGet || !g.SendToUser || !g.RecvOnChannel || !g.MsgRelease) {
                if (!g.loggedExports) { g.loggedExports = true; TO1_LOG("[steam] missing steam_api64 exports (will retry)\n"); }
                return false;
            }
            g.friends = Friends(); g.user = User(); g.msgs = Msgs(); g.utils = Utils();
            if (!g.friends || !g.user || !g.msgs || !g.utils) {
                if (!g.loggedIface) {
                    g.loggedIface = true;
                    TO1_LOG("[steam] Steam interfaces not there yet - will retry\n");
                }
                g.friends = g.user = g.msgs = g.utils = nullptr;
                return false;
            }
            g.appId = g.GetAppID(g.utils);
            if (NUtils && InitRelay) if (void* nu = NUtils()) InitRelay(nu);   // warm up Valve relay routes
            if (!g_sessionCbOn && g.AcceptSession) {
                if (auto RegisterCallback = Sym<fn_RegisterCb>(m, "SteamAPI_RegisterCallback")) {
                    RegisterCallback(&g_sessionCb, kCbNetworkingMessagesSessionRequest);
                    g_sessionCbOn = true;
                }
                else TO1_LOG("[steam] SteamAPI_RegisterCallback missing - incoming sessions are not auto-accepted\n");
            }
            else if (!g.AcceptSession)
                TO1_LOG("[steam] AcceptSessionWithUser missing - incoming sessions are not auto-accepted\n");
            g.ok = true;
            to1log::HideName(g.GetPersonaName(g.friends), "<you>");
            TO1_LOG("[steam] ready (app %u)\n", g.appId);
            InitLobbies(m);
            return true;
        }

        // ------------------------------------------------------------------ lobbies (Psychies)
        using fn_CreateLobby  = uint64_t (*)(void*, int, int);
        using fn_JoinLobby    = uint64_t (*)(void*, uint64_t);
        using fn_LeaveLobby   = void (*)(void*, uint64_t);
        using fn_LobbyOwner   = uint64_t (*)(void*, uint64_t);
        using fn_MemberCount  = int (*)(void*, uint64_t);
        using fn_MemberByIdx  = uint64_t (*)(void*, uint64_t, int);
        using fn_SetData      = bool (*)(void*, uint64_t, const char*, const char*);
        using fn_GetData      = const char* (*)(void*, uint64_t, const char*);
        using fn_SetJoinable  = bool (*)(void*, uint64_t, bool);
        using fn_InviteDialog = void (*)(void*, uint64_t);
        using fn_OverlayOn    = bool (*)(void*);
        using fn_CallDone     = bool (*)(void*, uint64_t, bool*);
        using fn_CallResult   = bool (*)(void*, uint64_t, void*, int, int, bool*);
        using fn_RequestLobbyData = bool (*)(void*, uint64_t);

        struct LobbyApi {
            bool ok = false;
            void* mm = nullptr;
            fn_CreateLobby CreateLobby = nullptr;
            fn_JoinLobby JoinLobby = nullptr;
            fn_LeaveLobby LeaveLobby = nullptr;
            fn_LobbyOwner GetLobbyOwner = nullptr;
            fn_MemberCount GetNumLobbyMembers = nullptr;
            fn_MemberByIdx GetLobbyMemberByIndex = nullptr;
            fn_SetData SetLobbyData = nullptr;
            fn_GetData GetLobbyData = nullptr;
            fn_SetJoinable SetLobbyJoinable = nullptr;
            fn_InviteDialog InviteDialog = nullptr;
            fn_OverlayOn IsOverlayEnabled = nullptr;
            fn_CallDone IsAPICallCompleted = nullptr;
            fn_CallResult GetAPICallResult = nullptr;
            fn_RequestLobbyData RequestLobbyData = nullptr;   // optional
        };
        LobbyApi L;

        std::atomic<uint64_t> g_joinRequest{ 0 };

        // Steam's callback object as steam_api64 sees it (CCallbackBase: vtable, then a flags
        // byte and the callback id). The game calls SteamAPI_RunCallbacks each frame, which runs
        // this on the game's own thread. Both Run overloads do the same thing, so the result is
        // right whichever vtable slot Steam calls.
        class JoinRequestedCallback {
        public:
            virtual void Run(void* param) { Take(param); }
            virtual void Run(void* param, bool, uint64_t) { Take(param); }
            virtual int GetCallbackSizeBytes() { return 16; }   // GameLobbyJoinRequested_t
            uint8_t flags = 0;
            int id = kCbGameLobbyJoinRequested;
        private:
            static void Take(void* param)
            {
                if (!param) return;
                const uint64_t lobby = *static_cast<const uint64_t*>(param);   // m_steamIDLobby
                g_joinRequest.store(lobby, std::memory_order_release);
            }
        };
        JoinRequestedCallback g_joinCb;

        void InitLobbies(HMODULE m)
        {
            auto Mm = Sym<fn_Iface>(m, "SteamAPI_SteamMatchmaking_v009");
            L.CreateLobby           = Sym<fn_CreateLobby>(m, "SteamAPI_ISteamMatchmaking_CreateLobby");
            L.JoinLobby             = Sym<fn_JoinLobby>(m, "SteamAPI_ISteamMatchmaking_JoinLobby");
            L.LeaveLobby            = Sym<fn_LeaveLobby>(m, "SteamAPI_ISteamMatchmaking_LeaveLobby");
            L.GetLobbyOwner         = Sym<fn_LobbyOwner>(m, "SteamAPI_ISteamMatchmaking_GetLobbyOwner");
            L.GetNumLobbyMembers    = Sym<fn_MemberCount>(m, "SteamAPI_ISteamMatchmaking_GetNumLobbyMembers");
            L.GetLobbyMemberByIndex = Sym<fn_MemberByIdx>(m, "SteamAPI_ISteamMatchmaking_GetLobbyMemberByIndex");
            L.SetLobbyData          = Sym<fn_SetData>(m, "SteamAPI_ISteamMatchmaking_SetLobbyData");
            L.GetLobbyData          = Sym<fn_GetData>(m, "SteamAPI_ISteamMatchmaking_GetLobbyData");
            L.SetLobbyJoinable      = Sym<fn_SetJoinable>(m, "SteamAPI_ISteamMatchmaking_SetLobbyJoinable");
            L.InviteDialog          = Sym<fn_InviteDialog>(m, "SteamAPI_ISteamFriends_ActivateGameOverlayInviteDialog");
            L.IsOverlayEnabled      = Sym<fn_OverlayOn>(m, "SteamAPI_ISteamUtils_IsOverlayEnabled");
            L.IsAPICallCompleted    = Sym<fn_CallDone>(m, "SteamAPI_ISteamUtils_IsAPICallCompleted");
            L.GetAPICallResult      = Sym<fn_CallResult>(m, "SteamAPI_ISteamUtils_GetAPICallResult");
            L.RequestLobbyData      = Sym<fn_RequestLobbyData>(m, "SteamAPI_ISteamMatchmaking_RequestLobbyData");
            auto RegisterCallback   = Sym<fn_RegisterCb>(m, "SteamAPI_RegisterCallback");
            if (!Mm || !L.CreateLobby || !L.JoinLobby || !L.LeaveLobby || !L.GetLobbyOwner || !L.GetNumLobbyMembers ||
                !L.GetLobbyMemberByIndex || !L.SetLobbyData || !L.GetLobbyData || !L.SetLobbyJoinable || !L.InviteDialog ||
                !L.IsOverlayEnabled || !L.IsAPICallCompleted || !L.GetAPICallResult || !RegisterCallback) {
                TO1_LOG("[steam] lobby exports missing - Steam invites off\n");
                return;
            }
            L.mm = Mm();
            if (!L.mm) { TO1_LOG("[steam] matchmaking interface unavailable - Steam invites off\n"); return; }
            RegisterCallback(&g_joinCb, kCbGameLobbyJoinRequested);
            L.ok = true;
        }
    }

    bool Available() { return Init(); }
    uint64_t MyId() { return Init() ? g.GetSteamID(g.user) : 0; }
    const char* MyName() { return Init() ? g.GetPersonaName(g.friends) : ""; }
    const char* FriendName(uint64_t id)      // the friend picks this name: cleaned like every text from another PC
    {
        static char name[128];
        snprintf(name, sizeof name, "%s", Init() ? g.GetFriendPersonaName(g.friends, id) : "");
        CleanNetText(name, sizeof name);
        to1log::HideName(name, "<friend>");
        return name;
    }

    static int g_lastSendResult = 0;   // EResult of the last failed Send (the "[NET] send error" line printed 0: nobody kept it)

    bool Send(uint64_t to, const void* data, int len, int channel)
    {
        if (!Init() || !to || len < 0) { g_lastSendResult = -1; return false; }
        const Ident id = MakeIdent(to);
        const int r = g.SendToUser(g.msgs, id.raw, data, static_cast<uint32_t>(len), kSendFlags, channel);
        if (r == 1) return true;                       // k_EResultOK
        g_lastSendResult = r;
        return false;
    }

    int LastSendResult() { return g_lastSendResult; }

    bool SendReliable(uint64_t to, const void* data, int len, int channel)
    {
        if (!Init() || !to || len < 0) return false;
        constexpr int kReliableFlags = 8 | 32;    // Reliable | AutoRestartBrokenSession
        const Ident id = MakeIdent(to);
        return g.SendToUser(g.msgs, id.raw, data, static_cast<uint32_t>(len), kReliableFlags, channel) == 1;
    }

    int Recv(int channel, void* buf, int cap, uint64_t* from)
    {
        if (!Init()) return -1;
        void* msg = nullptr;
        if (g.RecvOnChannel(g.msgs, channel, &msg, 1) != 1 || !msg) return -1;
        const uint8_t* m = static_cast<const uint8_t*>(msg);
        const void* data = *reinterpret_cast<const void* const*>(m + 0x00);    // SteamNetworkingMessage_t::m_pData
        int len = *reinterpret_cast<const int*>(m + 0x08);                      // m_cbSize
        if (from) *from = g.IdentGet(m + 0x10);                                 // m_identityPeer
        if (len > cap) len = cap;
        if (len > 0 && data) memcpy(buf, data, static_cast<size_t>(len));
        g.MsgRelease(msg);
        return len;
    }

    void DrainChannel(int channel)
    {
        if (!Init()) return;
        // Bound work on the game thread even if a peer is still transmitting.
        void* batch[64];
        for (int i = 0; i < 256; ++i) {
            const int count = g.RecvOnChannel(g.msgs, channel, batch, 64);
            if (count <= 0) break;
            for (int j = 0; j < count; ++j)
                if (batch[j]) g.MsgRelease(batch[j]);
            if (count < 64) break;
        }
    }

    void Close(uint64_t peer)
    {
        if (!Init() || !peer || !g.CloseSession) return;
        const Ident id = MakeIdent(peer);
        g.CloseSession(g.msgs, id.raw);
    }

    // ESteamNetworkingConnectionState of the session with `peer` (0 none, 1 connecting, 2 finding route, 3 connected,
    // 4 closed by peer, 5 problem detected locally); -1 when the optional export is missing. Same call and buffers as below.
    int SessionState(uint64_t peer)
    {
        if (!Init() || !peer || !g.SessionInfo) return -1;
        const Ident id = MakeIdent(peer);
        alignas(8) uint8_t info[1024] = {}, st[256] = {};
        return g.SessionInfo(g.msgs, id.raw, info, st);
    }

    // Steam's own view of the session with `peer` for the [net] line once a minute: its ping, quality, send queue and route (never
    // the name of the relay: it tells the region the player lives in). SteamNetConnectionRealTimeStatus_t (120 B) and SteamNetConnectionInfo_t (696 B) get zeroed buffers with room to
    // spare; each is read only when its m_eState (+0 / +176) equals the returned state (a layout check).
    bool SessionStatusLine(uint64_t peer, char* buf, size_t cap)
    {
        if (!Init() || !peer || !g.SessionInfo || !buf || !cap) return false;
        const Ident id = MakeIdent(peer);
        alignas(8) uint8_t info[1024] = {}, st[256] = {};
        const int state = g.SessionInfo(g.msgs, id.raw, info, st);
        if (state <= 0) return false;                  // k_ESteamNetworkingConnectionState_None: no session with them
        int stState = 0, ping = 0, infoState = 0, flags = 0;
        float qL = 0.0f, qR = 0.0f;
        int64_t queueUs = 0;
        uint32_t relay = 0;
        memcpy(&stState, st, 4);
        memcpy(&infoState, info + 176, 4);
        const char* route = "?";
        if (infoState == state) {
            memcpy(&relay, info + 172, 4);             // m_idPOPRelay
            memcpy(&flags, info + 440, 4);             // m_nFlags (16 = relayed)
            route = (relay || (flags & 16)) ? "relayed by Steam" : "direct";
        }
        if (stState != state) { snprintf(buf, cap, "Steam connection state %d, %s", state, route); return true; }
        memcpy(&ping, st + 4, 4); memcpy(&qL, st + 8, 4); memcpy(&qR, st + 12, 4); memcpy(&queueUs, st + 48, 8);
        if (queueUs < 0 || queueUs > 3600ll * 1000000) queueUs = -1000;   // not connected = INT64_MAX ("9223372036854776.0 ms"); print -1
        snprintf(buf, cap, "Steam ping %d ms, quality %.0f%% here / %.0f%% there, %.0f ms waiting to be sent, %s",
            ping, qL * 100.0f, qR * 100.0f, static_cast<double>(queueUs) / 1000.0, route);
        return true;
    }

    // ---------------------------------------------------------------------- lobbies (Psychies)
    bool LobbiesAvailable() { return Init() && L.ok; }

    uint64_t CreateLobby(int maxMembers)
    {
        return LobbiesAvailable() ? L.CreateLobby(L.mm, kLobbyFriendsOnly, maxMembers) : 0;
    }

    uint64_t JoinLobby(uint64_t lobby)
    {
        return (LobbiesAvailable() && lobby) ? L.JoinLobby(L.mm, lobby) : 0;
    }

    int PollCall(uint64_t call, void* out, int size, int callbackId)
    {
        if (!LobbiesAvailable() || !call) return -1;
        bool failed = false;
        if (!L.IsAPICallCompleted(g.utils, call, &failed)) return failed ? -1 : 0;
        if (failed) return -1;
        return L.GetAPICallResult(g.utils, call, out, size, callbackId, &failed) && !failed ? 1 : -1;
    }

    void LeaveLobby(uint64_t lobby) { if (LobbiesAvailable() && lobby) L.LeaveLobby(L.mm, lobby); }
    uint64_t LobbyOwner(uint64_t lobby) { return (LobbiesAvailable() && lobby) ? L.GetLobbyOwner(L.mm, lobby) : 0; }
    int LobbyMemberCount(uint64_t lobby) { return (LobbiesAvailable() && lobby) ? L.GetNumLobbyMembers(L.mm, lobby) : 0; }

    uint64_t LobbyMember(uint64_t lobby, int index)
    {
        return (LobbiesAvailable() && lobby) ? L.GetLobbyMemberByIndex(L.mm, lobby, index) : 0;
    }

    bool SetLobbyData(uint64_t lobby, const char* key, const char* value)
    {
        return LobbiesAvailable() && lobby && L.SetLobbyData(L.mm, lobby, key, value);
    }

    const char* LobbyData(uint64_t lobby, const char* key)
    {
        if (!LobbiesAvailable() || !lobby) return "";
        const char* v = L.GetLobbyData(L.mm, lobby, key);
        return v ? v : "";
    }

    bool SetLobbyJoinable(uint64_t lobby, bool joinable)
    {
        return LobbiesAvailable() && lobby && L.SetLobbyJoinable(L.mm, lobby, joinable);
    }

    bool RequestLobbyData(uint64_t lobby)
    {
        return LobbiesAvailable() && L.RequestLobbyData && lobby && L.RequestLobbyData(L.mm, lobby);
    }

    bool OverlayEnabled() { return LobbiesAvailable() && L.IsOverlayEnabled(g.utils); }

    bool OpenInviteDialog(uint64_t lobby)
    {
        if (!LobbiesAvailable() || !lobby) return false;
        L.InviteDialog(g.friends, lobby);
        return true;
    }

    uint64_t TakeJoinRequest() { return g_joinRequest.exchange(0, std::memory_order_acq_rel); }

    uint64_t LaunchLobby()
    {
        static bool taken = false;
        if (taken) return 0;
        taken = true;
        const char* cmd = GetCommandLineA();
        const char* at = cmd ? std::strstr(cmd, "+connect_lobby") : nullptr;
        if (!at) return 0;
        at += std::strlen("+connect_lobby");
        while (*at == ' ' || *at == '\t' || *at == '"') ++at;
        const uint64_t lobby = std::strtoull(at, nullptr, 10);
        TO1_LOG("[steam] the game was started from a Steam invite\n");
        return lobby;
    }
}
