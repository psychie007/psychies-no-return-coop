// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#pragma once

#include <cstdint>

// Encounter load barrier. No game calls, so the offline tests can run it.
//
// Entering an encounter (already out of the Hideout) waits out a 400 ms
// debounce, then freezes the clock and beacons until the partner is in the
// same epoch. The host resumes on that match. The client stays frozen for
// another 800 ms so the host's wave can arrive first. Returning to the
// Hideout drops the wait and the freeze and keeps the epoch, so a packet
// from the previous round cannot match this one. ResetSession (a new
// partner, or the session ending) puts the epoch back to 0.
//
// The poll that leaves the wait sends one reliable ready. Running then
// repeats the unreliable beacon for 3 s, and answers a waiting peer request that
// arrives during the run at once. A linked load gets 120 s. A lost link gets 30 s so the
// clock cannot stay at scale 0.
namespace coop::barrier {

    constexpr uint64_t kDebounceMs = 400;
    constexpr uint64_t kBeaconEveryMs = 100;
    constexpr uint64_t kHeadStartMs = 800;
    constexpr uint64_t kWaitWarnMs = 10000;
    constexpr uint64_t kReleaseTailMs = 3000;
    constexpr uint64_t kFailOpenMs = 120000, kLostLinkMs = 30000;

    // READY keeps the existing one-byte field. Only a waiting peer asks for
    // a reply. Echoing acknowledgements keeps both machines sending forever.
    constexpr uint8_t kWaiting = 1, kReady = 2;

    enum class State : uint8_t {
        Idle,
        Debouncing,
        WaitingForPeer,
        HoldingHeadStart,
        Running
    };

    struct Step {
        bool sendBeacon = false;         // kEncReady, this poll, unreliable
        bool go = false;                  // entered Running on this poll
        bool warnWait = false;           // still waiting, and another 10 s has passed
        bool epochChanged = false;       // epoch incremented on this poll
        bool sendReliableReady = false;  // one reliable kEncReady on the release
        bool failOpen = false;           // load or lost-link deadline: unfreeze anyway
        bool epochAdopted = false;       // the partner's higher epoch was taken on this poll
    };

    struct Machine {
        uint32_t epoch = 0;
        State state = State::Idle;
        bool isHost = false;
        uint64_t debounceUntilMs = 0;
        uint64_t bothPresentAtMs = 0;
        uint64_t lastBeaconSentMs = 0;
        uint64_t waitingSinceMs = 0;
        uint64_t releaseTailUntilMs = 0;
        bool freezeActive = false;

        bool havePeer = false;
        bool peerPresent = false;
        bool peerFresh = false;   // a beacon arrived since the last Update
        uint32_t peerEpoch = 0;
        uint64_t lastWarnMs = 0;

        uint32_t ActiveEpoch() const { return state == State::Idle || state == State::Debouncing ? 0 : epoch; }
        // The round whose one-shot messages must wait, 0 = none. Still waiting counts too: a partner that joined again is in "round 1"
        // until it has the host's number, and threw away what the host said for that round.
        uint32_t NextEpoch() const { return state == State::Running || state == State::HoldingHeadStart ? 0 : epoch + 1; }

        uint8_t Beacon() const { return state == State::WaitingForPeer ? kWaiting : kReady; }
        void Receive(uint32_t ep, uint8_t status, bool fresh) {
            OnPeer(ep, status != 0, fresh && status == kWaiting);
        }

        void SetHost(bool host) { isHost = host; }

        // fresh is true only for a beacon that arrived this poll. The latched
        // peer (fresh false) still matches, but it does not force a reply.
        void OnPeer(uint32_t ep, bool present, bool fresh = false)
        {
            havePeer = true;
            peerEpoch = ep;
            peerPresent = present;
            if (fresh) peerFresh = true;
        }

        void ClearPeer()
        {
            havePeer = false;
            peerPresent = false;
            peerEpoch = 0;
            peerFresh = false;
        }

        bool PeerMatches() const
        {
            return havePeer && peerPresent && epoch != 0 && peerEpoch == epoch;
        }

        // Only from Idle. The clock keeps running through the debounce.
        void OnEnterEncounter(uint64_t nowMs)
        {
            if (state != State::Idle) return;
            state = State::Debouncing;
            debounceUntilMs = nowMs + kDebounceMs;
            freezeActive = false;
        }

