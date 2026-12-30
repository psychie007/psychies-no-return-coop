// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
// Offline tests for the Hideout encounter vote and the channel-2 board/vote packets.
// Build and run: psychies\tests\run-tests.bat
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

#include "coop/encountervote.hpp"

static int g_pass = 0, g_fail = 0;
#define CHECK(cond) do { if (cond) ++g_pass; else { ++g_fail; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } } while (0)

using coop::encvote::Banner;
using coop::encvote::Machine;

static void Arg(uint8_t out[16], uint8_t tag)
{
    std::memset(out, 0, 16);
    out[0] = tag;
}

static void ChangedVoteTests()
{
    using namespace coop::encvote;
    uint8_t school[16], hospital[16];
    Arg(school, 8);
    Arg(hospital, 7);
    char label[64];
    FormatCardLabel(label, sizeof label, 8, 0x422355F121C1C940ull, 1, 0);
    CHECK(std::strcmp(label, "HUNTED - School") == 0);
    // at 03:27:21, 26, 38, 40. The previous selection turned blue.
    Machine m;
    CHECK(m.OnLocalVote(1000, school, 8, 3, 11, 12));
    CHECK(m.OnLocalVote(5694, hospital, 7, 3, 21, 22));
    CHECK(CardMark(m, 8, true) == Mark::None && CardMark(m, 7, true) == Mark::Host);
    CHECK(!m.peer.active && m.View() == Banner::LocalWait && !m.ShouldRelease(10000));
    CHECK(m.OnLocalVote(18208, school, 8, 3, 11, 12));
    CHECK(CardMark(m, 7, true) == Mark::None && CardMark(m, 8, true) == Mark::Host);
    CHECK(!m.peer.active && !m.ShouldRelease(18208));
    CHECK(!m.OnLocalVote(18300, school, 8, 3, 11, 12));
    CHECK(!m.ShouldRelease(18300));

    Machine online;
    {   // both switch to the other's card at the same moment, 200 ms one way: nobody starts on the partner's old pick
        coop::encvote::Machine m2;
        m2.OnLocalVote(1000, school, 8, 3, 11, 12);
        m2.OnPeerVote(1100, true, 7, 3, 21, 22);
        CHECK(m2.OnLocalVote(2000, hospital, 7, 3, 21, 22, 500));
        CHECK(!m2.ShouldRelease(2199));
        m2.OnPeerVote(2200, true, 8, 3, 11, 12);
        CHECK(!m2.ShouldRelease(2600));
    }
    CHECK(online.OnLocalVote(1000, school, 8, 3, 11, 12));
    CHECK(online.OnLocalVote(2000, hospital, 7, 3, 21, 22));
    CHECK(!online.peer.active && CardMark(online, 8, false) == Mark::None);
    CHECK(online.OnLocalVote(3500, hospital, 7, 3, 21, 22));
    CHECK(!online.peer.active && !online.ShouldRelease(4000));
    online.OnPeerVote(4200, true, 8, 3, 11, 12);
    CHECK(online.View() == Banner::Mismatch);
    CHECK(online.OnLocalVote(4300, school, 8, 3, 11, 12));
    CHECK(online.peer.card == 8 && online.ShouldRelease(4450));
    CHECK(online.OnLocalVote(4500, hospital, 7, 3, 21, 22));
    CHECK(online.peer.card == 8 && !online.ShouldRelease(4700));

    FollowPress p;
    CHECK(!p.Poll(online, 5000, 1, 7, true));
    CHECK(!p.Poll(online, 5050, 1, 7, false));
    CHECK(!p.Poll(online, 5100, 1, 8, false));   // later hover is not a vote
    CHECK(!p.Poll(online, 5200, 1, 8, true));
    CHECK(!p.Poll(online, 5250, 2, 8, false));   // board replaced
    CHECK(!p.Poll(online, 5300, 2, 7, true));
    CHECK(online.OnLocalVote(5510, hospital, 7, 3, 21, 22));
    CHECK(!p.Poll(online, 5520, 2, 8, false));   // native click consumed
    CHECK(!p.Poll(online, 5600, 2, 8, true));
    online.OnPeerVote(5610, true, 6, 3, 31, 32);
    CHECK(!p.Poll(online, 5650, 2, 6, false));   // incoming change cannot claim earlier input
    CHECK(!p.Poll(online, 5700, 2, 7, true));
    CHECK(p.Poll(online, 5750, 2, 6, false));    // burned card gains focus one frame later
    CHECK(!p.Poll(online, 5760, 2, 6, false));
}

