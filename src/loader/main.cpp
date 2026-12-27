// Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
#include "config.hpp"
#include "boot.hpp"
#include "winmm-proxy.hpp"

#include "log.hpp"
#include "coop/version.hpp"

#include <windows.h>

static DWORD WINAPI Initialize(void* context) {
	// Thread startup is serialized with process attach. Never wait for it in DllMain.
	winmm_proxy::ResolveReal();
	auto self = static_cast<HMODULE>(context);
	HMODULE game = GetModuleHandleA(nullptr);

	// launcher.exe, crs-handler.exe and crs-video.exe in the game folder load this DLL too: only the game gets the mod.
	if (GetModuleHandleA("tlou-ii.exe") != game)
		return FALSE;

	if (!boot::SupportedBuild(game)) {
		TO1_LOG("This game version is not supported (made for the Steam version 1.6.0). The mod stays off.\n");
		MessageBoxA(nullptr,
			"This game version is not supported, so the co-op mod stays off.\n"
			"The game itself runs normally.\n\n"
			"The mod is made for The Last of Us Part II Remastered 1.6.0 on Steam. Get a newer version of the mod, "
			"or remove winmm.dll from the game folder.",
			"Psychies No Return Co-op", MB_OK | MB_ICONINFORMATION | MB_TOPMOST | MB_SETFOREGROUND);
		return FALSE;
	}

	SYSTEMTIME st;
	GetSystemTime(&st);
	TO1_LOG("[coop] Psychies No Return Co-op, %s | %04u-%02u-%02u, all times in this file are UTC\n", coop::version::kPsyBuild, st.wYear, st.wMonth, st.wDay);
	to1log::InstallCrashLog();

	if (!boot::InitCore(game, self))
		return FALSE;

	return TRUE;
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID) {
	if (reason == DLL_PROCESS_ATTACH) {
		DisableThreadLibraryCalls(hModule);
		if (HANDLE worker = CreateThread(nullptr, 0, Initialize, hModule, 0, nullptr))
			CloseHandle(worker);
	}
	return TRUE;
}
