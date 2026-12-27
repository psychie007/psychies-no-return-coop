// Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
#pragma once

// tlou2-coop.log next to the game exe: always on, only on this PC, and safe to post in public. No call may print a name,
// an id of Steam, an address or a path ("host" / "partner" / "you" instead); Printf also scrubs every line (log-scrub.hpp).
#include <cstdio>
#include <cstring>
namespace to1log {
#if defined(__clang__)
    __attribute__((format(printf, 1, 2)))   // compile-time format checks (the MSVC-built tests skip it)
#endif
    void Printf(const char* fmt, ...);
    void HideName(const char* name, const char* as);   // a name this PC knows: the log shows `as` for it
    // A character name for the log: the game's own is "#" and its id, anything else was typed by a player into look=.
    inline const char* LookText(const char* look)
    {
        return look[0] == '#' && std::strspn(look + 1, "0123456789ABCDEFabcdef") == 16 && !look[17] ? look : "typed by hand";
    }
    void Hook(const char* what, bool ok);              // one game hook: only a failure gets its own line
    void HookSummary();
    // an unhandled crash writes its address (exe+offset), registers and call stack here, then the
    // previous handler (the game's / Windows error reporting) runs as before. Safe to call again later.
    void InstallCrashLog();
}
#define TO1_LOG(...) ::to1log::Printf(__VA_ARGS__)
