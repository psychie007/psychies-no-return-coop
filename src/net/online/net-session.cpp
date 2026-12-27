// Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
#include <chrono>
#include <atomic>
#include <cstring>
#include <intrin.h>

#include "net-session.hpp"
#include "session-lifecycle.hpp"
#include "anim.hpp"
#include "net-transport.hpp"
#include "net-steam.hpp"
#include "net-events.hpp"
#include "net-player.hpp"
#include "net-replication.hpp"
#include "net-debug.hpp"
#include "coop/coop.hpp"
#include "coop/frame-util.hpp"
#include "coop/lobby.hpp"
#include "coop/enemysync.hpp"

namespace coop::downed { CoopDownState LocalState(); }
namespace net::session {

    struct NetPeer {
        bool            active = false;
        uint8_t         slot = kInvalidSlot;
        uint64_t        addr = 0;               // Steam id
        float           lastRecv = 0.0f;
        float           lastHeartbeat = 0.0f;
        uint32_t        loggedExpired = 0;
        uint64_t        sessionNonce = 0;
        bool            lobbyPartner = false;   // this Steam peer was our lobby's partner (lifecycle::LobbyPartnerLeft)
        lifecycle::ControlOrder control;
        lifecycle::ControlOrder enemies;        // CoopEnemies: an older packet is dropped
        NetEventChannel chan;
    };

    static std::atomic<NetRole> g_role{NetRole::None};
    static std::atomic<int> g_mySlot{kInvalidSlot};
    static bool        g_welcomed = false;
    static uint64_t    g_hostAddr = 0;
    static float       g_joinStartTime = 0.0f;
    static float       g_lastHelloTime = 0.0f;
    static uint32_t    g_myStateSeq = 0;

    static char g_localLook[kNetLookLen] = "";
    static char g_localName[64] = "";

    static NetPeer g_peers[kMaxNetPlayers];
    static lifecycle::EventRoute g_eventRoute;
    static bool g_timedOut = false;

    // Only the session thread may inspect the mutable peer records.
    static bool HostHasGuest()
    {
        for (int s=1; s<kMaxNetPlayers; ++s) if (g_peers[s].active) return true;
        return false;
    }

    static uint64_t g_txBytes = 0, g_rxBytes = 0;   // since the last [net] line
    static uint32_t g_txPkts = 0;                   // datagrams since then

    static constexpr size_t kMaxPayloadBytes =
        (sizeof(PlayerNetState) > sizeof(AnimCmdPayload)) ? sizeof(PlayerNetState)
                                                          : sizeof(AnimCmdPayload);
    static uint8_t g_sendBuf[sizeof(NetPacketHeader) + kMaxPayloadBytes + 64];
    static uint8_t g_recvBuf[sizeof(NetPacketHeader) + kMaxPayloadBytes + 64];

    float Now()
    {
        using namespace std::chrono;
        // H4: relative to the first call. Float seconds since BOOT (steady_clock's epoch) have a 7.8 ms step after one
        // day of uptime and 62.5 ms after six (Fast Startup keeps uptime across shutdowns): resend, interpolation and
        // send pacing all quantize. Every caller only takes differences of Now() values.
        static const steady_clock::time_point t0 = steady_clock::now();
        return duration<float>(steady_clock::now() - t0).count();
    }

    // ---------------------------------------------------------------------------
    // datagram size tracking + over-MTU warning
    //
    // The warning is ADVISORY ONLY -- the packet is still sent. Crossing kPathMtuPayload
    // is not an error, it just means IP will fragment the datagram, which for per-frame
    // state costs extra effective packet loss rather than raising any visible failure.
    // sendto() cannot report it, so without this it degrades completely silently.
    //
    // The PEAK is tracked on every send, not only on oversized ones, because otherwise a
    // session that tops out one byte under the limit is indistinguishable from one that
    // never got close. Nothing else in the codebase keeps a high-water mark, so this is
    // the only place the real maximum is observable.
    //
    // Breach warnings are throttled per packet type: an oversized packet is usually
    // oversized every frame and would otherwise flood the log at the send rate. The first
    // breach prints immediately, then at most one line per kMtuWarnSeconds, each carrying
    // the peak and the suppressed count so the throttle loses nothing.
    // ---------------------------------------------------------------------------
    static constexpr float kMtuWarnSeconds = 5.0f;

    struct MtuWarnState {
        size_t   peak = 0;        // largest datagram of this type seen this session
        uint32_t over = 0;        // breaches since the last line was printed
        float    lastLog = -1.0f; // -1 = never logged, so the first breach prints at once
    };

    static MtuWarnState g_mtuWarn[static_cast<size_t>(NetPacketType::CoopGunPose) + 1];

    // Only ever used to label diagnostics
    [[maybe_unused]] static const char* PacketTypeName(NetPacketType t)
    {
        switch (t) {
        case NetPacketType::Hello:   return "Hello";
        case NetPacketType::Welcome: return "Welcome";
        case NetPacketType::Reject:  return "Reject";
        case NetPacketType::Roster:  return "Roster";
        case NetPacketType::State:   return "State";
        case NetPacketType::Goodbye: return "Goodbye";
        case NetPacketType::AnimCmd: return "AnimCmd";
        case NetPacketType::CoopEnemies: return "CoopEnemies";
        case NetPacketType::CoopAlive: return "CoopAlive";
        case NetPacketType::CoopEnemyAnim: return "CoopEnemyAnim";
        case NetPacketType::CoopPose: return "CoopPose";
        case NetPacketType::CoopVictimPose: return "CoopVictimPose";
        case NetPacketType::CoopCombatAnim: return "CoopCombatAnim";
        case NetPacketType::CoopCombatPose: return "CoopCombatPose";
        case NetPacketType::CoopPoseMap: return "CoopPoseMap";
        case NetPacketType::CoopBackpackPose: return "CoopBackpackPose";
        case NetPacketType::CoopGunPose: return "CoopGunPose";
        default:                     return "?";
        }
    }

    // Called for EVERY outgoing datagram with its true on-wire size; warns (throttled) only on a breach.
    static void NoteDatagram(NetPacketType type, size_t datagram)
    {
        const size_t idx = static_cast<size_t>(type);
        if (idx >= (sizeof(g_mtuWarn) / sizeof(g_mtuWarn[0]))) return;

        MtuWarnState& w = g_mtuWarn[idx];
        if (datagram > w.peak) w.peak = datagram;
        if (datagram <= kPathMtuPayload) return;

        w.over++;

        const float now = Now();
        if (w.lastLog >= 0.0f && (now - w.lastLog) < kMtuWarnSeconds) return;
        w.lastLog = now;

        TO1_LOG("[net] WARNING: %s packet of %zu bytes is over the %zu byte limit and gets split on the way (largest %zu, %u since the last warning)\n",
            PacketTypeName(type), datagram, kPathMtuPayload, w.peak, w.over);

        w.over = 0;   // the peak stays: it is session-wide
    }

