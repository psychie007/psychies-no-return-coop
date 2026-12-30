// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#include "coop/downed-rules.hpp"
#include "coop/lobbylink.hpp"
#include "coop/lobby.hpp"
#include "coop/version.hpp"
#include "net-steam.hpp"
#include "net/protocol/net-protocol.hpp"   // CleanNetText
#include "log.hpp"

#include <atomic>
#include <cstdio>
#include <cstring>

namespace coop::link {

    namespace {
        constexpr uint8_t kMagic = 'P';
        enum : uint8_t {
            kHello = 1, kPing = 2, kPong = 3, kStart = 4, kAck = 5, kBye = 6, kPhase = 7,
            kBoardKey = 8, kEncVote = 9, kEncReady = 10, kSharedHub = 11
        };
        enum : uint8_t { kHeardYou = 1, kImUp = 2 };      // HELLO flags
        constexpr uint64_t kHelloEveryMs = 1000, kPingEveryMs = 1000, kLostAfterMs = 10000;
        constexpr int kPingSize = 2 + 4 + 8 + 1 + 4;

        State    g_state = State::Down;
        uint64_t g_peer = 0;
        bool     g_heard = false;          // we got the partner's HELLO
        bool     g_peerHeardUs = false;    // the partner says it got ours
        bool     g_versionBad = false;
        uint64_t g_lastHeard = 0, g_nextHello = 0, g_nextPing = 0, g_now = 0;
        // PHASE and PING cross different delivery lanes. READY has its own
        // receive cursor so unrelated pings cannot suppress a release.
        struct Order {
            bool seen = false;
            uint32_t last = 0;
            bool Accept(uint32_t seq) {
                if (seen && (seq == last || seq - last >= 0x80000000u)) return false;
                seen = true;
                last = seq;
                return true;
            }
        };
        Order g_phaseOrder, g_readyOrder;
        uint32_t NextOrder() {
            static uint64_t last = 0;
            last = g_now > last ? g_now : last + 1;
            return static_cast<uint32_t>(last);
        }
        int      g_pingMs = -1;
        char     g_name[64] = "", g_version[48] = "";
        // START: the host's counter, the last start each side took, whether the guest acked
        uint32_t g_startCounter = 0, g_lastStartSeen = 0, g_sentStart = 0;
        bool     g_startPending = false, g_acked = false;
        uint32_t g_pendingId = 0, g_pendingSeed = 0, g_pendingRules = 0;
        uint8_t  g_pendingDiff = 0xFF;
        uint8_t  g_phase = static_cast<uint8_t>(Phase::InLobby);
        uint8_t  g_peerPhase = static_cast<uint8_t>(Phase::InLobby);
        uint32_t g_overSeed = 0, g_peerOverSeed = 0;   // SetRunOver; kept when the partner changes: the seed says which run it was
        char     g_menuPage[64] = "";
        char     g_status[160] = "";
        // Encounter board. The outgoing vote is kept across a partner change so it
        // can be sent again when the link comes back. What we heard is not.
        uint64_t g_outBoard = 0;
        bool     g_outBoardSet = false;
        bool     g_resendBoard = false;
        bool     g_outVoteValid = false;
        uint8_t  g_outActive = 0;
        int32_t  g_outCard = -1, g_outDepth = -1;
        uint64_t g_outNode = 0, g_outSub = 0;
        bool     g_resendVote = false;
        uint64_t g_peerBoard = 0;
        bool     g_havePeerVote = false;
        uint8_t  g_peerActive = 0;
        int32_t  g_peerCard = -1, g_peerDepth = -1;
        uint64_t g_peerNode = 0, g_peerSub = 0;
        bool     g_havePeerEnc = false;
        uint32_t g_peerEncEpoch = 0;
        uint8_t  g_peerEncPresent = 0;
        uint32_t g_peerEncGen = 0;
        // Shared Hideout toggle + host hubNode/hubSubnode.
        bool     g_outHubValid = false, g_resendHub = false;
        uint8_t  g_outHubEnabled = 1;
        uint8_t  g_outHubLoot = 0;         // SHARED LOOT (host), bit 1 of the HUB flags byte
        uint8_t  g_outHubDiff = 0;         // CO-OP DIFFICULTY (host) 0..2, bits 2-3 of the HUB flags byte
        uint8_t  g_outHubChar = 0;         // the host's locked character + 1 (0 = none), bits 4-7 of the HUB flags byte
        uint8_t  g_outHubBleed = coop::downed::kBleedDefault;   // DOWNED (host): bleed-out seconds, 0 = OFF
        uint64_t g_outHubNode = 0, g_outHubSub = 0;
        bool     g_havePeerHub = false;
        uint8_t  g_peerHubEnabled = 1;
        uint8_t  g_peerHubLoot = 0;
        uint8_t  g_peerHubDiff = 0;
        uint8_t  g_peerHubBleed = 0;
        std::atomic<int32_t> g_peerHubChar{ -1 };
        uint64_t g_peerHubNode = 0, g_peerHubSub = 0;