static void MachineTests()
{
    uint8_t a1[16], a2[16], a3[16];
    Arg(a1, 1); Arg(a2, 2); Arg(a3, 3);

    // First pick is 1/2. Nothing releases.
    {
        Machine m;
        CHECK(m.OnLocalVote(1000, a1, 4, 2, 0x10, 0x20));
        CHECK(m.View() == Banner::LocalWait);
        CHECK(m.local.active && m.local.card == 4 && m.local.depth == 2);
        CHECK(!m.ShouldRelease(1000));
        CHECK(!m.ShouldRelease(5000));
    }

    // Partner is already waiting. Our matching pick waits out the 150 ms flush.
    {
        Machine m;
        m.OnPeerVote(1000, true, 4, 2, 0x10, 0x20);
        CHECK(m.View() == Banner::PeerWait);
        CHECK(m.OnLocalVote(2000, a1, 4, 2, 0x10, 0x20));
        CHECK(m.View() == Banner::Matched);
        CHECK(!m.ShouldRelease(2000 + 149));
        CHECK(m.ShouldRelease(2000 + 150));
    }

    // We were already waiting. The partner's matching vote releases on that poll.
    {
        Machine m;
        CHECK(m.OnLocalVote(1000, a1, 4, 2, 0x10, 0x20));
        m.OnPeerVote(1800, true, 4, 2, 0x10, 0x20);
        CHECK(m.View() == Banner::Matched);
        CHECK(m.ShouldRelease(1800));
    }

    // Different cards hold. Switching onto the partner's card then matches, with the flush.
    {
        Machine m;
        CHECK(m.OnLocalVote(1000, a1, 1, 0, 0x10, 0x20));
        m.OnPeerVote(1000, true, 7, 0, 0x10, 0x20);
        CHECK(m.View() == Banner::Mismatch);
        CHECK(!m.ShouldRelease(4000));
        CHECK(m.OnLocalVote(1500, a2, 7, 0, 0x10, 0x20));
        CHECK(m.local.card == 7);
        CHECK(m.View() == Banner::Matched);
        CHECK(!m.ShouldRelease(1500 + 149));
        CHECK(m.ShouldRelease(1500 + 150));
    }

    // Same card number, different node or sub, does not launch.
    {
        Machine m;
        CHECK(m.OnLocalVote(1000, a1, 4, 1, 0xAA, 0x01));
        m.OnPeerVote(1000, true, 4, 1, 0xBB, 0x01);
        CHECK(m.View() == Banner::BoardDiverged);
        CHECK(!m.ShouldRelease(5000));
        Machine sub;
        CHECK(sub.OnLocalVote(1000, a1, 4, 1, 0xAA, 0x01));
        sub.OnPeerVote(1000, true, 4, 1, 0xAA, 0x02);
        CHECK(sub.View() == Banner::BoardDiverged);
        CHECK(!sub.ShouldRelease(5000));
    }

    // A zero id on one side is an unread field, not a mismatch.
    // Depth is compared only when both sides know it.
    {
        Machine m;
        CHECK(m.OnLocalVote(1000, a1, 4, -1, 0, 0));
        m.OnPeerVote(1000, true, 4, 3, 0x55, 0x66);
        CHECK(m.View() == Banner::Matched);
        CHECK(m.ShouldRelease(1000));
        Machine deep;
        CHECK(deep.OnLocalVote(1000, a1, 4, 2, 0x55, 0x66));
        deep.OnPeerVote(1100, true, 4, 3, 0x55, 0x66);
        CHECK(deep.View() != Banner::Matched);
        CHECK(deep.View() == Banner::BoardDiverged);       // shown as a warning, never a silent wait
        CHECK(!deep.ShouldRelease(5000));
    }

    // Board keys, once both are known, block a launch even when the card rows match.
    {
        Machine m;
        CHECK(m.OnLocalVote(1000, a1, 4, 1, 0x10, 0x20));
        m.OnPeerVote(1000, true, 4, 1, 0x10, 0x20);
        CHECK(m.ShouldRelease(1000));
        m.SetBoardKeys(0x111, 0x222, 1000);
        CHECK(m.View() == Banner::BoardDiverged);
        CHECK(!m.ShouldRelease(5000));
        m.SetBoardKeys(0x111, 0x111, 1200);
        CHECK(m.View() == Banner::Matched);
        CHECK(m.ShouldRelease(1200));
    }

    // Identical arg0 inside 1000 ms is ignored. A different arg0, or the same one
    // once the window has passed, is a new vote.
    {
        Machine m;
        CHECK(m.OnLocalVote(1000, a1, 1, 0, 1, 2));
        CHECK(!m.OnLocalVote(1999, a1, 9, 0, 3, 4));
        CHECK(m.local.card == 1 && m.local.node == 1);
        CHECK(m.OnLocalVote(1000 + 10, a2, 9, 0, 3, 4));
        CHECK(m.local.card == 9 && m.local.node == 3);
        CHECK(m.OnLocalVote(1000 + 10 + 1000, a2, 5, 0, 7, 8));
        CHECK(m.local.card == 5);
    }

    // Leaving the Hideout drops the local vote, the tries, and fail-open.
    {
        Machine m;
        CHECK(m.OnLocalVote(1000, a1, 2, 0, 1, 1));
        m.retryCount = 2;
        m.failOpen = true;
        CHECK(m.OnHideoutLeave());
        CHECK(!m.local.active && m.retryCount == 0 && !m.failOpen);
        CHECK(!m.OnHideoutLeave());
        CHECK(m.View() == Banner::None);
    }

    // Three launch tries that are still here after 3 s each, then stand aside.
    {
        Machine m;
        m.OnPeerVote(1000, true, 3, 1, 9, 8);
        CHECK(m.OnLocalVote(1000, a3, 3, 1, 9, 8));
        CHECK(!m.ShouldRelease(1149));
        CHECK(m.ShouldRelease(1150));
        m.NoteRelease(1150);
        CHECK(m.retryCount == 1);
        CHECK(!m.ShouldRelease(1150));
        CHECK(!m.PollWatchdog(4149));
        CHECK(m.PollWatchdog(4150));
        CHECK(m.ShouldRelease(4150));
        m.NoteRelease(4150);
        CHECK(m.retryCount == 2);
        CHECK(m.PollWatchdog(7150));
        m.NoteRelease(7150);
        CHECK(m.retryCount == 3);
        CHECK(!m.PollWatchdog(10150));
        CHECK(m.failOpen);
        CHECK(!m.ShouldRelease(20000));
        CHECK(m.View() == Banner::None);
        CHECK(m.OnHideoutLeave());
        CHECK(!m.failOpen && m.retryCount == 0 && !m.local.active);
    }
}

