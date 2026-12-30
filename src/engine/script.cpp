#include "script.hpp"   // Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
#include "engine/patterns.hpp"
#include "log.hpp"
#include "coop/coop.hpp"   // coop::Notify -- SHOW_NOTIFICATION target
#include "safe-mem.hpp"

#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace DcManager
{
    INIT_FUNCTION_PTR(Lookup_);
    const DcValue* Lookup(StringId64 Hash)
    {
        always_assert(DcManager::Lookup_ == nullptr, "Function pointer was not set!");
        return Lookup_(Hash, nullptr);
    }

    INIT_FUNCTION_PTR(LookupInModule_);
    DcValue* LookupInModule(StringId64 Symbol, StringId64 Module)
    {
        if (!LookupInModule_) return nullptr;
        __try { return LookupInModule_(Symbol, Module); }
        __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
    }

    INIT_FUNCTION_PTR(LoadActorByName_);
    bool LoadActorByName(char const* pActorName, AssetType pAssetType, bool sync)
    {
        if (!LoadActorByName_ || !pActorName) return false;
        __try { return LoadActorByName_(pActorName, pAssetType, sync); }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    }



    struct LookupContext
    {
        StringId64* args;
        int argCount;
        int currentArg;
    };

    INIT_FUNCTION_PTR(LookupObject_);
    uint64_t LookupObject(StringId64 nameHash)
    {
        StringId64 argsArray[1] = { nameHash };

        LookupContext ctx;
        ctx.args = argsArray;
        ctx.argCount = 1;
        ctx.currentArg = 0;

        return LookupObject_(&ctx, 1, 1);
    }
}

// A script float argument is the 32 float bits zero-extended into a value slot.
// std::bit_cast is the well-defined way to reinterpret the bits (no aliasing UB,
// and it can't over-read the way a uint64_t* cast on a 4-byte float would).
float floatFromUint64(uint64_t value) {
    return value == ~0ull ? 0.0f : std::bit_cast<float>(static_cast<uint32_t>(value));
}

namespace DC
{
    // the exe's first executable section (.text) bounds, read once from the PE header.
    bool detail::NativeSlotOk(uintptr_t fn, const char* name)
    {
        static const std::pair<uintptr_t, uintptr_t> text = [] {
            const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(
                base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
            const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
            for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i)
                if (sec[i].Characteristics & IMAGE_SCN_MEM_EXECUTE)
                    return std::pair{ base + sec[i].VirtualAddress, base + sec[i].VirtualAddress + sec[i].Misc.VirtualSize };
            return std::pair<uintptr_t, uintptr_t>{ 0, ~uintptr_t(0) };   // no section found: do not block
        }();
        if (fn >= text.first && fn < text.second)
            return true;
        static std::atomic<int> logged{ 0 };
        if (logged.fetch_add(1, std::memory_order_relaxed) < 20)
            TO1_LOG("[dc] %s is not a native (slot 0x%llx), call skipped\n", name, static_cast<unsigned long long>(fn));
        return false;
    }

    bool JOYPAD_COMMAND_ACTIVE(StringId64 command)
    {
        return DC::BoolResult(DC::Call<"joypad-command-active?">(command));
    }
}

namespace MEMORY
{
    uint64_t ALLOC_VECTOR(Vector3 xyz)
    {
        return DC::Call<"alloc-vector">(xyz.x, xyz.y, xyz.z, 1.0f, 0);
    }

    uint64_t ALLOC_QUATERNION(Quaternion xyzw)
    {
        return DC::Call<"alloc-quat">(xyzw.x, xyzw.y, xyzw.z, xyzw.w, 0);
    }

    uint64_t ALLOC_BOUND_FRAME(Vector3 xyz, Quaternion xyzw)
    {
        return DC::Call<"alloc-bound-frame">(MEMORY::ALLOC_VECTOR(xyz), MEMORY::ALLOC_QUATERNION(xyzw), 0, 0, 0);
    }

    uint64_t ALLOC_ARRAY(uint64_t unkFlag1, uint64_t unkFlag2, uint64_t unkFlag3)
    {
        return DC::Call<"#%alloc-array">(SID("single-frame"), unkFlag1, unkFlag2, unkFlag3);
    }

    // #%alloc-array (exe+14B62D0) returns a 16-byte header {items*, u32 count}, not a buffer, so the old
    // strcpy/memcpy into it ran past its 16 bytes. With init 0 the items are one Single Frame block of count*8 bytes.
    static char* AllocFrameBytes(size_t n)
    {
        const uint64_t hdr = MEMORY::ALLOC_ARRAY(1, (n + 15 + 7) / 8, 0);
        const uintptr_t items = (hdr && hdr != ~0ull) ? Rd<uintptr_t>(static_cast<uintptr_t>(hdr)) : 0;   // safe Rd
        return items ? reinterpret_cast<char*>((items + 15) & ~uintptr_t(15)) : nullptr;   // 16-aligned like the header was
    }

