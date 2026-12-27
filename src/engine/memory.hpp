// Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
// Parts from NdGameSdk (https://github.com/VIPO777/NdGameSdk), Copyright (c) 2025 ChartedClickers. MIT, see licenses/ndgamesdk-LICENSE.txt.
#pragma once

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

#include <safetyhook.hpp>

#include "engine/patterns.hpp"

// A failed startup assertion (always_assert_ has logged and shown it) ends the game cleanly.
// (Twelve Weeks hung the game forever here unless a debugger was attached.)
#if NDEBUG
#define BREAK() __fastfail(7 /* FAST_FAIL_FATAL_APP_EXIT */);
#else
#define BREAK() __debugbreak();
#endif

namespace Assertion
{
    void always_assert_(const char* reason, size_t line_num, const char* msg = nullptr);
    #define always_assert(reason, message) if (reason) { Assertion::always_assert_(#reason, __LINE__, message); BREAK() }
}

#define FUNCTION_PTR(return_type, func_name, func_addr, ...) \
    always_assert(func_addr == 0, "Unable to resolve " #return_type " " #func_name "(" #__VA_ARGS__ ")" "!"); \
    typedef return_type (*func_name##_t)(__VA_ARGS__); \
    func_name##_t func_name = (func_name##_t)(void*)(func_addr)

#define TYPEDEF_EXTERN_FUNCTION_PTR(ret_type, func_name, ...) \
    typedef ret_type (*func_name##_ptr)(__VA_ARGS__); \
    extern func_name##_ptr func_name

#define INIT_FUNCTION_PTR(func_name) \
    func_name##_ptr func_name = nullptr

namespace Utility::memory
{
    class Pattern {
    public:
        Pattern() = delete;
        explicit Pattern(const Patterns::Pattern& pattern);
        ~Pattern() = default;

        uint8_t* find(std::uint8_t* scanBytes, size_t sizeOfImage);
        uint8_t* find(HMODULE module);
        std::wstring patternName() const noexcept { return m_name; }

    private:
        std::wstring m_name;
        std::vector<int32_t> m_pattern;
    };

    std::optional<size_t> get_module_size(HMODULE module);
}

namespace Utility
{
    uintptr_t FindAndPrintPattern(HMODULE module, const Patterns::Pattern& pattern);
    uintptr_t ReadLEA32(HMODULE module, const Patterns::Pattern& pattern, size_t lea_size, size_t lea_opcode_size);
    safetyhook::MidHook MakeMidHook(void* source_target, safetyhook::MidHookFn target_jmp, const wchar_t* source_name, const wchar_t* hook_name);
}