    // Cleared on leave so a new session starts with a clean high-water mark and the
    // next occurrence warns immediately rather than being eaten by a stale timestamp.
    static void ResetMtuWarnings()
    {
        for (MtuWarnState& w : g_mtuWarn) w = MtuWarnState{};
    }

    static void SendRaw(NetPeer& peer, NetPacketType type, uint8_t senderSlot, uint32_t sequence,
        const void* payload, size_t payloadLen)
    {
        NetPacketHeader hdr{};
        hdr.magic = kNetMagic;
        hdr.version = kProtocolVersion;
        hdr.type = static_cast<uint8_t>(type);
        hdr.senderSlot = senderSlot;
        hdr.sequence = (type == NetPacketType::Hello || type == NetPacketType::Welcome || type == NetPacketType::Roster)
            ? peer.control.Next() : sequence;

        hdr.sessionNonce = peer.sessionNonce;
        const size_t prefix = HeaderBytes(type);
        size_t total = prefix + payloadLen;
        if (total > sizeof(g_sendBuf)) return;

        // Track the TRUE datagram size (payload + our header) and warn if it crosses the MTU.
        // Advisory only -- never drops.
        NoteDatagram(type, total);

        memcpy(g_sendBuf, &hdr, prefix);
        if (payloadLen) memcpy(g_sendBuf + prefix, payload, payloadLen);

        const int sent = transport::Send(peer.addr, g_sendBuf, static_cast<int>(total));
        if (sent >= 0) {
            if (lifecycle::RenewsHeartbeat(type)) peer.lastHeartbeat = Now();
            g_txBytes += total;
            g_txPkts++;
        }
        else if (sent != transport::kSendHeld) {
            // one line per 5 s with the count (host: 331 identical "send error: 0" lines in 3.5 s after the partner left)
            static float s_errAt = -10.0f;
            static uint32_t s_errQuiet = 0;
            const float t = Now();
            if (t - s_errAt < 5.0f) ++s_errQuiet;
            else {
                TO1_LOG("[net] sending failed: Steam result %d (%s), %u more in the last 5 s\n",
                    transport::LastError(), PacketTypeName(type), s_errQuiet);
                s_errAt = t;
                s_errQuiet = 0;
            }
        }
    }

    static void BuildRoster(RosterPayload& out, uint8_t forSlot)
    {
        out = {};
        out.sessionNonce = g_peers[forSlot].sessionNonce;
        out.yourSlot = forSlot;
        out.count = kMaxNetPlayers;
        for (int i = 0; i < kMaxNetPlayers; i++) {
            NetPlayer& p = NetPlayers::BySlot(i);
            RosterEntry& e = out.players[i];
            e.slot = static_cast<uint8_t>(i);
            e.active = p.active ? 1 : 0;
            e.team = kTeamUnknown;
            strncpy_s(e.name, p.name, _TRUNCATE);
            strncpy_s(e.look, p.look, _TRUNCATE);
        }
    }

    static void BroadcastRoster()
    {
        if (g_role != NetRole::Host) return;
        for (int s = 1; s < kMaxNetPlayers; s++) {
            if (!g_peers[s].active) continue;
            RosterPayload r;
            BuildRoster(r, g_peers[s].slot);
            SendRaw(g_peers[s], NetPacketType::Roster, static_cast<uint8_t>(g_mySlot), 0, &r, sizeof(r));
        }
    }

    static NetPeer* PeerForAddr(uint64_t addr)
    {
        for (int s = 0; s < kMaxNetPlayers; s++)
            if (g_peers[s].active && transport::SameAddr(g_peers[s].addr, addr))
                return &g_peers[s];
        return nullptr;
    }

    static void ResetPerSessionStatics();

    // account for the partial ten-second interval before destroying a channel.
    static void ReportChannelClose(int slot)
    {
        const auto& peer = g_peers[slot];
        const auto pending = peer.chan.PendingCount();
        const auto expired = peer.chan.ExpiredCount() - peer.loggedExpired;
        if (expired)
            TO1_LOG("[net] connection closing: %u events given up (%u in the whole session, last type %u), %zu on their way\n",
                expired, peer.chan.ExpiredCount(), peer.chan.LastExpiredType(), pending);
    }

    void LeaveInternal(bool sendGoodbye)
    {
        if (g_role == NetRole::None) return;
        g_eventRoute.SwitchTo(kInvalidSlot);
        NetAnimDictReset();
        NetAnimResetSessionResiduals();

        if (sendGoodbye && transport::IsOpen()) {
            for (int s = 0; s < kMaxNetPlayers; s++)
                if (g_peers[s].active) {
                    const uint64_t nonce = g_peers[s].sessionNonce;
                    for (int i = 0; i < 3; ++i)
                        SendRaw(g_peers[s], NetPacketType::Goodbye, static_cast<uint8_t>(g_mySlot), 0, &nonce, sizeof(nonce));
                }
        }

        NetPlayers::Reset();
        replication::ResetRuntime();
        transport::Close();

        for (int s = 0; s < kMaxNetPlayers; s++) {
            ReportChannelClose(s);
            g_peers[s] = NetPeer{};
            g_peers[s].chan.Reset();
        }
        g_role = NetRole::None;
        g_mySlot = kInvalidSlot;
        g_welcomed = false;
        g_myStateSeq = 0;
        ResetPerSessionStatics();
        ResetMtuWarnings();
        TO1_LOG("[net] session closed\n");
    }

    static void DropPeer(int slot, const char* reason)
    {
        if (slot <= 0 || slot >= kMaxNetPlayers || !g_peers[slot].active) return;
        TO1_LOG("[net] the partner is out of the session (%s)\n", reason);
        const auto addr = g_peers[slot].addr;
        const auto nonce = g_peers[slot].sessionNonce;
        ReportChannelClose(slot);
        g_peers[slot] = NetPeer{};
        // Remember the retired join until this slot is reused or the host exits.
        g_peers[slot].addr = addr;
        g_peers[slot].sessionNonce = nonce;
        g_peers[slot].chan.Reset();
        if (!HostHasGuest()) g_eventRoute.SwitchTo(kInvalidSlot);
        NetAnimClearSlot(slot);
        NetPlayers::OnPeerDropped(slot);
        BroadcastRoster();
    }