    uint64_t ALLOC_STRING(const char* text)
    {
        if (!text) text = "";
        const size_t n = std::strlen(text) + 1;
        char* memoryAddress = AllocFrameBytes(n);
        if (!memoryAddress) return reinterpret_cast<uint64_t>("");
        std::memcpy(memoryAddress, text, n);
        return reinterpret_cast<uint64_t>(memoryAddress);
    }

    uint64_t ALLOC_COLOR(float r, float g, float b, float a)
    {
        return DC::Call<"alloc-color">(r, g, b, a, 0);
    }

    uint64_t NEW_BOXED_VALUE(BoxedValueType type, uint64_t value)
    {
        return DC::Call<"new-boxed-value">(type, value);
    }

    bool LOAD_ACTOR(const char* actorName, AssetType assetType, bool sync)
    {
        return DcManager::LoadActorByName(actorName, assetType, sync);
    }

    void LOAD_LEVEL(char const* levelName)
    {
        DC::Call<"load-level">(MEMORY::ALLOC_STRING(levelName));
    }
}

namespace LOCATOR
{
    uintptr_t GET_LOCATOR(StringId64 entity)
    {
        return DC::Call<"get-object-locator">(entity);
    }

    uintptr_t GET_JOINT_LOCATOR(StringId64 entity, StringId64 joint)
    {
        return DC::Call<"get-joint-locator">(entity, joint);
    }

    uintptr_t GET_SPAWNER_LOCATOR(StringId64 entity)
    {
        return DC::Call<"get-spawner-locator">(entity, 1);
    }

    bool TRY_GET_LOCATOR_POSITION(uintptr_t locator, Vector3& out)
    {
        if (!locator || locator == ~uintptr_t(0)) return false;
        Vector3 pos{};
        if (!SafeRW(GET_LOCATOR_POSITION_PTR(locator), &pos, sizeof(pos), false)) return false;
        out = pos;
        return true;
    }

    Vector3 GET_LOCATOR_POSITION(uintptr_t locator)
    {
        Vector3 pos{};
        TRY_GET_LOCATOR_POSITION(locator, pos);
        return pos;
    }

    uintptr_t GET_LOCATOR_POSITION_PTR(uintptr_t locator)
    {
        return DC::Call<"get-locator-position">(locator);
    }

    Vector3 GET_POSITION_IN_FRONT_OF(StringId64 entity, float distanceInFront)
    {
        Transform objTransform = LOCATOR::GET_TRANSFORM(entity);

        Vector3 forward = {
            2.0f * (objTransform.Rotation.x * objTransform.Rotation.z + objTransform.Rotation.w * objTransform.Rotation.y),
            2.0f * (objTransform.Rotation.y * objTransform.Rotation.z - objTransform.Rotation.w * objTransform.Rotation.x),
            1.0f - 2.0f * (objTransform.Rotation.x * objTransform.Rotation.x + objTransform.Rotation.y * objTransform.Rotation.y)
        };

        return {
            objTransform.Position.x + forward.x * distanceInFront,
            objTransform.Position.y + forward.y * distanceInFront,
            objTransform.Position.z + forward.z * distanceInFront
        };
    }

    Quaternion GET_LOCATOR_ROTATION(uintptr_t locator)
    {
        if (!locator || locator == ~uintptr_t(0)) return Quaternion(0.0f, 0.0f, 0.0f, 1.0f);
        const uintptr_t p = DC::Call<"get-locator-rotation">(locator);
        return San(p) ? Rd<Quaternion>(p) : Quaternion(0.0f, 0.0f, 0.0f, 1.0f);
    }

    Transform GET_TRANSFORM(StringId64 entity)
    {
        uintptr_t locator = LOCATOR::GET_LOCATOR(entity);
        if (!locator || locator == ~uintptr_t(0)) return Transform(Vector3{}, Quaternion(0.0f, 0.0f, 0.0f, 1.0f));
        Vector3 position = LOCATOR::GET_LOCATOR_POSITION(locator);
        Quaternion rotation = LOCATOR::GET_LOCATOR_ROTATION(locator);
        Transform transform(position, rotation);
        return transform;
    }

    void SET_OBJECT_LOCATOR(StringId64 entity, uintptr_t locatorOrBoundFrame)
    {
        DC::Call<"set-object-locator">(entity, locatorOrBoundFrame);
    }