        void Put32(uint8_t* p, uint32_t v) { std::memcpy(p, &v, 4); }
        void Put64(uint8_t* p, uint64_t v) { std::memcpy(p, &v, 8); }
        uint32_t Get32(const uint8_t* p) { uint32_t v; std::memcpy(&v, p, 4); return v; }
        uint64_t Get64(const uint8_t* p) { uint64_t v; std::memcpy(&v, p, 8); return v; }

        void ResetPeer(uint64_t peer)
        {
            g_peer = peer;
            g_state = peer ? State::Hello : State::Down;
            g_heard = g_peerHeardUs = g_versionBad = false;
            g_lastHeard = g_now;
            g_nextHello = g_now;
            g_nextPing = 0;
            g_pingMs = -1;
            g_name[0] = g_version[0] = 0;
            g_acked = false;
            g_sentStart = 0;
            // A partner leaving must not leave a START latched for the next person, and a START
            // the guest had not taken yet is dropped with the peer it belonged to.
            g_startPending = false;
            g_pendingId = g_pendingRules = 0;
            g_pendingSeed = 0;
            g_pendingDiff = 0xFF;
            g_lastStartSeen = 0;
            g_phaseOrder = {};
            g_readyOrder = {};
            g_peerPhase = static_cast<uint8_t>(Phase::InLobby);
            g_peerBoard = 0;
            g_havePeerVote = false;
            g_peerActive = 0;
            g_peerCard = -1;
            g_peerDepth = -1;
            g_peerNode = g_peerSub = 0;
            g_havePeerEnc = false;
            g_peerEncEpoch = 0;
            g_peerEncPresent = 0;
            g_havePeerHub = false;
            g_peerHubEnabled = 1;
            g_peerHubLoot = 0;
            g_peerHubDiff = 0;
            g_peerHubBleed = 0;
            g_peerHubChar = -1;
            g_peerHubNode = g_peerHubSub = 0;
            // The local board, vote and shared-hub setting stay. The new peer has not heard them.
            if (g_outBoardSet) g_resendBoard = true;
            if (g_outVoteValid && g_outActive) g_resendVote = true;
            if (g_outHubValid) g_resendHub = true;
        }

        void EmitHub()
        {
            if (!g_outHubValid || !g_peer || g_state != State::Up) return;
            uint8_t b[2 + 1 + 8 + 8 + 1] = { kMagic, kSharedHub, static_cast<uint8_t>(g_outHubEnabled | (g_outHubLoot << 1) | (g_outHubDiff << 2) | (g_outHubChar << 4)) };
            Put64(b + 3, g_outHubNode);
            Put64(b + 11, g_outHubSub);
            b[19] = g_outHubBleed;
            if (net::steam::SendReliable(g_peer, b, sizeof(b), net::steam::kChannelLink))
                g_resendHub = false;
        }

