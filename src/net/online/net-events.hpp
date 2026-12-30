// Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
#pragma once

#include "net-protocol.hpp"
#include <vector>
#include <cstring>
#include <algorithm>
#include <array>

constexpr size_t kMaxEventPayload = 200;

// H4: how long an unacked event is resent. One-shot state that nothing else resends (kills, the mutual wipe, pickups,
// enemy weapons, weapon mods, doors, SHARED LOOT take / container / drop roll) is kept until the link itself times out; everything else (sounds, hits, shots,
// periodic lists) is worthless late and keeps the short window.
constexpr float kEventExpireStateSeconds = 30.0f;   // < kNetTimeoutSeconds (45 s)
inline float NetEventExpireSeconds(uint8_t type)
{
    switch (type) {
    case NEVT_COOP_WARNING: return 0.25f; // a retried directional warning is useful only briefly
    case NEVT_COOP_SFX: case NEVT_COOP_FOOTSTEP: case NEVT_COOP_ANIMSFX: case NEVT_COOP_OBJSFX:
    case NEVT_COOP_ENEMY_FIRE: case NEVT_FIRE_SHOT:
        return 0.5f;   // after a stall 5 s of steps / foley / gunfire came as one bang (NEVT_COOP_VOX stays: a lost breathing change sticks)
    case NEVT_COOP_ENEMY: case NEVT_COOP_HOST_DIED: case NEVT_COOP_ENEMY_WEAPON:
    case NEVT_COOP_LOOT_LEFT: case NEVT_COOP_LOOT_BORN: case NEVT_COOP_LOOT_ROLL:   // H5: SHARED LOOT one-shots
    case NEVT_COOP_WEAPON_MODS: case NEVT_OPEN_DOOR:
    case NEVT_COOP_BOSS_IGC: case NEVT_COOP_SUPPLYDROP: case NEVT_COOP_GLASS:
    case NEVT_COOP_CAPTURE:                                                         // one-shot, nothing resends it
    case NEVT_COOP_ENC_END:                                                         // one-shot, nothing resends it
    case NEVT_COOP_ENEMY_STATUS:                                                    // sent on change only (a lost "fire out" burns forever)
    case NEVT_COOP_GORE:                                                            // sent on change only
    case NEVT_COOP_HOLSTER_MODS:                                                    // sent on change only
    case NEVT_COOP_WORLDOBJ:                                                        // the last pose goes out once
    case NEVT_COOP_TRAPMINE:                                                        // each op once (client log: 81 events expired in one stall)
        return kEventExpireStateSeconds;
    default:
        return kEventExpireSeconds;
    }
}

struct NetPendingEvent {
    uint32_t id;
    uint8_t  type;
    uint8_t  senderSlot;
    uint8_t  targetSlot;
    uint8_t  size;
    uint8_t  data[kMaxEventPayload];
    float    firstSend;
    float    lastSend;
};

// between encounters, keep one-shot state for the immediately upcoming
// round on the sender's existing retry queue. Old rounds and transient effects
// must still drain normally. No extra receiver queue or protocol change.
inline bool WaitForEnemyEpoch(uint8_t type, const uint8_t* data, size_t size, uint32_t next)
{
    if (!next) return false;
    if (type == NEVT_COOP_ENEMY) {
        if (size < 4 + sizeof(CoopEnemyEntry) || (size - 4) % sizeof(CoopEnemyEntry)) return false;
    } else if (!((type == NEVT_COOP_ENEMY_WEAPON && size == sizeof(CoopEnemyWeaponEvent)) || (type == NEVT_COOP_ENEMY_STATUS && size == sizeof(CoopEnemyStatusEvent))
        || (type == NEVT_COOP_CAPTURE && size == sizeof(CoopCaptureEvent)) || (type == NEVT_COOP_ENC_END && size == sizeof(CoopEncEndEvent))
        || (type == NEVT_COOP_GORE && size >= offsetof(CoopGoreEvent, piece)))) return false;
    uint32_t epoch = 0;
    memcpy(&epoch, data, sizeof epoch);
    return epoch >= next;   // > : a partner that joined again counts from 1 for a moment, until it takes the host's round
}

class NetEventChannel {
public:
    void Reset()
    {
        m_pending.clear();
        m_acks.clear();
        m_ackHead = 0;
        m_queuedAck.fill(0);
        m_resume = false;
        m_seen.fill(0);
        m_haveNewest = false;
        m_nextId = 1;
        m_expired = m_statesGivenUp = 0;
        m_lastExpiredType = 0xFF;
    }