    uintptr_t GET_CAST_LOCATOR(uintptr_t raycast)
    {
        if (!raycast || raycast == ~0ull) return 0;
        const auto loc = DC::Call<"wait-raycast">(raycast);
        return loc == ~0ull ? 0 : loc;
    }
}

namespace ENTITY
{
    Spawner* GET_SPAWNER(const char* spawnerName)
    {
        return DC::Call<"get-spawner", Spawner>(SID(spawnerName));
    }

    StringId64 SPAWN_ENTITY(StringId64 spawnerName, Vector3 position, Quaternion rotation, StringId64 customLook)
    {
        StringId64 objectSID = DC::Call<"spawn-entity-at-with-look">(spawnerName, MEMORY::ALLOC_BOUND_FRAME(position, rotation), customLook);
        return objectSID;
    }

    bool KILL_ENTITY(StringId64 entity)
    {
        if (DOES_EXIST(entity))
        {
            uint8_t* f81 = coop::KillRedirectBegin(DcManager::LookupObject(entity));
            const bool ok = DC::BoolResult(DC::Call<"kill-entity-and-bound-entities">(entity));
            coop::KillRedirectEnd(f81);
            return ok;
        }
        else
        {
            return false;
        }
    }

    float GET_HEALTH(StringId64 entity)
    {
        uint64_t entityHealth = DC::Call<"get-object-health">(entity);
        return floatFromUint64(entityHealth);
    }

    void SET_HEALTH(StringId64 entity, float health)
    {
        DC::Call<"set-object-health">(entity, health);
    }

    bool DOES_EXIST(StringId64 entity)
    {
        const uint64_t r = DC::Call<"entity-exists?">(entity);
        return r != 0 && r != ~0ull;   // missing native must never read as true
    }
}

namespace ANIMATION
{
    void ANIMATE(StringId64 entity, StringId64 animation, uint64_t allocArray)
    {
        DC::Call<"animate_">(entity, animation, allocArray);
    }
}

namespace TIME
{
    bool IS_GAME_PAUSED()
    {
        const uint64_t r = DC::Call<"game-paused?">(0);
        return r != 0 && r != ~0ull;
    }

    float GET_DELTA_TIME()
    {
        uint64_t deltaTime = DC::Call<"get-delta-time">();
        return floatFromUint64(deltaTime);
    }

    void SET_CLOCK_MULTIPLIER(float scale)
    {
        DC::Call<"set-clock-multiplier/f">(scale, 1);
    }
}

namespace AUDIO
{
    void PLAY_VOICE_LINE(StringId64 npc, StringId64 voiceLineID)
    {
        DC::Call<"say">(npc, voiceLineID, 2, 0);
    }

    void PLAY_MUSIC_PLAYLIST(StringId64 playlistId)
    {
        DC::Call<"play-music-stinger">(playlistId, 0);
    }
}


namespace SYSTEM
{
    Vector2 WORLD_TO_SCREEN(Vector3 position)
    {
        const uintptr_t p = DC::Call<"world-space-to-screen-space">(0, MEMORY::ALLOC_VECTOR(position));
        Vector2 at = San(p) ? Rd<Vector2>(p) : Vector2{};
        if (San(p) && DC::BoolResult(DC::Call<"is-mirror-enabled?">())) at.x = 1280.0f - at.x;   // the mirror card flips the picture, not the answer
        return at;
    }
}

namespace PLAYER
{
    bool IS_IN_STATE(StringId64 state)
    {
        const uint64_t r = DC::Call<"player-in-state?">(state);
        return r != 0 && r != ~0ull;
    }

    int GET_HEALTH()
    {
        return DC::Call<"get-player-health">();
    }

    void SET_HEALTH(int health)
    {
        DC::Call<"set-player-health">(health);
    }
}

namespace CAMERA
{
    uint64_t GET_CAMERA_LOCATOR()
    {
        return DC::Call<"camera-locator">(0);
    }
}

namespace HUD
{
    // Co-op build: Twelve Weeks writes the message into the text of CUSTOM_CIPHER_MESSAGE, an
    // entry only its modified text archives provide. In the retail game that text is read-only
    // (writing it crashed the game), so notifications go to the co-op status line instead.
    void SHOW_NOTIFICATION(const char* message, float durationSeconds, int messageType, StringId64 customCipherId)
    {
        (void)durationSeconds; (void)messageType; (void)customCipherId;
        coop::Notify(message);
    }
}

namespace NPC
{
    void SET_FACTION_ID(StringId64 npc, Faction faction)
    {
        DC::Call<"set-object-faction">(npc, faction);
    }