    // ---------------------------------------------------------------------------
    // packet handlers
    // ---------------------------------------------------------------------------
    static void HandleHello(const NetPacketHeader& hdr, const uint8_t* body, size_t len,
        uint64_t from)
    {
        if (g_role != NetRole::Host) return;
        float now = Now();

        if (hdr.version != kProtocolVersion) {
            NetPeer tmp{}; tmp.addr = from;
            RejectPayload rj{ static_cast<uint8_t>(NetRejectReason::VersionMismatch), kProtocolVersion };
            SendRaw(tmp, NetPacketType::Reject, static_cast<uint8_t>(g_mySlot), 0, &rj, sizeof(rj));
            static uint16_t s_logged = kProtocolVersion;       // it asks twice a second: one line
            if (s_logged != hdr.version) TO1_LOG("[net] join refused: the partner has another version (network version %u, ours %u)\n", hdr.version, kProtocolVersion);
            s_logged = hdr.version;
            return;
        }

        if (len != sizeof(HelloPayload)) return;
        HelloPayload hello{};
        memcpy(&hello, body, sizeof(hello));
        for (const auto& retired : g_peers) {
            if (!retired.active && retired.sessionNonce && transport::SameAddr(retired.addr, from) &&
                ClassifyHello(hello.sessionNonce, retired.sessionNonce, false) == HelloAction::Ignore) return;
        }
        if (!hello.sessionNonce) return;
        CleanNetText(hello.name, kNetNameLen);
        CleanNetText(hello.look, kNetLookLen);
        if (NetPeer* peer = PeerForAddr(from)) {
            // Compare only IDs from this client. Reordered old Hellos must
            // never roll a replacement connection back to its first run.
            const auto action = ClassifyHello(hello.sessionNonce, peer->sessionNonce, true);
            if (action == HelloAction::Ignore) return;
            if (action == HelloAction::Refresh) {
                if (!peer->control.Accept(hdr.sequence)) return;
                peer->lastRecv = now;
                NetPlayer& known = NetPlayers::BySlot(peer->slot);
                if (hello.look[0] && std::strncmp(known.look, hello.look, kNetLookLen) != 0) {
                    if (known.spawned) {
                        const bool announced = known.announcedSpawn;
                        known.Despawn();
                        known.announcedSpawn = announced;
                    }
                    strncpy_s(known.look, hello.look, _TRUNCATE);
                    TO1_LOG("[net] the partner's character is now \"%s\"\n", to1log::LookText(known.look));
                    BroadcastRoster();
                }
                // A retry or loading heartbeat must preserve sequence and event history.
                RosterPayload r;
                BuildRoster(r, peer->slot);
                SendRaw(*peer, NetPacketType::Welcome, static_cast<uint8_t>(g_mySlot), 0, &r, sizeof(r));
                return;
            }
            // A guest starts one session, not one per packet; its next Hello comes in half a second.
            static float s_lastRestart = -1.0f;
            if (now - s_lastRestart < kHelloResendSeconds) return;
            s_lastRestart = now;
            DropPeer(peer->slot, "new client session");
        }

        int slot = -1;
        for (int s = 1; s < kMaxNetPlayers; s++)
            if (!g_peers[s].active) { slot = s; break; }

        if (slot < 0) {
            NetPeer tmp{}; tmp.addr = from;
            RejectPayload rj{ static_cast<uint8_t>(NetRejectReason::ServerFull), kProtocolVersion };
            SendRaw(tmp, NetPacketType::Reject, static_cast<uint8_t>(g_mySlot), 0, &rj, sizeof(rj));
            TO1_LOG("[net] join refused: the session is full\n");
            return;
        }

        if (!hello.name[0]) sprintf_s(hello.name, "Player %d", slot + 1);
        if (!hello.look[0]) strncpy_s(hello.look, NetPlayers::DefaultLook(slot), _TRUNCATE);

        NetPeer& peer = g_peers[slot];
        peer = NetPeer{};
        if (!HostHasGuest()) g_eventRoute.SwitchTo(static_cast<uint8_t>(g_mySlot));
        peer.active = true;
        peer.slot = static_cast<uint8_t>(slot);
        peer.addr = from;
        peer.sessionNonce = hello.sessionNonce;
        peer.control.Accept(hdr.sequence);
        peer.lastRecv = now;
        peer.chan.Reset();

        NetPlayer& p = NetPlayers::BySlot(slot);
        p.active = true;
        p.isLocal = false;
        strncpy_s(p.name, hello.name, _TRUNCATE);
        strncpy_s(p.look, hello.look, _TRUNCATE);
        p.ResetRuntime();

        TO1_LOG("[net] the partner joined the session (character \"%s\")\n", to1log::LookText(p.look));
        HUD::SHOW_NOTIFICATION((std::string(p.name) + " connected!").c_str(), 5.0f);
        p.announcedSpawn = true;   // shown here; AutoSpawnRemote's first spawn must not show it a second time

        RosterPayload r;
        BuildRoster(r, static_cast<uint8_t>(slot));
        SendRaw(peer, NetPacketType::Welcome, static_cast<uint8_t>(g_mySlot), 0, &r, sizeof(r));
        BroadcastRoster();
        NetAnimTxReset();
    }

    static void HandleWelcome(uint32_t sequence, const uint8_t* body, size_t len)
    {
        if (g_role != NetRole::Client || len < sizeof(RosterPayload)) return;
        RosterPayload r;
        memcpy(&r, body, sizeof(r));
        if (r.sessionNonce != g_peers[0].sessionNonce) return;

        if (!lifecycle::AcceptRoster(r, g_welcomed, g_mySlot, true)) return;
        if (!g_peers[0].control.Accept(sequence)) return;
        bool firstWelcome = !g_welcomed;
        g_mySlot = r.yourSlot;
        if (firstWelcome) g_eventRoute.SwitchTo(r.yourSlot);
        g_welcomed = true;
        g_peers[0].lastRecv = Now();
        NetPlayers::ApplyRoster(r, g_mySlot);

        if (firstWelcome) {
            TO1_LOG("[net] connected to the host\n");
            char msg[64];
            sprintf_s(msg, "Connected! You are player %d", g_mySlot + 1);
            HUD::SHOW_NOTIFICATION(msg, 5.0f);
        }
    }

    static int s_rosterActive = 0;

    static void HandleRoster(uint32_t sequence, const uint8_t* body, size_t len)
    {
        if (g_role != NetRole::Client || len < sizeof(RosterPayload)) return;
        RosterPayload r;
        memcpy(&r, body, sizeof(r));
        if (r.sessionNonce != g_peers[0].sessionNonce) return;
        if (!lifecycle::AcceptRoster(r, g_welcomed, g_mySlot, false)) return;
        if (!g_peers[0].control.Accept(sequence)) return;
        g_peers[0].lastRecv = Now();
        NetPlayers::ApplyRoster(r, g_mySlot);
        const int nowActive = NetPlayers::ActiveCount();
        if (nowActive > s_rosterActive) NetAnimTxReset();
        s_rosterActive = nowActive;
    }

