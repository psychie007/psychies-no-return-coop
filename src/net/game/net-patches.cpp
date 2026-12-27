// Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
#include "net-patches.hpp"
#include "net-protocol.hpp"
#include "net-debug.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <intrin.h>            // _InterlockedIncrement (anim guard throttle)
#include <safetyhook.hpp>
#include "engine/memory.hpp"
#include "safe-mem.hpp"

uintptr_t g_base = reinterpret_cast<uintptr_t>(GetModuleHandle(nullptr));

static bool PatchBytes(uintptr_t base, uint32_t rva, const uint8_t* bytes, size_t n)
{
    if (boot::WriteCode(reinterpret_cast<HMODULE>(base), base + rva, bytes, n)) return true;
    TO1_LOG("net-patch: write failed at exe+%X.\n", rva);
    return false;
}

namespace net::patch {
    namespace {

        SafetyHookInline g_hkProcLink, g_hkProcUnlink; // not needed anymore, no longer using players as puppets
        uintptr_t        g_singletonNode = 0;

        __int64 __fastcall hk_ProcLink(__int64 a1, __int64 a2) {
            boot::AwaitHook<g_hkProcLink>();
            if ((uintptr_t)a2 == g_singletonNode
                && *reinterpret_cast<uintptr_t*>(a2 + 8) != 0)
                return a1 + 0x481568;
            return g_hkProcLink.call<__int64>(a1, a2);
        }

        __int64 __fastcall hk_ProcUnlink(__int64 a1, __int64 a2) {
            boot::AwaitHook<g_hkProcUnlink>();
            if ((uintptr_t)a2 == g_singletonNode
                && *reinterpret_cast<uintptr_t*>(a2 + 8) == 0)
                return 0;
            return g_hkProcUnlink.call<__int64>(a1, a2);
        }

        void GuardProcessListLinks(uintptr_t base) {
            g_singletonNode = base + 0x380A398;   // off_14380A398
            boot::Install<g_hkProcLink>((void*)(base + 0x1A52C90), (void*)hk_ProcLink);
            boot::Install<g_hkProcUnlink>((void*)(base + 0x1A53630), (void*)hk_ProcUnlink);
        }
    }
}

SafetyHookInline g_hkWidgetFirstChild;
__int64 __fastcall hk_WidgetFirstChild(__int64 a1)
{
    boot::AwaitHook<g_hkWidgetFirstChild>();
    if (!a1) return 0;
    return g_hkWidgetFirstChild.call<__int64>(a1);
}

SafetyHookMid g_hkHudRootGuard;
static void hk_HudRootGuard(SafetyHookContext& ctx)
{
    if (ctx.rax == 0)
        ctx.rip = g_base + 0x87E2C3;
}



static SafetyHookInline g_hkDrawItem;   // sub_14129D890
static __int64 __fastcall hk_DrawItem(uintptr_t* a1, char a2, uintptr_t a3, uintptr_t a4) {
    boot::AwaitHook<g_hkDrawItem>();
    if (!a1 || !*a1) return 0;          // null drawable -> skip it
    return g_hkDrawItem.unsafe_fastcall<__int64>(a1, a2, a3, a4);
}

// AddMaterialToQueue fix

namespace net::patch {
    namespace {
        constexpr uint32_t kRvaMatRingLoad = 0x1395664;   // mov r12,[r15+r14*8+38h]
        constexpr int      kRingMaxNodes   = 64;          // walk bound; real rings are tiny
        constexpr uint32_t kRingMaxParams  = 256;         // sub_14184C910's reflection copy cap

        SafetyHookMid g_hkMatRing;
        std::atomic<unsigned long> g_dRingSevered{0};

        static bool RingNodeSane(uintptr_t node, uintptr_t defEntry)
        {
            if (!node || (node & 15u)) return false;                 // ring nodes are 16-B aligned
            if (node < 0x10000ull || node > 0x7FFFFFFFFFFFull) return false;
            uintptr_t owner = 0;
            uint32_t params = 0;
            if (!SafeRW(node + 0x10, &owner, sizeof owner, false) || owner != defEntry) return false;
            if (!SafeRW(node + 0x20, &params, sizeof params, false) || params > kRingMaxParams) return false;
            return true;
        }

