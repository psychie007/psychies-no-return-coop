// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
// What a partner with a changed build can send, against the real receive code: who is heard at all (net-steam.cpp and
// net-transport.cpp with a fake Steam), and the checks every packet's numbers, names and animation lists go through.
#include "net/online/net-transport.cpp"
#include "net/online/net-steam.cpp"
#include "net/anim/anim-codec.cpp"
#include "coop/backpack-logic.hpp"
#include "coop/combat-pose-logic.hpp"
#include "coop/lootlist.hpp"
#include "coop/setupflow.hpp"
#include <limits>

uint64_t g_base = 0;
namespace to1log { void Printf(const char*, ...) {} void HideName(const char*, const char*) {} }
namespace animcodec {                                                         // the clip dictionary (anim-tx.cpp, anim-rx.cpp) is not needed here
    uint8_t g_txEpoch = 0;
    void TxPendBegin() {}
    void PutRef(BitW&, uint64_t) {}
    void RxDictEpoch(int, uint8_t) {}
    bool GetRef(int, BitR&, uint64_t&) { return false; }
}
static uint64_t g_partner = 0;
namespace coop::lobby { uint64_t PartnerId() { return g_partner; } bool InLobby() { return g_partner != 0; } }

static int g_pass = 0, g_fail = 0;
#define CHECK(x) do { if (x) ++g_pass; else { ++g_fail; printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

// ---------------------------------------------------------------- fake Steam: a queue of messages
struct Msg { const void* data; int size; int pad; uint64_t from; };          // SteamNetworkingMessage_t: data, size, identity at +0x10
static std::vector<Msg*> g_inbox;
static uint64_t g_accepted = 0;
static int FakeRecv(void*, int, void** out, int)
{
    if (g_inbox.empty()) return 0;
    *out = g_inbox.front(); g_inbox.erase(g_inbox.begin());
    return 1;
}
static void Deliver(uint64_t from, const char* text) { g_inbox.push_back(new Msg{ text, static_cast<int>(strlen(text)), 0, from }); }
template <typename From> static int Take(int (*recv)(void*, int, From*), char* buf) { From from{}; memset(buf, 0, 64); return recv(buf, 63, &from); }

static void TestWhoIsHeard()
{
    using namespace net::steam;
    static int msgs;
    g.ok = true; g.msgs = &msgs;
    g.RecvOnChannel = FakeRecv;
    g.IdentGet = [](const void* p) { return *static_cast<const uint64_t*>(p); };
    g.MsgRelease = [](void* p) { delete static_cast<Msg*>(p); };
    g.AcceptSession = [](void*, const void* p) { g_accepted = *static_cast<const uint64_t*>(p); return true; };

    g.GetFriendPersonaName = [](void*, uint64_t) { return "a\nb <x>"; };       // chosen by the friend, drawn on our screen
    CHECK(!strcmp(FriendName(7), "a b (x)"));

    SessionRequestCallback cb;
    auto asks = [&cb](uint64_t id) { g_accepted = 0; cb.Run(&id); return g_accepted == id; };
    g_partner = 0;  CHECK(!asks(7)); CHECK(!asks(42));
    g_partner = 42; CHECK(asks(42)); CHECK(!asks(7)); CHECK(!asks(43));

    net::transport::g_steamOn = true;
    char buf[64];
    Deliver(7, "friend"); Deliver(42, ""); Deliver(43, "stranger"); Deliver(42, "partner");
    CHECK(Take(net::transport::Recv, buf) == 7 && !memcmp(buf, "partner", sizeof "partner" - 1));   // the empty and foreign ones do not end the frame's read
    CHECK(Take(net::transport::Recv, buf) <= 0);
    g_partner = 0;                                                            // the lobby is gone: only the peer of this session
    Deliver(43, "stranger"); Deliver(42, "bye");
    CHECK(Take(net::transport::Recv, buf) == 3 && !memcmp(buf, "bye", sizeof "bye" - 1));
    g_partner = 50;                                                           // a new partner: the old one is out
    Deliver(42, "old"); Deliver(50, "new");
    CHECK(Take(net::transport::Recv, buf) == 3 && !memcmp(buf, "new", sizeof "new" - 1));
    for (int i = 0; i < 5000; ++i) Deliver(43, "flood");
    CHECK(Take(net::transport::Recv, buf) <= 0 && g_inbox.size() == 4000);    // one call reads a bounded number
    for (Msg* m : g_inbox) delete m;
    g_inbox.clear();
}

