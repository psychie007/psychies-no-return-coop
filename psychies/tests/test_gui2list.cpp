// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
// Offline tests for the gui2 child-list splice. MoveAfter resolves widgets and then calls
// MoveAfterNodes; these tests call that same function. No game, no Steam.
// Build and run: psychies\tests\run-tests.bat
#define PNR_SAFE_MEM_IMPL            // MoveAfterNodes reads / writes through SafeRW
#include "coop/gui2raw.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

static int g_pass = 0, g_fail = 0;
#define CHECK(cond) do { if (cond) ++g_pass; else { ++g_fail; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } } while (0)

// Process-tree node. Offsets match the engine links MoveAfterNodes reads and writes.
struct Node {
    uint64_t unused0;
    uint64_t widget;
    uint8_t gap[0x14];
    uint32_t depth;
    uint64_t parent;
    uint64_t first;
    uint64_t next;
    uint64_t prev;
};
static_assert(offsetof(Node, widget) == 0x08, "widget");
static_assert(offsetof(Node, depth) == 0x24, "depth");
static_assert(offsetof(Node, parent) == 0x28, "parent");
static_assert(offsetof(Node, first) == 0x30, "first");
static_assert(offsetof(Node, next) == 0x38, "next");
static_assert(offsetof(Node, prev) == 0x40, "prev");
static_assert(sizeof(Node) == 0x48, "node size");

constexpr uint32_t kChildDepth = 0x00AB0024;
constexpr uint32_t kBoxDepth = 0x0102;
constexpr uint64_t kChildFirst = 0x5555;

static uintptr_t Addr(Node& n) { return reinterpret_cast<uintptr_t>(&n); }
static uintptr_t Load(uintptr_t at) { return *reinterpret_cast<const uintptr_t*>(at); }
static uint32_t Load32(uintptr_t at) { return *reinterpret_cast<const uint32_t*>(at); }

static void Fill(Node& n, uint32_t depth)
{
    std::memset(&n, 0xA5, sizeof n);
    n.widget = 0;
    n.depth = depth;
    n.parent = 0;
    n.first = 0;
    n.next = 0;
    n.prev = 0;
}

static void Link(Node& box, Node** kids, int count)
{
    box.first = count ? Addr(*kids[0]) : 0;
    for (int i = 0; i < count; ++i) {
        kids[i]->parent = Addr(box);
        kids[i]->next = (i + 1 < count) ? Addr(*kids[i + 1]) : 0;
        kids[i]->prev = (i > 0) ? Addr(*kids[i - 1]) : 0;
    }
}

static bool Canaries(Node& n)
{
    const uint8_t* b = reinterpret_cast<const uint8_t*>(&n);
    for (int off = 0; off < 8; ++off) if (b[off] != 0xA5) return false;
    for (int off = 0x10; off < 0x24; ++off) if (b[off] != 0xA5) return false;
    return true;
}

// Forward next and backward prev are the same sequence, with no cycle and no outside pointer.
static bool SameList(Node& box, Node** expect, const char* const* names, int count, const char* what)
{
    uintptr_t cur = Load(Addr(box) + 0x30);
    for (int i = 0; i < count; ++i) {
        const uintptr_t want = Addr(*expect[i]);
        if (cur != want) {
            std::printf("FAIL %s: forward[%d] wanted %s\n", what, i, names[i]);
            return false;
        }
        const uintptr_t wantPrev = (i == 0) ? 0 : Addr(*expect[i - 1]);
        const uintptr_t wantNext = (i + 1 == count) ? 0 : Addr(*expect[i + 1]);
        if (Load(cur + 0x38) != wantNext || Load(cur + 0x40) != wantPrev) {
            std::printf("FAIL %s: links of %s\n", what, names[i]);
            return false;
        }
        if (Load(cur + 0x28) != Addr(box) || Load32(cur + 0x24) != kChildDepth) {
            std::printf("FAIL %s: parent or depth of %s\n", what, names[i]);
            return false;
        }
        if (Load(cur + 0x08) != expect[i]->widget || Load(cur + 0x30) != kChildFirst || !Canaries(*expect[i])) {
            std::printf("FAIL %s: untouched fields of %s\n", what, names[i]);
            return false;
        }
        cur = Load(cur + 0x38);
    }
    if (cur != 0) {
        std::printf("FAIL %s: next chain continues\n", what);
        return false;
    }
    cur = Addr(*expect[count - 1]);
    for (int i = count - 1; i >= 0; --i) {
        if (cur != Addr(*expect[i])) {
            std::printf("FAIL %s: backward[%d] wanted %s\n", what, i, names[i]);
            return false;
        }
        cur = Load(cur + 0x40);
    }
    if (cur != 0) {
        std::printf("FAIL %s: prev chain continues\n", what);
        return false;
    }
    if (box.depth != kBoxDepth || box.parent != 0x1111 || box.next != 0x2222 || box.prev != 0x3333 ||
        box.widget != 0x4444 || !Canaries(box)) {
        std::printf("FAIL %s: container fields changed\n", what);
        return false;
    }
    return true;
}