        static bool RingIsSane(uintptr_t head, uintptr_t defEntry)
        {
            uintptr_t n = head;
            for (int i = 0; i < kRingMaxNodes; ++i) {
                if (!RingNodeSane(n, defEntry)) return false;
                uintptr_t next = 0;
                if (!SafeRW(n, &next, sizeof next, false)) return false;
                if (next == head) return true;                        // closed the circle cleanly
                n = next;
            }
            return false;                                             // unterminated -> corrupt
        }

        void hk_MatRingGuard(SafetyHookContext& ctx)
        {
            const uintptr_t defEntry = ctx.r15 + ctx.r14 * 8;
            uintptr_t head = 0;
            if (!SafeRW(defEntry + 0x38, &head, sizeof head, false)) return;
            if (!head) return;                                       // nothing to walk anyway

            if (!RingIsSane(head, defEntry)) {
                // Sever it. Leaving it linked means every later call re-walks the same dead ring,
                // so this both stops the crash and stops it recurring for this table.
                if (!Wr<uintptr_t>(defEntry + 0x38, 0)) return;
                const auto total = g_dRingSevered.fetch_add(1, std::memory_order_relaxed) + 1;
                if ((total % 32) == 1)
                    TO1_LOG("[engine] a broken material list was cut off (%lu so far)\n", total);
            }
        }
    }
}

namespace net::patch {
    namespace {
        constexpr uint32_t kRvaMatPatchCount = 0x824CBD8;   // g_numMaterialPatches
        constexpr uint32_t kRvaMatAddAssert  = 0x13949D6;   // site 1 assert block
        constexpr uint32_t kRvaMatTblAssert  = 0x13956C9;   // site 2 assert block
        constexpr uint32_t kRvaMatDrain      = 0x1394CA0;   // the per-frame drain

        uint32_t* g_matPatchCount = nullptr;
        SafetyHookInline g_hkMatDrain;
        std::atomic<bool> g_flushRequested{false};
        std::atomic<int> g_matPeak{0};

        void* hk_MatDrain(uintptr_t frameParams)
        {
            boot::AwaitHook<g_hkMatDrain>();
            if (g_matPatchCount) {
                // Only the engine's drain thread may discard queued entries.
                std::atomic_ref<uint32_t> count(*g_matPatchCount);
                if (g_flushRequested.exchange(false, std::memory_order_acquire)) {
                    const auto stale = count.exchange(0);
                    g_matPeak.store(0, std::memory_order_relaxed);
                    if (stale) TO1_LOG("[engine] %u old material changes dropped at a level change\n", stale);
                }
                const int n = static_cast<int>(count.load(std::memory_order_relaxed));
                int peak = g_matPeak.load(std::memory_order_relaxed);
                if (n > peak && g_matPeak.compare_exchange_strong(peak, n) && n >= 256)
                    TO1_LOG("[engine] material queue at %d of 512\n", n);
            }
            return g_hkMatDrain.unsafe_fastcall<void*>(frameParams);
        }

        void ClampMaterialPatchQueue(uintptr_t base)
        {
            static const uint8_t kSite1[] = { 0x41, 0xBA, 0xFF, 0x01, 0x00, 0x00, 0xEB, 0x7D };
            static const uint8_t kSite2[] = { 0xB9, 0xFF, 0x01, 0x00, 0x00, 0xEB, 0x7E, 0x90 };

            const bool add = PatchBytes(base, kRvaMatAddAssert, kSite1, sizeof(kSite1));
            const bool table = PatchBytes(base, kRvaMatTblAssert, kSite2, sizeof(kSite2));

            g_matPatchCount = reinterpret_cast<uint32_t*>(base + kRvaMatPatchCount);
            boot::Install<g_hkMatDrain>(base + kRvaMatDrain, hk_MatDrain);

            to1log::Hook("material queue limits", add && table && g_hkMatDrain);
        }
    }

