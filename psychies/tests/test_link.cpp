// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
// Offline tests for src/coop/lobbylink.cpp: a fake Steam and a fake lobby; the partner's side is
// played by hand (messages put into the receive queue, our sends inspected).
// Build and run: psychies\tests\run-tests.bat
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

#include "coop/setupflow.hpp"
#include "session-lifecycle.hpp"
#include <thread>

namespace to1log { void Printf(const char*, ...) {} void HideName(const char*, const char*) {} void Hook(const char*, bool) {} }

// ---------------------------------------------------------------- fake lobby
namespace fakelobby { uint64_t partner = 0; bool host = true; }
namespace coop::lobby {
    uint64_t PartnerId() { return fakelobby::partner; }
    bool IsLobbyHost() { return fakelobby::host; }
}

#include "net-steam.hpp"

// ---------------------------------------------------------------- fake Steam messages
namespace fake {
    struct Msg { uint64_t peer; std::vector<uint8_t> data; int channel; bool reliable; };
    std::vector<Msg> sent;
    std::deque<Msg> inbox;
    void Reset() { sent.clear(); inbox.clear(); }
    void Deliver(uint64_t from, std::vector<uint8_t> d) { inbox.push_back({ from, std::move(d), net::steam::kChannelLink, false }); }
    std::vector<Msg> SentOfType(uint8_t type)
    {
        std::vector<Msg> r;
        for (auto& m : sent) if (m.data.size() >= 2 && m.data[0] == 'P' && m.data[1] == type) r.push_back(m);
        return r;
    }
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

static int g_pass = 0, g_fail = 0;
#define CHECK(cond) do { if (cond) ++g_pass; else { ++g_fail; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } } while (0)

constexpr uint64_t kFriend = 2002, kStranger = 3003;
static uint64_t now = 100000;
static void Tick(uint64_t ms = 16) { now += ms; coop::link::Tick(now); }

static std::vector<uint8_t> Hello(uint8_t flags, const char* ver = coop::version::kPsyName, const char* name = "Friend")
{
    std::vector<uint8_t> v{ 'P', 1, flags };
    v.insert(v.end(), ver, ver + std::strlen(ver) + 1);
    v.insert(v.end(), name, name + std::strlen(name) + 1);
    return v;
}
static std::vector<uint8_t> Msg32(uint8_t type, uint32_t a) { std::vector<uint8_t> v{ 'P', type, 0, 0, 0, 0 }; std::memcpy(&v[2], &a, 4); return v; }

// Partner appears and the handshake runs to Up.
static void Connect()
{
    fakelobby::partner = kFriend;
    Tick();
    fake::Deliver(kFriend, Hello(1 | 2));      // "I heard you, I'm up"
    Tick();
}

static void Fresh(bool host)
{
    fakelobby::partner = 0;
    Tick();
    fake::Reset();
    fakelobby::host = host;
}

int main()
{
    // Online session on top of this lobby: reconnect to the same slot,
    // keep the loading heartbeat alive even while other streams send.
    {
        using namespace net::session::lifecycle;
        using T = NetPacketType;
        EventRoute route;
        CHECK(EventRoute::Sender(route.Snapshot()) == kInvalidSlot);
        route.SwitchTo(0);
        const auto first = route.Snapshot();
        CHECK(EventRoute::Sender(first) == 0);
        route.SwitchTo(kInvalidSlot);
        CHECK(EventRoute::Sender(route.Snapshot()) == kInvalidSlot);
        route.SwitchTo(0);
        CHECK(EventRoute::Sender(route.Snapshot()) == 0 && first != route.Snapshot());
        CaptureHistory history;
        CHECK(!history.Begin(kInvalidSlot) && !history.valid);
        CHECK(history.Begin(first) && !history.valid);
        history.valid = true;
        CHECK(history.Begin(first) && history.valid);
        CHECK(history.Begin(route.Snapshot()) && !history.valid);
        history.valid = true;
        route.SwitchTo(kInvalidSlot);
        CHECK(!history.Begin(route.Snapshot()) && !history.valid);
        CHECK(RenewsHeartbeat(T::Roster) && RenewsHeartbeat(T::State));
        CHECK(RenewsHeartbeat(T::Hello) && RenewsHeartbeat(T::Welcome));
        CHECK(!RenewsHeartbeat(T::CoopPose) && !RenewsHeartbeat(T::CoopEnemies));
        CHECK(ClientCanReceive(T::Welcome, false, true));
        CHECK(!ClientCanReceive(T::Welcome, false, false));
        CHECK(ClientCanReceive(T::Reject, false, true) && !ClientCanReceive(T::Reject, true, true));
        CHECK(!ClientCanReceive(T::Goodbye, false, true) && ClientCanReceive(T::Goodbye, true, true));
        CHECK(!ClientCanReceive(T::CoopEnemies, false, true));
        RosterPayload r{};
        r.yourSlot = 1;
        r.count = 2;
        r.players[0].active = r.players[1].active = 1;
        r.players[1].slot = 1;
        CHECK(AcceptRoster(r, false, kInvalidSlot, true));
        CHECK(!AcceptRoster(r, false, kInvalidSlot, false));
        CHECK(AcceptRoster(r, true, 1, false));
        CHECK(!AcceptRoster(r, true, 2, true));
        r.players[0].active = 0;
        CHECK(!AcceptRoster(r, true, 1, false));
        r.yourSlot = kInvalidSlot;
        CHECK(!AcceptRoster(r, false, kInvalidSlot, true));

        // Simultaneous reservations cannot wrap onto a still-pending slot.
        std::atomic<uint64_t> head{0}, tail{0}, claimed{0};
        auto claim = [&] {
            uint64_t index;
            while (Reserve(head, tail, 32, index))
                if (index < 32) claimed.fetch_or(1ull << index);
        };
        std::thread a(claim), b(claim), c(claim);
        claim(); a.join(); b.join(); c.join();
        CHECK(head == 32 && claimed == 0xffffffffull);
        uint64_t next;
        CHECK(!Reserve(head, tail, 32, next));
        tail.store(1);
        CHECK(Reserve(head, tail, 32, next) && next == 32);
        CHECK(!Reserve(head, tail, 32, next));
    }
    // --- 1. nobody else in the lobby
    Fresh(true);
    CHECK(coop::link::GetState() == coop::link::State::Down);
    CHECK(coop::link::StatusLine()[0] == 0);
    CHECK(!coop::link::Start(1));

    // --- 2. the partner appears: hello at once, then every second
    fakelobby::partner = kFriend;
    Tick();
    CHECK(coop::link::GetState() == coop::link::State::Hello);
    {
        auto h = fake::SentOfType(1);
        CHECK(h.size() == 1);
        CHECK(h[0].peer == kFriend && h[0].channel == net::steam::kChannelLink);
        CHECK(h[0].data.size() > 3 && h[0].data[2] == 0);
        CHECK(std::strcmp(reinterpret_cast<const char*>(&h[0].data[3]), coop::version::kPsyName) == 0);
    }
    CHECK(std::strcmp(coop::link::StatusLine(), "connecting to Friend...") == 0);
    Tick(500);
    CHECK(fake::SentOfType(1).size() == 1);
    Tick(600);
    CHECK(fake::SentOfType(1).size() == 2);

    // --- 3. partner's first hello (it hasn't heard us): we answer at once, not up yet
    fake::Deliver(kFriend, Hello(0));
    Tick();
    {
        auto h = fake::SentOfType(1);
        CHECK(h.size() == 3);
        CHECK(h.back().data[2] & 1);                   // "heard you"
    }
    CHECK(coop::link::GetState() == coop::link::State::Hello);
    CHECK(std::strcmp(coop::link::PartnerName(), "Friend") == 0);

    // --- 4. partner heard us: up, ping starts
    fake::Deliver(kFriend, Hello(1));
    Tick();
    CHECK(coop::link::GetState() == coop::link::State::Up);
    CHECK(fake::SentOfType(1).size() == 4);            // it wasn't up yet: one more hello so it learns we heard it
    CHECK(fake::SentOfType(2).size() == 1);
    CHECK(std::strcmp(coop::link::StatusLine(), "connected to Friend") == 0);
    CHECK(coop::link::PingMs() == -1);

    // --- 5. pong -> ping
    {
        auto p = fake::SentOfType(2).back().data;
        p[1] = 3;                                      // the partner echoes it as PONG
        now += 40;
        fake::Deliver(kFriend, p);
        Tick(0);
        CHECK(coop::link::PingMs() == 40);
        CHECK(std::strcmp(coop::link::StatusLine(), "connected to Friend - ping 40 ms") == 0);
    }

    // --- 6. the partner's ping is echoed
    {
        std::vector<uint8_t> p{ 'P', 2, 7, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8 };
        fake::Deliver(kFriend, p);
        Tick();
        auto pongs = fake::SentOfType(3);
        CHECK(pongs.size() == 1);
        CHECK(pongs.size() == 1 && std::memcmp(pongs[0].data.data() + 2, p.data() + 2, 12) == 0);
    }

    // --- 6b. a lost run rides on every ping: ours goes out, the partner's is kept -- also when he leaves -- and only that seed counts
    {
        using coop::link::PeerRunOver, coop::link::RunIsOver, coop::link::SetRunOver;
        CHECK(PeerRunOver() == 0 && !RunIsOver(0) && !RunIsOver(0x11u));
        SetRunOver(0x2A196570u);
        CHECK(RunIsOver(0x2A196570u) && !RunIsOver(0x1C3EAF98u) && PeerRunOver() == 0);
        fake::sent.clear();
        Tick(1000);
        auto mine = fake::SentOfType(2);
        CHECK(mine.size() == 1 && mine[0].data.size() == 19 && std::memcmp(mine[0].data.data() + 15, "\x70\x65\x19\x2A", 4) == 0);
        std::vector<uint8_t> his(19, 0);
        his[0] = 'P'; his[1] = 2; his[2] = 1; his[15] = 0x98; his[16] = 0xAF; his[17] = 0x3E; his[18] = 0x1C;
        fake::Deliver(kFriend, his);
        Tick();
        CHECK(PeerRunOver() == 0x1C3EAF98u && RunIsOver(0x1C3EAF98u) && RunIsOver(0x2A196570u) && !RunIsOver(0));
        CHECK(fake::SentOfType(3).size() == 1 && fake::SentOfType(3)[0].data.size() == 19);
        his[15] = his[16] = his[17] = his[18] = 0;         // his game was started again: it knows of no lost run
        fake::Deliver(kFriend, his);
        his.resize(17);                                    // cut short: not read
        fake::Deliver(kFriend, his);
        Tick();
        CHECK(PeerRunOver() == 0x1C3EAF98u && fake::SentOfType(3).size() == 2);
        fake::sent.clear();
    }

    // --- 7. host START: reliable to the guest, the host takes it too, the guest's ACK
    {
        CHECK(coop::link::Start(0xABCD1234));
        auto s = fake::SentOfType(4);
        CHECK(s.size() == 1 && s[0].reliable);
        CHECK(s[0].data.size() == 15 && s[0].data[10] == 0xFF);   // difficulty unset
        uint32_t id = 0, seed = 0;
        std::memcpy(&id, &s[0].data[2], 4);
        CHECK(coop::link::TakeStart(nullptr, &seed) && seed == 0xABCD1234);
        CHECK(!coop::link::TakeStart(nullptr, nullptr));
        CHECK(!coop::link::StartAcked());
        fake::Deliver(kFriend, Msg32(5, id + 1));     // an ack for something else
        Tick();
        CHECK(!coop::link::StartAcked());
        fake::Deliver(kFriend, Msg32(5, id));
        Tick();
        CHECK(coop::link::StartAcked());

        // a new pick while the link is down is unsent (the old ACK does not count), and a resend keeps its id
        Tick(11000);                                  // silence: Lost
        CHECK(coop::link::GetState() != coop::link::State::Up);
        CHECK(!coop::link::Start(0x2222) && !coop::link::StartAcked());
        Connect();
        CHECK(coop::link::GetState() == coop::link::State::Up);
        fake::sent.clear();
        CHECK(coop::link::Start(0x2222) && coop::link::Start(0x2222));
        s = fake::SentOfType(4);
        CHECK(s.size() == 2 && s[0].data == s[1].data);
        uint32_t id2 = 0;
        if (!s.empty()) std::memcpy(&id2, &s[0].data[2], 4);
        CHECK(id2 && id2 != id);
        fake::Deliver(kFriend, Msg32(5, id));         // the first pick's late ACK
        Tick();
        CHECK(!coop::link::StartAcked());
        fake::Deliver(kFriend, Msg32(5, id2));
        Tick();
        CHECK(coop::link::StartAcked());
        CHECK(coop::link::TakeStart(nullptr, &seed) && seed == 0x2222);
    }

    // --- 8. messages from anyone but the partner are ignored
    fake::Deliver(kStranger, std::vector<uint8_t>{ 'P', 6 });
    Tick();
    CHECK(coop::link::GetState() == coop::link::State::Up);

    // --- 9. A clear accepted by Steam just before silence must reach the same peer on reconnect.
    coop::link::SendEncVote(1, 2, 3, 4, 5);
    coop::link::SendEncVote(0, -1, -1, 0, 0);
    fake::sent.clear();
    Tick(10500);
    CHECK(coop::link::GetState() == coop::link::State::Lost);
    CHECK(std::strcmp(coop::link::StatusLine(), "connection to Friend lost - retrying") == 0);
    {
        const size_t before = fake::SentOfType(1).size();
        Tick(1100);
        CHECK(fake::SentOfType(1).size() > before);
    }
    fake::Deliver(kFriend, Hello(1));
    Tick();
    CHECK(coop::link::GetState() == coop::link::State::Up);

    {
        const auto votes = fake::SentOfType(9);
        CHECK(votes.size() == 1 && votes[0].reliable && votes[0].data.size() == 27 && votes[0].data[2] == 0);
    }

    // --- 10. goodbye from the partner
    fake::Deliver(kFriend, std::vector<uint8_t>{ 'P', 6 });
    Tick();
    CHECK(coop::link::GetState() == coop::link::State::Lost);

    // --- 11. guest side: START is acknowledged reliably and taken once, repeats are not
    Fresh(false);
    Connect();
    CHECK(coop::link::GetState() == coop::link::State::Up);
    CHECK(!coop::link::Start(1));                      // only the host starts
    {
        std::vector<uint8_t> st{ 'P', 4, 0, 0, 0, 0, 0, 0, 0, 0 };
        const uint32_t id = 777, seed = 0x5EED;
        std::memcpy(&st[2], &id, 4); std::memcpy(&st[6], &seed, 4);
        fake::Deliver(kFriend, st);
        Tick();
        auto acks = fake::SentOfType(5);
        CHECK(acks.size() == 1 && acks[0].reliable);
        uint32_t gotId = 0, gotSeed = 0;
        uint8_t gotDiff = 0;
        CHECK(coop::link::TakeStart(&gotId, &gotSeed, &gotDiff) && gotId == 777 && gotSeed == 0x5EED && gotDiff == 0xFF);
        fake::Deliver(kFriend, st);                    // the same START again (resent)
        Tick();
        CHECK(fake::SentOfType(5).size() == 2);        // acked again
        CHECK(!coop::link::TakeStart(nullptr, nullptr));   // but not taken twice
        // a short / malformed START is ignored
        fake::Deliver(kFriend, std::vector<uint8_t>{ 'P', 4, 1, 2 });
        Tick();
        CHECK(!coop::link::TakeStart(nullptr, nullptr));
    }

    // --- 12. version mismatch: never up, the status says why
    Fresh(true);
    fakelobby::partner = kFriend;
    Tick();
    fake::Deliver(kFriend, Hello(1 | 2, "PNR 0.0 (old)"));
    Tick();
    CHECK(coop::link::GetState() != coop::link::State::Up);
    CHECK(std::strstr(coop::link::StatusLine(), "both need") != nullptr);

    // --- 13. a malformed hello (no NUL) is ignored
    Fresh(true);
    fakelobby::partner = kFriend;
    Tick();
    fake::Deliver(kFriend, std::vector<uint8_t>{ 'P', 1, 1, 'x', 'y' });
    Tick();
    CHECK(coop::link::GetState() == coop::link::State::Hello);

    // --- 14. partner changes / leaves: state resets
    Connect();
    CHECK(coop::link::GetState() == coop::link::State::Up);
    fakelobby::partner = 0;
    Tick();
    CHECK(coop::link::GetState() == coop::link::State::Down);
    CHECK(coop::link::StatusLine()[0] == 0);
    CHECK(coop::link::PingMs() == -1);

    // --- 15. goodbye when leaving
    Connect();
    fake::sent.clear();
    coop::link::SayBye();
    CHECK(fake::SentOfType(6).size() == 1 && fake::SentOfType(6)[0].reliable);

    // --- 16. ResetPeer drops a START the guest had not taken yet
    Fresh(false);
    Connect();
    {
        std::vector<uint8_t> st{ 'P', 4, 0, 0, 0, 0, 0, 0, 0, 0, 3 };
        const uint32_t id = 42, seed = 0x1111;
        std::memcpy(&st[2], &id, 4); std::memcpy(&st[6], &seed, 4);
        fake::Deliver(kFriend, st);
        Tick();
        fakelobby::partner = 0;
        Tick();                                    // ResetPeer(0)
        fakelobby::partner = kFriend;
        Tick();
        CHECK(!coop::link::TakeStart(nullptr, nullptr));
    }

    // --- 17. START while still on the run summary stays latched until page-rogue
    Fresh(false);
    Connect();
    coop::link::SetMenuPage("menu/page-run-summary");
    {
        std::vector<uint8_t> st{ 'P', 4, 0, 0, 0, 0, 0, 0, 0, 0, 3 };
        const uint32_t id = 99, seed = 0xBEEF;
        std::memcpy(&st[2], &id, 4); std::memcpy(&st[6], &seed, 4);
        fake::Deliver(kFriend, st);
        Tick();
        uint32_t gotId = 0, gotSeed = 0;
        uint8_t gotDiff = 0;
        CHECK(!coop::link::TakeStart(&gotId, &gotSeed, &gotDiff));
        CHECK(!coop::link::TakeStart(nullptr, nullptr));   // still latched, not dropped
        coop::link::SetMenuPage("menu/page-rogue");
        CHECK(coop::link::TakeStart(&gotId, &gotSeed, &gotDiff) && gotId == 99 && gotSeed == 0xBEEF && gotDiff == 3);
        CHECK(!coop::link::TakeStart(nullptr, nullptr));
    }

    // --- 18. page-game-select also releases a held START; the host's own START is immediate
    Fresh(false);
    Connect();
    coop::link::SetMenuPage("menu/other");
    {
        std::vector<uint8_t> st{ 'P', 4, 0, 0, 0, 0, 0, 0, 0, 0 };
        const uint32_t id = 5, seed = 0x55;
        std::memcpy(&st[2], &id, 4); std::memcpy(&st[6], &seed, 4);
        fake::Deliver(kFriend, st);
        Tick();
        CHECK(!coop::link::TakeStart(nullptr, nullptr));
        coop::link::SetMenuPage("menu/page-game-select");
        uint32_t gotId = 0, gotSeed = 0;
        uint8_t gotDiff = 0x00;
        CHECK(coop::link::TakeStart(&gotId, &gotSeed, &gotDiff) && gotId == 5 && gotSeed == 0x55 && gotDiff == 0xFF);
    }
    Fresh(true);
    Connect();
    coop::link::SetMenuPage("");
    {
        CHECK(coop::link::Start(0x0A11, 3, 0x1A55A));
        auto s = fake::SentOfType(4);
        CHECK(!s.empty() && s.back().data.size() == 15 && s.back().data[10] == 3);
        uint32_t gotSeed = 0;
        uint8_t gotDiff = 0;
        uint32_t rules = 0;
        CHECK(coop::link::TakeStart(nullptr, &gotSeed, &gotDiff, &rules) && gotSeed == 0x0A11 && gotDiff == 3);
        CHECK(rules == 0x1A55A);
        CHECK(s.back().data[11] == 0x5A && s.back().data[12] == 0xA5 && s.back().data[13] == 1 && !s.back().data[14]);
    }

    // --- 19. a START while character select is up is taken at once (host re-pick)
    Fresh(false);
    Connect();
    coop::link::SetMenuPage("t2r-menu-character-select/t2r-character-select");
    {
        std::vector<uint8_t> st{ 'P', 4, 0, 0, 0, 0, 0, 0, 0, 0, 2 };
        st.insert(st.end(), { 0, 0, 1, 0 }); // first-run host with no unlocks is valid
        const uint32_t id = 3, seed = 0x111;
        std::memcpy(&st[2], &id, 4); std::memcpy(&st[6], &seed, 4);
        fake::Deliver(kFriend, st);
        Tick();
        uint32_t gotId = 0, gotSeed = 0;
        uint8_t gotDiff = 0;
        uint32_t rules = 0;
        CHECK(coop::link::TakeStart(&gotId, &gotSeed, &gotDiff, &rules) && gotId == 3 && gotSeed == 0x111 && gotDiff == 2);
        CHECK(rules == 0x10000);
        st.resize(11);
        const uint32_t id2 = 4, seed2 = 0x222;
        st[10] = 5;
        std::memcpy(&st[2], &id2, 4); std::memcpy(&st[6], &seed2, 4);
        fake::Deliver(kFriend, st);
        Tick();
        CHECK(coop::link::TakeStart(&gotId, &gotSeed, &gotDiff, &rules) && gotId == 4 && gotSeed == 0x222 && gotDiff == 5);
        CHECK(!rules);
        st[2] = 5;
        st.insert(st.end(), { 1, 2, 3, 4 });
        fake::Deliver(kFriend, st);
        Tick();
        CHECK(!coop::link::TakeStart(nullptr, nullptr));
    }
    // the run summary still holds a START (way back from a run, not setup)
    coop::link::SetMenuPage("menu/page-run-summary");
    {
        std::vector<uint8_t> st{ 'P', 4, 0, 0, 0, 0, 0, 0, 0, 0, 1 };
        const uint32_t id = 8, seed = 0x333;
        std::memcpy(&st[2], &id, 4); std::memcpy(&st[6], &seed, 4);
        fake::Deliver(kFriend, st);
        Tick();
        CHECK(!coop::link::TakeStart(nullptr, nullptr));
    }

    // --- 20. PHASE is reliable, and a hold keeps the phase on PING
    Fresh(true);
    Connect();
    fake::sent.clear();
    coop::link::SetPhase(coop::link::Phase::InSetup);
    {
        auto ph = fake::SentOfType(7);
        CHECK(ph.size() == 1 && ph[0].reliable);
        CHECK(ph[0].data.size() == 7 && ph[0].data[2] == static_cast<uint8_t>(coop::link::Phase::InSetup));
    }
    fake::sent.clear();
    coop::link::SetPhase(coop::link::Phase::InSetup);   // unchanged: nothing else goes out
    CHECK(fake::SentOfType(7).empty());
    CHECK(fake::SentOfType(2).empty());
    coop::link::SetPhase(coop::link::Phase::ReadyToLoad);
    {   // a host whose START the guest has not taken yet is still choosing: in a line gap the guest would load his old pick
        auto ph = fake::SentOfType(7);
        CHECK(ph.size() == 1 && ph[0].data[2] == static_cast<uint8_t>(coop::link::Phase::InSetup));
        CHECK(coop::link::Start(0x4444));
        uint32_t id = 0;
        std::memcpy(&id, &fake::SentOfType(4)[0].data[2], 4);
        fake::Deliver(kFriend, Msg32(5, id));
        Tick();
        CHECK(coop::link::StartAcked());
        coop::link::SetPhase(coop::link::Phase::InSetup);
        fake::sent.clear();
        coop::link::SetPhase(coop::link::Phase::ReadyToLoad);
    }
    {
        auto ph = fake::SentOfType(7);
        CHECK(ph.size() == 1 && ph[0].reliable);
        CHECK(ph[0].data.size() == 7 && ph[0].data[2] == static_cast<uint8_t>(coop::link::Phase::ReadyToLoad));
        auto ping = fake::SentOfType(2);
        CHECK(ping.size() == 1 && ping[0].data.size() == 19);
        CHECK(ping[0].data[14] == static_cast<uint8_t>(coop::link::Phase::ReadyToLoad));
    }
    fake::sent.clear();
    Tick(100);                                         // holding: ping again inside 150 ms, phase still on it
    {
        auto ping = fake::SentOfType(2);
        CHECK(ping.size() == 1 && ping[0].data.size() == 19);
        CHECK(ping[0].data[14] == static_cast<uint8_t>(coop::link::Phase::ReadyToLoad));
    }
    Tick(100);
    CHECK(fake::SentOfType(2).size() == 2);
    fake::sent.clear();
    coop::link::SetPhase(coop::link::Phase::InLobby);  // cancel is reliable too
    {
        auto ph = fake::SentOfType(7);
        CHECK(ph.size() == 1 && ph[0].reliable);
        CHECK(ph[0].data[2] == static_cast<uint8_t>(coop::link::Phase::InLobby));
        auto ping = fake::SentOfType(2);
        CHECK(ping.size() == 1 && ping[0].data[14] == static_cast<uint8_t>(coop::link::Phase::InLobby));
    }

    CHECK(coop::link::RunIsOver(0x1C3EAF98u) && coop::link::RunIsOver(0x2A196570u));   // still known after all the partner changes and reconnects above

    // --- 21. setup flow: client START lock, re-pick, 2/2 hold, flush delay, cancel
    using coop::setupflow::Machine;
    using coop::setupflow::Phase;
    using coop::setupflow::StartEffect;

    // the host's START goes out again while a linked friend has not acknowledged it
    {
        using coop::setupflow::kStartResendMs;
        Machine h;
        CHECK(!h.PollStartResend(5000, true, false));                       // nothing picked
        h.OnStart(0, 7, 2);
        CHECK(!h.PollStartResend(5000, false, false));                      // no friend on the link
        CHECK(!h.PollStartResend(9000, true, false));                       // link just came up: a normal ACK gets its time
        CHECK(!h.PollStartResend(9000 + kStartResendMs - 1, true, false));
        CHECK(h.PollStartResend(9000 + kStartResendMs, true, false));
        CHECK(!h.PollStartResend(9001 + kStartResendMs, true, false));      // once per interval
        CHECK(!h.PollStartResend(9500 + kStartResendMs, true, true));       // acknowledged: stop
        CHECK(!h.PollStartResend(20000, true, false));                      // another friend: from the start
        h.OnLaunchRequested(20100, Phase::InLobby);                         // host already locked in and waiting: still sent
        CHECK(h.PollStartResend(20000 + kStartResendMs, true, false));
        Machine run = h, back = h, guest = h;
        run.OnEnteredRun();
        back.OnHostReturnedToLobby();
        guest.client = true;
        for (Machine* m : { &run, &back, &guest }) {
            CHECK(!m->PollStartResend(40000, true, false));
            CHECK(!m->PollStartResend(40000 + kStartResendMs, true, false));
        }
    }
    {
        Machine client;
        client.client = true;
        CHECK(!client.ClientMayOpenCharacterSelect());                 // blocked before the host's START
        CHECK(client.OnStart(1, 0xABC, 2) == StartEffect::ApplyDifficultyNoPage);
        CHECK(client.ClientMayOpenCharacterSelect());
        CHECK(client.startUnlocked && client.seed == 0xABC && client.diff == 2);

        // host backs out to the lobby before anyone is in the run
        client.sawPeerLeaveLobby = true;
        client.local = Phase::InSetup;
        CHECK(client.OnPeerPhase(Phase::InLobby));
        CHECK(!client.startUnlocked && !client.startValid);
        CHECK(client.seed == 0 && client.diff == 0xFF);
        CHECK(!client.ClientMayOpenCharacterSelect());
        // a peer that never left the lobby must not wipe a new START
        CHECK(client.OnStart(2, 0x10, 1) == StartEffect::ApplyDifficultyNoPage);
        CHECK(!client.OnPeerPhase(Phase::InLobby));
        CHECK(client.startUnlocked && client.seed == 0x10);
    }
    {
        // re-pick while the client is already holding ReadyToLoad: new seed, hold cleared, no page push
        Machine client;
        client.client = true;
        CHECK(client.OnStart(1, 0x111, 2) == StartEffect::ApplyDifficultyNoPage);
        CHECK(client.ClientMayOpenCharacterSelect());
        CHECK(client.OnLaunchRequested(1000, Phase::InSetup));
        CHECK(client.holding && client.local == Phase::ReadyToLoad && !client.secondReady);
        CHECK(client.OnStart(2, 0x222, 4) == StartEffect::ApplyDifficultyNoPage);
        CHECK(!client.holding && client.local == Phase::InSetup);
        CHECK(client.seed == 0x222 && client.diff == 4 && client.startId == 2);
        CHECK(client.ClientMayOpenCharacterSelect());                  // still unlocked, still no page push
        CHECK(!client.PollRelease(5000, Phase::ReadyToLoad));
    }
    {
        // first ready PC: no flush delay, releases the moment the partner is ReadyToLoad or InRun
        Machine first;
        CHECK(first.OnLaunchRequested(1000, Phase::InSetup));
        CHECK(first.holding && !first.secondReady && first.local == Phase::ReadyToLoad);
        CHECK(!first.PollRelease(1000, Phase::InSetup));
        CHECK(!first.PollRelease(5000, Phase::InSetup));
        CHECK(first.PollRelease(5000, Phase::ReadyToLoad));
        CHECK(first.launched && first.local == Phase::ReadyToLoad);    // stays ReadyToLoad until the run
        CHECK(!first.PollRelease(5000, Phase::ReadyToLoad));
        first.OnEnteredRun();
        CHECK(first.local == Phase::InRun && first.reachedInRun && !first.holding);

        Machine firstLate;
        CHECK(firstLate.OnLaunchRequested(1000, Phase::InSetup));
        CHECK(firstLate.PollRelease(1000, Phase::InRun));              // partner entered a tick earlier
        CHECK(firstLate.launched);
    }
    {
        // second ready PC: already sees the partner, so the local load waits out the flush
        Machine second;
        CHECK(second.OnLaunchRequested(1000, Phase::ReadyToLoad));
        CHECK(second.secondReady && second.holding);
        CHECK(!second.PollRelease(1000, Phase::ReadyToLoad));
        CHECK(!second.PollRelease(1000 + coop::setupflow::kFlushDelayMs - 1, Phase::ReadyToLoad));
        CHECK(second.PollRelease(1000 + coop::setupflow::kFlushDelayMs, Phase::ReadyToLoad));
        CHECK(second.local == Phase::ReadyToLoad);

        Machine secondInRun;
        CHECK(secondInRun.OnLaunchRequested(2000, Phase::InRun));
        CHECK(secondInRun.secondReady);
        CHECK(!secondInRun.PollRelease(2000 + coop::setupflow::kFlushDelayMs - 1, Phase::InRun));
        CHECK(secondInRun.PollRelease(2000 + coop::setupflow::kFlushDelayMs, Phase::InRun));
    }
    {
        // partner drops out of ReadyToLoad during the flush: do not load; coming back does
        Machine held;
        CHECK(held.OnLaunchRequested(1000, Phase::ReadyToLoad));
        CHECK(!held.PollRelease(1100, Phase::InSetup));
        CHECK(held.holding && !held.launched);
        CHECK(!held.PollRelease(1000 + coop::setupflow::kFlushDelayMs + 50, Phase::InSetup));
        CHECK(held.PollRelease(1000 + coop::setupflow::kFlushDelayMs + 50, Phase::ReadyToLoad));
    }
    {
        // local Back cancels the hold; a partner InLobby before InRun re-locks the client
        Machine local;
        local.client = true;
        CHECK(local.OnStart(1, 0x55, 3) == StartEffect::ApplyDifficultyNoPage);
        CHECK(local.OnLaunchRequested(1000, Phase::ReadyToLoad));
        local.CancelHold();
        CHECK(!local.holding && local.local == Phase::InSetup);
        CHECK(!local.PollRelease(1000 + coop::setupflow::kFlushDelayMs + 10, Phase::ReadyToLoad));
        CHECK(local.ClientMayOpenCharacterSelect());                   // Back is not a host cancel

        Machine peerLeft;
        peerLeft.client = true;
        CHECK(peerLeft.OnStart(1, 0x55, 3) == StartEffect::ApplyDifficultyNoPage);
        peerLeft.sawPeerLeaveLobby = true;
        CHECK(peerLeft.OnLaunchRequested(1000, Phase::ReadyToLoad));
        CHECK(peerLeft.OnPeerPhase(Phase::InLobby));
        CHECK(!peerLeft.holding && !peerLeft.startUnlocked && peerLeft.seed == 0 && peerLeft.diff == 0xFF);
        CHECK(!peerLeft.PollRelease(5000, Phase::ReadyToLoad));
        CHECK(!peerLeft.ClientMayOpenCharacterSelect());
    }
    {
        // once the run has started, the partner returning to the lobby is not a setup cancel
        Machine running;
        running.client = true;
        CHECK(running.OnStart(1, 0x77, 1) == StartEffect::ApplyDifficultyNoPage);
        running.OnEnteredRun();
        running.sawPeerLeaveLobby = true;
        CHECK(!running.OnPeerPhase(Phase::InLobby));
        CHECK(running.startValid && running.seed == 0x77 && running.local == Phase::InRun);
        CHECK(running.OnStart(2, 0x88, 0) == StartEffect::Ignored);
        CHECK(running.seed == 0x77);
    }

    // each START opens character select once, by itself, for a client who is not in the setup yet
    {
        Machine c;
        c.client = true;
        CHECK(!c.PollOpenCharacterSelect(false, true, true));          // no START yet
        c.OnStart(1, 0x11, 2);
        CHECK(!c.PollOpenCharacterSelect(false, false, true));         // his page is not up yet
        CHECK(!c.PollOpenCharacterSelect(false, true, false));         // the link is not up yet
        CHECK(c.PollOpenCharacterSelect(false, true, true));
        CHECK(!c.PollOpenCharacterSelect(false, true, true));          // Back does not open it again
        c.OnStart(2, 0x22, 3);
        CHECK(!c.PollOpenCharacterSelect(true, false, true));          // another difficulty while he is there: he stays
        CHECK(!c.PollOpenCharacterSelect(false, true, true));          // and it does not open later, over a Back
        c.OnStart(3, 0x33, 3);
        c.sawPeerLeaveLobby = true;
        CHECK(c.OnPeerPhase(Phase::InLobby));                          // the host left before the page was ready
        CHECK(!c.PollOpenCharacterSelect(false, true, true));
        Machine h;
        h.OnStart(0, 0x44, 1);
        CHECK(!h.PollOpenCharacterSelect(false, true, true));          // the host's game opens its own
        Machine b;
        b.client = true;
        b.OnStart(1, 0x11, 2);
        CHECK(b.PollOpenCharacterSelect(false, true, true));
        b.OnStart(2, 0x22, 3);
        CHECK(b.PollOpenCharacterSelect(false, true, true));           // he stepped back and the host picks again
        b.OnLaunchRequested(1000, Phase::ReadyToLoad);
        CHECK(b.PollRelease(2000, Phase::ReadyToLoad));
        b.OnEnteredRun();
        b.OnReturnedToLobbyAfterRun();
        CHECK(!b.PollOpenCharacterSelect(false, true, true));
        b.OnStart(3, 0x33, 1);
        CHECK(b.PollOpenCharacterSelect(false, true, true));           // the second run
    }
    // CANCEL: from the first moment's guard until the partner is known to be locked in
    {
        using coop::setupflow::SettleMs;
        CHECK(SettleMs(-1) == 150 && SettleMs(36) == 150 && SettleMs(250) == 350 && SettleMs(5000) == 1000);
        Machine m;
        CHECK(!m.MayCancel(5000, Phase::InSetup, 150));                // nothing is locked
        m.OnLaunchRequested(1000, Phase::InSetup);
        CHECK(!m.MayCancel(1299, Phase::InSetup, 150) && m.MayCancel(1300, Phase::InSetup, 150));   // 300 ms: a double click on BEGIN
        CHECK(!m.MayCancel(1599, Phase::InSetup, 600) && m.MayCancel(1600, Phase::InSetup, 600));
        CHECK(!m.MayCancel(9000, Phase::ReadyToLoad, 150) && !m.MayCancel(9000, Phase::InRun, 150));
        CHECK(m.MayCancel(9000, Phase::InSetup, 150));                 // the partner cancelled first
        CHECK(m.MayCancel(9000, Phase::InLobby, 150));                 // the partner is gone
        CHECK(m.PollRelease(9000, Phase::ReadyToLoad) && !m.MayCancel(9000, Phase::InSetup, 150));
        Machine slow;
        slow.OnLaunchRequested(1000, Phase::ReadyToLoad);              // the second one waits a slow line's round trip
        CHECK(!slow.PollRelease(1599, Phase::ReadyToLoad, 600) && slow.PollRelease(1600, Phase::ReadyToLoad, 600));
    }
    // two PCs, one way d ms: whatever the moment of the two locks and of a CANCEL, nobody loads alone
    {
        int alone = 0, loads = 0, cancels = 0;
        for (int d = 10; d <= 250; d += 40)
            for (int gap = 0; gap <= 3 * d + 60; gap += 10)
                for (int press = 0; press <= 2 * (4 * d + 700); press += 10) {   // even tens: the first one presses CANCEL, odd: the second
                    const int who = press / 10 & 1, at = press / 20 * 10;
                    Machine m[2];
                    Phase heard[2] = { Phase::InSetup, Phase::InSetup };
                    std::vector<std::pair<int, Phase>> wire[2];        // to PC i: arrival, phase
                    const uint64_t settle = coop::setupflow::SettleMs(2 * d);
                    bool cancelled = false;
                    for (int t = 0; t <= 8 * d + 1500; t += 5) {
                        for (int i = 0; i < 2; ++i) {
                            for (auto& w : wire[i]) if (w.first == t) heard[i] = w.second;
                            if (t == (i ? gap : 0)) { m[i].OnLaunchRequested(1000 + t, heard[i]); wire[!i].push_back({ t + d, Phase::ReadyToLoad }); }
                            if (i == who && t == at && m[i].MayCancel(1000 + t, heard[i], settle)) { m[i].CancelHold(); cancelled = true; wire[!i].push_back({ t + d, Phase::InSetup }); }
                            m[i].PollRelease(1000 + t, heard[i], settle);
                        }
                    }
                    alone += m[0].launched != m[1].launched;
                    loads += m[0].launched && m[1].launched;
                    cancels += cancelled;
                }
        CHECK(alone == 0);
        CHECK(loads > 0 && cancels > 0);
    }

    // Full 2-player run, then back to the lobby, then a second run.
    // The load window (launched, not yet in the run) is not a post-run reset.
    {
        Machine host;
        CHECK(host.OnStart(1, 0xA11, 2) == StartEffect::ApplyDifficultyNoPage);
        CHECK(host.seed == 0xA11 && host.diff == 2 && host.startUnlocked && !host.client);
        CHECK(host.OnLaunchRequested(1000, Phase::InSetup));
        CHECK(host.PollRelease(1000, Phase::ReadyToLoad));
        CHECK(host.launched && !host.reachedInRun && host.local == Phase::ReadyToLoad);
        const bool caseA = !host.launched && !host.reachedInRun;
        const bool caseB = host.reachedInRun;
        CHECK(!caseA && !caseB);
        CHECK(host.seed == 0xA11);
        host.OnEnteredRun();
        CHECK(host.reachedInRun && host.local == Phase::InRun && !host.holding);
        host.OnReturnedToLobbyAfterRun();
        CHECK(!host.client);
        CHECK(!host.launched && !host.reachedInRun && !host.holding && !host.secondReady);
        CHECK(!host.startValid && !host.startUnlocked && !host.sawPeerLeaveLobby);
        CHECK(host.startId == 0 && host.seed == 0 && host.diff == 0xFF && host.holdAt == 0);
        CHECK(host.local == Phase::InLobby);
        CHECK(host.OnStart(2, 0xB22, 4) == StartEffect::ApplyDifficultyNoPage);
        CHECK(host.seed == 0xB22 && host.diff == 4 && host.startId == 2);
        CHECK(host.OnLaunchRequested(5000, Phase::ReadyToLoad));
        CHECK(host.secondReady && host.holding);
        CHECK(!host.PollRelease(5000 + coop::setupflow::kFlushDelayMs - 1, Phase::ReadyToLoad));
        CHECK(host.PollRelease(5000 + coop::setupflow::kFlushDelayMs, Phase::ReadyToLoad));
        host.OnEnteredRun();
        CHECK(host.reachedInRun && host.local == Phase::InRun);

        Machine client;
        client.client = true;
        CHECK(client.OnStart(1, 0xA11, 2) == StartEffect::ApplyDifficultyNoPage);
        CHECK(client.ClientMayOpenCharacterSelect());
        CHECK(client.OnLaunchRequested(1100, Phase::InSetup));
        CHECK(!client.PollRelease(1100, Phase::InSetup));
        CHECK(client.PollRelease(2000, Phase::InRun));
        CHECK(client.launched && !client.reachedInRun);
        CHECK(client.seed == 0xA11 && client.diff == 2);
        client.OnEnteredRun();
        CHECK(client.reachedInRun);
        client.OnReturnedToLobbyAfterRun();
        CHECK(client.client);
        CHECK(!client.launched && !client.reachedInRun && client.local == Phase::InLobby);
        CHECK(client.seed == 0 && client.diff == 0xFF);
        CHECK(client.OnStart(2, 0xB22, 4) == StartEffect::ApplyDifficultyNoPage);
        CHECK(client.ClientMayOpenCharacterSelect());
        CHECK(client.seed == 0xB22 && client.diff == 4);
        CHECK(client.OnLaunchRequested(8000, Phase::ReadyToLoad));
        CHECK(client.secondReady && client.holding && client.local == Phase::ReadyToLoad);
        CHECK(!client.PollRelease(8000 + coop::setupflow::kFlushDelayMs - 1, Phase::ReadyToLoad));
        CHECK(client.PollRelease(8000 + coop::setupflow::kFlushDelayMs, Phase::ReadyToLoad));
        client.OnEnteredRun();
        CHECK(client.reachedInRun && client.local == Phase::InRun && client.client);
    }

    // --- Shared Hideout character faction map, override resolution, wait guard, and lobby-link sync
    {
        using namespace coop::setupflow;
        // Character faction map matches exe+104CE50 jump table (Abby: 1,4,6,8,9,10; Ellie: 0,2,3,5,7,11+)
        for (int32_t c : { 1, 4, 6, 8, 9, 10 })
            CHECK(HideoutSubForCharacter(c) == kHideoutSubAbby);
        for (int32_t c : { 0, 2, 3, 5, 7, 11, 12, 13, 14, -1, 99 })
            CHECK(HideoutSubForCharacter(c) == kHideoutSubEllie);

        // Override resolution: the client override when armed with non-zero node/sub
        uint64_t outN = 0, outS = 0;
        CHECK(!ResolveHideoutOverride(false, kHideoutHubNode, kHideoutSubAbby, &outN, &outS));
        CHECK(!ResolveHideoutOverride(true, 0, kHideoutSubAbby, &outN, &outS));
        CHECK(!ResolveHideoutOverride(true, kHideoutHubNode, 0, &outN, &outS));
        CHECK(ResolveHideoutOverride(true, kHideoutHubNode, kHideoutSubAbby, &outN, &outS));
        CHECK(outN == kHideoutHubNode && outS == kHideoutSubAbby);

        // Client HUB wait guard: waits up to kHubWaitMaxMs only if client + peerSharedEnabled + hubSub == 0
        CHECK(!ShouldWaitForHostHub(false, true, true, 0, 1000, 1000));
        CHECK(!ShouldWaitForHostHub(true, false, true, 0, 1000, 1000));
        CHECK(!ShouldWaitForHostHub(true, true, false, 0, 1000, 1000));
        CHECK(!ShouldWaitForHostHub(true, true, true, kHideoutSubAbby, 1000, 1000));
        CHECK(ShouldWaitForHostHub(true, true, true, 0, 1000, 0));
        CHECK(ShouldWaitForHostHub(true, true, true, 0, 1000 + kHubWaitMaxMs - 1, 1000));
        CHECK(!ShouldWaitForHostHub(true, true, true, 0, 1000 + kHubWaitMaxMs, 1000));

        // Wire round-trip over coop::link ('P' 11 HUB)
        fakelobby::partner = 0; Tick();
        fake::Reset();
        fakelobby::host = true;

        Connect();
        CHECK(coop::link::GetState() == coop::link::State::Up);
        fake::sent.clear();
        coop::link::SendSharedHub(1, kHideoutHubNode, kHideoutSubAbby);
        auto hubs = fake::SentOfType(11);
        CHECK(hubs.size() == 1 && hubs[0].reliable && hubs[0].data.size() == 20);
        CHECK(hubs[0].data[0] == 'P' && hubs[0].data[1] == 11 && hubs[0].data[2] == 1);

        // Feed the serialized packet back in as if from the host
        fake::Deliver(kFriend, hubs[0].data);
        Tick();
        uint8_t pEn = 0; uint64_t pNode = 0, pSub = 0;
        CHECK(coop::link::PeerSharedHub(&pEn, &pNode, &pSub));
        CHECK(pEn == 1 && pNode == kHideoutHubNode && pSub == kHideoutSubAbby);

        // Toggle OFF clears sub to 0 and updates client view
        fake::sent.clear();
        coop::link::SendSharedHub(0, 0, 0);
        hubs = fake::SentOfType(11);
        CHECK(hubs.size() == 1 && hubs[0].data[2] == 0);
        fake::Deliver(kFriend, hubs[0].data);
        Tick();
        CHECK(coop::link::PeerSharedHub(&pEn, &pNode, &pSub));
        CHECK(pEn == 0 && pNode == 0 && pSub == 0);

        // SHARED LOOT rides bit1 of the HUB flags byte; the hideout bit stays as it was
        fake::sent.clear();
        CHECK(!coop::link::SharedLoot());
        coop::link::SetSharedLoot(true);
        hubs = fake::SentOfType(11);
        CHECK(hubs.size() == 1 && hubs[0].reliable && hubs[0].data[2] == 2);
        CHECK(coop::link::SharedLoot());                   // the host reads its own setting
        fakelobby::host = false;
        CHECK(!coop::link::SharedLoot());                  // the guest has heard no loot bit yet
        fake::Deliver(kFriend, hubs[0].data);
        Tick();
        CHECK(coop::link::SharedLoot());                   // ... now it has the host's
        CHECK(coop::link::PeerSharedHub(&pEn, nullptr, nullptr) && pEn == 0);
        std::vector<uint8_t> hub1 = hubs[0].data;
        hub1[2] = 1;                                       // hideout on, loot off
        fake::Deliver(kFriend, hub1);
        Tick();
        CHECK(!coop::link::SharedLoot());
        CHECK(coop::link::PeerSharedHub(&pEn, nullptr, nullptr) && pEn == 1);
        fakelobby::host = true;
        coop::link::SetSharedLoot(false);
    }

    // --- the HUB flags byte: hideout bit 0, loot bit 1, difficulty bits 2-3, the host's character + 1 in bits 4-7
    {
        fakelobby::host = true;
        coop::link::SetSharedLoot(true);
        fake::sent.clear();
        coop::link::SetCoopDifficulty(2);
        auto hubs = fake::SentOfType(11);
        CHECK(hubs.size() == 1 && hubs[0].reliable && hubs[0].data.size() == 20);
        CHECK(!hubs.empty() && (hubs[0].data[2] & 0xFE) == static_cast<uint8_t>(2 | (2 << 2)));
        fakelobby::host = false;
        fake::Deliver(kFriend, hubs[0].data);
        Tick();
        CHECK(coop::link::SharedLoot() && coop::link::CoopDifficulty() == 2);
        std::vector<uint8_t> hi = hubs[0].data;
        hi[2] |= 0xF0;
        fake::Deliver(kFriend, hi);
        Tick();
        CHECK(coop::link::SharedLoot() && coop::link::CoopDifficulty() == 2);
        CHECK(coop::link::PeerCharacter() == -1);                         // 15 is no character
        for (int c = 0; c < 12; ++c) {                                    // every character the host can lock in, other bits kept
            fakelobby::host = true;
            fake::sent.clear();
            coop::link::SendSharedHub(1, coop::setupflow::kHideoutHubNode, coop::setupflow::HideoutSubForCharacter(c), c);
            hubs = fake::SentOfType(11);
            CHECK(hubs.size() == 1 && hubs[0].data.size() == 20 && hubs[0].data[2] == (((c + 1) << 4) | (2 << 2) | 2 | 1));
            fakelobby::host = false;
            fake::Deliver(kFriend, hubs[0].data);
            Tick();
            CHECK(coop::link::PeerCharacter() == c && coop::link::SharedLoot() && coop::link::CoopDifficulty() == 2);
        }
        for (uint8_t s : std::initializer_list<uint8_t>{ 0, 20, 30, 45, 60, 25, 255 }) {                // DOWNED has its own byte: no character, loot or difficulty bit moves
            fakelobby::host = true;
            fake::sent.clear();
            coop::link::SetBleedSeconds(s);
            const uint8_t want = s % 5 || s == 25 || s == 255 ? 0 : s;
            hubs = fake::SentOfType(11);
            CHECK(coop::link::BleedSeconds() == want && hubs.size() == 1 && hubs[0].data.size() == 20 && hubs[0].data[19] == want && hubs[0].data[2] == ((12 << 4) | (2 << 2) | 2 | 1));
            fakelobby::host = false;
            fake::Deliver(kFriend, hubs[0].data);
            Tick();
            CHECK(coop::link::BleedSeconds() == want && coop::link::PeerCharacter() == 11 && coop::link::SharedLoot() && coop::link::CoopDifficulty() == 2);
            hubs[0].data[19] = 33;                                        // a number no host can choose = OFF
            fake::Deliver(kFriend, hubs[0].data);
            Tick();
            CHECK(coop::link::BleedSeconds() == 0);
        }
        fakelobby::host = false;
        for (int c : { -1, 12, 14, 99 }) {                                // none, or one that does not exist: "not known"
            fake::sent.clear();
            coop::link::SendSharedHub(0, 0, 0, c);
            hubs = fake::SentOfType(11);
            CHECK(hubs.size() == 1 && hubs[0].data[2] == ((2 << 2) | 2));
        }
        hi[2] = 13 << 4;
        fake::Deliver(kFriend, hi);
        Tick();
        CHECK(coop::link::PeerCharacter() == -1);
        hi[2] = 12 << 4;                                                  // Bill
        fake::Deliver(kFriend, hi);
        Tick();
        CHECK(coop::link::PeerCharacter() == 11);
        fakelobby::host = true;
        coop::link::SendSharedHub(1, coop::setupflow::kHideoutHubNode, coop::setupflow::kHideoutSubEllie, 11);
        fake::sent.clear();
        coop::link::SetSharedLoot(true);                                  // another setting later keeps the character
        hubs = fake::SentOfType(11);
        CHECK(hubs.size() == 1 && hubs[0].data[2] >> 4 == 12);
        fake::sent.clear();
        coop::link::SendSharedHub(1, 0, 0);                               // back in the lobby: no character any more
        hubs = fake::SentOfType(11);
        CHECK(hubs.size() == 1 && hubs[0].data[2] >> 4 == 0);
        fakelobby::host = false;
        fakelobby::partner = 0;                                           // a partner change drops the host's bits
        Tick();
        Connect();
        CHECK(coop::link::GetState() == coop::link::State::Up && !coop::link::SharedLoot() && coop::link::CoopDifficulty() == 0);
        CHECK(coop::link::PeerCharacter() == -1);
        fakelobby::host = true;
        CHECK(coop::link::CoopDifficulty() == 2);                         // our own host value stays
        coop::link::SetSharedLoot(false);
        coop::link::SetCoopDifficulty(0);
    }

    // --- the host's character reaches a partner who comes later, whose connection was cut, or who restarted the game
    {
        Fresh(true);
        coop::link::SendSharedHub(1, coop::setupflow::kHideoutHubNode, coop::setupflow::kHideoutSubEllie, 11);
        CHECK(fake::SentOfType(11).empty());                              // nobody there yet
        const auto told = [] {
            const auto h = fake::SentOfType(11);
            return h.size() == 1 && h[0].reliable && h[0].data.size() == 20 && h[0].data[2] >> 4 == 12;
        };
        Connect();
        CHECK(told());
        fake::sent.clear();
        Tick(11000);                                                      // silence
        CHECK(coop::link::GetState() == coop::link::State::Lost && fake::SentOfType(11).empty());
        fake::Deliver(kFriend, Hello(1 | 2));
        Tick();
        CHECK(coop::link::GetState() == coop::link::State::Up && told());
        fakelobby::partner = 0;
        Tick();
        fake::sent.clear();
        Connect();
        CHECK(told());
        coop::link::SendSharedHub(1, 0, 0);
    }

    // --- coop.cpp PartnerInRun(): the partner counts for the vote and the barrier only while
    // it loads into / plays the run. A partner back in the lobby (rejoined or quit mid-run) is InLobby / InSetup.
    {
        static_assert(static_cast<uint8_t>(coop::link::Phase::InLobby) == static_cast<uint8_t>(Phase::InLobby));
        static_assert(static_cast<uint8_t>(coop::link::Phase::InSetup) == static_cast<uint8_t>(Phase::InSetup));
        static_assert(static_cast<uint8_t>(coop::link::Phase::ReadyToLoad) == static_cast<uint8_t>(Phase::ReadyToLoad));
        static_assert(static_cast<uint8_t>(coop::link::Phase::InRun) == static_cast<uint8_t>(Phase::InRun));
        auto partnerInRun = [] { return coop::setupflow::PeerReady(static_cast<Phase>(static_cast<uint8_t>(coop::link::PartnerPhase()))); };
        const bool want[4] = { false, false, true, true };
        for (uint8_t p = 0; p < 4; ++p) {
            fake::Deliver(kFriend, std::vector<uint8_t>{ 'P', 7, p, uint8_t(1+p), 0, 0, 0 });
            Tick();
            CHECK(static_cast<uint8_t>(coop::link::PartnerPhase()) == p);
            CHECK(partnerInRun() == want[p]);
        }
        fake::Deliver(kFriend, std::vector<uint8_t>{ 'P', 7, 0, 5, 0, 0, 0 });   // partner quit the run to MULTIPLAYER
        Tick();
        CHECK(!partnerInRun());
        std::vector<uint8_t> ping(15, 0);                  // a ping re-states the phase (after a link blip)
        ping[0] = 'P'; ping[1] = 2; ping[2] = 6; ping[14] = static_cast<uint8_t>(coop::link::Phase::InRun);
        fake::Deliver(kFriend, ping);
        Tick();
        CHECK(partnerInRun());
        auto late = Hello(3);
        late.push_back(0);
        fake::Deliver(kFriend, late);
        fake::Deliver(kFriend, std::vector<uint8_t>{ 'P', 7, 0, 5, 0, 0, 0 });
        fake::Deliver(kFriend, std::vector<uint8_t>{ 'P', 7, 99, 8, 0, 0, 0 });
        Tick();
        CHECK(partnerInRun());
        fake::Deliver(kFriend, std::vector<uint8_t>{ 'P', 7, 0, 7, 0, 0, 0 });
        fake::Deliver(kFriend, ping);
        Tick();
        CHECK(!partnerInRun());
        coop::link::Order wrap;
        CHECK(wrap.Accept(0xffffffffu) && wrap.Accept(0) && !wrap.Accept(0xffffffffu));
    }

    // --- coop.cpp SteamLobbyTick: a guest in its run whose host went back to MULTIPLAYER leaves the session (once it
    // fights) and does not reconnect. Never the host, never on a link that is down (stale phase), never outside a No Return world.
    {
        using coop::setupflow::GuestAloneInRun;
        CHECK(GuestAloneInRun(false, true, Phase::InLobby, true));
        CHECK(GuestAloneInRun(false, true, Phase::InSetup, true));      // the host already sets up the next run
        CHECK(!GuestAloneInRun(false, true, Phase::ReadyToLoad, true)); // every in-run load of the host
        CHECK(!GuestAloneInRun(false, true, Phase::InRun, true));
        CHECK(!GuestAloneInRun(true, true, Phase::InLobby, true));      // the lobby host itself
        CHECK(!GuestAloneInRun(false, false, Phase::InLobby, true));     // link lost: the phase is the last one heard
        CHECK(!GuestAloneInRun(false, true, Phase::InLobby, false));     // on the menu: the normal lobby connect
    }

    // --- The host's second START while the guest is still in the old run (end screen, Hideout). Neither PC may take the other
    // one's last-run ReadyToLoad / InRun for this START.
    {
        const auto start = [](uint8_t id) { return std::vector<uint8_t>{ 'P', 4, id, 0, 0, 0, 0x77, 0, 0, 0, 2 }; };
        const auto phase = [](Phase p, uint8_t order) { return std::vector<uint8_t>{ 'P', 7, static_cast<uint8_t>(p), order, 0, 0, 0 }; };
        const auto peer = [] { return static_cast<Phase>(static_cast<uint8_t>(coop::link::PartnerPhase())); };
        for (const auto old : { coop::link::Phase::ReadyToLoad, coop::link::Phase::InRun }) {
            Fresh(false);
            Connect();
            coop::link::SetMenuPage("in-game");
            coop::link::SetPhase(old);
            fake::Deliver(kFriend, phase(Phase::InSetup, 1));
            fake::Deliver(kFriend, start(9));
            fake::sent.clear();
            Tick();
            const auto is = [](size_t i, uint8_t type) { return i < fake::sent.size() && fake::sent[i].reliable && fake::sent[i].data[1] == type; };
            CHECK(is(0, 7) && fake::sent[0].data[2] == static_cast<uint8_t>(Phase::InSetup));  // first: we are not ready for it
            CHECK(is(1, 5));                                                                  // then the ACK
            fake::sent.clear();
            for (int i = 0; i < 20; ++i) Tick(100);
            auto pings = fake::SentOfType(2);
            CHECK(!pings.empty());
            for (auto& p : pings) CHECK(p.data[14] == static_cast<uint8_t>(Phase::InSetup));
            fake::Deliver(kFriend, phase(Phase::ReadyToLoad, 2));                              // the host waits, it is not in our run
            Tick();
            CHECK(!coop::setupflow::PeerReady(peer()));
            fake::sent.clear();
            fake::Deliver(kFriend, start(9));                                                 // a repeat: the same answer again
            Tick();
            CHECK(is(0, 7) && fake::sent[0].data[2] == static_cast<uint8_t>(Phase::InSetup) && is(1, 5));
            coop::link::SetPhase(coop::link::Phase::InLobby);
            coop::link::SetMenuPage("menu/page-rogue");
            uint32_t id = 0;
            CHECK(coop::link::TakeStart(&id, nullptr) && id == 9);
            CHECK(coop::setupflow::PeerReady(peer()));                                        // now it is the same run
            fake::sent.clear();
            coop::link::SetPhase(coop::link::Phase::ReadyToLoad);
            CHECK(is(0, 7) && fake::sent[0].data[2] == static_cast<uint8_t>(Phase::ReadyToLoad));
            // the host goes back to the lobby before we could take the next START: it is cancelled
            coop::link::SetMenuPage("in-game");
            fake::Deliver(kFriend, start(10));
            fake::Deliver(kFriend, phase(Phase::InLobby, 3));
            Tick();
            coop::link::SetMenuPage("menu/page-rogue");
            CHECK(!coop::link::TakeStart(nullptr, nullptr));
        }
        Machine host, guest;
        guest.client = true;
        for (const auto old : { Phase::ReadyToLoad, Phase::InRun }) {
            CHECK(!coop::setupflow::PeerReady(host.PeerNow(old, false)));                     // no ACK yet: the last run's phase
            CHECK(host.PeerNow(old, true) == old && guest.PeerNow(old, false) == old);
        }
    }

    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
