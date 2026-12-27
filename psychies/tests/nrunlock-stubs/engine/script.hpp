// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#pragma once
// test stand-in for engine/script.hpp, only for src/coop/nrunlock.cpp in test_nrgate (run-tests.bat).
// DC::Call goes to StubDcCall, which test_nrgate.cpp defines (the hooked stat-value? native).
#include <cstddef>
#include <cstdint>

uint64_t StubDcCall(const char* name, uint64_t arg);

namespace DC {
    template <size_t N> struct StubName {
        char s[N];
        constexpr StubName(const char (&a)[N]) { for (size_t i = 0; i < N; ++i) s[i] = a[i]; }
    };
    template <StubName name> uint64_t Call(uint64_t arg) { return StubDcCall(name.s, arg); }
}
