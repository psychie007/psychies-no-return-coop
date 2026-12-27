// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
// SafeRW / CopyJointName must survive access violations when built EXACTLY like winmm.dll
// (clang-cl /EHsc /O2 ..., see run-tests.bat). The old SafeRW crashed this same test: its __try
// held an inlined memcpy, and clang's synchronous SEH only covers calls.
#include <Windows.h>
#include <cstdio>
#include <cstring>
#define PNR_SAFE_MEM_IMPL
#include "safe-mem.hpp"
#include "net/game/worker-actor.hpp"

static int g_pass = 0, g_fail = 0;
#define CHECK(cond) do { if (cond) ++g_pass; else { ++g_fail; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define RUN(fn) do { const int f0 = g_fail; fn(); std::printf("%-44s %s\n", #fn, g_fail == f0 ? "PASS" : "FAIL"); } while (0)

static volatile uintptr_t g_bad = 0x12345;            // inside San's range: a REAL access violation, not a range reject

static void UnmappedRead()
{
    uint8_t buf[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    CHECK(SafeRW(g_bad, buf, 8, false) == false);
    CHECK(Rd<uintptr_t>(g_bad) == 0);                  // the exact shape that crashed the game (Rd<uintptr_t>(fg + 0x30))
    CHECK(Rd<uint32_t>(g_bad + 0x30) == 0);
}
static void UnmappedWrite()
{
    uint8_t buf[8] = {};
    CHECK(SafeRW(g_bad, buf, 8, true) == false);
    CHECK(Wr<uint64_t>(g_bad, 0x1122334455667788ull) == false);   // must simply do nothing
    CHECK(Wr<uint8_t>(0x10, 1) == false);                          // below San's range: rejected before any access
}
static void BadStringPointer()
{
    char out[64] = "x";
    CHECK(CopyJointName(reinterpret_cast<const char*>(static_cast<uintptr_t>(g_bad)), out, 64) == false);
    CHECK(out[0] == 0);
    CHECK(CopyJointName(nullptr, out, 64) == false);
}
static void NoAccessPage()
{
    // a committed page we may not touch, and a string that runs off a readable page into it
    uint8_t* p = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x2000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    CHECK(p != nullptr);
    if (!p) return;
    DWORD old = 0;
    CHECK(VirtualProtect(p + 0x1000, 0x1000, PAGE_NOACCESS, &old) != 0);
    uint8_t buf[16] = {};
    CHECK(SafeRW(reinterpret_cast<uintptr_t>(p + 0x1000), buf, 16, false) == false);
    CHECK(SafeRW(reinterpret_cast<uintptr_t>(p + 0x1000), buf, 16, true) == false);
    CHECK(SafeRW(reinterpret_cast<uintptr_t>(p + 0xFF8), buf, 16, false) == false);    // straddles into the no-access page
    std::memset(p + 0xFF0, 'a', 0x10);                                                   // no terminator before the no-access page
    char out[64];
    CHECK(CopyJointName(reinterpret_cast<const char*>(p + 0xFF0), out, 64) == false);
    std::memcpy(p + 0xFF0, "l_hand\0", 7);
    CHECK(CopyJointName(reinterpret_cast<const char*>(p + 0xFF0), out, 64) == true && std::strcmp(out, "l_hand") == 0);
    VirtualFree(p, 0, MEM_RELEASE);
}
static void ValidAccess()
{
    alignas(16) uint8_t src[24], dst[24] = {};
    for (int i = 0; i < 24; ++i) src[i] = static_cast<uint8_t>(0xA0 + i);
    CHECK(SafeRW(reinterpret_cast<uintptr_t>(src), dst, 24, false) == true && std::memcmp(src, dst, 24) == 0);
    uint8_t w[5] = { 9, 8, 7, 6, 5 };
    CHECK(SafeRW(reinterpret_cast<uintptr_t>(dst + 3), w, 5, true) == true);
    CHECK(dst[2] == 0xA2 && dst[3] == 9 && dst[7] == 5 && dst[8] == 0xA8);
    const uint64_t v = 0x0123456789ABCDEFull;
    CHECK(Rd<uint64_t>(reinterpret_cast<uintptr_t>(&v)) == v);
    uint64_t t = 0;
    CHECK(Wr<uint64_t>(reinterpret_cast<uintptr_t>(&t), v) == true);
    CHECK(t == v);
    const float f = 0.966f;
    CHECK(Rd<float>(reinterpret_cast<uintptr_t>(&f)) == 0.966f);
    CHECK(SafeRW(reinterpret_cast<uintptr_t>(src), dst, 0, false) == false);   // nothing to copy
    CHECK(SafeRW(reinterpret_cast<uintptr_t>(src), nullptr, 4, false) == false);
}
static void ValidStrings()
{
    char out[64];
    CHECK(CopyJointName("spinea", out, sizeof out) == true && std::strcmp(out, "spinea") == 0);
    CHECK(CopyJointName("", out, sizeof out) == false && out[0] == 0);                       // empty
    CHECK(CopyJointName("abcdefgh", out, 8) == false && std::strcmp(out, "abcdefg") == 0);    // does not fit: truncated, terminated, false
    CHECK(CopyJointName("abcdefg", out, 8) == true && std::strcmp(out, "abcdefg") == 0);      // exactly fits
}
static void ManyFaults()
{
    // the handler must leave everything usable: 10000 faults in a row, then a good read
    int caught = 0;
    for (int i = 0; i < 10000; ++i) { uint32_t x; if (!SafeRW(g_bad + 4 * (i & 63), &x, 4, false)) ++caught; }
    CHECK(caught == 10000);
    const uint32_t good = 77;
    CHECK(Rd<uint32_t>(reinterpret_cast<uintptr_t>(&good)) == 77);
}

// gui2raw::Name's shape -- vtable and slot read with Rd, ONLY the call inside __try, the
// returned string copied with CopyJointName. Bad objects, bad vtables and a faulting callee.
using NameFn = const char* (*)(void*);
static const char* GoodName(void*) { return "menuTitle1"; }
__declspec(noinline) static const char* FaultingName(void*)
{
    return *reinterpret_cast<const char* const volatile*>(static_cast<uintptr_t>(g_bad));
}
static const char* BadStringName(void*) { return reinterpret_cast<const char*>(static_cast<uintptr_t>(g_bad)); }
static bool CallSlot5(uintptr_t obj, char* out, size_t cap)
{
    out[0] = 0;
    const uintptr_t vt = Rd<uintptr_t>(obj);
    const uintptr_t fn = vt ? Rd<uintptr_t>(vt + 5 * sizeof(void*)) : 0;
    if (!fn) return false;
    const char* s = nullptr;
    __try { s = reinterpret_cast<NameFn>(fn)(reinterpret_cast<void*>(obj)); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    return CopyJointName(s, out, cap);
}
static void VtableCall()
{
    void* vtGood[8] = { nullptr, nullptr, nullptr, nullptr, nullptr, reinterpret_cast<void*>(&GoodName), nullptr, nullptr };
    void* vtFault[8] = { nullptr, nullptr, nullptr, nullptr, nullptr, reinterpret_cast<void*>(&FaultingName), nullptr, nullptr };
    void* vtBadStr[8] = { nullptr, nullptr, nullptr, nullptr, nullptr, reinterpret_cast<void*>(&BadStringName), nullptr, nullptr };
    void* vtEmpty[8] = {};
    void* objGood[2] = { vtGood, nullptr };
    void* objFault[2] = { vtFault, nullptr };
    void* objBadStr[2] = { vtBadStr, nullptr };
    void* objEmpty[2] = { vtEmpty, nullptr };
    uintptr_t objBadVt[2] = { g_bad, 0 };
    char out[64];
    CHECK(CallSlot5(reinterpret_cast<uintptr_t>(objGood), out, sizeof out) && std::strcmp(out, "menuTitle1") == 0);
    CHECK(!CallSlot5(reinterpret_cast<uintptr_t>(objFault), out, sizeof out) && out[0] == 0);    // fault inside the callee
    CHECK(!CallSlot5(reinterpret_cast<uintptr_t>(objBadStr), out, sizeof out) && out[0] == 0);   // bad returned string
    CHECK(!CallSlot5(reinterpret_cast<uintptr_t>(objEmpty), out, sizeof out));                   // empty slot: no call
    CHECK(!CallSlot5(reinterpret_cast<uintptr_t>(objBadVt), out, sizeof out));                   // vtable unmapped
    CHECK(!CallSlot5(g_bad, out, sizeof out));                                                    // object unmapped
    uint8_t* p = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    CHECK(p != nullptr);
    if (p) {
        std::memcpy(p, objGood, sizeof objGood);
        DWORD old = 0;
        CHECK(VirtualProtect(p, 0x1000, PAGE_NOACCESS, &old) != 0);
        CHECK(!CallSlot5(reinterpret_cast<uintptr_t>(p), out, sizeof out));                      // object on a no-access page
        VirtualFree(p, 0, MEM_RELEASE);
    }
    for (int i = 0; i < 1000; ++i) CallSlot5(reinterpret_cast<uintptr_t>(objFault), out, sizeof out);   // repeated faults
    CHECK(CallSlot5(reinterpret_cast<uintptr_t>(objGood), out, sizeof out) && std::strcmp(out, "menuTitle1") == 0);
}

// RawMemCopy is std::memcpy now and the TRS reads copy 16 joints (768 B) at a time. Built like winmm.dll,
// a 768-byte copy must work, and one that runs from a readable page into a no-access page must return false
// (no crash) in both directions -- the SEH scope still covers the memcpy. Then the per-joint fallback
// (the quat at +16 of each 48-byte joint) still reads every joint before the no-access page.
static void ChunkCopy()
{
    uint8_t* p = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x2000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    CHECK(p != nullptr);
    if (!p) return;
    for (int i = 0; i < 0x1000; ++i) p[i] = static_cast<uint8_t>(i * 7 + 3);
    alignas(16) uint8_t buf[768], back[768];
    CHECK(SafeRW(reinterpret_cast<uintptr_t>(p + 0x100), buf, sizeof buf, false) == true && std::memcmp(buf, p + 0x100, sizeof buf) == 0);
    for (int i = 0; i < 768; ++i) back[i] = static_cast<uint8_t>(0xFF - i);
    CHECK(SafeRW(reinterpret_cast<uintptr_t>(p + 0x500), back, sizeof back, true) == true && std::memcmp(back, p + 0x500, sizeof back) == 0);
    CHECK(p[0x4FF] == static_cast<uint8_t>(0x4FF * 7 + 3) && p[0x800] == static_cast<uint8_t>(0x800 * 7 + 3));   // nothing outside
    DWORD old = 0;
    CHECK(VirtualProtect(p + 0x1000, 0x1000, PAGE_NOACCESS, &old) != 0);
    const uintptr_t straddle = reinterpret_cast<uintptr_t>(p + 0x1000 - 8 * 48);   // 8 joints readable, 8 not
    CHECK(SafeRW(straddle, buf, sizeof buf, false) == false);
    CHECK(SafeRW(straddle, back, sizeof back, true) == false);
    CHECK(SafeRW(reinterpret_cast<uintptr_t>(p + 0x1000), buf, sizeof buf, false) == false);   // starts on the no-access page
    int joints = 0;
    for (int j = 0; j < 16; ++j) { float v[4]; if (!SafeRW(straddle + 48ull * j + 16, v, sizeof v, false)) break; ++joints; }
    CHECK(joints == 8);
    for (int i = 0; i < 2000; ++i) SafeRW(straddle, buf, sizeof buf, false);                     // repeated faults
    CHECK(SafeRW(reinterpret_cast<uintptr_t>(p), buf, sizeof buf, false) == true && std::memcmp(buf, p, sizeof buf) == 0);
    VirtualFree(p, 0, MEM_RELEASE);
}

// coop.cpp Readable() trusts ResidentProtect() instead of VirtualQuery. It must give VirtualQuery's protection for a
// resident page and 0 (= ask VirtualQuery) for everything that may not be read, without touching (disarming) a guard page.
static void ResidentPage()
{
    uint8_t* p = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x5000, MEM_RESERVE, PAGE_READWRITE));
    CHECK(p != nullptr);
    if (!p) return;
    const uintptr_t a = reinterpret_cast<uintptr_t>(p);
    CHECK(ResidentProtect(a) == 0);                                  // reserved only
    CHECK(VirtualAlloc(p, 0x4000, MEM_COMMIT, PAGE_READWRITE) == p);
    for (int i = 0; i < 4; ++i) p[i * 0x1000] = 1;
    DWORD old = 0;
    CHECK(VirtualProtect(p + 0x1000, 0x1000, PAGE_READONLY, &old) && VirtualProtect(p + 0x2000, 0x1000, PAGE_NOACCESS, &old)
        && VirtualProtect(p + 0x3000, 0x1000, PAGE_READWRITE | PAGE_GUARD, &old));
    CHECK(ResidentProtect(a + 0xFFF) == PAGE_READWRITE);
    CHECK(ResidentProtect(a + 0x1000) == PAGE_READONLY);
    CHECK(ResidentProtect(a + 0x2000) == 0);
    CHECK(ResidentProtect(a + 0x3000) == 0);
    MEMORY_BASIC_INFORMATION m{};
    CHECK(VirtualQuery(p + 0x3000, &m, sizeof m) && (m.Protect & PAGE_GUARD));   // still armed
    CHECK(VirtualFree(p, 0x1000, MEM_DECOMMIT) != 0);
    CHECK(ResidentProtect(a) == 0);
    VirtualFree(p, 0, MEM_RELEASE);
    CHECK(ResidentProtect(a + 0x1000) == 0);                         // freed
    CHECK(VirtualQuery(reinterpret_cast<const void*>(&ResidentPage), &m, sizeof m)
        && ResidentProtect(reinterpret_cast<uintptr_t>(&ResidentPage)) == m.Protect);   // image code
}