// ---------------------------------------------------------------- animation lists
static uint32_t F(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static uint32_t Op(uint32_t op, uint32_t size) { return size << 16 | op; }

static void TestAnimLists()
{
    const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
    // header with 3 pose slots, two clips, a blend and a feather into slot 0, terminator
    auto list = [](uint32_t blendMode, float blendW, uint32_t featherMode, float featherW, float phase) {
        return std::vector<uint32_t>{ Op(OP_HEADER, 2), 3,
            Op(OP_CLIP, 7), 0, 1, 0, 1, F(phase), 9,      Op(OP_CLIP, 7), 0, 2, 0, 2, F(12.0f), 9,
            Op(OP_BLEND, 6), 1, 2, 0, blendMode, F(blendW),
            Op(OP_FEATHER, 12), 0, 1, 0, featherMode, F(featherW), 0, 0, 0, 0, 0, 0,   Op(OP_TERM, 2), 0 };
    };
    auto ok = [&](uint32_t bm, float bw, uint32_t fm, float fw, float ph) {
        auto v = list(bm, bw, fm, fw, ph);
        return AnimListValid(v.data(), static_cast<uint32_t>(v.size()));
    };
    for (uint32_t mode = 0; mode < 64; ++mode) CHECK(ok(mode, 0.5f, mode, 1.0f, 30.0f));
    CHECK(ok(1, 0.0f, 2, -1.0f, 0.0f)); CHECK(ok(1, 1.5f, 6, 2.0f, 40000.0f));
    for (uint32_t mode : { 64u, 0x3FFFu, 0xFFFFu, 0x10001u, 0xFFFFFFFFu }) { CHECK(!ok(mode, 0.5f, 1, 0.5f, 1.0f)); CHECK(!ok(1, 0.5f, mode, 0.5f, 1.0f)); }
    for (float bad : { nan, inf, -inf, 1.0e30f }) { CHECK(!ok(1, bad, 1, 0.5f, 1.0f)); CHECK(!ok(1, 0.5f, 1, bad, 1.0f)); CHECK(!ok(1, 0.5f, 1, 0.5f, bad)); }

    auto pack = [](uint32_t mode, float w, float phase) {
        using namespace coop::backpack;
        const uint32_t v[] = { Op(kBpOpHeader, 2), 2, Op(kBpOpClip, 7), 0, 1, 1, 0, F(phase), 9, Op(kBpOpBlend, 6), 0, 1, 0, mode, F(w), Op(kBpOpTerm, 2), 0 };
        return BackpackListShapeOk(v, static_cast<int>(std::size(v)));
    };
    CHECK(pack(1, 0.5f, 10.0f)); CHECK(pack(63, 1.0f, 0.0f));
    CHECK(!pack(64, 0.5f, 10.0f)); CHECK(!pack(0xFFFF, 0.5f, 10.0f));
    for (float bad : { nan, inf, 1.0e30f }) { CHECK(!pack(1, bad, 10.0f)); CHECK(!pack(1, 0.5f, bad)); }
}

// ---------------------------------------------------------------- numbers, names, places
static void TestNumbersAndNames()
{
    const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
    PlayerNetState good{}, st;
    uint8_t* raw = reinterpret_cast<uint8_t*>(&good);
    for (size_t i = 0; i < sizeof good; ++i) raw[i] = static_cast<uint8_t>(i * 7);
    auto fill = [](PlayerNetState& s, float v) {
        for (size_t at : { offsetof(PlayerNetState, posX), offsetof(PlayerNetState, health) })
            for (int i = 0, n = at ? 8 : 7; i < n; ++i) memcpy(reinterpret_cast<uint8_t*>(&s) + at + 4 * i, &v, 4);
    };
    for (float v : { 0.0f, -1234.5f, 99999.0f }) { fill(good, v); st = good; CleanNetState(st); CHECK(!memcmp(&st, &good, sizeof st)); }
    for (float v : { nan, inf, -inf, 1.0e30f }) {
        fill(good, v); st = good; CleanNetState(st);
        fill(good, 0.0f); CHECK(!memcmp(&st, &good, sizeof st));              // places and turns are 0 now and nothing else changed
    }
    static_assert(offsetof(PlayerNetState, animSpine) == offsetof(PlayerNetState, health) + 32);
    for (float v : { 0.0f, 99999.0f, -99999.0f }) CHECK(SaneNumber(v));
    for (float v : { nan, inf, -inf, 1.0e6f, -1.0e30f }) CHECK(!SaneNumber(v));

    auto clean = [](std::string s, size_t cap = kNetNameLen) { s.resize(cap, 'x'); CleanNetText(s.data(), cap); return std::string(s.c_str()); };
    using namespace std::string_literals;
    CHECK(clean("Psych 47 %s%n|x|\0"s) == "Psych 47 %s%n|x|");
    CHECK(clean("\xD0\x98\xD0\xBC\xD1\x8F \xE5\x90\x8D \xF0\x9F\x98\x80\0"s) == "\xD0\x98\xD0\xBC\xD1\x8F \xE5\x90\x8D \xF0\x9F\x98\x80");
    CHECK(clean("a\nb\x1B" "c\x7F" "d\0"s) == "a b c d");
    CHECK(clean("<color=red>x</color>\0"s) == "(color=red)x(/color)");
    CHECK(clean("cut \xE5\x90\0"s) == "cut "); CHECK(clean("\xFF\xC0\x80z\0"s) == "???z");
    CHECK(clean("").size() == kNetNameLen - 1);                               // never ended by the sender
    std::string cyr; for (int i = 0; i < 12; ++i) cyr += "\xD0\x98";          // 24 bytes: the last letter does not fit whole
    CHECK(clean(cyr) == cyr.substr(0, 22));

    const float unit[4] = { 0, 0, 0, 1 }, zero[4] = {}, at[3] = { 10, 2, -300 }, far_[3] = { 1.0e30f, 0, 0 }, bad[3] = { 0, nan, 0 };
    CHECK(coop::CombatPoseHasValidTransform(at, unit)); CHECK(!coop::CombatPoseHasValidTransform(at, zero));
    CHECK(!coop::CombatPoseHasValidTransform(far_, unit)); CHECK(!coop::CombatPoseHasValidTransform(bad, unit));
    CHECK(coop::backpack::WorkbenchPoseOk(at, unit)); CHECK(!coop::backpack::WorkbenchPoseOk(far_, unit));
    CoopBackpackEvent bp{}; bp.active = 1; bp.rot[3] = 1.0f; bp.pos[1] = 5.0f;
    CHECK(coop::backpack::BackpackPacketOk(sizeof bp, bp)); bp.pos[1] = 1.0e30f; CHECK(!coop::backpack::BackpackPacketOk(sizeof bp, bp));

    using namespace coop::setupflow;
    uint64_t node = 0, sub = 0;
    CHECK(ResolveHideoutOverride(true, kHideoutHubNode, kHideoutSubEllie, &node, &sub) && node == kHideoutHubNode && sub == kHideoutSubEllie);
    CHECK(ResolveHideoutOverride(true, kHideoutHubNode, kHideoutSubAbby, &node, &sub) && sub == kHideoutSubAbby);
    CHECK(!ResolveHideoutOverride(true, 0x1234, kHideoutSubAbby, &node, &sub));       // any other task of the game
    CHECK(!ResolveHideoutOverride(true, kHideoutHubNode, 0x1234, &node, &sub));

    coop::lootlist::TakenKeys taken; coop::lootlist::PendingAmounts amounts;
    for (uint32_t k = 1; k <= 100000; ++k) { taken.Mark(k, 0.0f); amounts.Note(k, 5); }
    CHECK(taken.until.size() == coop::lootlist::kMaxKeys && amounts.counts.size() == coop::lootlist::kMaxKeys);
    CHECK(taken.Contains(1) && amounts.Consume(1, 9) == 5);
}

int wmain()   // script.hpp has a menu stack named main
{
    TestWhoIsHeard();
    TestAnimLists();
    TestNumbersAndNames();
    printf("test_untrusted: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
