// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#pragma once

#include <cstdint>

// Decisions for the MULTIPLAYER run setup. No game calls, so the offline tests can
// run them. mpmenu performs the real page pushes only when one of these says so.
//
// Client START stays locked until a host difficulty START is applied, and locks
// again if the host returns to the lobby before anyone is in the run.
// Each START opens character select once, by itself, for a client who is not in the
// setup yet. A later START (host picked a new difficulty) updates seed and difficulty and
// drops a ReadyToLoad hold; a client who is already on character select stays there.
// A lock can be taken back (CANCEL) until the partner has locked in too.
// The run load is held until this PC is holding AND the partner is ReadyToLoad
// or already InRun. The PC that armed the hold while the partner was already
// there waits SettleMs: long enough for the outgoing ReadyToLoad to leave before the
// synchronous load, and for a CANCEL the partner sent before he heard of it to arrive.
// After the load is released, the local phase stays ReadyToLoad until the run is actually entered.
namespace coop::setupflow {

    constexpr uint64_t kFlushDelayMs = 150;
    constexpr uint64_t kHubWaitMaxMs = 1000;
    constexpr uint64_t kStartResendMs = 1000;
    constexpr uint64_t kCancelGuardMs = 300;   // CANCEL appears where BEGIN was: a double click must not hit it

    // One round trip and a bit. -1 (not measured yet) gives the flush delay.
    inline uint64_t SettleMs(int pingMs)
    {
        const int v = pingMs + 100;
        return v < static_cast<int>(kFlushDelayMs) ? kFlushDelayMs : v > 1000 ? 1000 : static_cast<uint64_t>(v);
    }

    // No Return Hideout hub node & faction subnodes (verified in tlou-ii.exe 1.6.0, exe+104CE50).
    constexpr uint64_t kHideoutHubNode  = 0x79188F61DF79A70Aull;
    constexpr uint64_t kHideoutSubEllie = 0x8B579F47592E5421ull;   // Ellie, Dina, Joel, Jesse, Tommy, Bill
    constexpr uint64_t kHideoutSubAbby  = 0x453772ACDC7E118Full;   // Abby, Lev, Yara, Mel, Manny, Marlene

    // Exact match to exe+104CE50 (RogueRunInfo::SetHubForCharacter) jump table at exe+104CEA4.
    inline uint64_t HideoutSubForCharacter(int32_t charId)
    {
        switch (charId) {
        case 1: case 4: case 6: case 8: case 9: case 10:
            return kHideoutSubAbby;
        default:
            return kHideoutSubEllie;
        }
    }

    inline const char* HideoutFactionName(uint64_t sub)
    {
        if (sub == kHideoutSubAbby) return "Abby";
        if (sub == kHideoutSubEllie) return "Ellie";
        return "unknown";
    }

    // Pure decision for whether SetHubForCharacter / SetHub should override the local Hideout.
    inline bool ResolveHideoutOverride(bool clientOverrideArmed, uint64_t clientHubNode, uint64_t clientHubSub,
                                       uint64_t* outNode, uint64_t* outSub)
    {
        // Straight from the host's packet, and it decides which task the game loads: only the two known Hideouts.
        if (clientOverrideArmed && clientHubNode == kHideoutHubNode && (clientHubSub == kHideoutSubEllie || clientHubSub == kHideoutSubAbby)) {
            if (outNode) *outNode = clientHubNode;
            if (outSub)  *outSub  = clientHubSub;
            return true;
        }
        return false;
    }

    // Client waiting for the host's HUB packet when an unreliable PING carried ReadyToLoad ahead
    // of the reliable kSharedHub packet. Returns true when release should wait a moment longer.
    inline bool ShouldWaitForHostHub(bool isClient, bool peerSharedKnown, bool peerSharedEnabled,
                                     uint64_t peerHubSub, uint64_t nowMs, uint64_t firstReadySeenAt)
    {
        if (!isClient || !peerSharedKnown || !peerSharedEnabled || peerHubSub != 0) return false;
        return firstReadySeenAt == 0 || nowMs < firstReadySeenAt + kHubWaitMaxMs;
    }

    enum class Phase : uint8_t { InLobby = 0, InSetup = 1, ReadyToLoad = 2, InRun = 3 };

    enum class StartEffect : uint8_t {
        Ignored,                 // already loading or in the run
        ApplyDifficultyNoPage    // write the difficulty, do not push a page
    };

    inline bool PeerReady(Phase peer)
    {
        return peer == Phase::ReadyToLoad || peer == Phase::InRun;
    }

    // a guest still in its own run whose host left that run but not the lobby (QUIT TO MAIN MENU lands on
    // MULTIPLAYER: the host's link phase goes InLobby, its session stays up and streams no enemies). Only a link that is Up
    // carries a current phase (a blip keeps the last one).
    inline bool GuestAloneInRun(bool lobbyHost, bool linkUp, Phase hostPhase, bool inNoReturnWorld)
    {
        return !lobbyHost && linkUp && !PeerReady(hostPhase) && inNoReturnWorld;
    }

    struct Machine {
        bool client = false;
        bool startValid = false;
        bool startUnlocked = false;
        bool holding = false;
        bool secondReady = false;     // armed while the partner was already ready
        bool launched = false;        // the real load has been released
        bool reachedInRun = false;
        bool sawPeerLeaveLobby = false;
        bool openDue = false;         // client: this START has not opened character select yet
        uint32_t startId = 0;
        uint32_t seed = 0;
        uint8_t diff = 0xFF;
        uint64_t holdAt = 0;
        uint64_t startResendAt = 0;
        Phase local = Phase::InLobby;

