// Parts from NdGameSdk (https://github.com/VIPO777/NdGameSdk), Copyright (c) 2025 ChartedClickers. MIT, see licenses/ndgamesdk-LICENSE.txt. Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
#include "engine/memory.hpp"
#include "engine/patterns.hpp"
#include "loader/config.hpp"
#include "log.hpp"

#pragma comment(lib, "user32.lib")

namespace Assertion
{
    void always_assert_(const char* reason, size_t line_num, const char* msg)
    {
        char message[2048]{};
        _snprintf_s(message, sizeof(message),
            "ASSERTION: %s%s%s\n"
            "\n"
            "Line: %zu",
            reason,
            msg ? "\nMessage: " : "",
            msg ? msg : "",
            line_num);

        MessageBoxA(nullptr, message, PROJECT_NAME " Assertion Failure", MB_ICONERROR | MB_OK);
        TO1_LOG("%s\n", message);
    }
}

namespace Utility::memory
{
    std::optional<size_t> get_module_size(HMODULE module)
    {
        if (module == nullptr) { return {}; }

        auto dosHeader = (PIMAGE_DOS_HEADER)module;

        if (dosHeader->e_magic != IMAGE_DOS_SIGNATURE) {
            return {};
        }

        auto ntHeaders = (PIMAGE_NT_HEADERS)((uintptr_t)dosHeader + dosHeader->e_lfanew);

        if (ntHeaders->Signature != IMAGE_NT_SIGNATURE) {
            return {};
        }

        return ntHeaders->OptionalHeader.SizeOfImage;
    }

    Pattern::Pattern(const Patterns::Pattern& pattern) : m_name{ pattern.name ? pattern.name : L"" }
    {
        m_pattern.resize(pattern.size);
        for (size_t i = 0; i < pattern.size; ++i) {
            m_pattern[i] = pattern.data[i] == Patterns::detail::kWildcard ? -1 : pattern.data[i];
        }
    }

    uint8_t* Pattern::find(std::uint8_t* scanBytes, size_t sizeOfImage)
    {
        auto s = m_pattern.size();
        auto d = m_pattern.data();

        if (sizeOfImage < s) { return {}; }

        for (auto i = 0ull; i < sizeOfImage - s; ++i) {
            bool found = true;
            for (auto j = 0ul; j < s; ++j) {
                if (scanBytes[i + j] != d[j] && d[j] != -1) {
                    found = false;
                    break;
                }
            }
            if (found) {
                return &scanBytes[i];
            }
        }

        return {};
    }

    uint8_t* Pattern::find(HMODULE module)
    {
        auto sizeOfImage = get_module_size(module);

        if (sizeOfImage.has_value()) {
            auto scanBytes = reinterpret_cast<std::uint8_t*>(module);
            return find(scanBytes, sizeOfImage.value());
        }

        return nullptr;
    }
}

namespace Utility {

    using memory::Pattern;

    static void LogPatternFailed(const wchar_t* name)
    {
        TO1_LOG("%ls: pattern not found\n", name);
    }

    uintptr_t FindAndPrintPattern(HMODULE module, const Patterns::Pattern& pattern)
    {
        Pattern patternBytes{ pattern };
        const uintptr_t Address_Result = (uintptr_t)patternBytes.find(module);
        if (!Address_Result)
        {
            LogPatternFailed(pattern.name);
            return NULL;
        }

        return Address_Result + pattern.offset;
    }

    uintptr_t ReadLEA32(HMODULE module, const Patterns::Pattern& pattern, size_t lea_size, size_t lea_opcode_size)
    {
        Pattern patternBytes{ pattern };
        const uintptr_t Address_Result = (uintptr_t)patternBytes.find(module);
        if (!Address_Result)
        {
            LogPatternFailed(pattern.name);
            return NULL;
        }

        const uintptr_t Patch_Address = Address_Result + pattern.offset;
        const int32_t lea_offset = *(int32_t*)(lea_size + Patch_Address);
        return Patch_Address + lea_offset + lea_opcode_size;
    }

    safetyhook::MidHook MakeMidHook(void* source_target, safetyhook::MidHookFn target_jmp, const wchar_t* source_name, const wchar_t* hook_name)
    {
        always_assert(!source_target || !target_jmp, "MakeMidHook: null target or hook");

        auto mid_hook = safetyhook::MidHook::create(source_target, target_jmp);

        if (!mid_hook.has_value()) {
            TO1_LOG("Failed to create MidHook for %ls: %d\n", hook_name,
                static_cast<int>(mid_hook.error().type));
            return {};
        }

        return std::move(*mid_hook);
    }
}
