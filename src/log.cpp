// Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
#include "log.hpp"
#include "log-scrub.hpp"
#include "safe-mem.hpp"   // SafeRW for LogStack

#include <Windows.h>
#include <share.h>
#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <intrin.h>
#include <mutex>

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace to1log {

	namespace {
		constexpr size_t kMaxFile = 8u << 20;   // bytes per game start; crash lines still go in after that
		std::timed_mutex s_lock;                // timed: the crash filter can run on the thread that holds it
		FILE* s_file = nullptr;
		bool s_initTried = false;
		size_t s_written = 0;
		HiddenName s_names[8] = {};
		int s_nameNext = 0;
		int s_hooks = 0, s_hooksFailed = 0;

		// Is this name also a word of our own log ("enemy", "Ellie")? Then it stays: marking it everywhere would wreck the
		// log and point at the name. All our texts are in this DLL's read-only data.
		bool OwnWord(const char* name) {
			const char* base = reinterpret_cast<const char*>(&__ImageBase);
			const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + __ImageBase.e_lfanew);
			const IMAGE_SECTION_HEADER* s = IMAGE_FIRST_SECTION(nt);
			for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++s)
				if (!memcmp(s->Name, ".rdata", 7) && HasWord(base + s->VirtualAddress, s->Misc.VirtualSize, name)) return true;
			return false;
		}

		void Hide(const char* name, const char* as) {
			if (!name || strlen(name) < 3) return;      // one or two letters are in every line
			HiddenName h{};
			strncpy_s(h.text, name, _TRUNCATE);
			for (const HiddenName& k : s_names) if (!strcmp(k.text, h.text)) return;
			h.as = OwnWord(h.text) ? nullptr : as;
			s_names[s_nameNext < 8 ? s_nameNext : 4 + s_nameNext % 4] = h;      // the first four (this PC, this player) never make room
			++s_nameNext;
		}

		void OpenFile() {
			s_initTried = true;
			char env[128];
			for (const char* var : { "USERNAME", "COMPUTERNAME" })
				if (const DWORD l = GetEnvironmentVariableA(var, env, sizeof env); l && l < sizeof env) Hide(env, "<pc>");
			wchar_t path[MAX_PATH];   // wide: a folder can have letters that this PC's code page lacks
			const DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
			if (n == 0 || n >= MAX_PATH) return;
			wchar_t* slash = nullptr;
			for (wchar_t* p = path; *p; ++p)
				if (*p == '\\' || *p == '/') slash = p;
			if (!slash) return;
			slash[1] = 0;
			wcscat_s(path, L"tlou2-coop.log");
			// Keep the previous game session's log as tlou2-coop.prev.log, so restarting the game
			// (to check a save, after a crash) does not wipe what happened before.
			wchar_t prev[MAX_PATH];
			wcscpy_s(prev, path);
			wcscpy_s(prev + (slash + 1 - path), MAX_PATH - (slash + 1 - path), L"tlou2-coop.prev.log");
			MoveFileExW(path, prev, MOVEFILE_REPLACE_EXISTING);
			s_file = _wfsopen(path, L"w", _SH_DENYWR);
		}

		LPTOP_LEVEL_EXCEPTION_FILTER s_prevFilter = nullptr;
		volatile long s_crashLogged = 0;

		// "exe+1A2B3C", "winmm.dll+1A2B", or the bare address outside every module
		void Where(DWORD64 a, char* out, size_t n) {
			HMODULE m = nullptr;
			if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
					reinterpret_cast<LPCSTR>(a), &m) || !m) {
				snprintf(out, n, "%016llX", a);
				return;
			}
			char path[MAX_PATH] = "?";
			const char* name = "exe";
			if (m != GetModuleHandleA(nullptr)) {
				GetModuleFileNameA(m, path, MAX_PATH);
				name = path;
				for (const char* p = path; *p; ++p) if (*p == '\\' || *p == '/') name = p + 1;
			}
			snprintf(out, n, "%s+%llX", name, a - reinterpret_cast<DWORD64>(m));
		}

		// Unwind with each module's own unwind data; a frame without any is a leaf (return address at rsp).
		void LogStack(CONTEXT u) {
			char at[MAX_PATH + 32];
			__try {
				for (int i = 0; i < 24 && u.Rip; ++i) {
					Where(u.Rip, at, sizeof at);
					Printf("[crash]   #%d %s\n", i, at);
					DWORD64 imageBase = 0;
					if (PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(u.Rip, &imageBase, nullptr)) {
						void* handlerData = nullptr;
						DWORD64 frame = 0;
						RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, u.Rip, fn, &u, &handlerData, &frame, nullptr);
					} else {
						// SafeRW, clang's __try covers calls only, so a bad rsp here faulted inside the filter (safe-mem.hpp)
						if (!SafeRW(u.Rsp, &u.Rip, sizeof u.Rip, false)) { Printf("[crash]   (stack unreadable past here)\n"); break; }
						u.Rsp += 8;
					}
				}
			} __except (EXCEPTION_EXECUTE_HANDLER) {
				Printf("[crash]   (stack unreadable past here)\n");
			}
		}

		LONG WINAPI CrashFilter(EXCEPTION_POINTERS* ep) {
			// a stack overflow has no stack left for logging
			if (ep && ep->ExceptionRecord && ep->ContextRecord && ep->ExceptionRecord->ExceptionCode != EXCEPTION_STACK_OVERFLOW
				&& _InterlockedExchange(&s_crashLogged, 1) == 0) {
				const EXCEPTION_RECORD& er = *ep->ExceptionRecord;
				const CONTEXT& c = *ep->ContextRecord;
				char at[MAX_PATH + 32];
				Where(reinterpret_cast<DWORD64>(er.ExceptionAddress), at, sizeof at);
				if (er.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er.NumberParameters >= 2)
					Printf("[crash] access violation (%s %016llX) at %s, thread %lu\n",
						er.ExceptionInformation[0] == 1 ? "write" : er.ExceptionInformation[0] == 8 ? "execute" : "read",
						static_cast<unsigned long long>(er.ExceptionInformation[1]), at, GetCurrentThreadId());
				else
					Printf("[crash] exception %08lX at %s, thread %lu\n", er.ExceptionCode, at, GetCurrentThreadId());
				const struct { const char* name; DWORD64 v; } regs[] = {
					{ "rax", c.Rax }, { "rbx", c.Rbx }, { "rcx", c.Rcx }, { "rdx", c.Rdx }, { "rsi", c.Rsi }, { "rdi", c.Rdi }, { "rbp", c.Rbp }, { "rsp", c.Rsp },
					{ "r8", c.R8 }, { "r9", c.R9 }, { "r10", c.R10 }, { "r11", c.R11 }, { "r12", c.R12 }, { "r13", c.R13 }, { "r14", c.R14 }, { "r15", c.R15 } };
				char line[256];
				int n = 0;
				for (int i = 0; i < 16; ++i) {
					bool text = true;                   // eight letters of some string: could be a piece of a name or a path
					for (DWORD64 v = regs[i].v, k = 0; k < 8; ++k, v >>= 8) text = text && (v & 0xFF) >= 0x20 && (v & 0xFF) < 0x7F;
					n += text ? snprintf(line + n, sizeof line - n, " %s=(text)", regs[i].name)
						: snprintf(line + n, sizeof line - n, " %s=%016llX", regs[i].name, regs[i].v);
					if (i % 8 == 7) { Printf("[crash]%s\n", line); n = 0; }
				}
				LogStack(c);
			}
			return s_prevFilter ? s_prevFilter(ep) : EXCEPTION_CONTINUE_SEARCH;
		}
	}

	void InstallCrashLog() {
		const LPTOP_LEVEL_EXCEPTION_FILTER prev = SetUnhandledExceptionFilter(CrashFilter);
		if (prev != CrashFilter) s_prevFilter = prev;
	}

	void HideName(const char* name, const char* as) {
		std::lock_guard<std::timed_mutex> g(s_lock);
		Hide(name, as);
	}

	void Hook(const char* what, bool ok) {
		++s_hooks;
		if (ok) return;
		++s_hooksFailed;
		Printf("[hooks] NOT installed: %s\n", what);
	}

	void HookSummary() {
		Printf("[hooks] %d of %d game hooks installed\n", s_hooks - s_hooksFailed, s_hooks);
	}

	void Printf(const char* fmt, ...) {
		char buf[2048], line[2048];
		va_list ap;
		va_start(ap, fmt);
		const int len = vsnprintf(buf, sizeof(buf), fmt, ap);
		va_end(ap);
		if (len < 0) return;
		SYSTEMTIME st;
		GetSystemTime(&st);                             // UTC: the logs of two PCs line up, and the time zone stays private
		const int stamp = snprintf(line, sizeof line, "%02u:%02u:%02u.%03u ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
		std::unique_lock<std::timed_mutex> g(s_lock, std::chrono::milliseconds(s_crashLogged ? 50 : 500));
		if (!s_initTried)
			OpenFile();
		if (!s_file) return;
		const size_t n = stamp + ScrubLine(buf, line + stamp, sizeof line - stamp, s_names, static_cast<int>(std::size(s_names)));
		if (!s_crashLogged && s_written >= kMaxFile) return;
		if (s_written < kMaxFile && s_written + n >= kMaxFile) fputs("(the log is full: only a crash is written from here on)\n", s_file);
		s_written += n;
		fwrite(line, 1, n, s_file);
		fflush(s_file);                                 // to Windows: the last line survives a crash of the game
	}
}