        // True when a wait was actually cancelled. Epoch stays, so the next
        // encounter is a new round. Peer arrival is dropped here.
        bool OnReturnToHub()
        {
            const bool was = state != State::Idle;
            state = State::Idle;
            freezeActive = false;
            debounceUntilMs = 0;
            bothPresentAtMs = 0;
            lastBeaconSentMs = 0;
            waitingSinceMs = 0;
            lastWarnMs = 0;
            releaseTailUntilMs = 0;
            ClearPeer();
            return was;
        }

        // Partner changed, or the session ended. Epoch goes back to 0 so the
        // next encounter on both PCs is epoch 1 again.
        void ResetSession()
        {
            state = State::Idle;
            epoch = 0;
            freezeActive = false;
            debounceUntilMs = 0;
            bothPresentAtMs = 0;
            lastBeaconSentMs = 0;
            waitingSinceMs = 0;
            lastWarnMs = 0;
            releaseTailUntilMs = 0;
            ClearPeer();
        }

        Step Update(uint64_t nowMs, bool linkedRun = true)
        {
            Step step;
            const bool wasRunning = state == State::Running;
            if (state == State::Debouncing && nowMs >= debounceUntilMs) {
                if (epoch != 0xFFFFFFFFu) ++epoch;
                state = State::WaitingForPeer;
                freezeActive = true;
                waitingSinceMs = nowMs;
                lastWarnMs = 0;
                // Unsigned wrap makes the beacon due on this same poll, including nowMs == 0.
                lastBeaconSentMs = nowMs - kBeaconEveryMs;
                step.epochChanged = true;
            }

            if (state == State::WaitingForPeer) {
                // epochs that drifted apart (a partner that left and came back mid-run, a lobby blip that reset one side)
                // never matched again: every later round waited 30 s at scale 0 and all enemy sync was dropped. The partner standing
                // in an encounter with a higher epoch is this round: take its number. A lower one waits for the partner to take ours.
                if (havePeer && peerPresent && peerEpoch > epoch) {
                    epoch = peerEpoch;
                    step.epochChanged = true;
                    step.epochAdopted = true;
                }
                if (nowMs - lastBeaconSentMs >= kBeaconEveryMs) {
                    step.sendBeacon = true;
                    lastBeaconSentMs = nowMs;
                }
                if (PeerMatches()) {
                    // One reliable ready. The unreliable tail starts once we are Running.
                    step.sendReliableReady = true;
                    if (isHost) {
                        state = State::Running;
                        freezeActive = false;
                        step.go = true;
                        releaseTailUntilMs = nowMs + kReleaseTailMs;
                    } else {
                        state = State::HoldingHeadStart;
                        bothPresentAtMs = nowMs;
                        freezeActive = true;
                    }
                } else if (nowMs - waitingSinceMs >= (linkedRun ? kFailOpenMs : kLostLinkMs)) {
                    state = State::Running;
                    freezeActive = false;
                    step.failOpen = true;
                    step.go = true;
                } else if (nowMs - waitingSinceMs >= kWaitWarnMs && nowMs - lastWarnMs >= kWaitWarnMs) {
                    step.warnWait = true;
                    lastWarnMs = nowMs;
                }
            }

            if (state == State::HoldingHeadStart) {
                freezeActive = true;
                if (nowMs - bothPresentAtMs >= kHeadStartMs) {
                    state = State::Running;
                    freezeActive = false;
                    step.go = true;
                    releaseTailUntilMs = nowMs + kReleaseTailMs;
                }
            }

            // Already Running before this poll: keep the 3 s tail, and answer
            // a partner beacon that is still arriving even after the tail.
            if (state == State::Running && wasRunning) {
                if (releaseTailUntilMs != 0 && nowMs < releaseTailUntilMs &&
                    nowMs - lastBeaconSentMs >= kBeaconEveryMs) {
                    step.sendBeacon = true;
                    lastBeaconSentMs = nowMs;
                }
                if (peerFresh && havePeer && peerPresent && peerEpoch && peerEpoch <= epoch) {
                    step.sendBeacon = true;
                    lastBeaconSentMs = nowMs;
                }
            }
            peerFresh = false;
            return step;
        }
    };
}