// the copy is recognised after the engine moved its object in memory, and nothing else ever is
static void MovedActor()
{
    alignas(16) static uint8_t heap[0x4000] = {};
    const auto at = [](size_t o) { return reinterpret_cast<uintptr_t>(heap + o); };
    const auto pid = [&](size_t o, uint32_t v) { CHECK(Wr<uint32_t>(at(o) + 0x94, v)); };
    WorkerActor a;
    CHECK(!a.Matches(at(0x2000)) && !a.Matches(0));       // nothing published, object without an id
    pid(0x2000, 0x6B0B4);
    a.Publish(at(0x2000));                                // our tick
    CHECK(a.Matches(at(0x2000)));
    std::memmove(heap + 0x1800, heap + 0x2000, 0x1000);   // end of the frame: the heap moves it down over a gap
    pid(0x2000, 0x6B0C1);                                 // its old place already belongs to the next object
    CHECK(a.Matches(at(0x1800)));                         // the next frame's jobs: still the copy (the old address match missed it)
    CHECK(!a.Matches(at(0x2000)));
    a.Publish(at(0x1800));
    CHECK(a.Matches(at(0x1800)));
    pid(0x1800, 0);                                       // killed: the engine clears the id before it frees the object
    CHECK(!a.Matches(at(0x1800)));
    pid(0x1800, 0x6B0D7);                                 // a new object at the same address
    CHECK(!a.Matches(at(0x1800)));
    a.Publish(0);                                         // the copy is gone here
    pid(0x1800, 0);
    CHECK(!a.Matches(at(0x1800)) && !a.Matches(at(0x2000)) && !a.Matches(0));
    pid(0x2000, 0x6B0B4);
    a.Publish(at(0x2000));
    CHECK(!a.Matches(g_bad) && !a.Matches(static_cast<uintptr_t>(-1)));   // unreadable object
    a.Publish(g_bad);
    CHECK(a.pid.load() == 0);
}

int main()
{
    RUN(UnmappedRead);
    RUN(UnmappedWrite);
    RUN(BadStringPointer);
    RUN(NoAccessPage);
    RUN(ValidAccess);
    RUN(ValidStrings);
    RUN(ManyFaults);
    RUN(VtableCall);
    RUN(ChunkCopy);
    RUN(ResidentPage);
    RUN(MovedActor);
    std::printf("seh tests: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
