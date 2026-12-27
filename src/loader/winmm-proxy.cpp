// Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
#include "winmm-proxy.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <atomic>
#include <cstring>

#include "winmm_names.inc"

extern "C" IMAGE_DOS_HEADER __ImageBase;
extern "C" void* g_to1WinmmFns[TO1_WINMM_COUNT];
void* g_to1WinmmFns[TO1_WINMM_COUNT];

extern "C" unsigned __int64 To1WinmmUnavailable();
unsigned __int64 To1WinmmUnavailable() {
	return 0;
}

namespace {
	std::atomic<HMODULE> g_real{nullptr};

	size_t Length(const wchar_t* text) {
		size_t n = 0;
		while (text[n]) ++n;
		return n;
	}

	bool Append(wchar_t* buffer, size_t capacity, size_t& used, const wchar_t* tail) {
		const size_t n = Length(tail);
		if (used + n + 1 > capacity) return false;
		for (size_t i = 0; i <= n; ++i) buffer[used + i] = tail[i];
		used += n;
		return true;
	}
}

namespace winmm_proxy {

	void ResolveReal() {
		wchar_t path[MAX_PATH];
		const UINT n = GetSystemDirectoryW(path, MAX_PATH);
		if (n == 0 || n >= MAX_PATH) return;

		size_t used = n;
		if (!Append(path, MAX_PATH, used, L"\\winmm.dll")) return;

		// Only this worker loads the DLL. A call from another DLL's process attach
		// must never wait for the worker or recursively enter LoadLibrary.
		HMODULE real = LoadLibraryW(path);
		if (real && real != reinterpret_cast<HMODULE>(&__ImageBase)) {
			g_real.store(real, std::memory_order_release);
		}
	}
}

extern "C" void* To1ResolveWinmm(unsigned byteOffset) {
	const unsigned index = byteOffset / sizeof(void*);
	const char* name = kTo1WinmmNames[index];
	void* fallback = reinterpret_cast<void*>(&To1WinmmUnavailable);
	HMODULE real = g_real.load(std::memory_order_acquire);
	if (!real) {
		// Never cache a transient miss. The next call can use the real DLL.
		if (std::strcmp(name, "timeGetTime") == 0)
			return reinterpret_cast<void*>(&GetTickCount);
		return fallback;
	}
	const DWORD error = GetLastError();
	void* fn = reinterpret_cast<void*>(GetProcAddress(real, name));
	if (!fn) fn = fallback;
	InterlockedExchangePointer(&g_to1WinmmFns[index], fn);
	SetLastError(error);
	return fn;
}