    // Player::TryNotifyBuddiesOfProjectileThrow (exe+DC38E0) has room for two companions and stops the game at the third within 3.2 m of a
    // molotov, smoke or stun bomb. With a companion each, the partner's copy is the third: it is not told (exe+DC3D09, the loop's own "next").
    static void SkipThirdBuddy(uintptr_t base)
    {
        static const uint8_t kWas[] = { 0x48, 0x83, 0xFE, 0x02, 0x7C, 0x71, 0xE8, 0xCE, 0xBB }, kNext[] = { 0xEB, 0x7A };
        uint8_t have[sizeof kWas] = {};
        to1log::Hook("throw near three companions", SafeRW(base + 0xDC3C87, have, sizeof have, false)
            && std::memcmp(have, kWas, sizeof kWas) == 0 && PatchBytes(base, 0xDC3C8D, kNext, sizeof kNext));
    }

    void FlushMaterialPatchQueue()
    {
        g_flushRequested.store(true, std::memory_order_release);
    }
}

constexpr uint32_t kRvaOwnerVCall = 0x15A1315;
constexpr uint32_t kRvaOwnerNull = 0x15A132D;
constexpr uint32_t kRvaPurecall = 0x287143C;
constexpr uint32_t kRvaTextBegin = 0x0001000;
constexpr uint32_t kRvaTextEnd = 0x2A8C000;
constexpr uint32_t kImageEnd = 0x9A68000;

SafetyHookMid g_hkOwnerVCall;

static bool OwnerIsLive(uintptr_t obj)
{
    if (!obj || (obj & 7u)) return false;
    uintptr_t vptr = 0;
    if (!SafeRW(obj, &vptr, sizeof vptr, false)) return false;
    if (vptr & 7u) return false;
    if (vptr <= g_base || vptr >= g_base + kImageEnd) return false;

    uintptr_t fn = 0;
    if (!SafeRW(vptr + 0x30, &fn, sizeof fn, false)) return false;
    if (fn == g_base + kRvaPurecall) return false;
    if (fn < g_base + kRvaTextBegin) return false;
    if (fn >= g_base + kRvaTextEnd)  return false;
    return true;
}

void hk_OwnerVCallGuard(SafetyHookContext& ctx)
{
    if (OwnerIsLive(ctx.r15)) return;
    ctx.rip = g_base + kRvaOwnerNull;
}

constexpr uint32_t kRvaOwnerTail = 0x15A13D3;
constexpr uint32_t kRvaOwnerTailEnd = 0x15A13DE;

SafetyHookInline g_hkPurecall;
SafetyHookMid g_hkOwnerTail;

static uintptr_t hk_Purecall()
{
    return 0;
}

void hk_OwnerTailGuard(SafetyHookContext& ctx)
{
    if (OwnerIsLive(ctx.r15)) return;
    Wr<uintptr_t>(ctx.rsi + 0x98, 0);
    ctx.rip = g_base + kRvaOwnerTailEnd;
}

// null-pose guard for sub_1414F8450, the anim overlay copy helper
// (desc, weight, destPose, jointBase, segCount, releaseAfter).
// Opcode 0x14 (exe+14F5760) frees desc->pose (desc+0x20 = 0) when a segment joint falls outside
// the segment (ellie-skel on c-lev-1). Opcodes 0x17 and 0x18 test that pointer; opcode 0x16
// (exe+169C49E) does not, and this helper then reads pose->mask at exe+14F8607 (crash).
// The helper touches the pose only when weight > 0 (not NaN) and the u16 count at desc+0x12 is > 1.
// Exactly that case is skipped, like opcode 0x17 (no copy, no release). Every other call runs the
// original unchanged, including its release through desc->vtable[+0x20].
constexpr uint32_t kRvaAnimOverlayCopy = 0x14F8450;
using AnimOverlayCopyFn = void(__fastcall*)(uintptr_t desc, float weight, uintptr_t destPose,
    int jointBase, uint32_t segCount, uint8_t releaseAfter);
static SafetyHookInline g_hkAnimOverlayCopy;
static volatile long g_animGuardSkips = 0;