        void EmitBoard()
        {
            // Key 0 is a real clear (left the Hideout). It still has to go out.
            if (!g_outBoardSet || !g_peer || g_state != State::Up) return;
            uint8_t b[2 + 8] = { kMagic, kBoardKey };
            Put64(b + 2, g_outBoard);
            if (net::steam::SendReliable(g_peer, b, sizeof(b), net::steam::kChannelLink))
                g_resendBoard = false;
        }

        void EmitVote()
        {
            if (!g_outVoteValid || !g_peer || g_state != State::Up) return;
            uint8_t b[2 + 1 + 4 + 4 + 8 + 8] = { kMagic, kEncVote, g_outActive };
            Put32(b + 3, static_cast<uint32_t>(g_outCard));
            Put32(b + 7, static_cast<uint32_t>(g_outDepth));
            Put64(b + 11, g_outNode);
            Put64(b + 19, g_outSub);
            if (net::steam::SendReliable(g_peer, b, sizeof(b), net::steam::kChannelLink))
                g_resendVote = false;
        }

        bool MenuReadyForStart()
        {
            if (!g_menuPage[0]) return true;
            // Lobby, main menu, or any page of this run's setup. A page that is none of
            // these (run summary, "menu/other", in-game) is the way back from a run:
            // the START stays latched until one of these is on screen.
            static const char* kReady[] = {
                "menu/page-rogue",
                "menu/page-game-select",
                "menu/page-new-run",
                "menu/page-new-run-difficulty",
                "menu/page-new-run-difficulty-custom",
                "menu/page-new-run-custom",
                "t2r-menu-character-select/t2r-character-select",
                "menu/message-box-yes-no_newrun",
            };
            for (const char* p : kReady)
                if (std::strcmp(g_menuPage, p) == 0) return true;
            return false;
        }

        // Guest: while the host's new START waits for our menu we are still in the last run and the host is not. So ReadyToLoad /
        // InRun of either side says nothing to the other one: both count as "in setup" until the START is taken.
        uint8_t ForPartner(uint8_t phase)
        {
            const bool twoRuns = g_startPending && !coop::lobby::IsLobbyHost();
            return twoRuns && phase > static_cast<uint8_t>(Phase::InSetup) ? static_cast<uint8_t>(Phase::InSetup) : phase;
        }

        // What we tell the partner of ourselves. A host is not ready while the guest has not taken the new START: in a line gap he
        // would load his old pick alone.
        uint8_t OurPhase()
        {
            if (coop::lobby::IsLobbyHost() && g_phase == static_cast<uint8_t>(Phase::ReadyToLoad) && !g_acked) return static_cast<uint8_t>(Phase::InSetup);
            return ForPartner(g_phase);
        }

        // Reliable, including the session-restart flag (8 | 32).
        void SendPhase()
        {
            uint8_t b[7] = { kMagic, kPhase, OurPhase() };
            Put32(b + 3, NextOrder());
            net::steam::SendReliable(g_peer, b, sizeof(b), net::steam::kChannelLink);
        }

        void SendPing()
        {
            if (!g_peer || g_state != State::Up) return;
            uint8_t b[kPingSize] = { kMagic, kPing };
            Put32(b + 2, NextOrder());
            Put64(b + 6, g_now);
            b[14] = OurPhase();
            Put32(b + 15, g_overSeed);
            net::steam::Send(g_peer, b, sizeof(b), net::steam::kChannelLink);
            // ReadyToLoad has to be on the wire before the other PC loads. The phase
            // packet is reliable; this ping repeats it quickly while we are holding.
            const uint64_t every = (g_phase == static_cast<uint8_t>(Phase::ReadyToLoad)) ? 100 : kPingEveryMs;
            g_nextPing = g_now + every;
        }