    static void HandleReject(const uint8_t* body, size_t len)
    {
        if (g_role != NetRole::Client) return;
        NetRejectReason reason = NetRejectReason::ServerFull;
        if (len >= 1) reason = static_cast<NetRejectReason>(body[0]);

        const char* msg = (reason == NetRejectReason::VersionMismatch)
            ? "Join rejected: version mismatch (update both sides)"
            : "Join rejected: session is full";
        TO1_LOG("[net] %s\n", msg);
        HUD::SHOW_NOTIFICATION(msg, 6.0f);
        LeaveInternal(false);
    }

    static void HandleGoodbye(uint64_t from, const uint8_t* body, size_t len)
    {
        uint64_t nonce;
        if (len != sizeof(nonce)) return;
        memcpy(&nonce, body, sizeof(nonce));
        NetPeer* peer = PeerForAddr(from);
        if (!peer || nonce != peer->sessionNonce) return;
        if (g_role == NetRole::Host) {
            DropPeer(peer->slot, "goodbye");
        }
        else if (g_role == NetRole::Client) {
            if (transport::SameAddr(from, g_hostAddr)) {
                coop::lobby::SuppressReconnect();
                HUD::SHOW_NOTIFICATION("Host ended the session", 5.0f);
                LeaveInternal(false);
            }
        }
    }

    static void HandleState(const NetPacketHeader& hdr, const uint8_t* body, size_t bodyLen,
        uint64_t from)
    {
        constexpr size_t kFixedPart = offsetof(PlayerNetState, eventBuf);
        if (bodyLen < kFixedPart) return;

        float now = Now();
        NetEventChannel* linkChan = nullptr;
        NetPeer* originPeer = nullptr;

        if (g_role == NetRole::Host) {
            originPeer = PeerForAddr(from);
            if (!originPeer) return;
            if (hdr.senderSlot != originPeer->slot) return;
            originPeer->lastRecv = now;
            linkChan = &originPeer->chan;
        }
        else {
            if (!transport::SameAddr(from, g_hostAddr)) return;
            if (!g_welcomed) return;
            if (hdr.senderSlot >= kMaxNetPlayers || hdr.senderSlot == g_mySlot) return;
            g_peers[0].lastRecv = now;
            linkChan = &g_peers[0].chan;
        }

        static PlayerNetState st;
        memset(&st, 0, kFixedPart);
        size_t copyLen = (std::min)(bodyLen, sizeof(PlayerNetState));
        memcpy(&st, body, copyLen);

        // H4: a length that matches bodyLen but exceeds eventBuf made ReadBlock read past the static st
        if (st.eventBytes > sizeof(st.eventBuf) || kFixedPart + st.eventBytes != bodyLen)
            st.eventBytes = 0;
        CleanNetState(st);

        NetPlayer& p = NetPlayers::BySlot(hdr.senderSlot);
        // A late relayed State after a leave must not resurrect an empty slot.
        // The reliable channel belongs to the host, so still process its block.
        if (p.active && !p.isLocal && !NetEventChannel::AckOnlyState(st, hdr.sequence)) p.PushState(st, hdr.sequence, now);

        if (st.eventBytes > 0 && linkChan) {
            linkChan->ReadBlock(st.eventBuf, st.eventBytes,
                [&](uint8_t type, uint8_t sender, uint8_t target, const uint8_t* data, uint8_t sz)
                {
                    // H4: the host takes a peer's events only as that peer's own (no spoofed host / other slot)
                    if (g_role == NetRole::Host && originPeer && sender != originPeer->slot) return;
                    bool forMe = (target == kBroadcastSlot) ||
                        (target == static_cast<uint8_t>(g_mySlot));
                    if (forMe)
                        replication::HandleNetEvent(sender, type, data, sz);

                    if (g_role == NetRole::Host) {
                        for (int s = 1; s < kMaxNetPlayers; s++) {
                            NetPeer& pr = g_peers[s];
                            if (!pr.active) continue;
                            if (originPeer && pr.slot == originPeer->slot) continue;
                            if (target != kBroadcastSlot && target != pr.slot) continue;
                            pr.chan.Queue(type, sender, target, data, sz, now);
                        }
                    }
                }, coop::NextLoadingEpoch());
        }
    }

    // ---- AnimCmd: the sender's captured AnimCmdList for its NPC puppet ----------
    // Its own packet because the list is large and variable (up to ~1000 dwords);
    // inline in PlayerNetState it would force a worst-case fixed array into every
    // state packet. Pure pose data -- unreliable and unordered on the wire, but
    // sequence-GATED on receive so a reorder cannot apply an older pose over a newer
    // one and a duplicate cannot be republished twice.
    static void HandleAnimCmd(const NetPacketHeader& hdr, const uint8_t* body, size_t bodyLen,
        uint64_t from)
    {
        if (bodyLen < offsetof(AnimCmdPayload, data)) return;

        // same origin checks the State path uses
        if (g_role == NetRole::Host) {
            NetPeer* originPeer = PeerForAddr(from);
            if (!originPeer) return;
            if (hdr.senderSlot != originPeer->slot) return;
        }
        else {
            if (!transport::SameAddr(from, g_hostAddr)) return;
            if (!g_welcomed) return;
            if (hdr.senderSlot >= kMaxNetPlayers || hdr.senderSlot == g_mySlot) return;
        }

        if (!NetAnimRxIngest(hdr.senderSlot, hdr.sequence)) return;

        uint16_t bits;  uint32_t skelId;  uint8_t epoch;
        memcpy(&bits,   body + offsetof(AnimCmdPayload, bits),      sizeof(bits));
        memcpy(&skelId, body + offsetof(AnimCmdPayload, skelId),    sizeof(skelId));
        memcpy(&epoch,  body + offsetof(AnimCmdPayload, dictEpoch), sizeof(epoch));
        uint32_t sendMs = 0;
        memcpy(&sendMs, body + offsetof(AnimCmdPayload, sendMs),    sizeof(sendMs));
        if (bits == 0 || bits > (uint32_t)kMaxAnimCmdBytes * 8u) return;
        if (NetAnimCmdWireSize(bits) != bodyLen) return;        // truncated / malformed

        NetSetRemoteAnimCmds(hdr.senderSlot, body + offsetof(AnimCmdPayload, data), bits, skelId, epoch, sendMs);

        if (g_role == NetRole::Host) {
            for (int s = 1; s < kMaxNetPlayers; ++s) {
                if (s == hdr.senderSlot) continue;
                if (!g_peers[s].active) continue;
                SendRaw(g_peers[s], NetPacketType::AnimCmd, hdr.senderSlot, hdr.sequence, body, bodyLen);
            }
        }
    }

