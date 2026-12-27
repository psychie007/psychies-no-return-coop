// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#pragma once

#include <cstdint>

// the host dying in a No Return encounter ends the client's run too, so both games run their own fail flow
// instead of the client playing on alone (wave 3). symmetric -- either player's death ends the
// other's run (same event, NEVT_COOP_HOST_DIED, sent by whichever side died). The decisions are pure
// and offline-tested (psychies/tests/test_pose.cpp); coop.cpp feeds them the engine state.
namespace coop::nrdeath {

    // whose death events we take. The host takes them from a client (slot != 0), a client
    // only from the host (slot 0): a relayed client-to-client event never kills anyone.
    inline bool AcceptPeerDeathSender(bool localIsHost, uint8_t senderSlot)
    {
        return localIsHost ? senderSlot != 0 : senderSlot == 0;
    }

    // kill-player, only if 'player-died did not end the run within 60 frames
    struct KillRetry {
        unsigned remaining = 0;
        void Arm() { remaining = 90; }
        bool Poll(bool playable, bool dead) {
            if (dead) remaining = 0;
            return playable && remaining && --remaining < 30 && remaining % 5 == 0;
        }
    };

    constexpr bool Active(bool hub, bool encounter, bool buddyDead, bool gameOver) {
        return !hub && (encounter || buddyDead || gameOver);
    }

    // Either side: our own death goes out as NEVT_COOP_HOST_DIED once per encounter epoch.
    struct HostLatch {
        uint32_t sentEpoch = 0;   // the epoch the event went out for (0 = not sent)

        // Every frame. active = host, connected, in No Return and in an encounter. True = send now.
        bool Update(bool active, uint32_t epoch, bool dead)
        {
            if (!active || epoch == 0) { sentEpoch = 0; return false; }   // left the encounter: re-arm
            if (!dead || sentEpoch == epoch) return false;                 // a new epoch re-arms by itself
            sentEpoch = epoch;
            return true;
        }
        void Reset() { sentEpoch = 0; }
        // we were killed BY the partner's death event: do not echo it back this epoch.
        void MarkApplied(uint32_t epoch) { sentEpoch = epoch; }
    };

    // May the received partner death be applied now? (named Client* since an earlier build; both roles since an earlier build)
    enum class Verdict : uint8_t { Kill, WrongEpoch, AlreadyApplied, NotInNoReturn, NoPlayer, NotInEncounter, AlreadyDead };

    struct ClientView {
        bool inNoReturn = false;     // world-rogue
        bool playerExists = false;   // ENTITY::DOES_EXIST(SID("player"))
        bool playerObject = false;   // DcManager::LookupObject(SID("player")) != 0
        bool inEncounter = false;    // rogue-player-in-encounter?
        bool alreadyDead = false;    // player-already-dead?
    };

    inline Verdict ClientCheck(uint32_t evtEpoch, uint32_t curEpoch, uint32_t appliedEpoch, const ClientView& v)
    {
        if (evtEpoch == 0 || evtEpoch != curEpoch) return Verdict::WrongEpoch;
        if (appliedEpoch == evtEpoch) return Verdict::AlreadyApplied;
        if (!v.inNoReturn) return Verdict::NotInNoReturn;
        if (!v.playerExists || !v.playerObject) return Verdict::NoPlayer;
        if (!v.inEncounter) return Verdict::NotInEncounter;
        if (v.alreadyDead) return Verdict::AlreadyDead;
        return Verdict::Kill;
    }

    // A player not there yet or an encounter flag not up yet may still come right: retried for a
    // short while. Every other "no" is final for that epoch.
    constexpr float kClientRetrySeconds = 3.0f;
    inline bool Transient(Verdict v) { return v == Verdict::NoPlayer || v == Verdict::NotInEncounter; }

    // This run is over for one of us, but goes on here (he died just after our win, or his message got lost). What to do now
    enum class LostStep : uint8_t { Wait, FailHere, LeaveHub };
    inline LostStep LostRun(bool stillTrying, bool fighting, bool hubIdle)
    {
        if (stillTrying) return LostStep::Wait;           // ClientCheck above may still end it in this encounter
        return fighting ? LostStep::FailHere : hubIdle ? LostStep::LeaveHub : LostStep::Wait;
    }

    inline const char* VerdictName(Verdict v)
    {
        switch (v) {
        case Verdict::Kill:           return "kill";
        case Verdict::WrongEpoch:     return "another encounter epoch";
        case Verdict::AlreadyApplied: return "already applied";
        case Verdict::NotInNoReturn:  return "not in No Return";
        case Verdict::NoPlayer:       return "no player";
        case Verdict::NotInEncounter: return "not in an encounter";
        case Verdict::AlreadyDead:    return "already dead";
        }
        return "?";
    }
}