struct Four {
    Node box{}, a{}, b{}, c{}, d{};
    void Setup()
    {
        Fill(box, kBoxDepth);
        box.parent = 0x1111;
        box.next = 0x2222;
        box.prev = 0x3333;
        box.widget = 0x4444;
        Node* all[4] = { &a, &b, &c, &d };
        for (int i = 0; i < 4; ++i) {
            Fill(*all[i], kChildDepth);
            all[i]->widget = 0xC000 + static_cast<uint64_t>(i);
            all[i]->first = kChildFirst;
        }
        Link(box, all, 4);
    }
    bool Move(Node& item, Node& after) { return coop::gui2::MoveAfterNodes(Addr(box), Addr(item), Addr(after)); }
};

static void TestMoves()
{
    const char* names[] = { "A", "B", "C", "D" };
    {
        Four f; f.Setup();
        CHECK(f.Move(f.a, f.c));                                   // first child after a middle child
        Node* order[] = { &f.b, &f.c, &f.a, &f.d };
        CHECK(SameList(f.box, order, names, 4, "move first"));
    }
    {
        Four f; f.Setup();
        f.b.prev = 0xDEADBEEF;                                     // stored prev must not be trusted
        CHECK(f.Move(f.b, f.d));                                   // middle child to the end
        Node* order[] = { &f.a, &f.c, &f.d, &f.b };
        CHECK(SameList(f.box, order, names, 4, "move middle"));
    }
    {
        Four f; f.Setup();
        CHECK(f.Move(f.d, f.a));                                   // last child after the first
        Node* order[] = { &f.a, &f.d, &f.b, &f.c };
        CHECK(SameList(f.box, order, names, 4, "move last"));
    }
    {
        Four f; f.Setup();
        CHECK(f.Move(f.b, f.c));                                   // item sits immediately before after
        Node* order[] = { &f.a, &f.c, &f.b, &f.d };
        CHECK(SameList(f.box, order, names, 4, "move adjacent-before"));
    }
    {
        Four f; f.Setup();
        CHECK(f.Move(f.a, f.d));                                   // first child after the last
        Node* order[] = { &f.b, &f.c, &f.d, &f.a };
        CHECK(SameList(f.box, order, names, 4, "move first to end"));
    }
    {
        Node box{}, a{}, b{};
        Fill(box, kBoxDepth);
        box.parent = 0x1111;
        box.next = 0x2222;
        box.prev = 0x3333;
        box.widget = 0x4444;
        Fill(a, kChildDepth);
        Fill(b, kChildDepth);
        a.widget = 0xC000;
        b.widget = 0xC001;
        a.first = b.first = kChildFirst;
        Node* both[] = { &a, &b };
        Link(box, both, 2);
        CHECK(coop::gui2::MoveAfterNodes(Addr(box), Addr(a), Addr(b)));
        const char* two[] = { "B", "A" };
        Node* order[] = { &b, &a };
        CHECK(SameList(box, order, two, 2, "two-node"));
    }
    {
        Four f; f.Setup();
        const Node box0 = f.box, a0 = f.a, b0 = f.b, c0 = f.c, d0 = f.d;
        CHECK(f.Move(f.b, f.a));                                   // already in place, prev already right
        CHECK(std::memcmp(&f.box, &box0, sizeof box0) == 0);
        CHECK(std::memcmp(&f.a, &a0, sizeof a0) == 0);
        CHECK(std::memcmp(&f.b, &b0, sizeof b0) == 0);
        CHECK(std::memcmp(&f.c, &c0, sizeof c0) == 0);
        CHECK(std::memcmp(&f.d, &d0, sizeof d0) == 0);
    }
    {
        Four f; f.Setup();
        const Node box0 = f.box, a0 = f.a, b0 = f.b, c0 = f.c, d0 = f.d;
        f.b.prev = 0xDEADBEEF;                                     // already in place, prev stale
        CHECK(f.Move(f.b, f.a));
        CHECK(std::memcmp(&f.box, &box0, sizeof box0) == 0);
        CHECK(std::memcmp(&f.a, &a0, sizeof a0) == 0);
        CHECK(std::memcmp(&f.b, &b0, sizeof b0) == 0);             // prev repaired, nothing else written
        CHECK(std::memcmp(&f.c, &c0, sizeof c0) == 0);
        CHECK(std::memcmp(&f.d, &d0, sizeof d0) == 0);
    }
}

