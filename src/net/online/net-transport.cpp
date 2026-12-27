// Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
#include "net-transport.hpp"
#include "net-debug.hpp"
#include "net-steam.hpp"
#include "coop/lobby.hpp"
#include <windows.h>
#include <algorithm>
#include <iterator>

namespace net::transport {

    static int         g_lastError = 0;
    static bool        g_steamOn = false;
    static uint64_t    g_steamPeers[16] = {};           // everybody we sent to or heard from: Close ends their Steam sessions

    // Steam's session with a peer that broke after it was up (host 00:21:00-00:21:35: the partner's game had
    // closed, the session sat in state 1 = AutoRestartBrokenSession re-dialing). Steam queues everything sent meanwhile (230-370 KB
    // "pending reliable" in 20 s) and then refuses every send (331 "[NET] send error" lines in 3.5 s), and a session that does come
    // back first delivers that stale backlog. While broken: one datagram a second per peer goes through (keeps the re-dial going,
    // carries a State / heartbeat), the rest is held (Send returns kSendHeld). The state is polled at most every 250 ms.
    struct SteamGate { uint64_t nextPoll = 0, nextPass = 0; int state = 0; bool wasUp = false, broken = false; uint32_t held = 0; };
    static SteamGate g_steamGate[16];

    static bool SteamHold(int i)
    {
        SteamGate& s = g_steamGate[i];
        const uint64_t now = GetTickCount64();
        if (now >= s.nextPoll) {
            s.nextPoll = now + 250;
            const int st = net::steam::SessionState(g_steamPeers[i]);
            if (st >= 0) s.state = st;                 // -1 = export missing: never hold
            if (s.state == 3) s.wasUp = true;
            const bool broken = s.wasUp && s.state != 3;
            if (broken != s.broken) {
                s.broken = broken;
                if (broken) TO1_LOG("[net] the Steam connection dropped (state %d) - game packets wait until it is back\n", s.state);
                else TO1_LOG("[net] the Steam connection is back (%u game packets held meanwhile)\n", s.held);
                s.held = 0;
            }
        }
        if (!s.broken || now >= s.nextPass) { if (s.broken) s.nextPass = now + 1000; return false; }
        ++s.held;
        return true;
    }

    // This peer's entry in the tables above, a new one the first time.
    static int PeerIndex(uint64_t steamId)
    {
        int freeSlot = -1;
        for (int i = 0; i < 16; ++i) {
            if (g_steamPeers[i] == steamId) return i;
            if (!g_steamPeers[i] && freeSlot < 0) freeSlot = i;
        }
        if (freeSlot < 0) freeSlot = 15;
        g_steamPeers[freeSlot] = steamId;
        g_steamGate[freeSlot] = SteamGate{};
        return freeSlot;
    }

    bool EnableSteam()
    {
        if (!net::steam::Available()) return false;
        net::steam::DrainChannel(net::steam::kChannelGame);
        g_steamOn = true;
        return true;
    }

    void Close()
    {
        if (!g_steamOn) return;
        // CloseSessionWithUser tears down every channel with that peer, including channel 2
        // (the MULTIPLAYER link). While the Steam lobby is still up, drop only the game
        // session's mapping. The lobby leave path closes the peer session itself.
        const bool keep = coop::lobby::InLobby();
        for (uint64_t& id : g_steamPeers) {
            if (id && !keep) net::steam::Close(id);
            id = 0;
        }
        for (SteamGate& s : g_steamGate) s = SteamGate{};
        if (keep) net::steam::DrainChannel(net::steam::kChannelGame);
        g_steamOn = false;
    }

    bool IsOpen() { return g_steamOn; }

    int Send(uint64_t to, const void* data, int len)
    {
        if (!g_steamOn || !to) return -1;
        if (SteamHold(PeerIndex(to))) return kSendHeld;
        if (net::steam::Send(to, data, len, net::steam::kChannelGame)) return len;
        g_lastError = net::steam::LastSendResult();   // the EResult (was left at 0: "send error: 0")
        return -1;
    }

    int Recv(void* buf, int cap, uint64_t* from)
    {
        for (int i = 0; g_steamOn && i < 1000; ++i) {
            const int n = net::steam::Recv(net::steam::kChannelGame, buf, cap, from);
            if (n < 0) break;
            // Only the partner in our lobby is heard. Once the lobby is gone, the peer we already play with may still say goodbye.
            const uint64_t partner = coop::lobby::PartnerId();
            const bool known = partner ? *from == partner
                : *from && std::find(std::begin(g_steamPeers), std::end(g_steamPeers), *from) != std::end(g_steamPeers);
            if (!known || n == 0) continue;                    // an empty message must not end the caller's loop either
            PeerIndex(*from);
            return n;
        }
        return -1;
    }

    int LastError() { return g_lastError; }

}