        void SendHello()
        {
            uint8_t b[160];
            size_t n = 0;
            b[n++] = kMagic; b[n++] = kHello;
            b[n++] = static_cast<uint8_t>((g_heard ? kHeardYou : 0) | (g_state == State::Up ? kImUp : 0));
            const char* ver = coop::version::kPsyName;
            const char* name = net::steam::MyName();
            const size_t lv = std::strlen(ver), ln = std::strlen(name ? name : "");
            if (n + lv + 1 + ln + 1 > sizeof(b)) return;
            std::memcpy(b + n, ver, lv + 1); n += lv + 1;
            std::memcpy(b + n, name ? name : "", ln + 1); n += ln + 1;
            if (n < sizeof(b)) b[n++] = OurPhase();
            net::steam::Send(g_peer, b, static_cast<int>(n), net::steam::kChannelLink);
        }

        void OnHello(const uint8_t* m, int len)
        {
            if (len < 4) return;
            const uint8_t flags = m[2];
            const char* ver = reinterpret_cast<const char*>(m + 3);
            const void* nul = std::memchr(ver, 0, static_cast<size_t>(len - 3));
            if (!nul) return;
            const char* name = static_cast<const char*>(nul) + 1;
            const int rest = len - static_cast<int>(name - reinterpret_cast<const char*>(m));
            snprintf(g_version, sizeof(g_version), "%s", ver);
            CleanNetText(g_version, sizeof(g_version));
            const void* nameNul = (rest > 0) ? std::memchr(name, 0, static_cast<size_t>(rest)) : nullptr;
            if (nameNul) {
                snprintf(g_name, sizeof(g_name), "%s", name);
                CleanNetText(g_name, sizeof(g_name));
                to1log::HideName(g_name, "<partner>");
                const uint8_t* after = static_cast<const uint8_t*>(nameNul) + 1;
                if (!g_phaseOrder.seen && after < m + len && *after <= static_cast<uint8_t>(Phase::InRun))
                    g_peerPhase = *after;
            }
            if (std::strcmp(g_version, coop::version::kPsyName) != 0) {
                if (!g_versionBad) TO1_LOG("[link] partner runs %s, we run %s\n", g_version, coop::version::kPsyName);
                g_versionBad = true;
                return;
            }
            const bool firstHello = !g_heard;
            g_heard = true;
            if (flags & kHeardYou) g_peerHeardUs = true;
            if (!(flags & kImUp)) SendHello();            // they still wait for a word from us
            if (firstHello) TO1_LOG("[link] hello from the partner (%s)\n", g_version);
        }

        void OnPing(const uint8_t* m, int len)
        {
            // 14 bytes is the old ping; 15 carries the sender's phase, 19 its last lost run too. Echo whichever arrived.
            if (len != 14 && len != 15 && len != kPingSize) return;
            if (len == kPingSize && Get32(m + 15)) g_peerOverSeed = Get32(m + 15);
            if (len >= 15 && m[14] <= static_cast<uint8_t>(Phase::InRun) && g_phaseOrder.Accept(Get32(m + 2)))
                g_peerPhase = m[14];
            uint8_t b[kPingSize];
            std::memcpy(b, m, static_cast<size_t>(len));
            b[1] = kPong;
            net::steam::Send(g_peer, b, len, net::steam::kChannelLink);
        }

        void OnPong(const uint8_t* m, int len)
        {
            if (len != 14 && len != 15 && len != kPingSize) return;
            const uint64_t sent = Get64(m + 6);
            if (sent > g_now || g_now - sent > kLostAfterMs) return;   // not an answer to a ping of ours
            const int rtt = static_cast<int>(g_now - sent);
            g_pingMs = g_pingMs < 0 ? rtt : (g_pingMs * 3 + rtt) / 4;
        }

