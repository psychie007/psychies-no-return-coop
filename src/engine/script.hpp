#pragma once   // Parts from NdGameSdk (https://github.com/VIPO777/NdGameSdk), Copyright (c) 2025 ChartedClickers. MIT, see licenses/ndgamesdk-LICENSE.txt.   // Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
#include "coop/frame-util.hpp"

#include "engine/memory.hpp"
#include "sid/sid.hpp"
#include "structs.hpp"

#include <atomic>
#include <bit>
#include <cstdint>
#include <string>
#include <functional>
#include <type_traits>
#include <vector>

#define SCRIPT_FUNC_INDEX 1

#include <algorithm>
#include <cstddef>

template<std::size_t N>
struct fixed_string {
    char data[N]{};
    constexpr fixed_string(const char (&str)[N]) {
        std::copy_n(str, N, data);
    }
    constexpr operator const char*() const { return data; }
};

struct DcValue
{
	uint64_t val[64];
};

struct ScriptCFunc
{
	void** c_func_caller;
	void* c_script_func;
};

enum BoxedValueType : uint16_t {
	kInvalid = 0, // 0x00
	kBool = 1, // 0x01
	kI32 = 2, // 0x04
	kU32 = 3, // 0x04
	kI64 = 4, // 0x08
	kU64 = 5, // 0x08
	kF32 = 6, // 0x04
	kSymbol = 7, // 0x08
	kTimeFramePOD = 8, // 0x08
	// 9 unused
	kNetTrackerId = 10, // 0x04
	kProcessHandleMutable = 11, // 0x10
	kProcessHandle = 12, // 0x10
	kPtr = 13, // 0x08
	kPoint = 14, // 0x10
	kVector = 15, // 0x10
	kQuat = 16, // 0x10
	kLocator = 17, // 0x20
	kBoundFrame = 18, // 0x50
	kStringCopy = 19, // 0x08
	// 20 unused
	kArray = 21, // 0x08
	kColor = 22, // 0x10
	kSsAnimateParams = 23, // 0x1A0
	kNdAttackInfo = 24 // 0x20
};

enum Faction : uint64_t {
	Object = 0,
	Threat = 1,
	Player = 2,
	Militia = 3,
	Scar = 4,
	Slaver = 5,
	Infected = 6,
	Buddy = 7,
	Ally = 8,
	Civilian = 9,
	NetFfa = 10,
	NetTeam0 = 11,
	NetTeam1 = 12,
	NetTeam2 = 13,
	NetTeam3 = 14
};

enum AssetType : uint32_t {
	Actor = 0,
	Level = 1,
	SoundBank = 2,
	IrPack = 3,
	Music = 4,
	Speech = 5,
	Movie = 6,
	Text_ = 7,
	Misc = 8,
	Gameplay = 9,
	Dc = 10,
	Shaders = 11,
	PipelineExecutables = 12,
};

enum MenuStack : StringId64 {
	main = 0x1f5962a2ce9803c8,
	hudMenuStack = 0xeb22d2a512e236b3,
	ingame = 0x3f4ec3ecb1cadeb4
};

namespace DcManager
{
	TYPEDEF_EXTERN_FUNCTION_PTR(const DcValue*, Lookup_, StringId64 Hash, void* unk);
	const DcValue* Lookup(StringId64 Hash);

	TYPEDEF_EXTERN_FUNCTION_PTR(DcValue*, LookupInModule_, StringId64 Symbol, StringId64 Module);
	DcValue* LookupInModule(StringId64 Symbol, StringId64 Module);

	TYPEDEF_EXTERN_FUNCTION_PTR(bool, LoadActorByName_, char const* pActorName, AssetType pAssetType, bool sync);
	bool LoadActorByName(char const* pActorName, AssetType pAssetType, bool sync);

	TYPEDEF_EXTERN_FUNCTION_PTR(uint64_t, LookupObject_, void* ctx, int printError, int consumeArg);
	uint64_t LookupObject(StringId64 nameHash);
}

namespace DC
{
	// Both native dispatch paths return all ones when lookup or validation fails.
	constexpr bool BoolResult(uint64_t raw) { return raw != 0 && raw != ~0ull; }
	static_assert(!BoolResult(0) && !BoolResult(~0ull) && BoolResult(1));

	namespace detail
	{
		inline std::atomic<uint32_t> g_calls{ 0 };   // nothing reads it now; without it the compiler puts every script call inline (+49 KB of changed code), so it stays

