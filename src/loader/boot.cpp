// Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
#include "boot.hpp"
#include "config.hpp"

#include "engine/patterns.hpp"
#include "engine/memory.hpp"
#include "engine/gameinfo.hpp"
#include "engine/script.hpp"
#include "engine/draw.hpp"
#include "log.hpp"
#include "safe-mem.hpp"
#include "net-patches.hpp"

#include <safetyhook.hpp>
#include <cstdio>
#include <cstring>   // memcmp
#include <net-common.hpp>

extern bool multiplayer;   // match.cpp: true while a co-op session runs

void NetTick();

namespace boot {

	static DWORD SupportedImageSize(HMODULE game) {
		if (!game || game != GetModuleHandleW(nullptr)) return 0;
		const auto base = reinterpret_cast<uintptr_t>(game);
		const auto dos = Rd<IMAGE_DOS_HEADER>(base);
		if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0 || dos.e_lfanew >= 0x1000) return 0;
		const auto nt = Rd<IMAGE_NT_HEADERS64>(base + dos.e_lfanew);
		if (nt.Signature != IMAGE_NT_SIGNATURE || nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
			nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
			nt.FileHeader.TimeDateStamp != 0x687DF976 || nt.OptionalHeader.SizeOfImage < 0x824CBDC)
			return 0;
		return nt.OptionalHeader.SizeOfImage;
	}

	bool SupportedBuild(HMODULE game) {
		return SupportedImageSize(game) != 0;
	}

	bool WriteCode(HMODULE game, uintptr_t address, const void* bytes, size_t size) {
		const auto imageSize = SupportedImageSize(game);
		const auto offset = address - reinterpret_cast<uintptr_t>(game);
		if (!bytes || !size || offset >= imageSize || size > imageSize - offset) return false;
		auto* target = reinterpret_cast<void*>(address);
		DWORD old{}, ignored{};
		if (!VirtualProtect(target, size, PAGE_EXECUTE_READWRITE, &old)) return false;
		const bool written = SafeRW(address, const_cast<void*>(bytes), size, true);
		const BOOL restored = VirtualProtect(target, size, old, &ignored);
		const BOOL flushed = FlushInstructionCache(GetCurrentProcess(), target, size);
		return written && restored && flushed;
	}

	static SafetyHookInline gLevelResetHook;
	static void (__fastcall* gInteractiveLogoutLevel)(uintptr_t level) = nullptr;

	static __int64 __fastcall hk_LevelReset(uintptr_t level) {
		boot::AwaitHook<gLevelResetHook>();
		if (level && gInteractiveLogoutLevel && *reinterpret_cast<const uintptr_t*>(level + 0x130) != 0)
			gInteractiveLogoutLevel(level);
		return gLevelResetHook.fastcall<__int64>(level);
	}

	static SafetyHookInline gFreeBackgroundHook;

	struct LevelBackgroundView {
		uint8_t pad[0x130];
		uintptr_t pBackground;
	};

	static __int64 __fastcall hk_FreeBackground(uintptr_t levelMgr, uintptr_t background) {
		boot::AwaitHook<gFreeBackgroundHook>();
		if (background && gInteractiveLogoutLevel) {
			LevelBackgroundView view{};
			view.pBackground = background;
			gInteractiveLogoutLevel(reinterpret_cast<uintptr_t>(&view));
		}
		return gFreeBackgroundHook.fastcall<__int64>(levelMgr, background);
	}

	static SafetyHookInline gPrepareLogoutHook;

	static char __fastcall hk_PreparePackageForLogout(uintptr_t packageMgr, uintptr_t package) {
		boot::AwaitHook<gPrepareLogoutHook>();
		if (package) {
			const uintptr_t level = *reinterpret_cast<const uintptr_t*>(package + 0x9B0);
			if (level && *reinterpret_cast<const uintptr_t*>(level + 0x130) != 0)
				*reinterpret_cast<uint8_t*>(level + 0x275) = 1;
		}
		return gPrepareLogoutHook.fastcall<char>(packageMgr, package);
	}

	// Co-op: a game that pauses or minimizes when its window loses focus stalls the session for the partner, so the game's
	// three checks of those options are skipped (je -> jmp) -- but only while a co-op session runs. The options themselves
	// are never written: every save stores them, so a game closed in a session kept them off for good.
	static void EnforceFocusLossSettings() {
		static bool skipping = false;
		if (multiplayer == skipping) return;
		skipping = multiplayer;
		struct Check { uint32_t rva, option; };   // cmp dword ptr [rax+option], 0 ; je
		static constexpr Check kChecks[] = { { 0xFEFBA6, 0x4574 }, { 0x34A880, 0x4578 }, { 0x1A8A791, 0x4578 } };
		constexpr uint8_t kJe = 0x74, kJmp = 0xEB;
		const HMODULE game = GetModuleHandleW(nullptr);
		int done = 0;
		for (const Check& c : kChecks) {
			const uintptr_t at = reinterpret_cast<uintptr_t>(game) + c.rva;
			if (Rd<uint16_t>(at) != 0xB883 || Rd<uint32_t>(at + 2) != c.option || Rd<uint8_t>(at + 7) != (skipping ? kJe : kJmp)) continue;
			if (WriteCode(game, at + 7, skipping ? &kJmp : &kJe, 1)) ++done;
		}
		TO1_LOG("[boot] co-op session %s: pause / minimize on focus loss %s (%d of 3 checks)\n",
			skipping ? "on" : "over", skipping ? "skipped" : "back to the player's options", done);
	}

	static bool ApplyBootPatches(HMODULE module) {
		// The level-def debug break would stop the game.
		static const unsigned char kNop6[] = { 0x90, 0x90, 0x90, 0x90, 0x90, 0x90 };
		const auto site = Utility::FindAndPrintPattern(module, Patterns::LevelDefDebugBreak);
		const bool levelDef = site && WriteCode(module, site, kNop6, sizeof(kNop6));

		if (!levelDef)
			TO1_LOG("[boot] WARNING: failed to patch pLevelDef debug break.\n");
		return levelDef;
	}

	static safetyhook::MidHook gFrameHook;

	// crash exe+15A4977 (write 0x108) on the MULTIPLAYER menu. The frame function
	// exe+2BA4D0 kicks the job Gui2_WidgetManager_PreRenderUpdate (exe+2BBA00) at exe+2BAB89, then
	// calls exe+2B7670 (this hook, exe+2B794E) at exe+2BAD26, and only waits for that job at
	// exe+2BAE55. So the menu code's gui2-set-widget-text ran WHILE a worker shaped the widget's
	// Text2::ShapedString (exe+159E6F0 -> 15A2C50 -> 15A4200). Setting a text releases the old
	// string (exe+17E6620 -> 16E4DA0 -> dtor 159D1F0 -> Clear 159DAD0: [obj+0x138] = 0, block freed;
	// or ResMgr modify 16E5550 runs the same dtor), and the next glyph wrote to 0 + i*0x2C.
	// Fix: on frames where the menu may write widgets, wait (without freeing) on that job's counter
	// first, the same call the engine makes at exe+2BAE55. FrameTick is entered right after the
	// engine's own job wait at exe+2B792F (exe+1237F70), so a fiber switch here is one it already takes.
	static bool Gui2WaitSiteOk(uintptr_t base) {
		static const uint8_t kProlog[] = { 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x81, 0xEC, 0x20, 0x05, 0x00, 0x00 };   // exe+2B767F
		static const uint8_t kKick[]   = { 0x4C, 0x8D, 0x45, 0x10 };                         // exe+2BAB79 lea r8,[rbp+10h] (RunJobs counter out)
		static const uint8_t kWait[]   = { 0x48, 0x8B, 0x45, 0x10 };                         // exe+2BAE44 mov rax,[rbp+10h] (then exe+2BAE55 wait)
		static const uint8_t kCall[]   = { 0xE8, 0x45, 0xC9, 0xFF, 0xFF };                   // exe+2BAD26 call exe+2B7670 (its only caller)
		static const uint8_t kWaitFn[] = { 0x40, 0x53, 0x56, 0x57, 0x48, 0x83, 0xEC, 0x60 }; // exe+1238C50 job counter wait
		uint8_t have[12] = {};
		const auto same = [&](uint32_t rva, const uint8_t* want, size_t n) {
			return SafeRW(base + rva, have, n, false) && std::memcmp(have, want, n) == 0;
		};
		return same(0x2B767F, kProlog, sizeof kProlog) && same(0x2BAB79, kKick, sizeof kKick) &&
			same(0x2BAE44, kWait, sizeof kWait) && same(0x2BAD26, kCall, sizeof kCall) && same(0x1238C50, kWaitFn, sizeof kWaitFn);
	}

	static void WaitGui2WidgetJob(const SafetyHookContext& ctx) {
		static const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
		static const bool siteOk = [] {
			const bool ok = Gui2WaitSiteOk(base);
			to1log::Hook("menu widget guard", ok);
			return ok;
		}();
		// every frame, not only menu frames. In a run DrawNameTags -> ShowGameHealthWidget (coop.cpp) calls
		// exe+1E90DC0, which spawns the buddy health widget (exe+1E4F220 -> 1BEFAF0) into the tree the job walks, plus
		// assign-to-category / set-progress-bar-percent / palette-tint on it; the pause menu and a missing mpmenu hook also
		// skipped the wait. The code path to this hook is the same on every frame (exe+2B7670 has no branch before 2B794E).
		if (!siteOk) return;
		// exe+2B7670: push rbp; push r14; push r15; sub rsp,520h -> exe+2BA4D0's rbp at [rsp+530h]; its counter at [rbp+10h]
		uintptr_t callerRbp = 0, counter = 0;
		if (!SafeRW(ctx.rsp + 0x530, &callerRbp, sizeof callerRbp, false) || callerRbp < 0x10000) return;
		if (!SafeRW(callerRbp + 0x10, &counter, sizeof counter, false) || counter < 0x10000) return;
		using fn_Wait = void(__fastcall*)(uintptr_t* counterVar, int64_t value, uint32_t mode);
		reinterpret_cast<fn_Wait>(base + 0x1238C50)(&counter, 0, 0);   // as exe+2BAE4C..2BAE55: (&var, 0, 0), no free
	}

	static void FrameTick(SafetyHookContext& ctx) {
		WaitGui2WidgetJob(ctx);   // before NetTick, so no mod code is mid-tick if the fiber moves threads
		NetTick();                // the entire MP driver

		static bool initialized = false;
		if (!initialized) {

			initialized = true;
		}

		EnforceFocusLossSettings();
	}

	bool InitCore(HMODULE gameModule, HMODULE selfModule) {

		if (!SupportedBuild(gameModule)) return false;

		if (!engine::InitGameInfo(gameModule)) {
			TO1_LOG("[boot] FATAL: game-info init failed.\n");
			return false;
		}

		if (!engine::InitScript(gameModule)) {
			TO1_LOG("[boot] FATAL: script init failed.\n");
			return false;
		}

		if (!engine::InitDebugDraw(gameModule)) {
			TO1_LOG("[boot] FATAL: debug draw init failed.\n");
			return false;
		}

		boot::Install<gPrepareLogoutHook>(
			reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(gameModule) + 0x1B98130),
			reinterpret_cast<void*>(hk_PreparePackageForLogout));
		if (!gPrepareLogoutHook)
			TO1_LOG("[boot] WARNING: PreparePackageForLogout hook failed; vegetation slot leak fix inactive.\n");

		gInteractiveLogoutLevel = reinterpret_cast<void(__fastcall*)(uintptr_t)>(
			reinterpret_cast<uintptr_t>(gameModule) + 0x13D75B0);
		boot::Install<gLevelResetHook>(
			reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(gameModule) + 0x1E99EA0),
			reinterpret_cast<void*>(hk_LevelReset));
		if (!gLevelResetHook)
			TO1_LOG("[boot] WARNING: Level reset hook failed; vegetation slot release on level free inactive.\n");
		boot::Install<gFreeBackgroundHook>(
			reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(gameModule) + 0x1A50620),
			reinterpret_cast<void*>(hk_FreeBackground));
		if (!gFreeBackgroundHook)
			TO1_LOG("[boot] WARNING: Background release hook failed; vegetation slot release on content-layer drop inactive.\n");

		ApplyBootPatches(gameModule);

		auto tick = (void*)Utility::FindAndPrintPattern(gameModule, Patterns::CommonGame_CommonGameLoop_GameDebugUpdate);
		if (!tick) {
			TO1_LOG("[boot] FATAL: GameDebugUpdate pattern not found.\n");
			return false;
		}
		// Publish the frame callback only after startup patches and guard hooks.
		NetPatch();
		gFrameHook = Utility::MakeMidHook(tick, FrameTick,
			Patterns::CommonGame_CommonGameLoop_GameDebugUpdate.name, L"FrameTick");

		return static_cast<bool>(gFrameHook);
	}
}