static void __fastcall hk_AnimOverlayCopy(uintptr_t desc, float weight, uintptr_t destPose,
    int jointBase, uint32_t segCount, uint8_t releaseAfter)
{
    boot::AwaitHook<g_hkAnimOverlayCopy>();
    // read only what decides the skip. weight <= 0 (or NaN) or count <= 1: the helper never touches the
    // pose, so desc+0x20 / pose+0x20 are not read at all.
    uint16_t count = 0;
    uintptr_t pose = 0, mask = 0;
    bool skip = desc < 0x10000 || (desc & 7u);
    if (!skip && weight > 0.0f) {
        if (!SafeRW(desc + 0x12, &count, sizeof count, false)) skip = true;
        else if (count > 1)
            skip = !SafeRW(desc + 0x20, &pose, sizeof pose, false) || pose < 0x10000 || (pose & 7u)
                || !SafeRW(pose + 0x20, &mask, sizeof mask, false) || mask < 0x10000;
    }
    if (skip) {
        // Normal once per frame while the copy wears an Ellie skeleton: its joints 127+ are a second group and this overlay has none of them.
        if (_InterlockedIncrement(&g_animGuardSkips) == 1)
            TO1_LOG("[engine] an animation layer without a pose was skipped (normal for a copy with Ellie's skeleton, told once)\n");
        return;
    }
    g_hkAnimOverlayCopy.original<AnimOverlayCopyFn>()(desc, weight, destPose, jointBase, segCount, releaseAfter);
}

static void InstallAnimOverlayGuard()
{
    static const uint8_t kPrologue[11] = { 0x4C, 0x8B, 0xDC, 0x56, 0x48, 0x81, 0xEC, 0xD0, 0x00, 0x00, 0x00 };
    const bool is160 = boot::SupportedBuild(reinterpret_cast<HMODULE>(g_base));
    uint8_t have[sizeof kPrologue] = {};
    const bool prologueOk = SafeRW(g_base + kRvaAnimOverlayCopy, have, sizeof have, false)
        && std::memcmp(have, kPrologue, sizeof kPrologue) == 0;
    if (!is160 || !prologueOk) {
        to1log::Hook("animation layer guard", false);
        return;
    }
    boot::Install<g_hkAnimOverlayCopy>(g_base + kRvaAnimOverlayCopy, hk_AnimOverlayCopy);
    to1log::Hook("animation layer guard", static_cast<bool>(g_hkAnimOverlayCopy));
}

// null-glyph-buffer guard for Text2::ShapedString::Shape (exe+15A2C50) and its
// flags_A0&2 sibling (exe+15A3AA0). ShapedString::Update (exe+159E6F0) only checks
// [this+0x138] == nullptr AFTER Shape returns, so if m_pGlyphs (+0x138) is null during a
// menu/page teardown (e.g. backing out of MULTIPLAYER -> page-game-select), the glyph
// writer at exe+15A4977 writes to NULL. Match the engine's own abort exit (exe+15A3A1F):
// mark +0x158 |= 0x04 and +0x28 = 1 so Update's post-check exits cleanly without retrying.
constexpr uint32_t kRvaShapedStringShape    = 0x15A2C50;
constexpr uint32_t kRvaShapedStringShapeAlt = 0x15A3AA0;
using ShapedStringShapeFn = void(__fastcall*)(uintptr_t self);
static SafetyHookInline g_hkShapedStringShape;
static SafetyHookInline g_hkShapedStringShapeAlt;
static volatile long g_shapedStringNullSkips = 0;

static bool SkipNullGlyphShapedString(uintptr_t self, const char* which)
{
    uintptr_t glyphs = 0;
    const bool liveObj = self >= 0x10000 && !(self & 7u);
    if (liveObj && SafeRW(self + 0x138, &glyphs, sizeof glyphs, false) && glyphs >= 0x10000)
        return false;
    if (liveObj) {
        uint8_t f158 = 0;
        if (SafeRW(self + 0x158, &f158, sizeof f158, false)) {
            f158 |= 0x04u;
            SafeRW(self + 0x158, &f158, sizeof f158, true);
        }
        uint8_t one = 1;
        SafeRW(self + 0x28, &one, sizeof one, true);
    }
    const long n = _InterlockedIncrement(&g_shapedStringNullSkips);
    if (n <= 8 || (n & 1023) == 0)
        TO1_LOG("[engine] a menu text without letters was skipped: %s (%ld so far)\n", which, n);
    return true;
}