    void HIGHLIGHT(StringId64 npc, float r, float g, float b, float a)
    {
        DC::Call<"character-highlight">(npc, 0, MEMORY::ALLOC_COLOR(r, g, b, a));
    }
}

namespace MELEE
{
    StringId64 GET_CURRENT_MELEE_ACTION(StringId64 entity)
    {
        return DC::Call<"get-current-melee-action-name">(entity);
    }
}

namespace FEDRA
{
    std::vector<StringId64> GET_ALL_NPCS()
    {
        std::vector<StringId64> npcList;
        uint64_t getSpawners = SID("all-npcs");
        uint64_t spawnerCount = DC::Call<"darray-count">(getSpawners);
        if (spawnerCount == ~0ull || spawnerCount > 4096) return npcList;

        for (uint64_t i = 0; i < spawnerCount; i++) {
            uint64_t spawnerAddr = DC::Call<"darray-at">(getSpawners, i);
            if (!San(spawnerAddr)) continue;
            npcList.push_back(Rd<StringId64>(static_cast<uintptr_t>(spawnerAddr)));
        }

        return npcList;
    }

    std::vector<StringId64> GET_ALL_ENEMIES()
    {
        std::vector<StringId64> enemyList;
        uint64_t getSpawners = SID("all-enemy-npcs");
        uint64_t spawnerCount = DC::Call<"darray-count">(getSpawners);
        if (spawnerCount == ~0ull || spawnerCount > 4096) return enemyList;
        enemyList.reserve(static_cast<size_t>(spawnerCount));

        for (uint64_t i = 0; i < spawnerCount; i++) {
            uint64_t spawnerAddr = DC::Call<"darray-at">(getSpawners, i);
            if (!San(spawnerAddr)) continue;
            enemyList.push_back(Rd<StringId64>(static_cast<uintptr_t>(spawnerAddr)));
        }

        return enemyList;
    }

    std::vector<StringId64> GET_ALL_BUDDIES()
    {
        std::vector<StringId64> enemyList;
        uint64_t getSpawners = SID("all-buddy-npcs");
        uint64_t spawnerCount = DC::Call<"darray-count">(getSpawners);
        if (spawnerCount == ~0ull || spawnerCount > 4096) return enemyList;
        enemyList.reserve(static_cast<size_t>(spawnerCount));

        for (uint64_t i = 0; i < spawnerCount; i++) {
            uint64_t spawnerAddr = DC::Call<"darray-at">(getSpawners, i);
            if (!San(spawnerAddr)) continue;
            enemyList.push_back(Rd<StringId64>(static_cast<uintptr_t>(spawnerAddr)));
        }

        return enemyList;
    }
}

namespace GUI2
{
    void SET_WIDGET_TEXT(StringId64 path, const char* text)
    {
        DC::Call<"gui2-set-widget-text-devonly">(path, MEMORY::ALLOC_STRING(text));
    }

    void SET_WIDGET_VISIBLE(StringId64 wPath, bool visible)
    {
        DC::Call<"gui2-set-widget-visible">(wPath, visible);
    }
}

namespace MENU2
{
    StringId64 GET_TOP_PAGE_IN_STACK(MenuStack stack)
    {
        return DC::Call<"menu2-get-top-page-in-stack">(stack, 0);
    }

    bool IS_PAGE_ON_STACK(MenuStack stack, StringId64 page)
    {
        const uint64_t r = DC::Call<"menu2-is-page-on-stack?">(stack, page);
        return r != 0 && r != ~0ull;
    }
}

namespace engine
{
    bool InitScript(HMODULE gameModule)
    {

                DcManager::Lookup_ = (DcManager::Lookup__ptr)Utility::FindAndPrintPattern(gameModule, Patterns::ScriptManager_Lookup);

                DcManager::LookupInModule_ = (DcManager::LookupInModule__ptr)Utility::FindAndPrintPattern(gameModule, Patterns::ScriptManager_LookupInModule);

                DcManager::LoadActorByName_ = (DcManager::LoadActorByName__ptr)Utility::FindAndPrintPattern(gameModule, Patterns::LoadActorByName);

                DcManager::LookupObject_ = (DcManager::LookupObject__ptr)Utility::FindAndPrintPattern(gameModule, Patterns::LookupObject);

        if (!DcManager::Lookup_ || !DcManager::LookupInModule_) {
            TO1_LOG("[script] FATAL: core DC patterns not found.\n");
            return false;
        }

        if (!DcManager::LoadActorByName_)
            TO1_LOG("[script] WARNING: LoadActorByName pattern not found.\n");
        if (!DcManager::LookupObject_)
            TO1_LOG("[script] WARNING: LookupObject pattern not found.\n");

        return true;
    }
}
