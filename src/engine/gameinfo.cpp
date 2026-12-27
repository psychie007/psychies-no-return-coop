// Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
// Parts from NdGameSdk (https://github.com/VIPO777/NdGameSdk), Copyright (c) 2025 ChartedClickers. MIT, see licenses/ndgamesdk-LICENSE.txt.
#include "engine/gameinfo.hpp"
#include "engine/patterns.hpp"
#include "engine/memory.hpp"
#include "log.hpp"

namespace engine {

	static uintptr_t** s_ComponentTable{};

	void* GetEngineComponent(size_t index) {
		if (!s_ComponentTable) return nullptr;
		return s_ComponentTable[index];
	}

	bool InitGameInfo(HMODULE gameModule)
	{
		// EngineComponents table (the game info is entry 0).
		s_ComponentTable = (uintptr_t**)Utility::ReadLEA32(gameModule, Patterns::EngineComponents_s_table, 3, 7);

		if (!s_ComponentTable) {
			TO1_LOG("[gameinfo] FATAL: EngineComponents_s_table not found.\n");
			return false;
		}

		return true;
	}
}