        void OnStart(const uint8_t* m, int len)
        {
            // 10 bytes is a peer that does not send difficulty yet (treated as unset).
            if ((len != 10 && len != 11 && len != 15) || coop::lobby::IsLobbyHost()) return;
            const uint32_t rules = len == 15 ? Get32(m + 11) : 0;
            if (rules && (rules >> 16) != 1) return;
            const uint32_t id = Get32(m + 2), seed = Get32(m + 6);
            const uint8_t diff = (len >= 2 + 4 + 4 + 1) ? m[10] : 0xFF;
            if (id != g_lastStartSeen) {                  // not a repeat of one we already took
                g_lastStartSeen = id;
                g_pendingRules = rules;
                g_startPending = true; g_pendingId = id; g_pendingSeed = seed; g_pendingDiff = diff;
                TO1_LOG("[link] START %u from the host (seed %08X, difficulty %u)\n", id, seed, diff);
            }
            SendPhase();                                  // ahead of the ACK: once the host has the ACK, it no longer sees the last run's phase
            uint8_t ack[2 + 4] = { kMagic, kAck };
            Put32(ack + 2, id);
            net::steam::SendReliable(g_peer, ack, sizeof(ack), net::steam::kChannelLink);
        }

        void OnPhase(const uint8_t* m, int len)
        {
            if (len != 7 || m[2] > static_cast<uint8_t>(Phase::InRun)) return;
            if (g_phaseOrder.Accept(Get32(m + 3))) g_peerPhase = m[2];
            // In order behind START: the host is back in the lobby before we could take it, so that START is cancelled.
            if (m[2] == static_cast<uint8_t>(Phase::InLobby) && !coop::lobby::IsLobbyHost()) g_startPending = false;
        }

        void OnBoardKey(const uint8_t* m, int len)
        {
            if (len != 2 + 8) return;
            g_peerBoard = Get64(m + 2);
        }

        void OnEncVote(const uint8_t* m, int len)
        {
            if (len != 2 + 1 + 4 + 4 + 8 + 8) return;
            g_havePeerVote = true;
            g_peerActive = m[2];
            g_peerCard = static_cast<int32_t>(Get32(m + 3));
            g_peerDepth = static_cast<int32_t>(Get32(m + 7));
            g_peerNode = Get64(m + 11);
            g_peerSub = Get64(m + 19);
        }

        void OnEncReady(const uint8_t* m, int len)
        {
            if (len != 15 || m[6] > 2 || !Get32(m + 2)) return;
            // Epochs restart on START. A peer rejoining mid-run can lack that ID.
            const uint32_t run = Get32(m + 11);
            if (run && g_pendingId && run != g_pendingId) return;
            if (!g_readyOrder.Accept(Get32(m + 7))) return;
            g_havePeerEnc = true;
            g_peerEncEpoch = Get32(m + 2);
            g_peerEncPresent = m[6];
            ++g_peerEncGen;
        }

        void OnSharedHub(const uint8_t* m, int len)
        {
            if (len != 2 + 1 + 8 + 8 + 1) return;
            g_havePeerHub = true;
            g_peerHubEnabled = (m[2] & 1) ? 1 : 0;
            g_peerHubLoot = (m[2] & 2) ? 1 : 0;
            g_peerHubDiff = static_cast<uint8_t>((m[2] >> 2) & 3);   // an older host sends 0 (NORMAL)
            g_peerHubChar = m[2] >> 4 <= 12 ? (m[2] >> 4) - 1 : -1;
            g_peerHubNode = Get64(m + 3);
            g_peerHubSub = Get64(m + 11);
            g_peerHubBleed = coop::downed::CleanBleed(m[19]);
        }

        void OnAck(const uint8_t* m, int len)
        {
            if (len != 2 + 4) return;
            if (Get32(m + 2) == g_sentStart && !g_acked) {
                g_acked = true;
                TO1_LOG("[link] the guest acknowledged START %u\n", g_sentStart);
            }
        }