    static void HandlePacket(const uint8_t* buf, int len, uint64_t from)
    {
        if (len < static_cast<int>(kHandshakePrefix)) return;
        NetPacketHeader hdr{};
        memcpy(&hdr, buf, kHandshakePrefix);
        if (hdr.magic != kNetMagic || g_role == NetRole::None) return;
        const auto type = static_cast<NetPacketType>(hdr.type);
        // A mismatched handshake must still reach the version-rejection path.
        if (hdr.version != kProtocolVersion && type != NetPacketType::Hello && type != NetPacketType::Reject) return;
        if (g_role == NetRole::Client &&
            !lifecycle::ClientCanReceive(type, g_welcomed, transport::SameAddr(from, g_hostAddr))) return;
        const size_t prefix = HeaderBytes(type);
        if (len < static_cast<int>(prefix)) return;
        if (prefix != kHandshakePrefix) {
            const auto* peer = PeerForAddr(from);
            uint64_t nonce{};
            memcpy(&nonce, buf + kHandshakePrefix, sizeof nonce);
            if (!peer || !CurrentJoin(peer->sessionNonce, nonce)) return;
            // Nobody speaks for another slot. A guest that leaves before its Welcome has no slot yet.
            if (hdr.senderSlot != peer->slot && type != NetPacketType::Goodbye) return;
            hdr.sessionNonce = nonce;
        }
        g_rxBytes += static_cast<uint64_t>(len);

        const uint8_t* body = buf + prefix;
        size_t bodyLen = static_cast<size_t>(len) - prefix;

        switch (static_cast<NetPacketType>(hdr.type)) {
        case NetPacketType::Hello:   HandleHello(hdr, body, bodyLen, from); break;
        case NetPacketType::Welcome: HandleWelcome(hdr.sequence, body, bodyLen); break;
        case NetPacketType::Roster:  HandleRoster(hdr.sequence, body, bodyLen); break;
        case NetPacketType::Reject:  HandleReject(body, bodyLen); break;
        case NetPacketType::State:   HandleState(hdr, body, bodyLen, from); break;
        case NetPacketType::AnimCmd: HandleAnimCmd(hdr, body, bodyLen, from); break;
        case NetPacketType::Goodbye: HandleGoodbye(from, body, bodyLen); break;
        case NetPacketType::CoopEnemies:
            // Only a client takes enemy positions, and only from its host.
            if (g_role == NetRole::Client && transport::SameAddr(from, g_hostAddr))
                if (NetPeer* host = PeerForAddr(from); host && host->enemies.Accept(hdr.sequence))
                    coop::enemies::OnHostState(body, bodyLen);
            break;
        case NetPacketType::CoopAlive:
            if (g_role == NetRole::Client && transport::SameAddr(from, g_hostAddr))
                coop::enemies::OnHostAlive(body, bodyLen);
            break;
        case NetPacketType::CoopEnemyAnim:
            // both ways: a client takes it from its host, the host from a known peer
            if ((g_role == NetRole::Client && transport::SameAddr(from, g_hostAddr)) ||
                (g_role == NetRole::Host && PeerForAddr(from)))
                coop::enemies::OnEnemyAnim(hdr.senderSlot, body, bodyLen);
            break;
        case NetPacketType::CoopCombatPose:
            // both ways -- host streams host-owned enemies; client streams client-owned enemies
            if ((g_role == NetRole::Client && transport::SameAddr(from, g_hostAddr)) ||
                (g_role == NetRole::Host && PeerForAddr(from)))
                coop::enemies::OnCombatPose(hdr.senderSlot, body, bodyLen);
            break;
        case NetPacketType::CoopVictimPose:
            if ((g_role == NetRole::Client && transport::SameAddr(from, g_hostAddr)) ||
                (g_role == NetRole::Host && PeerForAddr(from)))
                coop::enemies::OnVictimPose(hdr.senderSlot, body, bodyLen);
            break;
        case NetPacketType::CoopPose:
            if ((g_role == NetRole::Client && transport::SameAddr(from, g_hostAddr)) ||
                (g_role == NetRole::Host && PeerForAddr(from)))
                coop::OnPartnerPose(hdr.senderSlot, body, bodyLen);
            break;
        case NetPacketType::CoopPoseMap:
            if ((g_role == NetRole::Client && transport::SameAddr(from, g_hostAddr)) ||
                (g_role == NetRole::Host && PeerForAddr(from)))
                coop::OnPartnerPoseMap(hdr.senderSlot, body, bodyLen);
            break;
        case NetPacketType::CoopBackpackPose:
            if ((g_role == NetRole::Client && transport::SameAddr(from, g_hostAddr)) ||
                (g_role == NetRole::Host && PeerForAddr(from)))
                coop::OnPartnerBackpackPose(hdr.senderSlot, body, bodyLen);
            break;
        case NetPacketType::CoopGunPose:
            if ((g_role == NetRole::Client && transport::SameAddr(from, g_hostAddr)) ||
                (g_role == NetRole::Host && PeerForAddr(from)))
                coop::OnPartnerGunPose(hdr.senderSlot, body, bodyLen);
            break;
        default: break;
        }
    }

    // Co-op: host -> every connected partner, unreliable (newest packet wins).
    static void SendCoopToPeers(NetPacketType type, const void* payload, size_t len)
    {
        if (g_role != NetRole::Host) return;
        for (int s = 0; s < kMaxNetPlayers; s++) {
            NetPeer& peer = g_peers[s];
            if (!peer.active) continue;
            SendRaw(peer, type, static_cast<uint8_t>(g_mySlot), type == NetPacketType::CoopEnemies ? peer.enemies.Next() : 0, payload, len);
        }
    }
    void SendCoopEnemies(const void* payload, size_t len) { SendCoopToPeers(NetPacketType::CoopEnemies, payload, len); }
    void SendCoopAlive(const void* payload, size_t len)   { SendCoopToPeers(NetPacketType::CoopAlive, payload, len); }
    // Co-op, both ways (unlike the two above): every connected peer, unreliable.
    void SendCoopPose(const void* payload, size_t len)
    {
        if (!IsConnected()) return;
        for (int s = 0; s < kMaxNetPlayers; s++) {
            NetPeer& peer = g_peers[s];
            if (!peer.active) continue;
            SendRaw(peer, NetPacketType::CoopPose, static_cast<uint8_t>(g_mySlot), 0, payload, len);
        }
    }

