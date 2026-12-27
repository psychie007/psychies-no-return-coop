// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
// Offline tests for the encounter load barrier and the channel-2 READY beacon.
// Build and run: psychies\tests\run-tests.bat
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

#include "coop/barrierflow.hpp"

static int g_pass = 0, g_fail = 0;
#define CHECK(cond) do { if (cond) ++g_pass; else { ++g_fail; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } } while (0)

using coop::barrier::Machine;
using coop::barrier::State;
using coop::barrier::Step;

static void MachineTests()
{
    // Exchange packets with a one-poll delay. Drop all host replies through
    // its release tail. Client retries must recover and both sides go quiet.
    for (int lossMs : {0, 4000}) {
        Machine host, client;
        host.SetHost(true);
        host.OnEnterEncounter(0);
        client.OnEnterEncounter(0);
        int latePackets = 0;
        for (int now=0; now<=12000; now+=50) {
            const auto h = host.Update(now), c = client.Update(now);
            if (h.sendBeacon || h.sendReliableReady) {
                if (now >= lossMs) client.Receive(host.epoch, host.Beacon(), true);
                if (now >= 9000) ++latePackets;
            }
            if (c.sendBeacon || c.sendReliableReady) {
                host.Receive(client.epoch, client.Beacon(), true);
                if (now >= 9000) ++latePackets;
            }
        }
        CHECK(host.state == State::Running && client.state == State::Running);
        CHECK(!host.freezeActive && !client.freezeActive && host.epoch == client.epoch);
        CHECK(latePackets == 0);
        client.Receive(1, coop::barrier::kWaiting, true);
        CHECK(client.Update(12100).sendBeacon);
        host.Receive(1, client.Beacon(), true);
        CHECK(!host.Update(12200).sendBeacon);
    }

    // 400 ms debounce. The clock stays running until it ends, then the epoch arms.
    {
        Machine m;
        m.SetHost(true);
        m.OnEnterEncounter(1000);
        CHECK(m.state == State::Debouncing);
        CHECK(!m.freezeActive);
        CHECK(m.epoch == 0);
        CHECK(m.debounceUntilMs == 1400);
        Step early = m.Update(1399);
        CHECK(m.state == State::Debouncing);
        CHECK(!m.freezeActive);
        CHECK(m.epoch == 0);
        CHECK(!early.epochChanged && !early.sendBeacon && !early.go);
        Step arm = m.Update(1400);
        CHECK(arm.epochChanged);
        CHECK(arm.sendBeacon);
        CHECK(!arm.go);
        CHECK(m.epoch == 1);
        CHECK(m.state == State::WaitingForPeer);
        CHECK(m.freezeActive);
        Step again = m.Update(1499);
        CHECK(!again.sendBeacon);
        Step next = m.Update(1500);
        CHECK(next.sendBeacon);
        CHECK(m.lastBeaconSentMs == 1500);
    }

    // Entering again while the wait is up does not restart the debounce.
    {
        Machine m;
        m.OnEnterEncounter(1000);
        m.Update(1400);
        const uint32_t ep = m.epoch;
        m.OnEnterEncounter(2000);
        CHECK(m.epoch == ep);
        CHECK(m.state == State::WaitingForPeer);
        CHECK(m.debounceUntilMs == 1400);
    }

    // Host resumes the moment the matching beacon is in. No head-start.
    {
        Machine host;
        host.SetHost(true);
        host.OnEnterEncounter(1000);
        host.Update(1400);
        CHECK(host.freezeActive);
        host.OnPeer(1, true);
        Step go = host.Update(1400);
        CHECK(go.go);
        CHECK(!go.sendBeacon);
        CHECK(host.state == State::Running);
        CHECK(!host.freezeActive);
        CHECK(host.bothPresentAtMs == 0);
    }

    // Client holds 800 ms after the match, then resumes.
    {
        Machine client;
        client.SetHost(false);
        client.OnEnterEncounter(1000);
        client.Update(1400);
        client.OnPeer(1, true);
        Step hold = client.Update(1500);
        CHECK(!hold.go);
        CHECK(client.state == State::HoldingHeadStart);
        CHECK(client.freezeActive);
        CHECK(client.bothPresentAtMs == 1500);
        Step early = client.Update(1500 + 799);
        CHECK(!early.go);
        CHECK(client.freezeActive);
        CHECK(client.state == State::HoldingHeadStart);
        Step go = client.Update(1500 + 800);
        CHECK(go.go);
        CHECK(client.state == State::Running);
        CHECK(!client.freezeActive);
    }

    // A peer who is already waiting is taken on the same poll that arms the epoch.
    {
        Machine host;
        host.SetHost(true);
        host.OnEnterEncounter(1000);
        host.OnPeer(1, true);
        Step go = host.Update(1400);
        CHECK(go.epochChanged && go.go);
        CHECK(host.epoch == 1);
        CHECK(host.state == State::Running);
        CHECK(!host.freezeActive);

        Machine client;
        client.SetHost(false);
        client.OnEnterEncounter(1000);
        client.OnPeer(1, true);
        Step hold = client.Update(1400);
        CHECK(hold.epochChanged && !hold.go);
        CHECK(client.state == State::HoldingHeadStart);
        CHECK(client.freezeActive);
        CHECK(client.bothPresentAtMs == 1400);
        CHECK(!client.Update(2199).go);
        CHECK(client.Update(2200).go);
        CHECK(!client.freezeActive);
    }

    // Stale epoch does not match. The next round's epoch does.
    {
        Machine m;
        m.SetHost(true);
        m.OnEnterEncounter(1000);
        m.Update(1400);
        CHECK(m.epoch == 1);
        m.OnReturnToHub();
        CHECK(m.state == State::Idle);
        CHECK(!m.freezeActive);
        CHECK(m.epoch == 1);
        m.OnEnterEncounter(3000);
        m.Update(3400);
        CHECK(m.epoch == 2);
        CHECK(m.freezeActive);
        m.OnPeer(1, true);
        Step stale = m.Update(3400);
        CHECK(!stale.go);
        CHECK(m.state == State::WaitingForPeer);
        CHECK(m.freezeActive);
        m.OnPeer(2, false);
        CHECK(!m.Update(3500).go);
        CHECK(m.state == State::WaitingForPeer);
        m.OnPeer(2, true);
        Step go = m.Update(3500);
        CHECK(go.go);
        CHECK(m.state == State::Running);
        CHECK(!m.freezeActive);
    }

    // Leaving during the debounce, or after the freeze, drops the wait and the freeze.
    {
        Machine early;
        early.OnEnterEncounter(1000);
        CHECK(early.OnReturnToHub());
        CHECK(early.state == State::Idle);
        CHECK(!early.freezeActive);
        CHECK(early.epoch == 0);
        CHECK(!early.Update(2000).epochChanged);
        CHECK(!early.OnReturnToHub());

        Machine frozen;
        frozen.SetHost(false);
        frozen.OnEnterEncounter(1000);
        frozen.Update(1400);
        frozen.OnPeer(1, true);
        frozen.Update(1400);
        CHECK(frozen.state == State::HoldingHeadStart);
        CHECK(frozen.freezeActive);
        CHECK(frozen.havePeer);
        CHECK(frozen.OnReturnToHub());
        CHECK(frozen.state == State::Idle);
        CHECK(!frozen.freezeActive);
        CHECK(!frozen.havePeer);
        CHECK(!frozen.peerPresent);
        CHECK(frozen.epoch == 1);
        CHECK(frozen.bothPresentAtMs == 0);
        CHECK(frozen.waitingSinceMs == 0);
    }

    // The 10 s wait warns once, then again after another 10 s, and not every poll.
    {
        Machine m;
        m.OnEnterEncounter(1000);
        Step arm = m.Update(1400);
        CHECK(!arm.warnWait);
        CHECK(!m.Update(1400 + 9999).warnWait);
        CHECK(m.Update(1400 + 10000).warnWait);
        CHECK(!m.Update(1400 + 10001).warnWait);
        CHECK(m.Update(1400 + 20000).warnWait);
        CHECK(m.freezeActive);
        CHECK(m.state == State::WaitingForPeer);
    }

    // Host already has the client's beacon when its debounce ends. The arm
    // poll's unreliable beacon is the one a drop would lose. The reliable
    // ready plus the 3 s tail still release the client.
    {
        Machine client;
        client.SetHost(false);
        client.OnEnterEncounter(0);
        Step cArm = client.Update(coop::barrier::kDebounceMs);
        CHECK(cArm.epochChanged && cArm.sendBeacon && !cArm.sendReliableReady);
        CHECK(client.epoch == 1 && client.state == State::WaitingForPeer);

        Machine host;
        host.SetHost(true);
        host.OnEnterEncounter(0);
        host.OnPeer(1, true);
        Step hGo = host.Update(coop::barrier::kDebounceMs);
        CHECK(hGo.go && hGo.sendReliableReady);
        CHECK(host.state == State::Running && !host.freezeActive);
        // Drop hGo.sendBeacon. The next cadence tick is still inside the tail.
        Step tail = host.Update(coop::barrier::kDebounceMs + coop::barrier::kBeaconEveryMs);
        CHECK(tail.sendBeacon && !tail.sendReliableReady);
        CHECK(host.state == State::Running);
        const uint64_t tailEnd = coop::barrier::kDebounceMs + coop::barrier::kReleaseTailMs;
        uint64_t t = coop::barrier::kDebounceMs + coop::barrier::kBeaconEveryMs;
        while (t + coop::barrier::kBeaconEveryMs < tailEnd) {
            t += coop::barrier::kBeaconEveryMs;
            CHECK(host.Update(t).sendBeacon);
        }
        CHECK(!host.Update(tailEnd).sendBeacon);

        // Client never saw the arm-poll beacon. A tail beacon releases it.
        client.OnPeer(1, true);
        Step cHold = client.Update(coop::barrier::kDebounceMs + coop::barrier::kBeaconEveryMs);
        CHECK(!cHold.go && cHold.sendReliableReady);
        CHECK(client.state == State::HoldingHeadStart && client.freezeActive);
        Step cGo = client.Update(coop::barrier::kDebounceMs + coop::barrier::kBeaconEveryMs + coop::barrier::kHeadStartMs);
        CHECK(cGo.go && client.state == State::Running && !client.freezeActive);
    }

    // A beacon that arrives while the host is already Running is answered at once.
    {
        Machine host;
        host.SetHost(true);
        host.OnEnterEncounter(1000);
        host.Update(1400);
        host.OnPeer(1, true);
        Step go = host.Update(1400);
        CHECK(go.go && go.sendReliableReady && !go.sendBeacon);
        host.OnPeer(1, true, true);
        Step reply = host.Update(1450);
        CHECK(reply.sendBeacon && host.state == State::Running && !host.freezeActive);
        host.OnPeer(1, true, false);
        CHECK(!host.Update(1460).sendBeacon);
        host.OnReturnToHub();
        CHECK(host.ActiveEpoch() == 0);
        host.OnEnterEncounter(2000);
        CHECK(host.ActiveEpoch() == 0);
        host.OnPeer(2, true, true);
        host.Update(2400);
        CHECK(host.ActiveEpoch() == 2 && host.state == State::Running);
        host.OnPeer(1, true, true);
        CHECK(host.Update(9000).sendBeacon);
        host.OnPeer(1, false, true);
        CHECK(!host.Update(9001).sendBeacon);
    }

    // The captured host took ~71 s. A live partner gets the long wait.
    {
        Machine m;
        m.SetHost(true);
        m.OnEnterEncounter(1000);
        m.Update(1400);
        CHECK(!m.Update(31400, true).failOpen && m.freezeActive);
        CHECK(!m.Update(72400, true).failOpen && m.freezeActive);
        CHECK(m.Update(72401, false).failOpen && !m.freezeActive);
        CHECK(coop::barrier::kFailOpenMs == 120000);
    }
    // A linked wait still has a hard deadline.
    {
        Machine m;
        m.SetHost(true);
        m.OnEnterEncounter(1000);
        m.Update(1400);
        CHECK(m.freezeActive);
        const uint64_t t = 1400 + coop::barrier::kFailOpenMs;
        Step early = m.Update(t - 1);
        CHECK(!early.failOpen && !early.go);
        CHECK(m.state == State::WaitingForPeer && m.freezeActive);
        Step open = m.Update(t);
        CHECK(open.failOpen && open.go && !open.warnWait);
        CHECK(m.state == State::Running && !m.freezeActive && m.epoch == 1);
    }

    // A restarted player comes back at epoch 0. The next encounter matches at 1.
    {
        Machine m;
        m.SetHost(true);
        m.OnEnterEncounter(1000);
        m.Update(1400);
        m.OnReturnToHub();
        CHECK(m.epoch == 1);
        m.OnEnterEncounter(3000);
        m.Update(3400);
        m.OnPeer(2, true);
        CHECK(m.Update(3400).go);
        CHECK(m.epoch == 2 && m.state == State::Running);
        m.ResetSession();
        CHECK(m.epoch == 0 && m.state == State::Idle && !m.freezeActive);
        CHECK(!m.havePeer && !m.peerPresent && m.peerEpoch == 0);
        CHECK(m.waitingSinceMs == 0 && m.bothPresentAtMs == 0);
        m.OnEnterEncounter(8000);
        Step arm = m.Update(8400);
        CHECK(arm.epochChanged && m.epoch == 1);
        m.OnPeer(1, true);
        Step go = m.Update(8400);
        CHECK(go.go && m.state == State::Running && !m.freezeActive);
    }

    // drifted epochs converge on the higher one while waiting; a lower or absent partner epoch is never taken.
    {
        Machine c;
        c.SetHost(false);
        c.OnEnterEncounter(1000);
        CHECK(c.NextEpoch() == 1 && c.Update(1400).epochChanged && c.epoch == 1);
        CHECK(c.NextEpoch() == 2);                         // round 3's one-shot messages wait until it is in round 3
        c.OnPeer(3, true);
        const Step s = c.Update(1500);
        CHECK(s.epochChanged && s.epochAdopted && c.epoch == 3);
        CHECK(s.sendReliableReady && c.state == State::HoldingHeadStart && !c.NextEpoch());
        Machine h;
        h.SetHost(true);
        h.epoch = 3;
        h.OnEnterEncounter(1000);
        const Step arm = h.Update(1400);
        CHECK(arm.epochChanged && !arm.epochAdopted && h.epoch == 4);
        h.OnPeer(3, true);
        const Step w = h.Update(1500);
        CHECK(!w.epochChanged && !w.go && h.epoch == 4 && h.state == State::WaitingForPeer);
        h.OnPeer(9, false);
        CHECK(!h.Update(1600).epochChanged && h.epoch == 4);
        h.OnPeer(4, true);
        CHECK(h.Update(1700).go && h.epoch == 4);
        Machine r;                                          // Running: a higher beacon changes nothing mid-round
        r.SetHost(true);
        r.OnEnterEncounter(1000);
        r.Update(1400);
        r.OnPeer(1, true);
        CHECK(r.Update(1400).go);
        r.OnPeer(5, true, true);
        CHECK(!r.Update(1500).epochChanged && r.epoch == 1);
    }
}

