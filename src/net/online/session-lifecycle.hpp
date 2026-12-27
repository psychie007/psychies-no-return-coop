// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#pragma once

#include "../protocol/net-protocol.hpp"
#include <atomic>

namespace net::session::lifecycle {
    // Game-thread writer. A hook sees its slot and connection generation as
    // one value, even if the host keeps the lobby open between two guests.
    class EventRoute {
        std::atomic<uint64_t> value_{kInvalidSlot};
    public:
        uint64_t Snapshot() const { return value_.load(std::memory_order_acquire); }
        static uint8_t Sender(uint64_t stamp) { return static_cast<uint8_t>(stamp); }
        void SwitchTo(uint8_t sender) {
            const uint64_t next = ((Snapshot() >> 8) + 1) << 8;
            value_.store(next | sender, std::memory_order_release);
        }
    };

    // The last playable state is useful while this pair loads a map, but must
    // never be the first state a replacement partner sees.
    struct CaptureHistory {
        uint64_t stamp = kInvalidSlot;
        bool valid = false;
        bool Begin(uint64_t route) {
            if (stamp != route) { stamp = route; valid = false; }
            return EventRoute::Sender(route) != kInvalidSlot;
        }
    };

    inline bool Reserve(std::atomic<uint64_t>& head, const std::atomic<uint64_t>& drained,
                        uint64_t capacity, uint64_t& idx) {
        idx = head.load(std::memory_order_relaxed);
        for (;;) {
            const auto tail = drained.load(std::memory_order_acquire);
            if (idx < tail) { idx = head.load(std::memory_order_relaxed); continue; }
            if (idx - tail >= capacity) return false;
            if (head.compare_exchange_weak(idx, idx + 1, std::memory_order_relaxed)) return true;
        }
    }

    // Hello and the two roster-bearing messages share the existing header
    // sequence within each direction. Old protocol-90 peers always sent zero.
    struct ControlOrder {
        uint32_t tx = 0, rx = 0;
        uint32_t Next() {
            if (++tx == 0) ++tx;
            return tx;
        }
        bool Accept(uint32_t sequence) {
            if (!sequence) return rx == 0;
            if (rx && static_cast<int32_t>(sequence - rx) <= 0) return false;
            rx = sequence;
            return true;
        }
    };

    // A roster is also the host's loading-screen keepalive. The welcome
    // establishes the client slot before ordinary roster traffic can use it.
    inline bool AcceptRoster(const RosterPayload& r, bool welcomed, int mySlot, bool welcome) {
        if (!welcomed && !welcome) return false;
        if (!r.yourSlot || r.yourSlot >= kMaxNetPlayers || r.count > kMaxNetPlayers ||
            (welcomed && r.yourSlot != mySlot)) return false;
        bool host = false, us = false;
        for (int i = 0; i < r.count; ++i) {
            const auto& entry = r.players[i];
            if (!entry.active) continue;
            host |= entry.slot == 0;
            us |= entry.slot == r.yourSlot;
        }
        return host && us;
    }

    // Only these packet types renew the opposite endpoint's timeout.
    // Pose and log traffic must not suppress the loading heartbeat.
    constexpr bool RenewsHeartbeat(NetPacketType type) {
        return type == NetPacketType::Hello || type == NetPacketType::Welcome ||
               type == NetPacketType::Roster || type == NetPacketType::State;
    }

    constexpr bool ClientCanReceive(NetPacketType type, bool welcomed, bool fromHost) {
        if (!fromHost) return false;
        if (type == NetPacketType::Reject) return !welcomed;
        return welcomed || type == NetPacketType::Welcome;
    }

    // host side. A Steam peer that was seen as the lobby's partner and no longer is (left / its game closed), quiet for 2 s,
    // is gone: drop it now instead of after the 45 s timeout. Peers without a Steam ID and peers that never were the lobby
    // partner (no lobby) are never dropped here; a partner still sending (lobby list lag) is not dropped either.
    constexpr float kLobbyGoneQuietSeconds = 2.0f;
    inline bool LobbyPartnerLeft(uint64_t peerSteamId, uint64_t lobbyPartner, bool& wasPartner, float silentSeconds) {
        if (!peerSteamId) return false;
        if (peerSteamId == lobbyPartner) { wasPartner = true; return false; }
        return wasPartner && silentSeconds >= kLobbyGoneQuietSeconds;
    }

    // guest side. A session that ended on a timeout may be joined again while the lobby is still up: the host keeps its session
    // open, so nothing else ever lifted the "do not reconnect" mark and both played on alone for the rest of the run.
    struct Rejoin {
        bool want = false;
        int  tries = 0;                                    // timeouts in a row without a connection between them
        void OnTimeout() { want = ++tries <= 3; }
        // True once, when the old session is torn down and the lobby link hears the host again (still in the run, else never).
        bool Take(bool sessionDown, bool linkUp, bool hostInRun) {
            if (!want || !sessionDown || !linkUp) return false;
            want = false;
            return hostInRun;
        }
    };
}
