// Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
// Parts from NdGameSdk (https://github.com/VIPO777/NdGameSdk), Copyright (c) 2025 ChartedClickers. MIT, see licenses/ndgamesdk-LICENSE.txt.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace Patterns {

	struct Pattern {
		const uint16_t* data{};
		size_t size{};
		const wchar_t* name{};
		size_t offset{};
	};

	namespace detail {
		constexpr uint16_t kWildcard = 0x100;

		template <typename CharT>
		constexpr bool IsSpace(CharT c) { return c == ' ' || c == '\t'; }

		template <typename CharT>
		constexpr int HexDigit(CharT c) {
			if (c >= '0' && c <= '9') return static_cast<int>(c - '0');
			if (c >= 'a' && c <= 'f') return static_cast<int>(c - 'a') + 10;
			if (c >= 'A' && c <= 'F') return static_cast<int>(c - 'A') + 10;
			return -1;
		}

		template <typename CharT, size_t N>
		consteval size_t CountTokens(const CharT (&s)[N]) {
			size_t count = 0;
			bool inToken = false;
			for (size_t i = 0; i + 1 < N; ++i) {
				if (IsSpace(s[i])) inToken = false;
				else if (!inToken) { inToken = true; ++count; }
			}
			return count;
		}

		template <size_t Count, typename CharT, size_t N>
		consteval std::array<uint16_t, Count> Encode(const CharT (&s)[N]) {
			std::array<uint16_t, Count> out{};
			size_t index = 0;
			size_t i = 0;
			while (i + 1 < N) {
				if (IsSpace(s[i])) { ++i; continue; }
				uint16_t value = 0;
				if (s[i] == '?') {
					value = kWildcard;
					while (i + 1 < N && s[i] == '?') ++i;
				} else {
					const int hi = HexDigit(s[i]);
					const int lo = (i + 2 < N) ? HexDigit(s[i + 1]) : -1;
					const bool terminated = (i + 3 >= N) || IsSpace(s[i + 2]);
					if (hi < 0 || lo < 0 || !terminated) throw "malformed pattern byte";
					value = static_cast<uint16_t>(hi * 16 + lo);
					i += 2;
				}
				if (index >= Count) throw "pattern token overflow";
				out[index] = value;
				++index;
			}
			if (index != Count) throw "pattern token underflow";
			return out;
		}
	}

#define TO1_WIDEN_(s) L##s

#define TO1_PATTERN(Name, Sig, ...) \
	inline constexpr auto Name##_bytes = ::Patterns::detail::Encode<::Patterns::detail::CountTokens(Sig)>(Sig); \
	inline constexpr ::Patterns::Pattern Name{ Name##_bytes.data(), Name##_bytes.size(), TO1_WIDEN_(#Name) __VA_OPT__(,) __VA_ARGS__ }

	TO1_PATTERN(EngineComponents_s_table, L"48 89 74 24 20 41 54 41 56 41 57 48 83 ec 30 8b f1 45 8b f8 4c 8d 25 ?? ?? ?? ?? 4c 8b f2 48 85 d2 0f 84 ?? ?? ?? ??", +0x14);
	TO1_PATTERN(CommonGame_CommonGameLoop_GameDebugUpdate, L"48 8d 4d 08 e8 ?? ?? ?? ?? c7 44 24 30 01 00 00 00 4c", +0x51);
	TO1_PATTERN(WindowContext_WindowContext, L"48 89 5c 24 18 48 89 6c 24 20 56 48 83 ec 30 80 3d ?? ?? ?? ?? 00 49 8b f0 48 63 ea 48 8b d9 74 ?? 33 c0 c7 01 ff ff ff ff 48 89 41 08 48 89 41 10 48 89 41 18 48 8b c1 c7 41 20 ff ff ff ff 48 8b 5c 24 50 48 8b 6c 24 58");
	TO1_PATTERN(FrameParams_GetFrameParams, L"40 57 48 83 ec 30 48 8b 05 ?? ?? ?? ?? 48 33 c4 48 89 44 24 28 e8 ?? ?? ?? ?? 0f b6 f8 84 c0 74 ?? 48 8d 54 24 20 b9 02 00 00 00 e8 ?? ?? ?? ?? 84 c0 74 ?? 48 8b 44 24 20 48 8b 4c 24 28 48 33 cc e8 ?? ?? ?? ?? 48 83 c4 30 5f c3");
	TO1_PATTERN(Text_textPrintV, L"4c 8b dc 48 83 ec 58 c5 fa 10 84 24 80 00 00 00 49 8d 43 40 49 89 43 f0 49 8b 43 38 49 89 43 e8 33 c0 89 44 24 38 89 44 24 30 8b 84 24 88 00 00 00 89 44 24 28 c5 fa 11 44 24 20");
	TO1_PATTERN(Text2_GetTextWidthHeight, L"4c 8b dc 53 56 57 48 81 ec f0 00 00 00 c4 c1 78 29 73 d8 48 8b 05 ?? ?? ?? ?? 48 33 c4 48 89 84 24 d0 00 00 00 33 c0 48 8b f1 48 8d 4c 24 40 41 89 43 a0 49 89 43 a8 49 8b f8 c5 f8 28 f3 8b da");
	TO1_PATTERN(DMENU_DrawRectangle, L"48 83 ec 58 8b 01 c5 fa 10 41 10 c5 fa 10 59 0c c5 fa 10 51 08 c5 fa 10 49 04 48 c7 44 24 48 00 00 00 00 48 8d 0d ?? ?? ?? ?? c6 44 24 40 01 c7 44 24 38 04 00 00 00 c7 44 24 30 0b 00 00 00 89 44 24 28 c5 fa 11 44 24 20 e8 ?? ?? ?? ?? 48 83 c4 58 c3");
	TO1_PATTERN(ScriptManager_Lookup, L"40 53 48 83 ec 20 48 8b da e8 e2 f5 ff ff 48 85 c0 75 09 48 8b c3 48 83 c4 20 5b c3 48 8b 00 48");
	TO1_PATTERN(ScriptManager_LookupInModule, L"48 89 5c 24 08 48 89 6c 24 10 57 48 83 ec 20 48 8b d9 33 ed 48 85 c9 0f 84 ?? ?? ?? ?? 48 b8 ca de 18 72 18 1c ?? ?? ?? ??");
	TO1_PATTERN(LoadActorByName, L"48 89 5c 24 08 48 89 6c 24 10 48 89 74 24 18 57 48 83 ec 50 40 32 ff 41 0f b6 e8 48 8b f1 bb 02 00 00 00");
	TO1_PATTERN(LookupObject, L"40 53 56 57 48 83 EC 40 48 8B 05 E9 2A C4 01 48 33 C4 48 89 44 24 30 48 63 41 0C 8B DA 48 8B F9");
	TO1_PATTERN(LevelDefDebugBreak, L"e8 81 ad 77 ff cc 48 85 f6 0f 84 93 00 00 00 33 c9 ff d6 e9 8a 00 00 00 48 85 db 75 68 e8 e4 b3 77");

}
