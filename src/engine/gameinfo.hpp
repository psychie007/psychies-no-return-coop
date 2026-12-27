// Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
// Parts from NdGameSdk (https://github.com/VIPO777/NdGameSdk), Copyright (c) 2025 ChartedClickers. MIT, see licenses/ndgamesdk-LICENSE.txt.
#pragma once

#include <Windows.h>
#include <cstddef>

namespace engine {
	bool InitGameInfo(HMODULE gameModule);
	void* GetEngineComponent(size_t index);
}