static void __fastcall hk_ShapedStringShape(uintptr_t self)
{
    boot::AwaitHook<g_hkShapedStringShape>();
    if (SkipNullGlyphShapedString(self, "Text2::ShapedString::Shape")) return;
    g_hkShapedStringShape.original<ShapedStringShapeFn>()(self);
}

static void __fastcall hk_ShapedStringShapeAlt(uintptr_t self)
{
    boot::AwaitHook<g_hkShapedStringShapeAlt>();
    if (SkipNullGlyphShapedString(self, "Text2::ShapedString::ShapeAlt")) return;
    g_hkShapedStringShapeAlt.original<ShapedStringShapeFn>()(self);
}

static void InstallShapedStringGuard()
{
    static const uint8_t kPrologueMain[15] = {
        0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x10, 0x48, 0x89, 0x70, 0x18, 0x48, 0x89, 0x78, 0x20
    };
    static const uint8_t kPrologueAlt[9] = {
        0x40, 0x57, 0x48, 0x81, 0xEC, 0x60, 0x01, 0x00, 0x00
    };
    const bool is160 = boot::SupportedBuild(reinterpret_cast<HMODULE>(g_base));
    uint8_t haveMain[sizeof kPrologueMain] = {};
    uint8_t haveAlt[sizeof kPrologueAlt] = {};
    const bool mainOk = is160 && SafeRW(g_base + kRvaShapedStringShape, haveMain, sizeof haveMain, false)
        && std::memcmp(haveMain, kPrologueMain, sizeof kPrologueMain) == 0;
    const bool altOk = is160 && SafeRW(g_base + kRvaShapedStringShapeAlt, haveAlt, sizeof haveAlt, false)
        && std::memcmp(haveAlt, kPrologueAlt, sizeof kPrologueAlt) == 0;
    if (mainOk) boot::Install<g_hkShapedStringShape>(g_base + kRvaShapedStringShape, hk_ShapedStringShape);
    if (altOk) boot::Install<g_hkShapedStringShapeAlt>(g_base + kRvaShapedStringShapeAlt, hk_ShapedStringShapeAlt);
    to1log::Hook("menu text guard", g_hkShapedStringShape && g_hkShapedStringShapeAlt);
}

extern "C" void NetPatch() {
    using namespace net::patch;
    if (!boot::SupportedBuild(reinterpret_cast<HMODULE>(g_base))) return;

    InstallAnimOverlayGuard();   // Ellie on c-lev-1 crash at exe+14F8607
    InstallShapedStringGuard();  // Text2::ShapedString null-glyph crash at exe+15A4977

    GuardProcessListLinks(g_base);
    ClampMaterialPatchQueue(g_base); // AddMaterialToQueue assert on leaving a match (see the block above)
    SkipThirdBuddy(g_base);
    g_hkMatRing = safetyhook::create_mid(g_base + kRvaMatRingLoad, hk_MatRingGuard);

    boot::Install<g_hkWidgetFirstChild>(g_base + 0x1340B10, hk_WidgetFirstChild); // untested. HUD2::Root is momentarily returning null causing the crash, this should fix it. ------ no longer needed since using NPCs as clients
    g_hkHudRootGuard = safetyhook::create_mid(g_base + 0x87E2AE, hk_HudRootGuard);




    // another crash fix
    boot::Install<g_hkDrawItem>(g_base + 0x129D890, hk_DrawItem);



    // gui2 crash fix
    g_hkOwnerVCall = safetyhook::create_mid(g_base + kRvaOwnerVCall, hk_OwnerVCallGuard);
    g_hkOwnerTail  = safetyhook::create_mid(g_base + kRvaOwnerTail, hk_OwnerTailGuard);
    boot::Install<g_hkPurecall>(g_base + kRvaPurecall, hk_Purecall);

}