    void SendCoopPoseMap(const void* payload, size_t len)
    {
        if (!IsConnected()) return;
        for (int s = 0; s < kMaxNetPlayers; s++) {
            NetPeer& peer = g_peers[s];
            if (!peer.active) continue;
            SendRaw(peer, NetPacketType::CoopPoseMap, static_cast<uint8_t>(g_mySlot), 0, payload, len);
        }
    }

    void SendCoopBackpackPose(const void* payload, size_t len)
    {
        if (!IsConnected()) return;
        for (int s = 0; s < kMaxNetPlayers; s++) {
            NetPeer& peer = g_peers[s];
            if (!peer.active) continue;
            SendRaw(peer, NetPacketType::CoopBackpackPose, static_cast<uint8_t>(g_mySlot), 0, payload, len);
        }
    }

    void SendCoopGunPose(const void* payload, size_t len)
    {
        if (!IsConnected()) return;
        for (int s = 0; s < kMaxNetPlayers; s++) {
            NetPeer& peer = g_peers[s];
            if (!peer.active) continue;
            SendRaw(peer, NetPacketType::CoopGunPose, static_cast<uint8_t>(g_mySlot), 0, payload, len);
        }
    }

    void SendCoopCombatPose(const void* payload, size_t len)
    {
        if (!IsConnected()) return;
        for (int s = 0; s < kMaxNetPlayers; s++) {
            NetPeer& peer = g_peers[s];
            if (!peer.active) continue;
            SendRaw(peer, NetPacketType::CoopCombatPose, static_cast<uint8_t>(g_mySlot), 0, payload, len);
        }
    }

    void SendCoopVictimPose(const void* payload, size_t len)
    {
        if (!IsConnected()) return;
        for (int s = 0; s < kMaxNetPlayers; s++) {
            NetPeer& peer = g_peers[s];
            if (!peer.active) continue;
            SendRaw(peer, NetPacketType::CoopVictimPose, static_cast<uint8_t>(g_mySlot), 0, payload, len);
        }
    }

    void SendCoopEnemyAnim(const void* payload, size_t len)
    {
        if (!IsConnected()) return;
        for (int s = 0; s < kMaxNetPlayers; s++) {
            NetPeer& peer = g_peers[s];
            if (!peer.active) continue;
            SendRaw(peer, NetPacketType::CoopEnemyAnim, static_cast<uint8_t>(g_mySlot), 0, payload, len);
        }
    }


    static constexpr uint32_t kEvtRingCap   = 256; // power of two, far past worst case
    static_assert((kEvtRingCap & (kEvtRingCap - 1)) == 0);

    struct RingEvent {
        std::atomic<uint32_t> ready{ 0 };  // 0 = free / being written, 1 = ready to drain
        uint64_t route = 0;                // sender and connection generation from one snapshot
        float    now = 0.0f;               // Now() at enqueue -- channel pacing timestamp
        uint8_t  type = 0;
        uint8_t  sender = 0;               // g_mySlot at enqueue (call-time capture)
        uint8_t  target = 0;
        uint8_t  size = 0;
        uint8_t  data[kMaxEventPayload];
    };
    static RingEvent             g_evtRing[kEvtRingCap];
    static std::atomic<uint64_t> g_evtHead{ 0 };     // producers reserve via compare_exchange
    static std::atomic<uint64_t> g_evtTail{ 0 };     // consumer-owned; atomic for the capacity check
    static std::atomic<long>     g_evtOverflow{ 0 }; // release-mode overflow counter (never reset)

    static void NoteEventRingOverflow()
    {
        const long n = g_evtOverflow.fetch_add(1, std::memory_order_relaxed) + 1;
        if (n == 1 || (n % 64) == 0)               // count-throttled: hook paths must not log-spam
            TO1_LOG("[net] WARNING: a game event was lost, the event buffer is full (%ld so far)\n", n);
    }

    // Routing, run at the drain point on the game thread.
    static void RouteRingEvent(const RingEvent& e)
    {
        if (g_role == NetRole::Client) {
            // The host routes; we just hand it to our one link.
            if (g_peers[0].active)
                g_peers[0].chan.Queue(e.type, e.sender, e.target, e.data, e.size, e.now);
            return;
        }

        for (int s = 1; s < kMaxNetPlayers; s++) {
            NetPeer& peer = g_peers[s];
            if (!peer.active) continue;
            if (e.target != kBroadcastSlot && e.target != peer.slot) continue;
            peer.chan.Queue(e.type, e.sender, e.target, e.data, e.size, e.now);
        }
    }

    // Game thread only (from Update). Strict FIFO: stops at the first entry a
    // producer is still writing; whatever remains is picked up next drain.
    static void DrainEventRing()
    {
        const uint64_t route = g_eventRoute.Snapshot();
        uint64_t       tail = g_evtTail.load(std::memory_order_relaxed);
        const uint64_t head = g_evtHead.load(std::memory_order_acquire);
        while (tail != head) {
            RingEvent& e = g_evtRing[tail % kEvtRingCap];
            if (!e.ready.load(std::memory_order_acquire))
                break;                                 // mid-write producer: preserve FIFO, stop
            if (e.route == route && g_role != NetRole::None)
                RouteRingEvent(e);                     // dead-generation entries are discarded
            e.ready.store(0, std::memory_order_relaxed);
            ++tail;
            g_evtTail.store(tail, std::memory_order_release);
        }
    }

    static void SendHello()
    {
        HelloPayload hello{};
        // All three join paths create a fresh host peer before their first Hello.
        // The clock is local to the client. No synchronization with the host is needed.
        if (!g_peers[0].sessionNonce) {
            static uint64_t previous = 0;
            const auto ticks = std::chrono::system_clock::now().time_since_epoch().count();
            previous = (std::max)(previous + 1, static_cast<uint64_t>(ticks));
            g_peers[0].sessionNonce = previous;
        }
        hello.sessionNonce = g_peers[0].sessionNonce;
        strncpy_s(hello.name, LocalName(), _TRUNCATE);
        strncpy_s(hello.look, g_localLook, _TRUNCATE);
        SendRaw(g_peers[0], NetPacketType::Hello, kInvalidSlot, 0, &hello, sizeof(hello));
        g_lastHelloTime = Now();
    }
    static PlayerNetState s_lastGood;
    static lifecycle::CaptureHistory s_captureHistory;