		// false (logged) when a symbol's function slot is not in the exe's code, i.e. not a
		// VM native (script-only symbol, SIMPLE native, empty slot): calling it would crash or __fastfail.
		bool NativeSlotOk(uintptr_t fn, const char* name);

		template<fixed_string functionName>
		uint64_t Invoke(int argCount, DcValue args)
		{
			g_calls.fetch_add(1, std::memory_order_relaxed);
			static std::atomic<uintptr_t> cached{0};
			const auto FuncAddr = coop::frame::Native(cached, []() -> uintptr_t {
				const auto* symbol = DcManager::Lookup(SID(functionName.data));
				if (!symbol) return 0;
				const auto fn = symbol->val[SCRIPT_FUNC_INDEX];
				return fn && NativeSlotOk(fn, functionName.data) ? fn : 0;
			});
			if (!FuncAddr) return -1;
			FUNCTION_PTR(DcValue, DcCallFunc, FuncAddr, int argc, DcValue* argv_first, uint64_t argv_sec);
			DcValue ret = DcCallFunc(argCount, &args, 0);
			return ret.val[0];
		}

		template<fixed_string functionName>
		uint64_t InvokeV2(int argCount, DcValue args)
		{
			(void)argCount;
			g_calls.fetch_add(1, std::memory_order_relaxed);
			static std::atomic<uintptr_t> cached{0};
			const auto FuncAddr = coop::frame::Native(cached, []() -> uintptr_t {
				const auto* symbol = DcManager::Lookup(SID(functionName.data));
				if (!symbol) return 0;
				const auto fn = symbol->val[2];
				return fn && NativeSlotOk(fn, functionName.data) ? fn : 0;
			});
			if (!FuncAddr) return -1;
			using FnT = DcValue* (__fastcall*)(DcValue*,
				uint64_t, uint64_t, uint64_t, uint64_t,
				uint64_t, uint64_t, uint64_t, uint64_t);
			FnT fn = reinterpret_cast<FnT>(FuncAddr);

			DcValue ret{};
			fn(&ret,
				args.val[0], args.val[1], args.val[2], args.val[3],
				args.val[4], args.val[5], args.val[6], args.val[7]);
			return ret.val[0];
		}

		constexpr size_t kMaxArgs = sizeof(DcValue) / sizeof(uint64_t);

		template <typename T>
		constexpr uint64_t ToSlot(T value)
		{
			if constexpr (std::is_same_v<T, float>)
				return std::bit_cast<uint32_t>(value);
			else if constexpr (std::is_same_v<T, double>)
				return std::bit_cast<uint32_t>(static_cast<float>(value));
			else
				return static_cast<uint64_t>(value);
		}

		template <typename... Args>
		DcValue Pack(Args... args)
		{
			static_assert(sizeof...(Args) <= kMaxArgs,
				"DC::Call: more arguments than DcValue has slots");

			return DcValue{ { ToSlot(args)... } };
		}
	}

	template <fixed_string functionName, typename OutT = uint64_t, typename... Args>
	std::conditional_t<std::is_same_v<OutT, uint64_t>, uint64_t, OutT*> Call(Args... args)
	{
        const uint64_t raw = detail::Invoke<functionName>(static_cast<int>(sizeof...(Args)), detail::Pack(args...));
        if constexpr (!std::is_same_v<OutT, uint64_t>)
            return raw == ~0ull ? nullptr : reinterpret_cast<OutT*>(raw);
        else
            return raw;
	}

	template <fixed_string functionName, typename... Args>
	uint64_t Call_V2(Args... args)
	{
		return detail::InvokeV2<functionName>(static_cast<int>(sizeof...(Args)), detail::Pack(args...));
	}

	bool JOYPAD_COMMAND_ACTIVE(StringId64 command);

}

float    floatFromUint64(uint64_t value);

namespace MEMORY
{
	uint64_t ALLOC_VECTOR(Vector3 xyz);
	uint64_t ALLOC_QUATERNION(Quaternion xyzw);
	uint64_t ALLOC_BOUND_FRAME(Vector3 xyz, Quaternion xyzw);
	uint64_t ALLOC_ARRAY(uint64_t unkFlag1, uint64_t unkFlag2, uint64_t unkFlag3);
	uint64_t ALLOC_STRING(const char* text);
	uint64_t ALLOC_COLOR(float r, float g, float b, float a);
	uint64_t NEW_BOXED_VALUE(BoxedValueType type, uint64_t value);
	bool LOAD_ACTOR(const char* actorName, AssetType assetType, bool sync);
	void LOAD_LEVEL(char const* levelName);
}