        void Receive()
        {
            uint8_t m[256];
            uint64_t from = 0;
            for (int guard = 0; guard < 64; ++guard) {
                const int n = net::steam::Recv(net::steam::kChannelLink, m, sizeof(m), &from);
                if (n < 0) break;
                if (!g_peer || from != g_peer || n < 2 || m[0] != kMagic) continue;   // not our partner
                g_lastHeard = g_now;
                switch (m[1]) {
                case kHello: OnHello(m, n); break;
                case kPing:  OnPing(m, n); break;
                case kPong:  OnPong(m, n); break;
                case kStart: OnStart(m, n); break;
                case kAck:   OnAck(m, n); break;
                case kPhase: OnPhase(m, n); break;
                case kBoardKey: OnBoardKey(m, n); break;
                case kEncVote: OnEncVote(m, n); break;
                case kEncReady: OnEncReady(m, n); break;
                case kSharedHub: OnSharedHub(m, n); break;
                case kBye:
                    TO1_LOG("[link] the partner said goodbye\n");
                    g_state = State::Lost;
                    g_heard = g_peerHeardUs = false;
                    break;
                default: break;
                }
            }
        }
    }

    void Tick(uint64_t nowMs)
    {
        g_now = nowMs;
        const uint64_t peer = coop::lobby::PartnerId();
        if (peer != g_peer) {
            if (peer) TO1_LOG("[link] a partner is in the lobby - saying hello\n");
            else if (g_peer) TO1_LOG("[link] partner gone\n");
            ResetPeer(peer);
        }
        Receive();
        if (!g_peer) return;

        const bool up = g_heard && g_peerHeardUs && !g_versionBad;
        if (up && g_state != State::Up) {
            const bool reconnect = g_state == State::Lost;
            g_state = State::Up;
            g_nextPing = g_now;
            // H4: a Lost -> Up reconnect (same peer, no ResetPeer) may have lost what was sent on the broken session
            // (AutoRestartBrokenSession): the latest board / vote / shared-hub values are idempotent -- send them again.
            if (g_outBoardSet) g_resendBoard = true;
            if (g_outVoteValid && (g_outActive || reconnect)) g_resendVote = true;
            if (g_outHubValid) g_resendHub = true;
            TO1_LOG("[link] connected to the partner\n");
        }
        // A board key or a vote update that has not left yet (we were not Up, the
        // peer reconnected, or the send failed) goes out while the link is up.
        if (g_state == State::Up) {
            if (g_resendBoard) EmitBoard();
            if (g_resendVote) EmitVote();
            if (g_resendHub) EmitHub();
        }
        if (g_state == State::Up && g_now - g_lastHeard > kLostAfterMs) {
            TO1_LOG("[link] nothing from the partner for %llu ms - connection lost, retrying\n",
                static_cast<unsigned long long>(g_now - g_lastHeard));
            g_state = State::Lost;
            g_heard = g_peerHeardUs = false;
            g_pingMs = -1;
            g_havePeerEnc = false; // what it was in before the cut: a guest that joins again counts from one and took it for this round
        }

        if (g_state != State::Up && g_now >= g_nextHello) {
            g_nextHello = g_now + kHelloEveryMs;
            SendHello();
        }
        if (g_state == State::Up && g_now >= g_nextPing)
            SendPing();
    }

    State GetState() { return g_state; }
    bool Heard() { return g_state == State::Up && g_now - g_lastHeard < 3000; }
    int PingMs() { return g_state == State::Up ? g_pingMs : -1; }
    const char* PartnerName() { return g_name; }
    bool Start(uint32_t seed, uint8_t difficulty, uint32_t boardRules)
    {
        if (!coop::lobby::IsLobbyHost()) return false;
        if (seed != g_pendingSeed) { g_sentStart = 0; g_acked = false; }   // a new pick: the last one's ACK does not count for it
        if (g_state != State::Up) return false;
        if (!g_startCounter) g_startCounter = static_cast<uint32_t>(g_now & 0xFFFF) << 8;   // differs between launches
        const uint32_t id = g_sentStart && !g_acked ? g_sentStart : ++g_startCounter;   // a resend keeps its id: a guest that has it only ACKs again
        uint8_t b[15] = { kMagic, kStart };
        Put32(b + 2, id);
        Put32(b + 6, seed);
        b[10] = difficulty;
        Put32(b + 11, boardRules);
        if (!net::steam::SendReliable(g_peer, b, sizeof(b), net::steam::kChannelLink)) return false;
        g_sentStart = id;
        g_pendingRules = boardRules;
        g_acked = false;
        g_startPending = true; g_pendingId = id; g_pendingSeed = seed; g_pendingDiff = difficulty;   // the host takes its own START too
        TO1_LOG("[link] START %u sent (seed %08X, difficulty %u)\n", id, seed, difficulty);
        return true;
    }