        bool ClientMayOpenCharacterSelect() const
        {
            return client && startValid && startUnlocked && !launched && !reachedInRun;
        }

        // True once per START: open character select now. A client who is already in the setup stays where he is,
        // and one who stepped back opens it with START himself.
        bool PollOpenCharacterSelect(bool inSetup, bool pageReady, bool linkUp)
        {
            if (!openDue) return false;
            if (inSetup || !ClientMayOpenCharacterSelect()) { openDue = false; return false; }
            if (!pageReady || !linkUp) return false;
            openDue = false;
            return true;
        }

        // CANCEL works until the partner is known to be locked in. It starts after SettleMs, so two players who lock
        // at the same moment both hear of it first: nobody cancels under a partner who already loads.
        bool MayCancel(uint64_t nowMs, Phase peer, uint64_t settleMs) const
        {
            const uint64_t wait = settleMs > kCancelGuardMs ? settleMs : kCancelGuardMs;
            return holding && !launched && !PeerReady(peer) && nowMs >= holdAt + wait;
        }

        // The partner's phase as it counts for this START. Until the guest acknowledged it, the host may still hear the last run's
        // ReadyToLoad / InRun: the guest can sit on the end-of-run screen for many seconds longer than the host.
        Phase PeerNow(Phase peer, bool startAcked) const { return client || startAcked ? peer : Phase::InLobby; }

        // Host difficulty START, including a re-pick while this PC is already
        // on character select. Drops a hold that has not loaded yet.
        StartEffect OnStart(uint32_t id, uint32_t newSeed, uint8_t newDiff)
        {
            if (launched || reachedInRun) return StartEffect::Ignored;
            const bool dropHold = holding;
            startValid = true;
            startUnlocked = true;
            openDue = client;
            startId = id;
            seed = newSeed;
            diff = newDiff;
            if (dropHold) {
                holding = false;
                secondReady = false;
                if (local == Phase::ReadyToLoad) local = Phase::InSetup;
            }
            return StartEffect::ApplyDifficultyNoPage;
        }

        // host: true each time this setup's START has to go out again, because the friend on the link never
        // acknowledged it (the link came up after the difficulty was picked). A normal pick is acknowledged long before.
        bool PollStartResend(uint64_t nowMs, bool linkUp, bool acked)
        {
            if (client || !startValid || launched || reachedInRun || !linkUp || acked) {
                startResendAt = 0;
                return false;
            }
            const bool due = startResendAt && nowMs >= startResendAt;
            if (due || !startResendAt) startResendAt = nowMs + kStartResendMs;
            return due;
        }

        // PushNext(9) was requested. True means swallow it.
        // A client with no START is swallowed and not armed.
        // Otherwise this PC holds at ReadyToLoad.
        bool OnLaunchRequested(uint64_t nowMs, Phase peer)
        {
            if (launched) return false;
            if (client && !startValid) return true;
            holding = true;
            secondReady = PeerReady(peer);
            holdAt = nowMs;
            local = Phase::ReadyToLoad;
            return true;
        }

        // True once, on the frame the real PushNext(9) may run.
        bool PollRelease(uint64_t nowMs, Phase peer, uint64_t settleMs = kFlushDelayMs)
        {
            if (!holding || launched) return false;
            if (!PeerReady(peer)) return false;
            if (secondReady && nowMs < holdAt + settleMs) return false;
            launched = true;
            return true;
        }

        // CANCEL, or a page other than character select and its boxes, before the load.
        void CancelHold()
        {
            if (!holding || launched) return;
            holding = false;
            secondReady = false;
            if (local == Phase::ReadyToLoad) local = Phase::InSetup;
        }

        // Partner phase. True when a setup cancel fired: clear seed, difficulty,
        // the guest save block, and the hold, and lock START again.
        // InRun (or a load already released) is not a setup cancel.
        bool OnPeerPhase(Phase peer)
        {
            if (peer != Phase::InLobby) {
                sawPeerLeaveLobby = true;
                return false;
            }
            if (!sawPeerLeaveLobby) return false;
            if (launched || reachedInRun || local == Phase::InRun) return false;
            if (!startValid && !holding) {
                sawPeerLeaveLobby = false;
                return false;
            }
            sawPeerLeaveLobby = false;
            startValid = false;
            startUnlocked = false;
            startId = 0;
            seed = 0;
            diff = 0xFF;
            holding = false;
            secondReady = false;
            if (local == Phase::ReadyToLoad || local == Phase::InSetup)
                local = Phase::InLobby;
            return true;
        }

        void OnEnteredRun()
        {
            reachedInRun = true;
            local = Phase::InRun;
            holding = false;
        }

        // Host is back on the lobby page before the load. The client keeps a
        // valid START when they step back themselves; only the host clears it
        // here. The client's clear is OnPeerPhase.
        void OnHostReturnedToLobby()
        {
            if (launched || reachedInRun) return;
            holding = false;
            secondReady = false;
            startValid = false;
            startUnlocked = false;
            startId = 0;
            seed = 0;
            diff = 0xFF;
            sawPeerLeaveLobby = false;
            local = Phase::InLobby;
        }

        // Both players are back on the lobby page after a run that actually
        // started. Clears the latched START so the next run can be picked.
        // client stays as it was: the guest is still the guest.
        void OnReturnedToLobbyAfterRun()
        {
            startValid = false;
            startUnlocked = false;
            holding = false;
            secondReady = false;
            launched = false;
            reachedInRun = false;
            sawPeerLeaveLobby = false;
            startId = 0;
            seed = 0;
            diff = 0xFF;
            holdAt = 0;
            local = Phase::InLobby;
        }
    };
}