static void TestRepeated()
{
    Four f; f.Setup();
    struct Step { Node* item; Node* after; Node* order[4]; const char* what; };
    Step steps[] = {
        { &f.a, &f.d, { &f.b, &f.c, &f.d, &f.a }, "rep1" },
        { &f.c, &f.a, { &f.b, &f.d, &f.a, &f.c }, "rep2" },
        { &f.b, &f.c, { &f.d, &f.a, &f.c, &f.b }, "rep3" },
        { &f.a, &f.d, { &f.d, &f.a, &f.c, &f.b }, "rep4 already" },
        { &f.d, &f.b, { &f.a, &f.c, &f.b, &f.d }, "rep5" },
        { &f.c, &f.a, { &f.a, &f.c, &f.b, &f.d }, "rep6 already" },
        { &f.b, &f.a, { &f.a, &f.b, &f.c, &f.d }, "rep7" },
        { &f.d, &f.c, { &f.a, &f.b, &f.c, &f.d }, "rep8 already" },
    };
    const char* names[] = { "A", "B", "C", "D" };
    for (Step& s : steps) {
        if (std::strcmp(s.what, "rep4 already") == 0) f.a.prev = 0xDEADBEEF;
        CHECK(f.Move(*s.item, *s.after));
        CHECK(SameList(f.box, s.order, names, 4, s.what));
    }
}

static bool FourSame(const Four& live, const Four& snap)
{
    return std::memcmp(&live.box, &snap.box, sizeof(Node)) == 0 &&
           std::memcmp(&live.a, &snap.a, sizeof(Node)) == 0 &&
           std::memcmp(&live.b, &snap.b, sizeof(Node)) == 0 &&
           std::memcmp(&live.c, &snap.c, sizeof(Node)) == 0 &&
           std::memcmp(&live.d, &snap.d, sizeof(Node)) == 0;
}