    static void SendPhase()
    {
        float now = Now();
        // H4: State + AnimCmd went out every frame (~110-140 Hz in the saved runs, ~45-70 KB/s each way, and the AnimCmd
        // lists were dropped at the partner's rig gate 100% of the time). 60 Hz; no burst after a stall.
        static float s_nextSend = 0.0f;
        constexpr float kSendInterval = 1.0f / 60.0f;
        if (now < s_nextSend) return;
        s_nextSend = coop::frame::NextSend(s_nextSend, now, kSendInterval);

        static PlayerNetState myState;
        const bool linked = s_captureHistory.Begin(g_eventRoute.Snapshot());
        const bool captured = linked && replication::CaptureLocalState(myState);

        if (captured) { s_lastGood = myState; s_captureHistory.valid = true; }
        else if (s_captureHistory.valid) myState = s_lastGood;
        myState.down = coop::downed::LocalState();         // always the present one, also beside a kept state (loading, dead)

        const bool canSend = linked && s_captureHistory.valid;
        if (canSend)
            g_myStateSeq++;

        static AnimCmdPayload s_anim;
        // a list the partner's rig gate would drop (different character,: every list, ~60/s, both ways) is not
        // encoded or sent; the pose stream drives the copy. Decided before the encode: the dictionary is charged only on a send.
        const uint32_t rigOff = (canSend && captured) ? NetPartnerRigDiffers() : 0;
        {
            static uint32_t s_rigOffLogged = 0;                // 0 = the same body type, or not known yet: no line
            if (rigOff != s_rigOffLogged && (canSend && captured)) {
                s_rigOffLogged = rigOff;
                if (rigOff) TO1_LOG("[net] the partner plays another body type: poses are sent instead of animation lists\n");
            }
        }
        if (canSend && captured && !rigOff) {
            s_anim.bits = NetGetLocalAnimCmds(s_anim.data, static_cast<uint16_t>(kMaxAnimCmdBytes), &s_anim.skelId, &s_anim.dictEpoch);
            s_anim.sendMs = NetAnimClockMs();
        }
        else
            s_anim.bits = 0;

        for (int s = 0; s < kMaxNetPlayers; s++) {
            NetPeer& peer = g_peers[s];
            if (!peer.active) continue;

            if (canSend) {
                myState.eventBytes = static_cast<uint16_t>(
                    peer.chan.WriteBlock(myState.eventBuf, sizeof(myState.eventBuf), now));
                SendRaw(peer, NetPacketType::State, static_cast<uint8_t>(g_mySlot), g_myStateSeq,
                    &myState, NetStateWireSize(myState.eventBytes));

                if (s_anim.bits)
                    SendRaw(peer, NetPacketType::AnimCmd, static_cast<uint8_t>(g_mySlot),
                        g_myStateSeq, &s_anim, NetAnimCmdWireSize(s_anim.bits));
            }
            else if (linked && peer.chan.HasAcks()) {
                PlayerNetState ack{};
                ack.eventBytes = static_cast<uint16_t>(peer.chan.WriteBlock(ack.eventBuf, sizeof ack.eventBuf, now, true));
                if (ack.eventBytes) SendRaw(peer, NetPacketType::State, static_cast<uint8_t>(g_mySlot), 0,
                    &ack, NetStateWireSize(ack.eventBytes));
            }
            else if (now - peer.lastHeartbeat > 1.0f) {
                if (g_role == NetRole::Client) {
                    SendHello();
                }
                else {
                    RosterPayload r;
                    BuildRoster(r, peer.slot);
                    SendRaw(peer, NetPacketType::Roster, static_cast<uint8_t>(g_mySlot), 0, &r, sizeof(r));
                }
            }

            if (g_role == NetRole::Host) {
                for (int r = 0; r < kMaxNetPlayers; r++) {
                    if (r == g_mySlot || r == peer.slot) continue;
                    NetPlayer& rp = NetPlayers::BySlot(r);
                    if (!rp.active || !rp.hasState) continue;
                    rp.stateNew.eventBytes = 0;
                    SendRaw(peer, NetPacketType::State, static_cast<uint8_t>(r), rp.lastSequence,
                        &rp.stateNew, NetStateWireSize(0));
                }
            }
        }
    }


    static void ResetPerSessionStatics()
    {
        s_rosterActive = 0;
        s_lastGood     = PlayerNetState{};
        s_captureHistory = {};
    }

    void HostGame()
    {
        LeaveInternal(true);

        if (!transport::EnableSteam()) {
            HUD::SHOW_NOTIFICATION("Steam is not available", 5.0f);
            return;
        }

        g_role = NetRole::Host;
        g_mySlot = 0;
        g_welcomed = true;

        NetPlayers::Reset();
        NetPlayers::SetupLocal(0, LocalName(), g_localLook);

        TO1_LOG("[net] hosting over Steam\n");
    }

    void JoinGameSteam(uint64_t hostSteamId)
    {
        LeaveInternal(true);

        if (!transport::EnableSteam()) {
            HUD::SHOW_NOTIFICATION("Steam is not available", 5.0f);
            return;
        }

        g_role = NetRole::Client;
        g_mySlot = kInvalidSlot;
        g_welcomed = false;
        g_hostAddr = hostSteamId;
        g_joinStartTime = Now();

        NetPlayers::Reset();

        g_peers[0] = NetPeer{};
        g_peers[0].active = true;
        g_peers[0].slot = 0; // host is always slot 0
        g_peers[0].addr = hostSteamId;
        g_peers[0].lastRecv = Now();
        g_peers[0].chan.Reset();

        TO1_LOG("[net] connecting to the host over Steam\n");
        SendHello();
    }

    void Leave()
    {
        if (!IsRunning()) return;
        LeaveInternal(true);
        HUD::SHOW_NOTIFICATION("Left the session", 4.0f);
    }

