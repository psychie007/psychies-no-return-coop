// San, Rd, Wr and SafeRW are based on Twelve Weeks (https://github.com/kelliex3/Twelve-Weeks, winmm/src/net/anim/anim-internal.hpp). Copyright (C) Kellie and the Twelve Weeks contributors. GPL-3.0 with the attribution term in NOTICE.
// Modified for Psychies No Return Co-op since December 2026. Changes and the rest Copyright (C) 2026 Psych; attribution terms: NOTICE-PSYCHIES.
// ============================================================================
//  safe-mem.hpp -- the mod's ONE guarded memory access (repo-wide).
//
//  WHY THIS SHAPE: the mod builds with clang-cl /EHsc /O2. clang's __try is
//  "synchronous": it only covers CALLS made inside the __try body, never a load
//  or store the optimizer inlined into it. The old header-static SafeRW did
//  memcpy inside __try; for a fixed size (Rd<uintptr_t>) the memcpy became a
//  plain mov, clang dropped the scope, and a stale pointer took the whole game
//  down (WINMM.dll+0x5992B, live run). So every guarded access here is an
//  indirect call through a VOLATILE function pointer: the compiler can neither
//  inline it nor prove it cannot fault, and the call gets a real scope entry.
//  Proven offline by psychies/tests/test_seh.cpp (built with the build's own
//  clang-cl and flags) and in winmm.dll's .pdata.
//
//  Declarations for every TU; the ONE definition is emitted where
//  PNR_SAFE_MEM_IMPL is defined before the include (anim-hooks.cpp, and the
//  offline test).
//
//  RULE : never dereference a game pointer inside __try. Read it with
//  Rd/Wr/SafeRW/CopyJointName; keep __try only around a CALL into game code
//  (a vtable slot or engine function whose pointer was itself read with Rd).
// ============================================================================
#pragma once
#include <Windows.h>
#include <Psapi.h>   // QueryWorkingSetEx
#include <cstddef>
#include <cstdint>
#include <cstring>

static inline bool San(uintptr_t p) { return p >= 0x10000 && p < 0x7FFFFFFFFFFFull; }

// Copies n bytes between a game address and buf. False (never a crash) on an unusable
// address or an access violation. A failed read may leave buf partly written.
bool SafeRW(uintptr_t a, void* buf, size_t n, bool write);
// Copies the NUL-terminated string at p into out (cap bytes, always terminated). False when
// p is unusable, faults, is empty, or does not fit.
bool CopyJointName(const char* p, char* out, size_t cap);

// Typed guarded load/store: Rd returns T{} on an unusable address or a fault.
template<class T> inline T Rd(uintptr_t a) { T v{}; if (San(a)) SafeRW(a, &v, sizeof(T), false); return v; }
template<class T> inline bool Wr(uintptr_t a, T v) { return San(a) && SafeRW(a, &v, sizeof(T), true); }

// the PAGE_* protection of the one page at a, 0 when it is not resident (free, reserved, guard, no-access,
// paged out: ask VirtualQuery). VirtualQuery walks every resident page up to the end of the region to fill RegionSize
// (5-9 ms per GB), this costs 0.5 us. It never touches the page.
inline DWORD ResidentProtect(uintptr_t a)
{
    PSAPI_WORKING_SET_EX_INFORMATION ws{};
    ws.VirtualAddress = reinterpret_cast<void*>(a);
    if (!QueryWorkingSetEx(GetCurrentProcess(), &ws, sizeof ws) || !ws.VirtualAttributes.Valid) return 0;
    return static_cast<DWORD>(ws.VirtualAttributes.Win32Protection);
}

#ifdef PNR_SAFE_MEM_IMPL
namespace safemem_detail {
    // memcpy, not a byte loop (TRS chunks are 768 B). Still only ever reached through the volatile
    // g_rawCopyFn call inside SafeRW's __try, so a fault anywhere in here is caught there (test_seh ChunkCopy).
    __declspec(noinline) void RawMemCopy(void* dst, const void* src, size_t n)
    {
        std::memcpy(dst, src, n);
    }
    // length copied, or SIZE_MAX when no terminator within cap - 1 bytes (out stays terminated)
    __declspec(noinline) size_t RawStrCopy(char* out, const char* p, size_t cap)
    {
        const volatile char* s = p;
        size_t i = 0;
        for (; i + 1 < cap; ++i) { const char ch = s[i]; out[i] = ch; if (!ch) return i; }
        out[i] = 0;
        return s[i] ? SIZE_MAX : i;
    }
    void (*volatile g_rawCopyFn)(void*, const void*, size_t) = &RawMemCopy;
    size_t (*volatile g_rawStrFn)(char*, const char*, size_t) = &RawStrCopy;
}

__declspec(noinline) bool SafeRW(uintptr_t a, void* buf, size_t n, bool write)
{
    if (!San(a) || !buf || !n || n > 0x7FFFFFFFFFFFull - a) return false;
    __try {
        if (write) safemem_detail::g_rawCopyFn(reinterpret_cast<void*>(a), buf, n);
        else safemem_detail::g_rawCopyFn(buf, reinterpret_cast<const void*>(a), n);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

__declspec(noinline) bool CopyJointName(const char* p, char* out, size_t cap)
{
    if (!out || cap < 2) return false;
    out[0] = 0;
    if (!San(reinterpret_cast<uintptr_t>(p))) return false;
    size_t len = SIZE_MAX;
    __try { len = safemem_detail::g_rawStrFn(out, p, cap); }
    __except (EXCEPTION_EXECUTE_HANDLER) { out[0] = 0; return false; }
    return len != SIZE_MAX && len > 0;
}
#endif