    void Queue(uint8_t type, uint8_t senderSlot, uint8_t targetSlot,
               const void* data, uint8_t size, float now)
    {
        if (size > kMaxEventPayload) size = kMaxEventPayload;
        NetPendingEvent e{};
        e.id = m_nextId++;
        e.type = type;
        e.senderSlot = senderSlot;
        e.targetSlot = targetSlot;
        e.size = size;
        if (size && data) memcpy(e.data, data, size);
        e.firstSend = now;
        e.lastSend = -1.0f;
        // a newer state replaces the one not acknowledged yet: resent on its own rhythm, the older one could land last
        const size_t key = type == NEVT_COOP_ENEMY_WEAPON ? 12 : 0;   // encEpoch + npc; WEAPON_MODS: the gun in hand, only one
        if (data && size >= key && (key || type == NEVT_COOP_WEAPON_MODS))
            std::erase_if(m_pending, [&](const NetPendingEvent& p) {
                return p.type == type && p.senderSlot == senderSlot && p.targetSlot == targetSlot && memcmp(p.data, data, key) == 0;
            });
        m_pending.push_back(e);
    }

    bool HasAcks() const { return m_ackHead < m_acks.size(); }

    // Use a normal State envelope without a playable transform while loading.
    // Require a pure ACK block so even sequence wrap cannot hide a valid pose.
    static bool AckOnlyState(const PlayerNetState& st, uint32_t seq) {
        return seq == 0 && !st.rotX && !st.rotY && !st.rotZ && !st.rotW
            && st.eventBytes >= 6 && st.eventBytes <= sizeof st.eventBuf
            && st.eventBytes == 2u + 4u * st.eventBuf[0] && !st.eventBuf[st.eventBytes - 1];
    }

    size_t WriteBlock(uint8_t* buf, size_t bufSize, float now, bool ackOnly = false)
    {
        size_t w = 0;
        if (ackOnly && (!HasAcks() || bufSize < 6)) return 0;

        // Abandon events older than their type's window -- counted: a silent loss here was a permanent desync
        m_pending.erase(
            std::remove_if(m_pending.begin(), m_pending.end(),
                [this, now](const NetPendingEvent& e) {
                    if (now - e.firstSend <= NetEventExpireSeconds(e.type)) return false;
                    ++m_expired;
                    if (NetEventExpireSeconds(e.type) == kEventExpireStateSeconds) ++m_statesGivenUp;
                    m_lastExpiredType = e.type;
                    return true;
                }),
            m_pending.end());

        // ACKs
        if (bufSize < 2) return 0;
        // A burst of duplicate retries must not consume the next frame's
        // entire event block. Leave room for a maximum-size pending event.
        constexpr size_t eventRoom = 8 + kMaxEventPayload;
        const size_t reserve = !ackOnly && !m_pending.empty() && bufSize >= 2 + 4 + eventRoom ? eventRoom : 0;
        const size_t ackC = (std::min)({m_acks.size() - m_ackHead, size_t{255}, (bufSize - 2 - reserve) / 4});
        buf[w++] = static_cast<uint8_t>(ackC);
        for (size_t i = 0; i < ackC; i++) {
            const uint32_t id = m_acks[m_ackHead++];
            auto& queued = m_queuedAck[id % m_queuedAck.size()];
            if (queued == uint64_t{id} + 1) queued = 0;
            memcpy(buf + w, &id, 4); w += 4;
        }
        // Amortize compaction when a loading stall leaves many ACKs queued.
        if (m_ackHead && m_ackHead >= m_acks.size() - m_ackHead) {
            m_acks.erase(m_acks.begin(), m_acks.begin() + m_ackHead);
            m_ackHead = 0;
        }

        if (ackOnly) { buf[w++] = 0; return w; }
        // Events (resend every kEventResendSeconds)
        if (w + 1 > bufSize) return w;
        size_t countPos = w++;
        uint8_t count = 0;

        // Resume at the first event that did not fit. Otherwise retries at the
        // head can consume every frame before a later event is ever sent.
        // IDs stay in enqueue order across ACK/expiry erasure and uint32 wrap.
        auto next = m_pending.begin();
        if (m_resume) {
            next = std::partition_point(m_pending.begin(), m_pending.end(),
                [this](const NetPendingEvent& e) { return static_cast<int32_t>(e.id - m_resumeId) < 0; });
            m_resume = false;
        }
        for (size_t left = m_pending.size(); left; --left) {
            if (next == m_pending.end()) next = m_pending.begin();
            auto& e = *next++;
            if (e.lastSend >= 0 && now - e.lastSend < kEventResendSeconds) continue;
            size_t needed = 4 + 1 + 1 + 1 + 1 + e.size;
            if (w + needed > bufSize || count >= 255) {
                m_resumeId = e.id;
                m_resume = true;
                break;
            }

            memcpy(buf + w, &e.id, 4); w += 4;
            buf[w++] = e.type;
            buf[w++] = e.senderSlot;
            buf[w++] = e.targetSlot;
            buf[w++] = e.size;
            memcpy(buf + w, e.data, e.size); w += e.size;

            e.lastSend = now;
            count++;
        }
        buf[countPos] = count;
        return w;
    }

