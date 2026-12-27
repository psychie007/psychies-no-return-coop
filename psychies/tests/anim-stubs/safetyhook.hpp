// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
// test_animmove: the engine functions behind the anim hooks are plain callbacks, nothing is patched
#pragma once
#include <cstdint>
struct SafetyHookContext {};
struct SafetyHookMid {};
struct SafetyHookInline {
    uintptr_t (*fn)(uintptr_t) = nullptr;
    template<class R, class... A> R unsafe_call(uintptr_t a, A...) { return fn ? (R)fn(a) : R{}; }
    template<class R, class... A> R unsafe_call(A*...) { return R{}; }
    explicit operator bool() const { return true; }
};
namespace safetyhook {
struct MidHook {};
using MidHookFn = void (*)(SafetyHookContext&);
inline MidHook create_mid(void*, MidHookFn) { return {}; }
template<class... A> SafetyHookInline create_inline(A...) { return {}; }
}