namespace LOCATOR
{
	uintptr_t GET_LOCATOR(StringId64 entity);
	uintptr_t GET_JOINT_LOCATOR(StringId64 entity, StringId64 joint);
	uintptr_t GET_SPAWNER_LOCATOR(StringId64 entity);
	bool TRY_GET_LOCATOR_POSITION(uintptr_t locator, Vector3& out);
	Vector3 GET_LOCATOR_POSITION(uintptr_t locator);
	uintptr_t GET_LOCATOR_POSITION_PTR(uintptr_t locator);
	Vector3 GET_POSITION_IN_FRONT_OF(StringId64 entity, float distanceInFront);
	Quaternion GET_LOCATOR_ROTATION(uintptr_t locator);
	Transform GET_TRANSFORM(StringId64 entity);
	void SET_OBJECT_LOCATOR(StringId64 entity, uintptr_t locatorOrBoundFrame); // a bound frame or a locator pointer. A locator (e.g. a raycast locator) copies more than transform - it also carries what the raycast attached to.
	uintptr_t GET_CAST_LOCATOR(uintptr_t raycast); // wait-raycast, only after the ray is readable
}

namespace HUD
{
	void SHOW_NOTIFICATION(const char* message, float durationSeconds, int messageType = 1, StringId64 customCipherId = SID("CUSTOM_CIPHER_MESSAGE")); // Requires modification of text/eng.common and uke.common (uk english) to add CUSTOM_CIPHER_MESSAGE as an entry.
	// messageType:
	//		0 = debug (shows at the bottom of the screen like a subtitle)
	//		1 = normal (normal notification that fades in and shows on the left)
	//		2 = player (fades in and shows next to the player)
	//		6 = debug with fade (shows at the bottom of the screen like a subtitle)
}

namespace ANIMATION
{
	void ANIMATE(StringId64 entity, StringId64 animation, uint64_t allocArray);
}

namespace TIME
{
	bool IS_GAME_PAUSED();
	float GET_DELTA_TIME();
	void SET_CLOCK_MULTIPLIER(float scale);
}

namespace AUDIO
{
	void PLAY_VOICE_LINE(StringId64 npc, StringId64 voiceLineID);// from vox-igc
	void PLAY_MUSIC_PLAYLIST(StringId64 playlistId);
}

namespace SYSTEM
{
	Vector2 WORLD_TO_SCREEN(Vector3 position);
}

namespace PLAYER
{
	bool IS_IN_STATE(StringId64 state);
	int GET_HEALTH();
	void SET_HEALTH(int health);
}

namespace CAMERA
{
	uint64_t GET_CAMERA_LOCATOR();
}

namespace ENTITY
{
	Spawner* GET_SPAWNER(const char* spawnerName);
	StringId64 SPAWN_ENTITY(StringId64 spawnerName, Vector3 position, Quaternion rotation, StringId64 customLook = 0);
	bool KILL_ENTITY(StringId64 entity);
	float GET_HEALTH(StringId64 entity);
	void SET_HEALTH(StringId64 entity, float health);
	bool DOES_EXIST(StringId64 entity);
}

namespace NPC
{
	void SET_FACTION_ID(StringId64 npc, Faction faction);
	void HIGHLIGHT(StringId64 npc, float r, float g, float b, float a);
}

namespace MELEE
{
	StringId64 GET_CURRENT_MELEE_ACTION(StringId64 entity);
}

namespace FEDRA
{
	std::vector<StringId64> GET_ALL_NPCS();
	std::vector<StringId64> GET_ALL_ENEMIES();
	std::vector<StringId64> GET_ALL_BUDDIES();
}

namespace GUI2
{
	void SET_WIDGET_TEXT(StringId64 path, const char* text);
	void SET_WIDGET_VISIBLE(StringId64 wPath, bool visible);
}

namespace MENU2
{
	StringId64 GET_TOP_PAGE_IN_STACK(MenuStack stack);
	bool IS_PAGE_ON_STACK(MenuStack stack, StringId64 page);
}

namespace engine
{
	bool InitScript(HMODULE gameModule);
}