    template <typename Sink>
    void ReadBlock(const uint8_t* buf, size_t size, Sink&& sink, uint32_t nextLoadingEpoch = 0)
    {
        size_t o = 0;
        if (o >= size) return;

        // ACKs for our outgoing events
        uint8_t ackCount = buf[o++];
        const size_t ackBytes = size_t{ackCount} * sizeof(uint32_t);
        if (o + ackBytes >= size) return; // event count must follow
        if (ackCount && !m_pending.empty()) {
            uint32_t ids[255];
            memcpy(ids, buf + o, ackBytes);
            std::sort(ids, ids + ackCount);
            m_pending.erase(std::remove_if(m_pending.begin(), m_pending.end(),
                [&](const NetPendingEvent& e) { return std::binary_search(ids, ids + ackCount, e.id); }),
                m_pending.end());
        }
        o += ackBytes;

        // Incoming events
        if (o >= size) return;
        uint8_t count = buf[o++];

        for (uint8_t i = 0; i < count; i++) {
            if (o + 8 > size) return;
            uint32_t id;
            memcpy(&id, buf + o, 4); o += 4;
            uint8_t type   = buf[o++];
            uint8_t sender = buf[o++];
            uint8_t target = buf[o++];
            uint8_t sz     = buf[o++];
            if (o + sz > size) return;

            // Defer before BOTH acknowledgement and duplicate tracking.
            if (WaitForEnemyEpoch(type, buf + o, sz, nextLoadingEpoch)) { o += sz; continue; }

            // Coalesce only while an ACK is pending. A retry after flush
            // must be ACKed again. Cache collisions merely allow duplicates.
            auto& queued = m_queuedAck[id % m_queuedAck.size()];
            if (queued != uint64_t{id} + 1) {
                m_acks.push_back(id);
                queued = uint64_t{id} + 1;
            }

            if (!Seen(id))
                sink(type, sender, target, buf + o, sz);

            o += sz;
        }
    }

    size_t PendingCount() const { return m_pending.size(); }
    uint32_t ExpiredCount() const { return m_expired; }
    uint32_t StatesGivenUp() const { return m_statesGivenUp; }
    uint8_t LastExpiredType() const { return m_lastExpiredType; }

private:
    // One 1024-byte block holds at most 127 events. At 60 Hz, a 30 s
    // retransmission can arrive after 228,600 newer IDs. A 4096-entry FIFO
    // could replay a hit after an ACK was lost during a busy encounter.
    static constexpr uint32_t kWords = 4096;
    static constexpr uint32_t kWindow = kWords * 64;
    static_assert(kWindow - 64 > 127 * 60 * kEventExpireStateSeconds);

    bool Seen(uint32_t id)
    {
        if (!m_haveNewest) {
            m_newest = id;
            m_haveNewest = true;
        } else if (static_cast<int32_t>(id - m_newest) > 0) {
            // Clear only newly entered 64-ID blocks, including at uint32 wrap.
            const uint32_t distance = id - m_newest;
            if (distance >= kWindow) m_seen.fill(0);
            else {
                const uint32_t words = ((m_newest & 63u) + distance) / 64;
                for (uint32_t i = 1; i <= words; ++i)
                    m_seen[(m_newest / 64 + i) % kWords] = 0;
            }
            m_newest = id;
        } else if (m_newest - id >= kWindow - (63u - (m_newest & 63u))) {
            return true; // older than the earliest retained block
        }
        auto& word = m_seen[(id / 64) % kWords];
        const uint64_t bit = uint64_t{1} << (id & 63u);
        if (word & bit) return true;
        word |= bit;
        return false;
    }

    std::vector<NetPendingEvent> m_pending;
    uint32_t m_resumeId = 0;
    bool m_resume = false;
    std::vector<uint32_t>        m_acks;
    size_t m_ackHead = 0;
    std::array<uint64_t,1024> m_queuedAck{};
    std::array<uint64_t, kWords> m_seen{};
    uint32_t m_newest = 0;
    bool m_haveNewest = false;
    uint32_t m_nextId = 1;
    uint32_t m_expired = 0;            // H4: events given up on this session (never acked)
    uint32_t m_statesGivenUp = 0;      // of them one-shot state (a line cut of 30 to 45 s)
    uint8_t  m_lastExpiredType = 0xFF;
};
