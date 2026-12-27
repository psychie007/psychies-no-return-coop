// Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
// Parts from NdGameSdk (https://github.com/VIPO777/NdGameSdk), Copyright (c) 2025 ChartedClickers, author icemesh. MIT, see licenses/ndgamesdk-LICENSE.txt.
#pragma once

#include "sid/sid.hpp"

// The mod ships no name table: a string id has no readable name, the log prints its hash.
namespace NdGameSdk::Sidbase {
	constexpr bool g_bSidbaseAvailable = false;
	inline const char* StringIdToStringInternal(StringId64) { return nullptr; }
}