    bool TakeStart(uint32_t* startId, uint32_t* seed, uint8_t* difficulty, uint32_t* boardRules)
    {
        if (!g_startPending) return false;
        // Still on the way back from the last run: hold the START until the menu can open the
        // next one. Dropping it here is how the host ends up in setup alone.
        if (!MenuReadyForStart()) return false;
        g_startPending = false;
        g_havePeerEnc = false; // a second run in this lobby restarts at epoch one
        if (startId) *startId = g_pendingId;
        if (seed) *seed = g_pendingSeed;
        if (difficulty) *difficulty = g_pendingDiff;
        if (boardRules) *boardRules = g_pendingRules;
        return true;
    }

    void SetPhase(Phase phase)
    {
        const uint8_t n = static_cast<uint8_t>(phase);
        if (n == g_phase) return;
        g_phase = n;
        if (!g_peer) return;
        // ReadyToLoad and a cancel back to InLobby also ride out on a ping immediately.
        SendPhase();
        if (phase == Phase::ReadyToLoad || phase == Phase::InLobby)
            SendPing();
    }

    Phase GetPhase() { return static_cast<Phase>(g_phase); }
    Phase PartnerPhase() { return static_cast<Phase>(ForPartner(g_peerPhase)); }

    void SetRunOver(uint32_t seed) { g_overSeed = seed; }
    uint32_t PeerRunOver() { return g_peerOverSeed; }
    bool RunIsOver(uint32_t seed) { return seed && (seed == g_overSeed || seed == g_peerOverSeed); }

    void SetMenuPage(const char* page)
    {
        if (!page) page = "";
        snprintf(g_menuPage, sizeof(g_menuPage), "%s", page);
    }

    bool StartAcked() { return g_acked; }

    void SayBye()
    {
        if (!g_peer) return;
        const uint8_t b[2] = { kMagic, kBye };
        net::steam::SendReliable(g_peer, b, sizeof(b), net::steam::kChannelLink);
        TO1_LOG("[link] goodbye sent\n");
    }

    void SendBoardKey(uint64_t key)
    {
        g_outBoard = key;
        g_outBoardSet = true;
        g_resendBoard = true;
        EmitBoard();
    }

    void SendEncVote(uint8_t active, int32_t card, int32_t depth, uint64_t node, uint64_t sub)
    {
        g_outVoteValid = true;
        g_outActive = active;
        g_outCard = card;
        g_outDepth = depth;
        g_outNode = node;
        g_outSub = sub;
        // A reconnect to the same peer also replays a clear that may have been lost.
        g_resendVote = true;
        EmitVote();
    }

    uint64_t PeerBoardKey() { return g_peerBoard; }

    bool PeerEncVote(uint8_t* active, int32_t* card, int32_t* depth, uint64_t* node, uint64_t* sub)
    {
        if (!g_havePeerVote) return false;
        if (active) *active = g_peerActive;
        if (card) *card = g_peerCard;
        if (depth) *depth = g_peerDepth;
        if (node) *node = g_peerNode;
        if (sub) *sub = g_peerSub;
        return true;
    }