// ---------------------------------------------------------------- link packets
namespace to1log { void Printf(const char*, ...) {} void HideName(const char*, const char*) {} void Hook(const char*, bool) {} }
namespace fakelobby { uint64_t partner = 0; bool host = true; }
namespace coop::lobby {
    uint64_t PartnerId() { return fakelobby::partner; }
    bool IsLobbyHost() { return fakelobby::host; }
}
#include "net-steam.hpp"
namespace fake {
    struct Msg { uint64_t peer; std::vector<uint8_t> data; int channel; bool reliable; };
    std::vector<Msg> sent;
    std::deque<Msg> inbox;
    void Reset() { sent.clear(); inbox.clear(); }
    void Deliver(uint64_t from, std::vector<uint8_t> d) { inbox.push_back({ from, std::move(d), net::steam::kChannelLink, false }); }
}
namespace net::steam {
    const char* MyName() { return "Psych"; }
    const char* FriendName(uint64_t) { return "Friend"; }
    bool Send(uint64_t to, const void* d, int len, int ch)
    {
        fake::sent.push_back({ to, std::vector<uint8_t>(static_cast<const uint8_t*>(d), static_cast<const uint8_t*>(d) + len), ch, false });
        return true;
    }
    bool SendReliable(uint64_t to, const void* d, int len, int ch)
    {
        fake::sent.push_back({ to, std::vector<uint8_t>(static_cast<const uint8_t*>(d), static_cast<const uint8_t*>(d) + len), ch, true });
        return true;
    }
    int Recv(int ch, void* buf, int cap, uint64_t* from)
    {
        for (auto it = fake::inbox.begin(); it != fake::inbox.end(); ++it) {
            if (it->channel != ch) continue;
            const int n = static_cast<int>(it->data.size()) < cap ? static_cast<int>(it->data.size()) : cap;
            std::memcpy(buf, it->data.data(), n);
            if (from) *from = it->peer;
            fake::inbox.erase(it);
            return n;
        }
        return -1;
    }
}
#include "coop/version.hpp"
#include "coop/lobbylink.cpp"