    void Update()
    {
        if (g_role == NetRole::None) return;
        float now = Now();
        {   // once a minute while connected: the state of the connection
            static float s_netAt = 0.0f;
            if (now - s_netAt >= 60.0f) {
                const float dt = now - s_netAt;
                s_netAt = now;
                if (IsConnected() && dt < 90.0f)
                    for (int s = 0; s < kMaxNetPlayers; s++) {
                        if (!g_peers[s].active) continue;
                        char steam[160] = "";
                        const uint64_t sid = g_peers[s].addr;
                        if (sid) net::steam::SessionStatusLine(sid, steam, sizeof steam);
                        TO1_LOG("[net] last minute: sent %.1f KB/s in %.0f packets/s, received %.1f KB/s, answer time %d ms | %s\n",
                            static_cast<float>(g_txBytes) / 1024.0f / dt, static_cast<float>(g_txPkts) / dt, static_cast<float>(g_rxBytes) / 1024.0f / dt,
                            NetPlayers::BySlot(g_peers[s].slot).PingMs(), steam);
                    }
                g_txBytes = g_rxBytes = 0;
                g_txPkts = 0;
            }
        }

        for (int i = 0; i < 1000; i++) {
            uint64_t from = 0;
            int bytes = transport::Recv(g_recvBuf, sizeof(g_recvBuf), &from);
            if (bytes <= 0) break;
            HandlePacket(g_recvBuf, bytes, from);
            if (g_role == NetRole::None) return; // Goodbye / Reject closed the transport
        }

        DrainEventRing();

        if (g_role == NetRole::Client && !g_welcomed) {
            if (now - g_joinStartTime > kJoinGiveUpSeconds) {
                TO1_LOG("[net] the host did not answer - giving up\n");
                g_timedOut = true;
                HUD::SHOW_NOTIFICATION("Could not reach host (timed out)", 5.0f);
                LeaveInternal(false);
                return;
            }
            if (now - g_lastHelloTime > kHelloResendSeconds)
                SendHello();
        }

        // State keeps the link alive but does not carry identity. Repair a
        // lost look change or roster even during uninterrupted gameplay.
        else if (g_role == NetRole::Client && now - g_lastHelloTime >= 4.0f)
            SendHello();

        // H4: reliable events given up on (never acked): one line when the count grows, at most every 10 s
        {
            static float s_nextExpLog = 0.0f;
            if (now >= s_nextExpLog) {
                s_nextExpLog = now + 10.0f;
                for (int s = 0; s < kMaxNetPlayers; s++) {
                    if (!g_peers[s].active) continue;
                    const uint32_t n = g_peers[s].chan.ExpiredCount();
                    if (n == g_peers[s].loggedExpired) continue;
                    TO1_LOG("[net] WARNING: %u game events were never confirmed by the partner (%u so far, last type %u, %zu waiting)\n",
                        n - g_peers[s].loggedExpired, n, g_peers[s].chan.LastExpiredType(), g_peers[s].chan.PendingCount());
                    g_peers[s].loggedExpired = n;
                }
            }
        }

        if (g_role == NetRole::Host) {
            for (int s = 1; s < kMaxNetPlayers; s++) {
                NetPeer& pr = g_peers[s];
                if (!pr.active) continue;
                if (now - pr.lastRecv > kNetTimeoutSeconds) { DropPeer(s, "timeout"); continue; }
                // the partner's game closed -> Steam takes it out of our lobby within seconds, but the session kept the slot
                // for the full 45 s silence timeout (host: "Psych left your lobby" 00:20:59.768, dropped 00:21:35.492), streaming
                // 36-60 KB/s into a dead Steam session meanwhile. A quiet Steam peer that was our lobby partner and is not any more is gone.
                if (lifecycle::LobbyPartnerLeft(pr.addr, coop::lobby::PartnerId(), pr.lobbyPartner, now - pr.lastRecv))
                    DropPeer(s, "left the Steam lobby");
            }
        }
        else if (g_role == NetRole::Client && g_welcomed) {
            if (now - g_peers[0].lastRecv > kNetTimeoutSeconds) {
                TO1_LOG("[net] connection to the host lost\n");
                g_timedOut = true;
                HUD::SHOW_NOTIFICATION("Connection to host lost", 5.0f);
                LeaveInternal(false);
                return;
            }
        }

        SendPhase();
    }

    bool    IsRunning() { return g_role != NetRole::None; }
    bool    TakeTimedOut() { const bool t = g_timedOut; g_timedOut = false; return t; }
    bool    IsHost() { return g_role == NetRole::Host; }
    int     MySlot() { return g_mySlot; }

    uint64_t ConnectionGeneration() { return g_eventRoute.Snapshot() >> 8; }
    uint64_t StateGeneration()
    {
        uint32_t lost = 0;
        for (const NetPeer& p : g_peers) lost += p.chan.StatesGivenUp();
        return ConnectionGeneration() << 16 | (lost & 0xFFFFu);
    }

    bool IsConnected()
    {
        // Called from animation, sound and damage workers during join and teardown.
        return lifecycle::EventRoute::Sender(g_eventRoute.Snapshot()) != kInvalidSlot;
    }

    const char* LocalName()
    {
        return g_localName[0] ? g_localName : "Player";
    }
    void SetLocalName(const char* name)
    {
        if (!name || !name[0]) return;
        if (name != g_localName)
            strncpy_s(g_localName, name, _TRUNCATE);
        if (NetPlayer* l = NetPlayers::Local()) {
            strncpy_s(l->name, LocalName(), _TRUNCATE);
            if (g_role == NetRole::Host) BroadcastRoster();
        }
    }

    const char* LocalLook() { return g_localLook; }
    void SetLocalLook(const char* look)
    {
        const char* next = look ? look : "";
        const bool changed = std::strncmp(g_localLook, next, kNetLookLen) != 0;
        strncpy_s(g_localLook, next, _TRUNCATE);
        if (NetPlayer* l = NetPlayers::Local()) {
            strncpy_s(l->look, g_localLook, _TRUNCATE);
            if (g_role == NetRole::Host) BroadcastRoster();
        }
        // The host learned our look from HELLO. A No Return look chosen after
        // that join has to ride the same packet. An already-connected host
        // copies it onto our slot and broadcasts the roster.
        if (changed && g_role == NetRole::Client && g_peers[0].active)
            SendHello();
        if (changed) TO1_LOG("[net] our character is \"%s\"\n", g_localLook[0] ? to1log::LookText(g_localLook) : "(default)");
    }

    void SendEventRaw(uint8_t type, const void* data, uint8_t size, uint8_t targetSlot)
    {
        const auto route = g_eventRoute.Snapshot();
        if (lifecycle::EventRoute::Sender(route) == kInvalidSlot || (size && !data)) return;

        if (size > kMaxEventPayload)
            size = static_cast<uint8_t>(kMaxEventPayload);

        // Check capacity and claim the position together. A stalled producer
        // cannot overrun the ring after another producer fills the last slot.
        uint64_t idx;
        if (!lifecycle::Reserve(g_evtHead, g_evtTail, kEvtRingCap, idx)) { NoteEventRingOverflow(); return; }
        RingEvent& e = g_evtRing[idx % kEvtRingCap];
        e.route  = route;
        e.now    = Now();
        e.type   = type;
        e.sender = lifecycle::EventRoute::Sender(route);
        e.target = targetSlot;
        e.size   = size;
        if (size && data) memcpy(e.data, data, size);
        e.ready.store(1, std::memory_order_release);
    }

}