// ---------------------------------------------------------------- own-release token
// The engine defers our release broadcast and hands a copy back through the hook a few ms later.
// hk_BroadcastEvent asks TakeOwnRelease first; only when that says no does it treat the delivery
// as a click (OnLocalVote). These tests drive the machine the way that hook does.
static void OwnReleaseTests()
{
    uint8_t a1[16], a2[16];
    Arg(a1, 1); Arg(a2, 2);

    // Once, then no more.
    {
        Machine m;
        m.ArmOwnRelease(5000, a1);
        CHECK(m.TakeOwnRelease(5003, a1));
        CHECK(!m.TakeOwnRelease(5004, a1));
        CHECK(!m.ownReleaseActive);
    }

    // A different arg0 is not ours and does not use the token up.
    {
        Machine m;
        m.ArmOwnRelease(5000, a1);
        CHECK(!m.TakeOwnRelease(5003, a2));
        CHECK(m.ownReleaseActive);
        CHECK(m.TakeOwnRelease(5005, a1));
    }

    // Expired after 1000 ms: refused and dropped. The edge itself is still in time.
    {
        Machine m;
        m.ArmOwnRelease(5000, a1);
        CHECK(m.TakeOwnRelease(6000, a1));
        m.ArmOwnRelease(5000, a1);
        CHECK(!m.TakeOwnRelease(6001, a1));
        CHECK(!m.ownReleaseActive);
        CHECK(!m.TakeOwnRelease(5500, a1));
    }

    // ClearOwnRelease and leaving the Hideout both drop an armed token.
    {
        Machine m;
        m.ArmOwnRelease(5000, a1);
        m.ClearOwnRelease();
        CHECK(!m.TakeOwnRelease(5001, a1));
        m.ArmOwnRelease(5000, a1);
        m.OnHideoutLeave();
        CHECK(!m.ownReleaseActive);
        CHECK(!m.TakeOwnRelease(5001, a1));
    }

    // The host's 2026-12-04 timeline (ms of the minute 17:09): board SAME, our click on card 0
    // at 47371, the partner's matching vote at 56460, release at 56464, the deferred copy back at
    // 56467. Before this that copy became a new vote and fired try 2 at 56633.
    {
        Machine m;
        m.SetBoardKeys(0xA4851CBC11F0F4A8ull, 0xA4851CBC11F0F4A8ull, 0);
        CHECK(m.OnLocalVote(47371, a1, 0, 0, 0xC71AF6B131B27D98ull, 0x0A56B95D6D737C57ull));
        CHECK(!m.ShouldRelease(47371));
        m.OnPeerVote(56460, true, 0, 0, 0xC71AF6B131B27D98ull, 0x0A56B95D6D737C57ull);
        CHECK(m.ShouldRelease(56464));
        m.NoteRelease(56464);                       // TickEncounterVote: in flight first
        m.ArmOwnRelease(56464, a1);                 // FireRelease: then the token, then Broadcast
        CHECK(m.inFlight && m.retryCount == 1);

        // the hook, at the copy's arrival: ours, so it goes to the game and OnLocalVote is skipped
        CHECK(m.TakeOwnRelease(56467, a1));
        CHECK(m.inFlight);
        CHECK(m.retryCount == 1);
        CHECK(!m.releaseArmed);
        CHECK(!m.ShouldRelease(56467 + 150));       // no try 2 at 56633
        CHECK(!m.ShouldRelease(59000));
        CHECK(!m.PollWatchdog(59463));              // the watchdog still owns the next try
        CHECK(m.View() == Banner::Matched);

        // a real second click with the same arg0 later is a click again, not our release
        CHECK(!m.TakeOwnRelease(56900, a1));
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

static int CountType(uint8_t type, bool reliable)
{
    int n = 0;
    for (const auto& m : fake::sent)
        if (m.data.size() >= 2 && m.data[0] == 'P' && m.data[1] == type && m.reliable == reliable) ++n;
    return n;
}

static void LinkTests()
{
    fakelobby::partner = 0;
    Tick();
    fake::Reset();

    Connect();
    CHECK(coop::link::GetState() == coop::link::State::Up);
    fake::sent.clear();

    coop::link::SendBoardKey(0x0123456789ABCDEFULL);
    CHECK(CountType(8, true) == 1);
    CHECK(CountType(8, false) == 0);
    {
        const auto& m = fake::sent.back();
        CHECK(m.data.size() == 10);
        uint64_t key = 0;
        std::memcpy(&key, m.data.data() + 2, 8);
        CHECK(key == 0x0123456789ABCDEFULL);
        CHECK(m.channel == net::steam::kChannelLink);
    }

    coop::link::SendEncVote(1, 6, 3, 0x111, 0x222);
    CHECK(CountType(9, true) == 1);
    {
        const auto& m = fake::sent.back();
        CHECK(m.data.size() == 27);
        CHECK(m.data[2] == 1);
        int32_t card = 0, depth = 0;
        uint64_t node = 0, sub = 0;
        std::memcpy(&card, m.data.data() + 3, 4);
        std::memcpy(&depth, m.data.data() + 7, 4);
        std::memcpy(&node, m.data.data() + 11, 8);
        std::memcpy(&sub, m.data.data() + 19, 8);
        CHECK(card == 6 && depth == 3 && node == 0x111 && sub == 0x222);
    }

    // Partner's board and vote arrive, then a partner change drops them.
    std::vector<uint8_t> board{ 'P', 8, 0, 0, 0, 0, 0, 0, 0, 0 };
    const uint64_t peerKey = 0xAABBCCDDEEFF0011ULL;
    std::memcpy(board.data() + 2, &peerKey, 8);
    fake::Deliver(kFriend, board);
    std::vector<uint8_t> vote{ 'P', 9, 1 };
    int32_t card = 6, depth = 3;
    uint64_t node = 0x10, sub = 0x20;
    vote.resize(27);
    vote[2] = 1;
    std::memcpy(vote.data() + 3, &card, 4);
    std::memcpy(vote.data() + 7, &depth, 4);
    std::memcpy(vote.data() + 11, &node, 8);
    std::memcpy(vote.data() + 19, &sub, 8);
    fake::Deliver(kFriend, vote);
    Tick();
    CHECK(coop::link::PeerBoardKey() == peerKey);
    uint8_t active = 0;
    int32_t gc = 0, gd = 0;
    uint64_t gn = 0, gs = 0;
    CHECK(coop::link::PeerEncVote(&active, &gc, &gd, &gn, &gs));
    CHECK(active == 1 && gc == 6 && gd == 3 && gn == 0x10 && gs == 0x20);
    vote[2] = coop::encvote::kVoteUp | coop::encvote::kVoteCompanion;
    fake::Deliver(kFriend, vote);
    Tick();
    CHECK(coop::link::PeerEncVote(&active, &gc, &gd, &gn, &gs) && active == 3);

    fake::sent.clear();
    fakelobby::partner = 0;
    Tick();
    CHECK(coop::link::PeerBoardKey() == 0);
    CHECK(!coop::link::PeerEncVote(&active, &gc, &gd, &gn, &gs));

    // The active local vote is sent again once the link is back.
    fakelobby::partner = kFriend;
    Tick();
    fake::Deliver(kFriend, Hello(1 | 2));
    Tick();
    CHECK(coop::link::GetState() == coop::link::State::Up);
    CHECK(CountType(9, true) == 1);
    CHECK(CountType(8, true) == 1);
    CHECK(fake::sent.back().reliable || CountType(9, true) == 1);

    // A clear is reliable, and it is not repeated after the next reconnect.
    fake::sent.clear();
    coop::link::SendEncVote(0, -1, -1, 0, 0);
    CHECK(CountType(9, true) == 1);
    CHECK(fake::sent.back().data[2] == 0);
    fake::sent.clear();
    fakelobby::partner = 0;
    Tick();
    fakelobby::partner = kFriend;
    Tick();
    fake::Deliver(kFriend, Hello(1 | 2));
    Tick();
    CHECK(CountType(9, true) == 0);
}

// card labels and who voted first.
static void LabelTests()
{
    using namespace coop::encvote;
    // Hashes seen in game logs: SID("lev"), and the ids of three voted cards.
    CHECK(Fnv("lev") == 0x127282191DCC5414ull);
    CHECK(Fnv("capitol-hill") == 0xC1B4574FE7B02E1Bull);
    CHECK(Fnv("brewery") == 0x5FB13418FCB27A5Dull);
    CHECK(Fnv("hardware") == 0xC3AC1A5D82CFFD39ull);

    char out[96];
    FormatCardLabel(out, sizeof(out), 2, Fnv("capitol-hill"), 1, Fnv("lev"));
    CHECK(std::strcmp(out, "HUNTED - Gas Station - with Lev") == 0);
    FormatCardLabel(out, sizeof(out), 2, Fnv("capitol-hill"), 1, Fnv("lev"), false, true);
    CHECK(std::strcmp(out, "HUNTED - Gas Station") == 0);
    FormatCardLabel(out, sizeof(out), 2, Fnv("capitol-hill"), 1, Fnv("lev"), true, true);
    CHECK(std::strcmp(out, "MYSTERY") == 0);
    FormatCardLabel(out, sizeof(out), 0, Fnv("brewery"), 0, 0);
    CHECK(std::strcmp(out, "ASSAULT - Brewery") == 0);
    // The live "?" photo was a real Capitol Hill record with a mystery skull.
    uint8_t record[0x80]{};
    const uint64_t skull = 0x4B169014E959CDB9ull;
    for (int i = 0; i < 6; ++i) {
        std::memset(record, 0, sizeof record);
        std::memcpy(record + 0x48 + i * 8, &skull, 8);
        record[0x78] = static_cast<uint8_t>(i);
        CHECK(!ConcealCard(record));  // stale slot after the active list
        ++record[0x78];
        CHECK(ConcealCard(record));
        FormatCardLabel(out, sizeof(out), 0, Fnv("capitol-hill"), 0, Fnv("dina"), ConcealCard(record));
        CHECK(std::strcmp(out, "MYSTERY") == 0);
    }
    std::memset(record, 0, sizeof record);
    record[0x78] = 7;
    CHECK(ConcealCard(record));
    record[0x78] = 1;
    CHECK(!ConcealCard(record));
    // The same pin tracks a camera pan without a page offset or still-frame gate.
    const auto wide = ProjectMark(548.f, 286.f, 1362.f, 1.34375f);
    const auto pan = ProjectMark(402.f, 345.f, 1362.f, 1.34375f);
    CHECK(wide.size > 0 && pan.size == wide.size);
    CHECK(std::fabs(wide.x - pan.x - 146.f * 1.34375f) < .01f);
    CHECK(std::fabs(pan.y - wide.y - 59.f) < .01f);
    CHECK(std::fabs(ProjectMark(548,286,1362,1).x - 548 - 1362*.038f) < .01f);
    CHECK(!ProjectMark(NAN,0,500,1).size && !ProjectMark(100,-1,500,1).size);
    CHECK(!ProjectMark(100,100,INFINITY,1).size && !ProjectMark(100,100,0,1).size);
    // A mystery card says nothing else, whatever its mode or buddy.
    FormatCardLabel(out, sizeof(out), 1, Fnv("mystery-a"), 3, Fnv("dina"));
    CHECK(std::strcmp(out, "MYSTERY") == 0);
    // Unknown map: card number; unknown mode: no mode word.
    FormatCardLabel(out, sizeof(out), 3, 0x1234, 2, 0);
    CHECK(std::strcmp(out, "HOLDOUT - Card #4") == 0);
    FormatCardLabel(out, sizeof(out), 0, 0, 9, 0x99);
    CHECK(std::strcmp(out, "Card #1") == 0);
    // the board's own names, and maps found in the solo log.
    CHECK(Fnv("motel") == 0x15009392F1601A0Aull);
    for (const uint64_t id : { 0x9F3CF99CC8DE6390ull, 0xB7F74ABF576ADC63ull, 0xE4673501293E5E42ull, Fnv("ski-restaurant"), Fnv("forest"), Fnv("overpass"),
             Fnv("train-station"), Fnv("infected-corridor"), Fnv("med-rooftop") }) CHECK(MapSlug(id));
    FormatCardLabel(out, sizeof(out), 4, 0xE4673501293E5E42ull, 1, 0);
    CHECK(std::strcmp(out, "HUNTED - Office 2F") == 0);
    CHECK(Fnv("bloater-king") == 0x39841A5893E6338Eull);
    FormatCardLabel(out, sizeof(out), 0, 0x3DEE6CB26FC774FFull, 0, 0);   // "shipyard" id from the log
    CHECK(std::strcmp(out, "ASSAULT - Shipping Yard") == 0);
    FormatCardLabel(out, sizeof(out), 13, Fnv("bloater-king"), 4, 0);
    CHECK(std::strcmp(out, "BOSS - Garage Bloater") == 0);
    char tag[64];
    FormatVoteTag(tag, sizeof(tag), "ASSAULT - Shipping Yard", false);
    CHECK(std::strcmp(tag, "ASSAULT - Shipping Yard 1/2") == 0);
    FormatVoteTag(tag, sizeof(tag), "MYSTERY", true);
    CHECK(std::strcmp(tag, "MYSTERY 2/2") == 0);
    // Small buffer is truncated, not overrun.
    char tiny[8];
    FormatCardLabel(tiny, sizeof(tiny), 2, Fnv("capitol-hill"), 1, Fnv("lev"));
    CHECK(std::strlen(tiny) == 7);

    uint8_t a1[16] = { 1 };
    {
        Machine m;
        CHECK(m.first == 0);
        m.OnLocalVote(1000, a1, 4, 2, 0x10, 0x20);
        CHECK(m.first == 1);
        m.OnPeerVote(1100, true, 4, 2, 0x10, 0x20);
        CHECK(m.first == 1);
        m.OnHideoutLeave();
        CHECK(m.first == 1);          // partner's vote still up
        m.OnPeerVote(1200, false, -1, -1, 0, 0);
        CHECK(m.first == 0);
    }
    {
        Machine m;
        m.OnPeerVote(1000, true, 2, 2, 0x10, 0x20);
        CHECK(m.first == 2);
        m.OnLocalVote(1100, a1, 2, 2, 0x10, 0x20);
        CHECK(m.first == 2);
    }
}

// The companion on a card is per player. What the partner said about its own card holds for the encounter that starts with it.
static void CompanionTests()
{
    uint8_t a1[16] = { 1 }, a2[16] = { 2 };
    Machine m;
    m.OnPeerVote(1000, true, 3, 2, 0x10, 0x20, true);            // first another card, one with a companion
    m.OnPeerVote(1100, true, 1, 2, 0x10, 0x20, false);
    m.OnLocalVote(1200, a1, 1, 2, 0x10, 0x20);
    m.NoteRelease(1400);
    CHECK(!m.partnerCompanion);
    m.OnHideoutLeave();
    m.OnPeerVote(1500, false, -1, -1, 0, 0);
    m.OnPeerVote(8900, true, 2, 3, 0x10, 0x20, false);
    m.OnPeerVote(9000, true, 2, 3, 0x10, 0x20, true);            // the last word counts, also for the same card
    CHECK(!m.partnerCompanion);                                  // a vote alone starts nothing
    m.OnLocalVote(9100, a2, 2, 3, 0x10, 0x20);
    m.NoteRelease(9300);
    CHECK(m.partnerCompanion);
    m.OnHideoutLeave();
    m.OnPeerVote(9400, false, -1, -1, 0, 0);
    CHECK(m.partnerCompanion);                                   // the level asks long after both ballots are cleared
}

// which board card gets which colored check.
static void MarkTests()
{
    using coop::encvote::CardMark;
    using coop::encvote::Mark;
    uint8_t a1[16] = { 1 };
    {
        Machine m;
        CHECK(CardMark(m, 2, true) == Mark::None);               // no vote, no mark
        m.OnLocalVote(1000, a1, 2, 0, 0x10, 0x20);
        CHECK(CardMark(m, 2, true) == Mark::Host);               // host's own vote: gold
        CHECK(CardMark(m, 2, false) == Mark::Client);            // client's own vote: blue
        CHECK(CardMark(m, 3, true) == Mark::None);
        m.OnPeerVote(1100, true, 3, 0, 0x10, 0x20);
        CHECK(CardMark(m, 3, true) == Mark::Client);             // the partner of a host is the client
        CHECK(CardMark(m, 3, false) == Mark::Host);
        m.OnPeerVote(1200, true, 2, 0, 0x10, 0x20);
        CHECK(CardMark(m, 2, true) == Mark::Both);
        CHECK(CardMark(m, 3, true) == Mark::None);
        CHECK(CardMark(m, -1, true) == Mark::None);
    }
    {
        // Different boards: the same index can be another card on the partner's PC, so no marks.
        Machine m;
        m.SetBoardKeys(0xAAAA, 0xBBBB, 1000);
        m.OnLocalVote(1000, a1, 1, 0, 0x10, 0x20);
        CHECK(m.View() == Banner::BoardDiverged);
        CHECK(CardMark(m, 1, true) == Mark::None);
    }
}

// selecting the partner's card votes for it (host's Marlene picked card 3, burned on the client)
static void FollowTests()
{
    using coop::encvote::FollowsPeerPick;
    uint8_t a3[16], a4[16];
    Arg(a3, 3); Arg(a4, 4);
    Machine m;
    CHECK(!FollowsPeerPick(m, 3, true));                         // no partner vote
    m.OnPeerVote(1000, true, 3, 2, 0x10, 0x20);
    CHECK(FollowsPeerPick(m, 3, true));
    CHECK(!FollowsPeerPick(m, 3, false));                        // no press
    CHECK(!FollowsPeerPick(m, 4, true));                         // focus on another card
    m.OnLocalVote(1100, a4, 4, 2, 0x10, 0x20);                   // our own vote elsewhere can still change
    CHECK(FollowsPeerPick(m, 3, true));
    m.OnLocalVote(1200, a3, 3, 2, 0x10, 0x20);
    CHECK(m.View() == Banner::Matched);
    CHECK(!FollowsPeerPick(m, 3, true));                         // already on it
}

// the Hideout wait line
// The partner's pick at the top of the screen while their character isn't in our Hideout.
static void AwayVoteTests()
{
    using namespace coop::encvote;
    Machine m;
    CHECK(!ShowAwayVote(m, false));                          // no vote yet
    m.SetBoardKeys(5, 5, 1);
    m.OnPeerVote(10, true, 3, 0, 7, 8);
    CHECK(ShowAwayVote(m, false) && !ShowAwayVote(m, true)); // their character here carries the tag instead
    uint8_t arg[16];
    Arg(arg, 1);
    CHECK(m.OnLocalVote(20, arg, 2, 0, 7, 8));               // we picked another card: theirs stays up
    CHECK(ShowAwayVote(m, false));
    Arg(arg, 2);
    CHECK(m.OnLocalVote(30, arg, 3, 0, 7, 8) && m.Matched());
    CHECK(ShowAwayVote(m, false));                           // both on it, until the launch
    m.SetBoardKeys(5, 6, 40);
    CHECK(!ShowAwayVote(m, false));                          // the boards-differ warning has the line
    m.SetBoardKeys(5, 5, 50);
    m.failOpen = true;
    CHECK(!ShowAwayVote(m, false));
    m.failOpen = false;
    m.OnPeerVote(60, false, -1, -1, 0, 0);
    CHECK(!ShowAwayVote(m, false));                          // taken back; our own pick alone shows nothing
    char line[160];
    FormatAwayVote(line, sizeof(line), "HUNTED - Supermarket", false);
    CHECK(std::strcmp(line, "Partner picked HUNTED - Supermarket") == 0);
    FormatAwayVote(line, sizeof(line), "HUNTED - Supermarket", true);
    CHECK(std::strcmp(line, "You both picked HUNTED - Supermarket") == 0);
    char tiny[8];
    FormatAwayVote(tiny, sizeof(tiny), "MYSTERY", false);
    CHECK(std::strlen(tiny) == 7);
}

static void HideoutWaitTests()
{
    using coop::encvote::HideoutWait;
    using coop::encvote::kHideoutWaitShowMs;
    {   // partner still on its results: shown only after the grace, gone once its BOARD arrives
        coop::encvote::HideoutWaitWatch w;
        CHECK(!w.Update(1000, true, true, 0));
        CHECK(w.shown == HideoutWait::None);
        CHECK(!w.Update(1000 + kHideoutWaitShowMs - 1, true, true, 0));
        CHECK(w.Update(1000 + kHideoutWaitShowMs, true, true, 0));
        CHECK(w.shown == HideoutWait::OnTheWay);
        CHECK(w.Update(9000, true, true, 0xABC));
        CHECK(w.shown == HideoutWait::None);
    }
    {   // his vote got lost and he is in the encounter: 5 s of the run check, then his card counts as his vote
        coop::encvote::StartedWatch w;
        CHECK(!w.Update(1000, true, 3, 1, 2, 2, 4, 5));
        CHECK(!w.Update(5999, true, 3, 1, 2, 2, 4, 5) && w.Update(6000, true, 3, 1, 2, 2, 4, 5));
        CHECK(!w.Update(6100, false, 3, 1, 2, 2, 4, 5) && !w.Update(6200, true, 3, 1, 2, 2, 4, 5));   // not fresh: from the start again
        for (int i = 0; i < 6; ++i) {
            coop::encvote::StartedWatch x;                  // on his results (depth up / old card), in the Hideout, no run, no card, we are away
            const auto up = [&](uint64_t t) { return i == 0 ? x.Update(t, true, 3, 1, 2, 3, 4, 5) : i == 1 ? x.Update(t, true, 3, 1, 2, 2, 4, 4)
                : i == 2 ? x.Update(t, true, 3, 3, 2, 2, 4, 5) : i == 3 ? x.Update(t, true, 3, 0, 2, 2, 4, 5) : i == 4 ? x.Update(t, true, 3, 1, 2, 2, 4, -1) : x.Update(t, true, 1, 1, 2, 2, 4, 5); };
            CHECK(!up(1000) && !up(20000));
        }
        coop::encvote::StartedWatch first;                  // the first encounter: both cards may read the same
        CHECK(!first.Update(1, true, 3, 1, 0, 0, 0, 0) && first.Update(5001, true, 3, 1, 0, 0, 0, 0));
    }
    {   // the reward box is still closed: one pick a round is held
        coop::encvote::BoxWarn b;
        CHECK(b.Hold(1000, 2, false) == 0);
        CHECK(b.Hold(1000, 2, true) == 1 && b.Hold(1050, 2, true) == 2);   // the same press comes in twice
        CHECK(b.Hold(1549, 2, true) == 2 && b.Hold(2049, 2, true) == 0 && b.Hold(9000, 2, true) == 0);
        CHECK(b.Hold(9100, 3, true) == 1 && b.Hold(9200, 3, false) == 0);
    }
    {   // both launch: the partner's board key drops for less than the grace -> never shown
        coop::encvote::HideoutWaitWatch w;
        CHECK(!w.Update(5000, true, true, 0));
        CHECK(!w.Update(5900, true, true, 0));
        CHECK(!w.Update(6000, false, true, 0));       // we left the Hideout too
        CHECK(!w.Update(6000 + kHideoutWaitShowMs, true, true, 0));   // timer restarted on our return
        CHECK(w.shown == HideoutWait::None);
    }
    {   // partner back in the menu: left-run line; on-the-way switches to it at once
        coop::encvote::HideoutWaitWatch w;
        w.Update(0, true, true, 0);
        CHECK(w.Update(kHideoutWaitShowMs, true, true, 0) && w.shown == HideoutWait::OnTheWay);
        CHECK(w.Update(kHideoutWaitShowMs + 16, true, false, 0) && w.shown == HideoutWait::LeftRun);
        CHECK(w.Update(kHideoutWaitShowMs + 32, false, false, 0) && w.shown == HideoutWait::None);   // partner gone from the lobby
    }
    {   // a board key from a partner in the lobby still counts as left the run
        coop::encvote::HideoutWaitWatch w;
        w.Update(0, true, false, 0x55);
        w.Update(kHideoutWaitShowMs, true, false, 0x55);
        CHECK(w.shown == HideoutWait::LeftRun);
    }
    char buf[128];
    coop::encvote::FormatHideoutWait(buf, sizeof(buf), HideoutWait::OnTheWay, "Ana");
    CHECK(std::strcmp(buf, "Waiting for Ana - still on the encounter results or loading the Hideout") == 0);
    coop::encvote::FormatHideoutWait(buf, sizeof(buf), HideoutWait::LeftRun, "Ana");
    CHECK(std::strcmp(buf, "Ana has left the run - quit to the menu to play on together") == 0);
    coop::encvote::FormatHideoutWait(buf, sizeof(buf), HideoutWait::None, "Ana");
    CHECK(buf[0] == 0);
}

static void BoardGenerationTests()
{
    using namespace coop::encvote;
    // Replay both captured START seeds through the real packet codec.
    // The logs show first-run status, not the other 15 bits. Exercise both extremes.
    for (uint32_t seed : {0x45B4AD32u, 0xBA8228FDu}) {
        for (uint32_t flags : {0u, 0xfffeu, 1u, 0xffffu}) {
            fakelobby::partner = 0;
            Tick();
            fake::Reset();
            fakelobby::host = true;
            Connect();
            CHECK(coop::link::Start(seed, 2, kBoardValid | flags));
            const auto packet = fake::sent.back().data;
            fakelobby::partner = 0;
            Tick();
            fake::Reset();
            fakelobby::host = false;
            Connect();
            fake::Deliver(kFriend, packet);
            Tick();
            uint32_t gotSeed = 0, gotRules = 0;
            uint8_t diff = 0;
            CHECK(coop::link::TakeStart(nullptr, &gotSeed, &diff, &gotRules));
            CHECK(gotSeed == seed && diff == 2 && gotRules == (kBoardValid | flags));
            for (unsigned i = 0; i < 16; ++i) {
                const bool host = (flags & (1u << i)) != 0;
                CHECK(bool(BoardStat(gotRules | kGenerating, kBoardStats[i], !host)) == host);
                CHECK(bool(BoardStat(0, kBoardStats[i], !host)) != host);
            }
        }
    }
    fakelobby::host = true;
    // paired run 45B4AD32. First-run host, returning guest.
    const auto active = kBoardValid | kGenerating;
    CHECK(BoardStat(active, 0x156C6E6645F702D4ull, 1) == 0);
    CHECK(BoardStat(active | 1u, kBoardStats[0], 0) == 1);
    CHECK(BoardStat(active, 0x1234, 7) == 7);
    // the cards are dealt for the host's character, only on a guest in a deal, only for a real character
    for (int host = 0; host < 12; ++host)
        for (int ours = 0; ours < 12; ++ours) {
            CHECK(DealCharacter(active, host, ours) == host);
            CHECK(DealCharacter(0, host, ours) == ours && DealCharacter(kBoardValid, host, ours) == ours);
        }
    CHECK(DealCharacter(active, -1, 11) == 11 && DealCharacter(active, 12, 11) == 11);
    CHECK(BoardSeeded(0xDADE95C51DF64389ull));
    CHECK(!BoardSeeded(0xE7DE238ABBC10DEEull));
    for (unsigned i = 0; i < 16; ++i) {
        const auto key = kBoardStats[i];
        CHECK(BoardStat(0, key, 42) == 42);
        CHECK(BoardStat(kBoardValid, key, 42) == 42);
        CHECK(BoardStat(active, key, 42) == 0);
        CHECK(BoardStat(active | (1u << i), key, 42) == 42);
        CHECK(BoardStat(active | (1u << i), key, 0) == 1);
        CHECK(BoardStat(active | (1u << ((i+1)%16)), key, 1) == 0);
    }
}

// the game's table of random numbers, built the way exe+1046370 writes it
static void CategoryTests()
{
    using namespace coop::encvote;
    std::vector<uint8_t> manager(0x7400), table(65 * 0x150);
    const auto put = [](std::vector<uint8_t>& v, size_t at, auto x) { std::memcpy(&v[at], &x, sizeof x); };
    const auto base = reinterpret_cast<uintptr_t>(manager.data()), tab = reinterpret_cast<uintptr_t>(table.data());
    const auto count = [&](uint64_t n) { put(manager, 0x7300, n); };
    for (uint32_t i = 0; i < 65; ++i) {
        put(table, i * 0x150, uint64_t{ 0x1000 } + i);
        for (size_t o = 8; o < 0x150; o += 4) put(table, i * 0x150 + o, 0xBAD00000u | static_cast<uint32_t>(o));   // everything else in an entry
        put(table, i * 0x150 + 0x24, 0x500u + i);
        put(table, i * 0x150 + 0x38, 3 * i);
    }
    put(manager, 0x72F0, uint64_t{ tab });
    count(48);
    int reads = 0, failAt = -1;
    const auto mem = [&](uintptr_t a, void* out, size_t n) {
        if (reads++ == failAt) return false;
        CHECK((a >= base && a + n <= base + manager.size()) || (a >= tab && a + n <= tab + table.size()));
        std::memcpy(out, reinterpret_cast<const void*>(a), n);
        return true;
    };
    uint32_t seed = 1, draws = 2;
    const auto find = [&](uint64_t id) { reads = 0; return FindCategory(base, id, mem, seed, draws); };
    for (uint32_t i = 0; i < 48; ++i) CHECK(find(0x1000 + i) && seed == 0x500 + i && draws == 3 * i);
    seed = 1, draws = 2;
    CHECK(!find(0x1000 + 48) && !find(7) && seed == 1 && draws == 2);        // not in it: nothing is written
    count(0);
    CHECK(!find(0x1000));
    count(64);
    CHECK(find(0x1000 + 63));
    count(65);                                                               // not the table we know
    CHECK(!find(0x1000));
    count(48);
    for (failAt = 0; failAt < 4; ++failAt) CHECK(!find(0x1000 + 5));         // memory that can't be read
    failAt = -1;
    put(manager, 0x72F0, uint64_t{ 0 });
    CHECK(!find(0x1000));
}

// A run as the game plays it: the load sets the seed, about 10 s later the deal sets it again, draws once per card and its map
// picker asks for the character. Only that one question gets the host's answer.
static void DealAskTests()
{
    using namespace coop::encvote;
    constexpr uint32_t rules = kBoardValid | kGenerating, game = 7, other = 9;
    DealAsk ask;
    uint32_t draws = 0, reads = 0;
    const auto cards = [&] { ++reads; return draws; };
    const auto seed = [&](uint32_t r, uint32_t tid) { ask.Seeded(r, tid); draws = 0; };
    const auto asks = [&](uint32_t tid) { return ask.IsPicker(tid, cards); };

    CHECK(kCardDraws == 0xEBBB693101E1C134ull);      // the game's number (deal script 4EE961A5E5026D4A): one digit off and Bill's boards differ again
    draws = 14;                                      // the last run's deal is still in the table, no seed set yet
    CHECK(!asks(game) && !reads);
    seed(0, game);                                   // a run of our own, or the host's: never, and the table isn't read
    draws = 14;
    CHECK(!asks(game) && !reads);
    for (int run = 0; run < 3; ++run) {
        draws = 14;                                  // still the run before
        seed(rules, game);                           // the run loads
        for (int i = 0; i < 100; ++i) CHECK(!asks(game));   // our own "is this character borrowed?" and the game's other scripts
        seed(rules, game);                           // the deal
        CHECK(!asks(game));
        for (int card = 0; card < 14; ++card) ++draws;
        CHECK(!asks(other));                         // another thread in that moment
        CHECK(asks(game));                           // the picker
        for (int i = 0; i < 10; ++i) CHECK(!asks(game));    // companions, upgrade manuals
        ask.Done();
        CHECK(!asks(game));
    }
    seed(rules, other);                              // loaded on one thread, dealt on another
    seed(rules, game);
    draws = 1;
    CHECK(!asks(other) && asks(game));
    seed(rules, game);                               // the deal is over and nobody asked
    draws = 14;
    ask.Done();
    CHECK(!asks(game));
    seed(rules, game);                               // the next run is not the host's any more
    seed(0, game);
    draws = 14;
    CHECK(!asks(game));
}

int main()
{
    CategoryTests();
    DealAskTests();
    BoardGenerationTests();
    HideoutWaitTests();
    AwayVoteTests();
    LabelTests();
    MarkTests();
    CompanionTests();
    FollowTests();
    ChangedVoteTests();
    MachineTests();
    OwnReleaseTests();
    LinkTests();
    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