constexpr uint64_t kFriend = 2002;
static uint64_t g_now = 100000;
static void Tick(uint64_t ms = 16) { g_now += ms; coop::link::Tick(g_now); }

static std::vector<uint8_t> Hello(uint8_t flags)
{
    const char* ver = coop::version::kPsyName;
    const char* name = "Friend";
    std::vector<uint8_t> v{ 'P', 1, flags };
    v.insert(v.end(), ver, ver + std::strlen(ver) + 1);
    v.insert(v.end(), name, name + std::strlen(name) + 1);
    return v;
}

static void Connect()
{
    fakelobby::partner = kFriend;
    Tick();
    fake::Deliver(kFriend, Hello(1 | 2));
    Tick();
}

static void LinkTests()
{
    fakelobby::partner = 0;
    Tick();
    fake::Reset();
    Connect();
    CHECK(coop::link::GetState() == coop::link::State::Up);
    fake::sent.clear();

    coop::link::SendEncReady(7, 1);
    CHECK(fake::sent.size() == 1);
    const auto& m = fake::sent.back();
    CHECK(!m.reliable);
    CHECK(m.channel == net::steam::kChannelLink);
    CHECK(m.data.size() == 15);
    CHECK(m.data[0] == 'P' && m.data[1] == 10);
    uint32_t epoch = 0;
    std::memcpy(&epoch, m.data.data() + 2, 4);
    CHECK(epoch == 7);
    CHECK(m.data[6] == 1);

    // The release beacon can go reliable. The default stays unreliable.
    fake::sent.clear();
    coop::link::SendEncReady(9, 1, true);
    CHECK(fake::sent.size() == 1);
    CHECK(fake::sent.back().reliable);
    CHECK(fake::sent.back().channel == net::steam::kChannelLink);
    CHECK(fake::sent.back().data.size() == 15);
    CHECK(fake::sent.back().data[0] == 'P' && fake::sent.back().data[1] == 10);
    CHECK(fake::sent.back().data[6] == 1);

    // A clear is still a real packet.
    fake::sent.clear();
    coop::link::SendEncReady(7, 0);
    CHECK(fake::sent.size() == 1);
    CHECK(fake::sent.back().data.size() == 15);
    CHECK(fake::sent.back().data[6] == 0);
    CHECK(!fake::sent.back().reliable);

    std::vector<uint8_t> pkt{ 'P', 10, 0, 0, 0, 0, 1, 1 };
    pkt.resize(15);
    const uint32_t peerEp = 4;
    std::memcpy(pkt.data() + 2, &peerEp, 4);
    const uint32_t gen = coop::link::PeerEncGeneration();
    fake::Deliver(kFriend, pkt);
    Tick();
    CHECK(coop::link::PeerEncGeneration() == gen + 1);
    uint32_t got = 0;
    uint8_t present = 0;
    CHECK(coop::link::PeerEncReady(&got, &present));
    CHECK(got == 4 && present == 1);

    pkt[7] = 2;
    pkt[6] = 2;
    fake::Deliver(kFriend, pkt);
    Tick();
    CHECK(coop::link::PeerEncReady(&got, &present) && present == 2);
    pkt[7] = 3;
    pkt[6] = 3;
    fake::Deliver(kFriend, pkt);
    Tick();
    CHECK(coop::link::PeerEncGeneration() == gen + 2);

    // A short packet is ignored. The last good one stays.
    fake::Deliver(kFriend, std::vector<uint8_t>{ 'P', 10, 1, 2, 3 });
    Tick();
    CHECK(coop::link::PeerEncReady(&got, &present));
    CHECK(got == 4 && present == 2);
    pkt[6] = 0;
    fake::Deliver(kFriend, pkt);
    fake::Deliver(kFriend, pkt);
    pkt[6] = 1;
    pkt[7] = 1;
    fake::Deliver(kFriend, pkt);
    Tick();
    CHECK(coop::link::PeerEncGeneration() == gen + 3);
    CHECK(coop::link::PeerEncReady(&got, &present) && present == 0);
    coop::link::g_pendingId = 13;
    pkt[11] = 12;
    pkt[7] = 5;
    fake::Deliver(kFriend, pkt);
    Tick();
    CHECK(coop::link::PeerEncGeneration() == gen + 3);
    CHECK(coop::link::PeerEncReady(&got, &present) && present == 0);
    pkt[11] = 13;
    pkt[7] = 4;
    pkt[2] = 1;
    fake::Deliver(kFriend, pkt);
    Tick();
    CHECK(coop::link::PeerEncReady(&got, &present) && got == 1 && present == 1);

    // The line is gone for 10 s: what the partner was in before is no longer true.
    // A guest that joins again counts from one, took the old one for this round, and the host stood still for 120 s.
    Tick(11000);
    CHECK(coop::link::GetState() != coop::link::State::Up);
    CHECK(!coop::link::PeerEncReady(&got, &present));
    Connect();
    pkt[7] = 5;
    fake::Deliver(kFriend, pkt);
    Tick();
    CHECK(coop::link::PeerEncReady(&got, &present) && got == 1 && present == 1);

    fakelobby::partner = 0;
    Tick();
    CHECK(!coop::link::PeerEncReady(&got, &present));
}

int main()
{
    MachineTests();
    LinkTests();
    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