    void SendEncReady(uint32_t epoch, uint8_t isPresent, bool reliable)
    {
        if (!g_peer || g_state != State::Up) return;
        uint8_t b[15] = { kMagic, kEncReady };
        Put32(b + 2, epoch);
        b[6] = isPresent;
        Put32(b + 7, NextOrder());
        Put32(b + 11, g_pendingId);
        if (reliable)
            net::steam::SendReliable(g_peer, b, sizeof(b), net::steam::kChannelLink);
        else
            net::steam::Send(g_peer, b, sizeof(b), net::steam::kChannelLink);
    }

    bool PeerEncReady(uint32_t* epoch, uint8_t* isPresent)
    {
        if (!g_havePeerEnc) return false;
        if (epoch) *epoch = g_peerEncEpoch;
        if (isPresent) *isPresent = g_peerEncPresent;
        return true;
    }

    uint32_t PeerEncGeneration() { return g_peerEncGen; }

    void SendSharedHub(uint8_t enabled, uint64_t hubNode, uint64_t hubSubnode, int32_t character)
    {
        g_outHubValid = true;
        g_outHubEnabled = enabled ? 1 : 0;
        g_outHubNode = hubNode;
        g_outHubSub = hubSubnode;
        g_outHubChar = character >= 0 && character < 12 ? static_cast<uint8_t>(character + 1) : 0;
        g_resendHub = true;
        EmitHub();
    }

    bool PeerSharedHub(uint8_t* enabled, uint64_t* hubNode, uint64_t* hubSubnode)
    {
        if (!g_havePeerHub) return false;
        if (enabled) *enabled = g_peerHubEnabled;
        if (hubNode) *hubNode = g_peerHubNode;
        if (hubSubnode) *hubSubnode = g_peerHubSub;
        return true;
    }

    int32_t PeerCharacter() { return g_peerHubChar; }

    void SetSharedLoot(bool on)
    {
        g_outHubLoot = on ? 1 : 0;
        g_outHubValid = true;
        g_resendHub = true;
        EmitHub();
    }

    bool SharedLoot()
    {
        // a guest is a non-host WITH a partner; alone (no lobby yet) the row shows our own setting
        if (coop::lobby::PartnerId() && !coop::lobby::IsLobbyHost()) return g_havePeerHub && g_peerHubLoot;
        return g_outHubLoot != 0;
    }

    void SetCoopDifficulty(uint8_t level)
    {
        g_outHubDiff = level > 2 ? 2 : level;
        g_outHubValid = true;
        g_resendHub = true;
        EmitHub();
    }

    uint8_t CoopDifficulty()
    {
        if (coop::lobby::PartnerId() && !coop::lobby::IsLobbyHost()) return g_havePeerHub ? (g_peerHubDiff > 2 ? 2 : g_peerHubDiff) : 0;
        return g_outHubDiff;
    }

    void SetBleedSeconds(uint8_t seconds)
    {
        g_outHubBleed = coop::downed::CleanBleed(seconds);
        g_outHubValid = true;
        g_resendHub = true;
        EmitHub();
    }

    uint8_t BleedSeconds()
    {
        if (coop::lobby::PartnerId() && !coop::lobby::IsLobbyHost()) return g_havePeerHub ? g_peerHubBleed : 0;
        return g_outHubBleed;
    }

    const char* StatusLine()
    {
        if (!g_peer) return "";
        const char* who = g_name[0] ? g_name : net::steam::FriendName(g_peer);
        if (g_versionBad)
            snprintf(g_status, sizeof(g_status), "%s runs %s - both need %s", who, g_version, coop::version::kPsyName);
        else if (g_state == State::Up && g_pingMs >= 0)
            snprintf(g_status, sizeof(g_status), "connected to %s - ping %d ms", who, g_pingMs);
        else if (g_state == State::Up)
            snprintf(g_status, sizeof(g_status), "connected to %s", who);
        else if (g_state == State::Lost)
            snprintf(g_status, sizeof(g_status), "connection to %s lost - retrying", who);
        else
            snprintf(g_status, sizeof(g_status), "connecting to %s...", who);
        return g_status;
    }
}
