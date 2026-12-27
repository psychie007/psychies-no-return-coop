// Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
#pragma once

#include <windows.h>
#include <atomic>
#include <safetyhook.hpp>

namespace boot {
	bool SupportedBuild(HMODULE game);
	bool WriteCode(HMODULE game, uintptr_t address, const void* bytes, size_t size);

	// The pinned SafetyHook activates a detour before returning its trampoline.
	// Publish each permanent hook independently, immediately after assignment.
	template<SafetyHookInline& Hook>
	inline std::atomic<bool> ready{false};

	template<SafetyHookInline& Hook>
	void Install(auto target, auto detour) {
		Hook = safetyhook::create_inline(target, detour);
		ready<Hook>.store(true, std::memory_order_release);
	}

	template<SafetyHookInline& Hook>
	void AwaitHook() {
		while (!ready<Hook>.load(std::memory_order_acquire)) YieldProcessor();
	}

	bool InitCore(HMODULE gameModule, HMODULE selfModule);
}