static void TestRefuse()
{
    Four f; f.Setup();
    const Four f0 = f;
    CHECK(!f.Move(f.a, f.a));                                      // item is after
    CHECK(FourSame(f, f0));

    Four other; other.Setup();
    const Four other0 = other;
    CHECK(!coop::gui2::MoveAfterNodes(Addr(f.box), Addr(f.b), Addr(other.b))); // other parent
    CHECK(FourSame(f, f0));
    CHECK(FourSame(other, other0));

    Node orphan{};
    Fill(orphan, kChildDepth);
    orphan.parent = Addr(f.box);                                   // right parent, not in the chain
    orphan.widget = 0xC0FE;
    orphan.first = kChildFirst;
    const Node orphan0 = orphan;
    CHECK(!coop::gui2::MoveAfterNodes(Addr(f.box), Addr(orphan), Addr(f.b)));
    CHECK(!coop::gui2::MoveAfterNodes(Addr(f.box), Addr(f.b), Addr(orphan)));
    CHECK(FourSame(f, f0));
    CHECK(std::memcmp(&orphan, &orphan0, sizeof orphan0) == 0);

    Four cyc; cyc.Setup();
    cyc.d.next = Addr(cyc.a);                                      // A -> B -> C -> D -> A
    const Four cyc0 = cyc;
    CHECK(!cyc.Move(cyc.b, cyc.c));
    CHECK(FourSame(cyc, cyc0));

    CHECK(!coop::gui2::MoveAfterNodes(0, Addr(f.a), Addr(f.b)));
    CHECK(!coop::gui2::MoveAfterNodes(Addr(f.box), 0, Addr(f.b)));
    CHECK(!coop::gui2::MoveAfterNodes(Addr(f.box), Addr(f.a), 0));
    CHECK(FourSame(f, f0));
}

static void TestLength()
{
    auto build = [](int count, Node& box, std::vector<Node>& nodes) {
        nodes.assign(count, Node{});
        Fill(box, kBoxDepth);
        box.parent = 0x1111;
        box.next = 0x2222;
        box.prev = 0x3333;
        box.widget = 0x4444;
        std::vector<Node*> ptrs(count);
        for (int i = 0; i < count; ++i) {
            Fill(nodes[i], kChildDepth);
            nodes[i].widget = 0xD000 + static_cast<uint64_t>(i);
            nodes[i].first = kChildFirst;
            ptrs[i] = &nodes[i];
        }
        Link(box, ptrs.data(), count);
    };

    Node box{};
    std::vector<Node> nodes;
    build(64, box, nodes);
    CHECK(coop::gui2::MoveAfterNodes(Addr(box), Addr(nodes[63]), Addr(nodes[0])));
    std::vector<Node*> expect;
    expect.push_back(&nodes[0]);
    expect.push_back(&nodes[63]);
    for (int i = 1; i < 63; ++i) expect.push_back(&nodes[i]);
    uintptr_t cur = Load(Addr(box) + 0x30);
    bool fwd = true;
    for (int i = 0; i < 64; ++i) {
        if (cur != Addr(*expect[i]) || Load(cur + 0x28) != Addr(box) || Load32(cur + 0x24) != kChildDepth)
            fwd = false;
        const uintptr_t wantPrev = (i == 0) ? 0 : Addr(*expect[i - 1]);
        const uintptr_t wantNext = (i + 1 == 64) ? 0 : Addr(*expect[i + 1]);
        if (Load(cur + 0x40) != wantPrev || Load(cur + 0x38) != wantNext) fwd = false;
        cur = Load(cur + 0x38);
    }
    CHECK(fwd && cur == 0);
    cur = Addr(*expect[63]);
    bool back = true;
    for (int i = 63; i >= 0; --i) {
        if (cur != Addr(*expect[i])) back = false;
        cur = Load(cur + 0x40);
    }
    CHECK(back && cur == 0);
    CHECK(box.depth == kBoxDepth && box.parent == 0x1111 && box.next == 0x2222 && box.prev == 0x3333);

    Node longBox{};
    std::vector<Node> longNodes;
    build(65, longBox, longNodes);
    const Node boxSnap = longBox;
    std::vector<Node> nodeSnap = longNodes;
    CHECK(!coop::gui2::MoveAfterNodes(Addr(longBox), Addr(longNodes[1]), Addr(longNodes[0])));
    CHECK(std::memcmp(&longBox, &boxSnap, sizeof boxSnap) == 0);
    CHECK(std::memcmp(longNodes.data(), nodeSnap.data(), longNodes.size() * sizeof(Node)) == 0);
}

int main()
{
    TestMoves();
    TestRepeated();
    TestRefuse();
    TestLength();
    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
