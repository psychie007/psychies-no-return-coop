// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#include "coop/mpmenu.hpp"
#include "coop/coop.hpp"
#include "coop/downed-hud-logic.hpp"
#include "coop/downed-rules.hpp"
#include "coop/gui2raw.hpp"
#include "coop/lobby.hpp"
#include "coop/lobbylink.hpp"
#include "coop/lobbyui.hpp"
#include "coop/nrunlock.hpp"
#include "coop/setupflow.hpp"
#include "coop/nrgate.hpp"     // borrowed-character run latch
#include "engine/draw.hpp"
#include "engine/script.hpp"
#include "net-steam.hpp"
#include "log.hpp"
#include "safe-mem.hpp"

#include <safetyhook.hpp>

#include <Windows.h>
#include <intrin.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <string>

namespace coop::mpmenu {

    namespace {
        // ---------------------------------------------------------------- game 1.6.0
        constexpr uint32_t kMainAction = 0xFE0E90;    // page-game-select's press handler (page, const StringId64* action)
        constexpr uint32_t kRogueAction = 0xFD8180;   // page-rogue / new-run / difficulty press handler
        constexpr uint32_t kPushPage = 0xFD9F60;      // Menu2::PushPageForNewRunFlow(int)
        constexpr uint32_t kPushNext = 0xFD9A00;      // Menu2::PushNextPageForNewRunFlow(int); 9 loads the run
        constexpr uint32_t kApplyDiff = 0xFDAD70;     // apply a difficulty index, then push the next page
        constexpr uint32_t kKindCur = 0x4144614;      // run kind: 0 standard, 1 custom, 2 daily
        constexpr uint32_t kKindPrev = 0x4144610;     // the kind saved before that write
        constexpr const char* kMainSig = "48 89 5C 24 18 55 56 57 41 54 41 55 41 56 41 57";
        constexpr const char* kRogueSig = "48 89 5C 24 18 55 56 57 41 56 41 57 48 8D AC 24";
        constexpr const char* kPushPageSig = "48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 55 41 54 41 55 41 56 41 57";
        constexpr const char* kPushNextSig = "48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 55 48 8D AC 24";
        constexpr const char* kApplySig = "48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 48 83 EC 20 8B F1";
        // The standard-run kind writes inside 0xFD8180. Each disp32 must land on the global above.
        constexpr const char* kKindReadSig = "8B 05 C8 BC 16 03";   // exe+FD8946 -> 0x4144614
        constexpr const char* kKindZeroSig = "89 3D C0 BC 16 03";   // exe+FD894E -> 0x4144614
        constexpr const char* kKindSaveSig = "89 05 B6 BC 16 03";   // exe+FD8954 -> 0x4144610
        constexpr uint32_t kKindReadAt = 0xFD8946, kKindZeroAt = 0xFD894E, kKindSaveAt = 0xFD8954;
        // RogueRunInfo Hideout setters (game 1.6.0). SetHubForCharacter runs inside
        // PushNextPageForNewRunFlow(9) at exe+FD9C2B; SetHub is called by script rogue-set-hub.
        constexpr uint32_t kSetHubForChar = 0x104CE50;
        constexpr uint32_t kSetHub        = 0x104BE10;
        constexpr uint32_t kStackPushPage = 0x1E41820;   // Menu2Stack::PushPage(stack, pagePath, params)
        // Character Select writes the newly chosen character to RogueRunInfo + 0x1C (exe+4162CEC),
        // which PushNextPageForNewRunFlow(9) commits to +0x3C (rogue-get-player-character) at exe+FD9C13.
        constexpr uint32_t kRogueRunInfoRva   = 0x4162CD0;
        constexpr uint32_t kPendingCharRva    = 0x4162CEC;
        constexpr uint32_t kCommitCallSiteRva = 0xFD9C0C;
        constexpr const char* kCommitCallSig  = "48 8D 0D BD 90 18 03";
        constexpr const char* kPendingLoadSig = "8B 51 1C";   // exe+1043066: mov edx, [rcx+0x1C]
        constexpr const char* kSetHubForCharSig = "8B 51 3C 48 B8 21 54 2E 59 47 9F 57 8B";
        constexpr const char* kSetHubSig        = "48 89 51 50 4C 89 41 58 C3";
        constexpr const char* kStackPushPageSig = "48 89 5C 24 20 55 56 57 41 54 41 55 41 56 41 57";
        // page-rogue's Back = vtable 0x142D5EB60 +0x500, called by the Menu2 page input exe+1E3BA30 on
        // "menu-back". It only broadcasts event 5E409790ABC8AE22 (no other exe reference); the menu script pops the page.
        constexpr uint32_t kRogueBack = 0xFD98B0;
        constexpr const char* kRogueBackSig = "48 83 EC 78 33 C9 E8";
        // The lock box: the game's own one-button box over character select. Its button (exe+1B3DB10), Back (exe+1E3C950)
        // and menu2-pop-page all close it through Menu2Stack::QueuePopPage(stack, page name id).
        constexpr uint32_t kQueuePop = 0x1E40C80;
        constexpr const char* kQueuePopSig = "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 30 48 8B DA 48 8B F9 48 8D 05";
        constexpr const char* kLockName = "menu/message-box-ok";
        constexpr const char* kLockPage = "canvas.menuRoot.main.menu/message-box-ok";
        const uint64_t kLockSid = SID("menu/message-box-ok");

        // The action a row sends is its button's name id.
        const uint64_t kActRogue = SID("buttonRogue");
        const uint64_t kActNewRun = SID("buttonNewRun"), kActChallenges = SID("buttonChallenges");
        const uint64_t kActRogueExtras = SID("buttonRogueExtras"), kActResumeRun = SID("buttonResumeRun");
        const uint64_t kActTutorials = SID("buttonTutorials");
        const uint64_t kActDaily = SID("buttonDailyRun"), kActCustomRun = SID("buttonCustomRun");
        const uint64_t kActCustomDiff = SID("buttonNewRunCustom");

        struct DiffBtn { uint64_t id; uint8_t index; const char* name; };
        const DiffBtn kDiffs[] = {
            { SID("buttonNewRunUltraEasy"), 0, "Very Light" },
            { SID("buttonNewRunEasy"), 1, "Light" },
            { SID("buttonNewRunNormal"), 2, "Moderate" },
            { SID("buttonNewRunHard"), 3, "Hard" },
            { SID("buttonNewRunUltraHard"), 4, "Survivor" },
            { SID("buttonNewRunGrounded"), 5, "Grounded" },
        };

        // MULTIPLAYER is the PlayStation button the menu is already drawing (sign-in,
        // or the link / overlay button when that is the one on screen). A hidden
        // button stays hidden, so this row is that live button: same type, same
        // highlight, moved into the column under STORY. Its sign-in action is swallowed.
        constexpr const char* kMainPage = "canvas.menuRoot.main.menu/page-game-select";
        constexpr const char* kRoguePage = "canvas.menuRoot.main.menu/page-rogue";

        uint64_t Id(const char* page, const char* rel)
        {
            std::string p(page);
            if (rel && rel[0]) { p += '.'; p += rel; }
            return ToStringId64(p.c_str());
        }

        struct Ids {
            uint64_t main = 0, mainContainer = 0, story = 0, mainTip = 0;
            uint64_t rogueBtn = 0, optionsBtn = 0, extrasBtn = 0, makingBtn = 0;
            uint64_t rogue = 0, title = 0, group = 0, pageCont = 0;
            uint64_t cont = 0, desc = 0, resume = 0;
            uint64_t newRun = 0, newRunLabel = 0, challenges = 0, challengesLabel = 0;
            uint64_t extras = 0, extrasLabel = 0, tutorials = 0, tutorialsLabel = 0, info = 0;
            uint64_t pageNewRun = 0, pageDiff = 0, pageChar = 0, pageBox = 0;
            uint64_t pageLock = 0, lockTitle = 0, lockText = 0, lockButton = 0;
        };
        Ids I;

        void InitIds()
        {
            I.main = Id(kMainPage, "");
            I.mainContainer = Id(kMainPage, "anim-group.container");
            I.story = Id(kMainPage, "anim-group.container.buttonStory");
            I.rogueBtn = Id(kMainPage, "anim-group.container.buttonRogue");
            I.optionsBtn = Id(kMainPage, "anim-group.container.buttonOptions3");
            I.extrasBtn = Id(kMainPage, "anim-group.container.buttonExtras");
            I.makingBtn = Id(kMainPage, "anim-group.container.buttonExtras1");
            I.mainTip = Id(kMainPage, "anim-group.toolTip1.container.text0");
            I.rogue = Id(kRoguePage, "");
            I.title = Id(kRoguePage, "anim-group.titleGroup.menuTitle1");
            I.group = Id(kRoguePage, "anim-group");
            I.pageCont = Id(kRoguePage, "anim-group.container");
            I.cont = Id(kRoguePage, "anim-group.container.continueOption");
            I.desc = Id(kRoguePage, "anim-group.container.continueOption.continueDescription");
            I.resume = Id(kRoguePage, "anim-group.container.continueOption.buttonResumeRun");
            I.newRun = Id(kRoguePage, "anim-group.container.otherFlow.buttonNewRun");
            I.newRunLabel = Id(kRoguePage, "anim-group.container.otherFlow.buttonNewRun.label0");
            I.challenges = Id(kRoguePage, "anim-group.container.otherFlow.buttonChallenges");
            I.challengesLabel = Id(kRoguePage, "anim-group.container.otherFlow.buttonChallenges.label0");
            I.extras = Id(kRoguePage, "anim-group.container.otherFlow.buttonRogueExtras");
            I.extrasLabel = Id(kRoguePage, "anim-group.container.otherFlow.buttonRogueExtras.label0");
            I.tutorials = Id(kRoguePage, "anim-group.container.otherFlow.buttonTutorials");
            I.tutorialsLabel = Id(kRoguePage, "anim-group.container.otherFlow.buttonTutorials.label0");
            I.info = Id(kRoguePage, "anim-group.infoPaneFlow.toolTip.container.text0");
            I.pageNewRun = Id("canvas.menuRoot.main.menu/page-new-run", "");
            I.pageDiff = Id("canvas.menuRoot.main.menu/page-new-run-difficulty", "");
            I.pageChar = Id("canvas.menuRoot.main.t2r-menu-character-select/t2r-character-select", "");
            I.pageBox = Id("canvas.menuRoot.main.menu/message-box-yes-no_newrun", "");
            I.pageLock = Id(kLockPage, "");
            I.lockTitle = Id(kLockPage, "flow.titleGroup.title0");
            I.lockText = Id(kLockPage, "flow.text0");
            I.lockButton = Id(kLockPage, "flow.buttons.messageBoxOk.label0");
        }

        // ---------------------------------------------------------------- state
        bool      g_installed = false;
        SafetyHookInline g_hkMain, g_hkRogue;
        coop::lobbyui::MainPageObjTracker g_mainTracker;  // the main menu page object + the instance we dressed
        uint64_t  g_row = 0, g_rowLabel = 0;   // the live PlayStation button, shown as MULTIPLAYER
        uint64_t  g_rowAction = 0;             // that button's name id, when the game sends it
        char      g_rowName[32] = "";
        int       g_adoptTries = 0;
        bool      g_rowGiveUp = false, g_moveLogged = false, g_rowLit = false;
        bool      g_forcedLogged = false, g_forceVisLogged = false;
        int       g_hiddenFrames = 0;          // frames with no PlayStation row showing, before the fallback
        bool      g_pitchReady = false, g_rectLogged = false;
        float     g_pitch = 0;

        // The resume card does not draw when no run is in progress. The lobby itself is the
        // glass drawn over the cork, not widgets spawned onto the page.
        struct Lobby {
            bool cardHidden = false;
        };
        Lobby g_lob;
        bool      g_openPending = false, g_pageVisible = false;
        bool      g_waitPageLogged = false;    // "waiting for main menu page object", once per wait
        bool      g_inCoopFlow = false;        // left the MULTIPLAYER page into setup or the run; the lobby stays
        bool      g_leftRogue = false;         // we have seen a page other than page-rogue during this flow
        uint64_t  g_pendingAt = 0, g_now = 0;
        char      g_msg[160] = "";
        uint64_t  g_msgUntil = 0;
        char      g_note[180] = "";          // banner on setup pages (I.info only draws on page-rogue)
        uint64_t  g_noteUntil = 0;
        char      g_pickedLine[160] = "";    // "Host picked Moderate - press START" (the MULTIPLAYER page only)
        bool      g_lockOpen = false;        // WE opened the lock box. The game shows the same page for its own messages.
        bool      g_lockSeen = false;        // it has been the top page since
        uint64_t  g_lockPage = 0;            // the page id the game gave it (I.pageLock is computed, never seen in a log)
        bool      g_noLockBox = false;       // it came up under an id we do not know: the banner and Back for the rest of the session
        uint64_t  g_flowAt = 0;              // when START, or the host's pick, left the MULTIPLAYER page
        uint64_t  g_readyAt = 0;             // since when the MULTIPLAYER page can take character select
        uint64_t  g_backAt = 0;              // last Back on the MULTIPLAYER page
        bool      g_showCreditsCard = false; // CREDITS pressed -> the credits card replaces the lobby box
        uint64_t  g_creditsToggleMs = 0;
        // One CREDITS press reaches both hk_StackPushPage (page-tutorials) and hk_RogueAction (kActTutorials) in the
        // same frame; toggling in both opened and closed the card at once. Count one toggle per press.
        void ToggleCreditsCard()
        {
            const uint64_t now = GetTickCount64();
            if (now - g_creditsToggleMs < 150) return;
            g_creditsToggleMs = now;
            g_showCreditsCard = !g_showCreditsCard;
            TO1_LOG("[menu] CREDITS card %s\n", g_showCreditsCard ? "shown" : "hidden");
        }
        void Message(const char* m);
        const char* const kCoopDiffNames[3] = { "NORMAL", "HARDER", "HARDEST" };
        uint64_t  g_diffToggleMs = 0;
        void CycleCoopDifficulty()
        {
            const uint64_t now = GetTickCount64();
            if (now - g_diffToggleMs < 150) return;
            g_diffToggleMs = now;
            if (coop::lobby::InLobby() && !coop::lobby::IsLobbyHost()) { Message("Host controls Co-op Difficulty."); return; }
            coop::link::SetCoopDifficulty(static_cast<uint8_t>((coop::link::CoopDifficulty() + 1) % 3));
            TO1_LOG("[menu] co-op difficulty: %s\n", kCoopDiffNames[coop::link::CoopDifficulty()]);
        }
        uint64_t  g_lootToggleMs = 0;
        void ToggleSharedLoot()
        {
            const uint64_t now = GetTickCount64();
            if (now - g_lootToggleMs < 150) return;
            g_lootToggleMs = now;
            if (coop::lobby::InLobby() && !coop::lobby::IsLobbyHost()) { Message("Host controls Shared Loot."); return; }
            coop::link::SetSharedLoot(!coop::link::SharedLoot());
            TO1_LOG("[menu] shared loot: %s\n", coop::link::SharedLoot() ? "on" : "off");
        }
        const char* LootInfo(bool isClient)
        {
            if (isClient) return "Host setting: one loot layout in runs (the host's); a pickup taken by either is gone for both.";
            if (coop::link::SharedLoot()) return "One loot layout for both in runs: anything either of you picks up is gone for both. Hideout stays your own.";
            return "Each player finds and keeps their own loot in runs.";
        }
        const char* DiffInfo(bool isClient)
        {
            const uint8_t lvl = coop::link::CoopDifficulty();
            if (isClient) return "Host setting: custom encounter scaling for both players (waves, attackers, mode caps).";
            if (lvl == 1) return "Works solo & co-op: +2 intensity (+1 Very Light/Light), 3-5 attackers, bigger Assault waves, more Capture defenders, bigger Holdout/Hunted crowds.";
            if (lvl == 2) return "Works solo & co-op: +3 intensity, 4-6 attackers, 4 Assault waves, more Capture defenders, biggest crowds, faster wave enemies with native HP.";
            return "Standard No Return difficulty (no extra scaling).";
        }
        coop::downed::Rules DownedRules() { return coop::downed::RulesFor(coop::link::BleedSeconds(), coop::link::CoopDifficulty()); }
        void DownedLabel(char* out, size_t cap)            // the seconds the difficulty really gives, as the countdown shows them
        {
            const int s = coop::downed::ui::BleedSecs(DownedRules().bleed);
            if (s) snprintf(out, cap, "DOWNED: %d s", s);
            else snprintf(out, cap, "DOWNED: OFF");
        }
        uint64_t  g_downedToggleMs = 0;
        void CycleDowned()
        {
            const uint64_t now = GetTickCount64();
            if (now - g_downedToggleMs < 150) return;
            g_downedToggleMs = now;
            if (coop::lobby::InLobby() && !coop::lobby::IsLobbyHost()) { Message("Host controls Downed."); return; }
            coop::link::SetBleedSeconds(coop::downed::NextBleed(coop::link::BleedSeconds()));
            char label[48];
            DownedLabel(label, sizeof label);
            TO1_LOG("[menu] %s (set to %u, %s)\n", label, unsigned(coop::link::BleedSeconds()), kCoopDiffNames[coop::link::CoopDifficulty()]);
        }
        const char* DownedInfo(bool isClient)
        {
            const coop::downed::Rules rules = DownedRules();
            if (rules.bleed <= 0.0f) return isClient ? "Host setting: one death ends the run for both." : "One death ends the run for both.";
            static char s[160];
            char downs[32] = "";
            if (rules.maxDowns) snprintf(downs, sizeof downs, ", %d downs per encounter", rules.maxDowns);
            snprintf(s, sizeof s, isClient ? "Host setting: a killing hit downs you and your partner can help you up. Bleed-out %d s%s."
                : "A killing hit downs you: your partner holds Interact next to you to help you up. Bleed-out %d s%s. Both down ends the run.",
                coop::downed::ui::BleedSecs(rules.bleed), downs);
            return s;
        }

        // CO-OP OPTIONS. Rows 1-4 (otherFlow) are the only buttons every PC draws. Row 5 (continueOption)
        // is hidden by the page's data source with no saved run: menu2 component hidden bit +0x4E0 bit7, set only by
        // Menu2Comp_SetHidden exe+1FF99A0 and read by its visible getter exe+1FF8660; the gui2 visible bit (+0x229,
        // vt+0x2E8) the hook guards is another flag. So row 4 opens a second set of rows on the same page:
        // options on rows 1-3, row 4 MORE / BACK. A new option = one kOpts entry + its switch cases.
        enum class Opt { SharedLoot, CoopDiff, Downed, Credits };
        const Opt kOpts[] = { Opt::SharedLoot, Opt::CoopDiff, Opt::Downed, Opt::Credits };
        constexpr int kOptCount = static_cast<int>(sizeof(kOpts) / sizeof(kOpts[0]));
        bool      g_optMode = false;     // the page shows the CO-OP OPTIONS rows
        int       g_optPage = 0;
        uint64_t  g_row4Ms = 0;
        SafetyHookInline g_hkRogueBack;

        uint64_t RowBtn(int r) { return r == 0 ? I.newRun : r == 1 ? I.challenges : r == 2 ? I.extras : I.tutorials; }
        const Opt* OptOnRow(int row)
        {
            const int i = coop::lobbyui::OptEntryAt(g_optPage, row, kOptCount);
            return i >= 0 ? &kOpts[i] : nullptr;
        }

        void LeaveOptions()
        {
            if (!g_optMode) return;
            g_optMode = false;
            g_optPage = 0;
            g_showCreditsCard = false;
        }

        // Row 4 (buttonTutorials): one press reaches hk_StackPushPage and hk_RogueAction in the same frame.
        void PressRow4()
        {
            const uint64_t now = GetTickCount64();
            if (now - g_row4Ms < 150) return;
            g_row4Ms = now;
            if (!g_optMode) {
                g_optMode = true;
                g_optPage = 0;
            }
            else if (g_optPage + 1 < coop::lobbyui::OptPages(kOptCount)) {
                ++g_optPage;
            }
            else LeaveOptions();
        }

        void PressOptRow(int row)
        {
            const Opt* o = OptOnRow(row);
            if (!o) return;
            switch (*o) {
            case Opt::SharedLoot: ToggleSharedLoot(); break;
            case Opt::CoopDiff: CycleCoopDifficulty(); break;
            case Opt::Downed: CycleDowned(); break;
            case Opt::Credits: ToggleCreditsCard(); break;
            }
        }

        void DressOptionRows()
        {
            const uint64_t labels[3] = { I.newRunLabel, I.challengesLabel, I.extrasLabel };
            char text[48];
            for (int r = 0; r < 3; ++r) {
                const Opt* o = OptOnRow(r);
                text[0] = 0;
                if (o && *o == Opt::SharedLoot) snprintf(text, sizeof text, "SHARED LOOT: %s", coop::link::SharedLoot() ? "ON" : "OFF");
                else if (o && *o == Opt::CoopDiff) snprintf(text, sizeof text, "CO-OP DIFFICULTY: %s", kCoopDiffNames[coop::link::CoopDifficulty()]);
                else if (o && *o == Opt::Downed) DownedLabel(text, sizeof text);
                else if (o && *o == Opt::Credits) snprintf(text, sizeof text, "CREDITS");
                gui2::SetText(labels[r], text);
            }
            const int pages = coop::lobbyui::OptPages(kOptCount);
            if (g_optPage + 1 < pages) snprintf(text, sizeof text, "MORE (%d/%d)", g_optPage + 1, pages);
            else snprintf(text, sizeof text, "BACK");
            gui2::SetText(I.tutorialsLabel, text);
        }

        const char* OptRowInfo(uint64_t focused, bool isClient)
        {
            if (focused == I.tutorials)
                return g_optPage + 1 < coop::lobbyui::OptPages(kOptCount) ? "More co-op options." : "Back to the MULTIPLAYER rows (Back does the same).";
            for (int r = 0; r < 3; ++r) {
                const Opt* o = focused == RowBtn(r) ? OptOnRow(r) : nullptr;
                if (!o) continue;
                if (*o == Opt::SharedLoot) return LootInfo(isClient);
                if (*o == Opt::CoopDiff) return DiffInfo(isClient);
                if (*o == Opt::Downed) return DownedInfo(isClient);
                return "View project credits and open-source licenses.";
            }
            return nullptr;
        }

        // The row whose press shows the credits card (the card closes when the focus leaves it).
        uint64_t CreditsBtn()
        {
            for (int r = 0; g_optMode && r < 3; ++r)
                if (const Opt* o = OptOnRow(r); o && *o == Opt::Credits) return RowBtn(r);
            return 0;
        }
        // Shared Hideout (host toggle + client run override).
        bool      g_sharedHideout = true;
        bool      g_clientHubOverride = false;
        uint64_t  g_clientHubNode = 0, g_clientHubSub = 0;
        uint64_t  g_hubWaitSince = 0;
        uint64_t  g_lastLoggedHubSub = 0;
        bool      g_pendingCharOk = false;   // verified RogueRunInfo + 0x1C site
        SafetyHookInline g_hkSetHubForChar, g_hkSetHub, g_hkStackPushPage;

        // Run setup. g_flowOk is false until the new prologues and the kind-global
        // sites match this exe. Nothing below calls those functions otherwise.
        bool      g_flowOk = false;
        bool      g_suppressPush = false;    // FDAD70's PushNext is skipped (fields still written)
        bool      g_releasing = false;       // the one real PushNext(9), so the hook does not hold it
        SafetyHookInline g_hkPushNext, g_hkQueuePop;
        using FnInt = void(__fastcall*)(int);
        FnInt     g_pushPage = nullptr;
        FnInt     g_applyDiff = nullptr;
        int32_t*  g_kind = nullptr;
        int32_t*  g_prevKind = nullptr;

        coop::setupflow::Machine g_flow;
        // the run about to load (pending +0x1C) and the one committed (+0x3C) both go to the gate, so the
        // borrowed-run latch is on before the run's first save (the Hideout rogue-set-run-active save).
        void NoteRunCommit(bool after)
        {
            coop::NoteGuestRunLoads(g_inCoopFlow && g_flow.client);
            const bool daily = g_kind && *g_kind == 2;
            int32_t ch = -1;
            if (after) ch = static_cast<int32_t>(DC::Call<"rogue-get-player-character">());
            else if (!g_pendingCharOk || !SafeRW(reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) + kPendingCharRva, &ch, sizeof ch, false)) return;
            coop::nrgate::NoteRunCharacter(ch, daily, after ? "committed" : "pending");
        }

        bool Matches(uint32_t rva, const char* hex)
        {
            const uint8_t* p = reinterpret_cast<const uint8_t*>(reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) + rva);
            const size_t len = std::strlen(hex);              // "AA BB CC": byte i at hex[3i], hex[3i+1]
            for (size_t i = 0; i * 3 + 1 < len; ++i) {
                unsigned v = 0;
                if (sscanf_s(hex + i * 3, "%2x", &v) != 1 || p[i] != v) return false;
            }
            return true;
        }

        uint64_t Focused() { return DC::Call<"menu2-get-focused-component">(static_cast<uint64_t>(MenuStack::main)); }


        void Message(const char* m)
        {
            snprintf(g_msg, sizeof(g_msg), "%s", m);
            g_msgUntil = g_now + 4000;
            TO1_LOG("[menu] %s\n", m);
        }

        // The lobby tooltip only draws on page-rogue. Setup pages get the same words
        // as a short debug-draw banner (see DrawSetupBanner).
        void ShowNote(const char* m)
        {
            Message(m);
            snprintf(g_note, sizeof(g_note), "%s", m);
            g_noteUntil = g_now + 4000;
        }

        const char* DiffName(uint8_t d)
        {
            for (const DiffBtn& b : kDiffs)
                if (b.index == d) return b.name;
            return "Unknown";
        }

        const DiffBtn* FindDiff(uint64_t action)
        {
            for (const DiffBtn& b : kDiffs)
                if (b.id == action) return &b;
            return nullptr;
        }

        coop::setupflow::Phase MapPhase(coop::link::Phase p)
        {
            return static_cast<coop::setupflow::Phase>(static_cast<uint8_t>(p));
        }

        void RefreshRole()
        {
            const bool client = coop::lobby::InLobby() && !coop::lobby::IsLobbyHost();
            if (client == g_flow.client) return;
            // Accepting an invite can switch roles without closing the page first.
            g_flow = {};
            g_flow.client = client;
            g_pickedLine[0] = 0;
        }

        bool KindSite(uint32_t rva, const char* hex, uint32_t target)
        {
            if (!Matches(rva, hex)) return false;
            const uint8_t* p = reinterpret_cast<const uint8_t*>(reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) + rva);
            int n = 0;
            const size_t len = std::strlen(hex);
            for (size_t i = 0; i * 3 + 1 < len; ++i) ++n;
            if (n < 4) return false;
            int32_t disp = 0;
            std::memcpy(&disp, p + (n - 4), 4);
            const uint32_t got = rva + static_cast<uint32_t>(n) + static_cast<uint32_t>(disp);
            if (got != target) {
                TO1_LOG("[menu] exe+%X displacement points at %X, expected %X\n", rva, got, target);
                return false;
            }
            return true;
        }

        void WriteStandardKind()
        {
            if (!g_kind || !g_prevKind) return;
            *g_prevKind = *g_kind;
            *g_kind = 0;
        }

        void PushPage(int which)
        {
            if (!g_flowOk || !g_pushPage) {
                TO1_LOG("[menu] PushPageForNewRunFlow(%d) not called - signature check failed\n", which);
                return;
            }
            g_pushPage(which);
        }

        void ApplyDifficulty(uint8_t diff)
        {
            if (!g_flowOk || !g_applyDiff) {
                TO1_LOG("[menu] difficulty %u not applied - signature check failed\n", diff);
                return;
            }
            g_suppressPush = true;
            g_applyDiff(static_cast<int>(diff));
            g_suppressPush = false;
        }

        const char* PartnerLabel()
        {
            const char* who = coop::link::PartnerName();
            if (who && who[0]) return who;
            const uint64_t id = coop::lobby::PartnerId();
            who = id ? net::steam::FriendName(id) : nullptr;
            return (who && who[0]) ? who : "your partner";
        }

        // ---------------------------------------------------------------- opening / closing the page
        void OpenPage(const char* why)
        {
            if (g_openPending || g_pageVisible) return;
            void* pageObj = g_mainTracker.PageObj();
            if (!pageObj) {
                // MENU2::PUSH_PAGE(main, "menu/page-rogue") here crashed the game. Wait for
                // the menu's own page object (its init actions or the next press bring it).
                if (!g_waitPageLogged) {
                    g_waitPageLogged = true;
                    TO1_LOG("[menu] waiting for main menu page object before opening MULTIPLAYER (%s)\n", why);
                }
                return;
            }
            g_waitPageLogged = false;
            g_openPending = true;
            g_pendingAt = g_now;
            // the way NO RETURN opens it: the game's own handler with NO RETURN's action. exe+FE0E90
            // reads the action block up to +0x128, so pass a zeroed 384-byte block, not one qword.
            uint64_t act[0x30] = { kActRogue };
            g_hkMain.unsafe_call<void>(pageObj, act);
        }

        void ClearClientHubOverride()
        {
            g_clientHubOverride = false;
            g_clientHubNode = 0;
            g_clientHubSub = 0;
            g_hubWaitSince = 0;
            g_lastLoggedHubSub = 0;
        }

        void OnOpened()
        {
            if (!coop::lobby::InLobby()) coop::lobby::Host();
            if (!coop::lobby::InLobby() || coop::lobby::IsLobbyHost())
                coop::link::SendSharedHub(g_sharedHideout ? 1 : 0, 0, 0);
            TO1_LOG("[menu] MULTIPLAYER page open%s\n", coop::lobby::InLobby() ? " (in a lobby)" : ", opening our lobby");
        }

        void DropLobbyWidgets();

        bool OnLockBox(uint64_t top) { return g_lockOpen && top && (top == g_lockPage || top == I.pageLock); }

        bool IsSetupPage(uint64_t top)
        {
            return top && (top == I.pageNewRun || top == I.pageDiff || top == I.pageChar || top == I.pageBox || OnLockBox(top));
        }

        // Character select, the overwrite box and the lock box are still the held confirm.
        // Back to an earlier setup page, or to the lobby, drops the hold.
        bool IsHoldPage(uint64_t top)
        {
            return top == I.pageChar || top == I.pageBox || OnLockBox(top);
        }

        // ---------------------------------------------------------------- the lock box
        // A pick locks: the game's own box covers character select, so pad, keyboard and mouse reach nothing but CANCEL.
        bool StackShown() { return DC::BoolResult(DC::Call<"menu2-is-page-stack-shown?">(static_cast<uint64_t>(MenuStack::main))); }

        // Only from inside PushNext(9), which is the overwrite box's own OK: the focus then goes from box to box in one
        // update. Opened from Tick, the script of character select would wake up in between and take the focus.
        void OpenLockBox()
        {
            g_lockOpen = g_lockSeen = false;
            if (!g_noLockBox && StackShown()) {   // a box opened on a hidden stack hides the whole stack again when it closes
                // title and text: the game's own "Cancel", until DressLockBox writes ours
                g_lockPage = DC::Call<"menu2-push-message-box">(static_cast<uint64_t>(MenuStack::main),
                    reinterpret_cast<uint64_t>(kLockName), SID("MENU_CANCEL"), SID("MENU_CANCEL"), 0ull, SID("pnr-lock-box"), 2ull, 1ull);
                g_lockOpen = g_lockPage && g_lockPage != ~0ull;
            }
            if (!g_lockOpen) TO1_LOG("[menu] the lock box did not open: Back cancels\n");
        }

        void CloseLockBox()
        {
            if (g_lockOpen) DC::Call<"menu2-pop-page">(static_cast<uint64_t>(MenuStack::main), kLockSid);
        }

        // False: the box has other widgets than we know, so the banner has to say it.
        bool DressLockBox(bool peerReady)
        {
            if (!gui2::Widget(I.lockText) || !gui2::Widget(I.lockButton)) return false;
            gui2::SetText(I.lockTitle, "CHARACTER LOCKED IN");
            gui2::SetText(I.lockText, peerReady ? "Both players are ready."
                : !coop::lobby::PartnerId() ? "Your partner left the lobby."
                : coop::link::GetState() == coop::link::State::Lost ? "Connection to your partner lost - retrying..."
                : "Waiting for your partner to choose a character...");
            gui2::SetText(I.lockButton, "CANCEL");
            return true;
        }

        // The lock is taken back: CANCEL, Back, another page, or the lobby is gone.
        void DropHold(const char* why)
        {
            g_flow.CancelHold();
            // the Hideout sent with the lock belongs to the character that is no longer picked
            if (!g_flow.client) coop::link::SendSharedHub(g_sharedHideout ? 1 : 0, 0, 0);
            coop::link::SetPhase(coop::link::Phase::InSetup);
            TO1_LOG("[menu] our character is free again: %s\n", why);
        }

        // The box stays while CANCEL is not allowed: the first moment (a double click on BEGIN lands on it), and from the
        // moment the partner is locked in too. Our own closes come after the hold ended or the load was released.
        void __fastcall hk_QueuePop(void* stack, uint64_t page)
        {
            if (page == kLockSid && g_lockOpen && g_flow.holding && !g_flow.launched) {
                const auto peer = g_flow.PeerNow(MapPhase(coop::link::PartnerPhase()), coop::link::StartAcked());
                if (!g_flow.MayCancel(GetTickCount64(), peer, coop::setupflow::SettleMs(coop::link::PingMs()))) return;
            }
            g_hkQueuePop.unsafe_call<void>(stack, page);
        }

        void NoteMenuPage(uint64_t top)
        {
            const char* page = "in-game";      // or loading: no page on top
            // The last run is not closed yet: a START taken now would be ignored and lost.
            if (g_flow.launched || g_flow.reachedInRun) page = "menu/other";
            else if (top == I.rogue) page = "menu/page-rogue";
            else if (top == I.main) page = "menu/page-game-select";
            // his own No Return setup (a START must not arm that run): it waits until he is back on page-rogue
            else if (IsSetupPage(top) && !g_inCoopFlow) page = "menu/other";
            else if (top == I.pageNewRun) page = "menu/page-new-run";
            else if (top == I.pageDiff) page = "menu/page-new-run-difficulty";
            else if (top == I.pageChar) page = "t2r-menu-character-select/t2r-character-select";
            else if (top == I.pageBox || OnLockBox(top)) page = "menu/message-box-yes-no_newrun";   // both cover character select
            else if (top) page = "menu/other";
            coop::link::SetMenuPage(page);
        }

        void OnClosed()
        {
            g_inCoopFlow = false;
            g_leftRogue = false;
            g_lockOpen = g_lockSeen = false;
            g_flow = {};
            g_pickedLine[0] = 0;
            ClearClientHubOverride();
            coop::ClearNoReturnSetup();
            coop::nrunlock::Update(false, false);   // no borrowed characters outside the flow
            TO1_LOG("[menu] MULTIPLAYER page closed, leaving the lobby\n");
            // The page destroys widgets spawned onto it. Forget them, or the next visit
            // still holds the dead ids and draws nothing.
            DropLobbyWidgets();
            coop::link::SayBye();
            coop::lobby::Leave();
        }

        // ---------------------------------------------------------------- the page's rows
        bool LobbyReadyToSetup()
        {
            if (!coop::lobby::InLobby()) { Message("Opening the lobby..."); coop::lobby::Host(); return false; }
            // A friend is not required to open the setup pages. The run load still waits
            // until both players lock their character (or there is no partner to wait for).
            if (!g_flowOk) { Message("Multiplayer setup is unavailable on this game build."); return false; }
            return true;
        }

        // Host START on MULTIPLAYER: a real standard run, then the difficulty page.
        // The kind page (Daily / Custom / Standard) is not opened. START is not sent yet.
        void HostBeginStandard()
        {
            if (!LobbyReadyToSetup()) return;
            WriteStandardKind();
            g_inCoopFlow = true;
            g_flowAt = g_now;
            g_pageVisible = false;
            coop::nrunlock::Update(true, false);   // on before the first setup page builds
            coop::link::SetPhase(coop::link::Phase::InSetup);
            TO1_LOG("[menu] we pressed START (host)\n");
            PushPage(2);
        }

        constexpr const char* kFriendInRun = "Your friend is in a run - you can play together when it is over.";

        // The client's character select, only after a difficulty START for this setup. It opens by itself when the host
        // picks; START opens it again after a step back. page-new-run and the difficulty page are skipped.
        void ClientOpenCharacterSelect(bool byHost)
        {
            if (!g_flowOk || !coop::SaveBlockReady()) {   // never the host's run without the block on our own save
                ShowNote("Multiplayer setup is unavailable on this game build.");
                return;
            }
            RefreshRole();
            if (!g_flow.ClientMayOpenCharacterSelect()) {
                ShowNote(coop::link::PartnerPhase() == coop::link::Phase::InRun ? kFriendInRun : "Waiting for host to select difficulty.");
                return;
            }
            if (coop::link::GetState() != coop::link::State::Up) {
                ShowNote("Still connecting to your friend...");
                return;
            }
            g_flow.openDue = false;
            g_inCoopFlow = true;
            g_flowAt = g_now;
            g_pageVisible = false;
            coop::nrunlock::Update(true, false);   // on before character select builds
            coop::link::SetPhase(coop::link::Phase::InSetup);
            TO1_LOG("[menu] character select opens (client, %s): difficulty %u, seed %08X\n", byHost ? "the host picked" : "we pressed START", g_flow.diff, g_flow.seed);
            PushPage(5);
        }

        void HostPickDifficulty(const DiffBtn* d, void* page, const uint64_t* action)
        {
            if (!LobbyReadyToSetup()) return;
            uint32_t seed = static_cast<uint32_t>(GetTickCount64() * 2654435761ull);
            if (!seed) seed = 1;
            // The set-seed hook reads this as soon as the game asks. Latch it before
            // the handler, which applies the difficulty and opens character select.
            coop::ArmNoReturnSetup(seed, d->index, false);
            coop::link::SendSharedHub(g_sharedHideout ? 1 : 0, 0, 0);
            if (!coop::link::Start(seed, d->index, coop::HostBoardRules()))
                TO1_LOG("[menu] no partner is connected: the difficulty stays here\n");
            RefreshRole();
            g_flow.OnStart(0, seed, d->index);
            TO1_LOG("[menu] we picked difficulty %u (%s), seed %08X\n", d->index, d->name, seed);
            g_hkRogue.unsafe_call<void>(page, action);
        }

        void Invite()
        {
            if (coop::lobby::InLobby() && !coop::lobby::IsLobbyHost()) { Message("Only the host invites."); return; }
            if (coop::lobby::MemberCount() >= 2) { Message("The lobby is full."); return; }
            coop::lobby::Invite();
        }

        // ---------------------------------------------------------------- hooks
        void hk_MainAction(void* page, const uint64_t* action)
        {
            g_mainTracker.OnMainAction(page, gui2::Widget(I.main));
            const uint64_t a = action ? *action : 0;
            const uint64_t focused = Focused();
            // our row: its own action, or a press while it has the focus, opens the MULTIPLAYER page.
            // A select while the dot is still on STORY is STORY's (focused != story).
            if (g_row && (a == g_rowAction || (focused == g_row && focused != I.story &&
                (DC::JOYPAD_COMMAND_ACTIVE(SID("menu-select")) || (GetAsyncKeyState(VK_LBUTTON) & 0x8000))))) {
                OpenPage("MULTIPLAYER row");
                return;
            }
            g_hkMain.unsafe_call<void>(page, action);
        }

        // Our next page is queued and page-rogue still takes one round of input: the game would open its own page over ours,
        // or leave under it. The 3 s net in Tick sets g_leftRogue, so nothing stays blocked when no page comes.
        bool PageComing()
        {
            return g_inCoopFlow && !g_pageVisible && !g_leftRogue && MENU2::GET_TOP_PAGE_IN_STACK(MenuStack::main) == I.rogue;
        }

        uintptr_t __fastcall hk_StackPushPage(void* stack, const char* pagePath, void* params)
        {
            // buttonTutorials pushes menu/page-tutorials directly in GUI2 instead of
            // sending a button action to hk_RogueAction. Swallow it while MULTIPLAYER is open
            // and toggle the CREDITS card in place (zero flash, solo NO RETURN untouched).
            if (pagePath && reinterpret_cast<uintptr_t>(pagePath) >= 0x10000 && (g_pageVisible || PageComing())) {
                char buf[64];
                CopyJointName(pagePath, buf, sizeof buf);
                if (std::strstr(buf, "page-tutorials") != nullptr) {
                    if (g_pageVisible) PressRow4();        // row 4 is CO-OP OPTIONS / MORE / BACK
                    return 0;
                }
            }
            return g_hkStackPushPage.unsafe_call<uintptr_t>(stack, pagePath, params);
        }

        // Back (Esc / Circle) on CO-OP OPTIONS goes back to the MULTIPLAYER rows instead of closing the
        // page, which would leave the lobby. Every other Back goes to the game. The one caller ignores rax.
        uintptr_t __fastcall hk_RogueBack(void* page, uintptr_t arg)
        {
            if (g_optMode && g_pageVisible) {
                LeaveOptions();
                return 0;
            }
            if (PageComing()) return 0;
            if (g_pageVisible) g_backAt = g_now;   // he is leaving: character select must not open over that
            return g_hkRogueBack.unsafe_call<uintptr_t>(page, arg);
        }

        void __fastcall hk_SetHubForChar(uintptr_t runInfo)
        {
            g_hkSetHubForChar.unsafe_call<void>(runInfo);
            uint64_t ovNode = 0, ovSub = 0;
            if (!coop::setupflow::ResolveHideoutOverride(g_clientHubOverride, g_clientHubNode, g_clientHubSub,
                    &ovNode, &ovSub))
                return;
            if (runInfo < 0x10000 || (runInfo & 7u)) return;
            uint64_t origSub = 0;
            SafeRW(runInfo + 0x58, &origSub, sizeof origSub, false);
            SafeRW(runInfo + 0x50, &ovNode, sizeof ovNode, true);
            SafeRW(runInfo + 0x58, &ovSub, sizeof ovSub, true);
            g_lastLoggedHubSub = ovSub;
            TO1_LOG("[menu] Hideout: %s becomes the host's %s\n", coop::setupflow::HideoutFactionName(origSub), coop::setupflow::HideoutFactionName(ovSub));
        }

        void __fastcall hk_SetHub(uintptr_t runInfo, uint64_t node, uint64_t sub)
        {
            uint64_t ovNode = 0, ovSub = 0;
            if (coop::setupflow::ResolveHideoutOverride(g_clientHubOverride, g_clientHubNode, g_clientHubSub,
                    &ovNode, &ovSub)) {
                if (sub != ovSub || g_lastLoggedHubSub != ovSub) {
                    g_lastLoggedHubSub = ovSub;
                    TO1_LOG("[menu] Hideout: %s becomes the host's %s\n", coop::setupflow::HideoutFactionName(sub), coop::setupflow::HideoutFactionName(ovSub));
                }
                g_hkSetHub.unsafe_call<void>(runInfo, ovNode, ovSub);
                return;
            }
            g_hkSetHub.unsafe_call<void>(runInfo, node, sub);
        }

        // the character id PushNext(9) commits (RogueRunInfo+0x1C), -1 when unknown.
        int32_t PendingChar()
        {
            int32_t pending = -1;
            if (!g_pendingCharOk) return -1;
            const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            if (!SafeRW(base + kPendingCharRva, &pending, sizeof pending, false)) return -1;
            return pending;
        }

        void __fastcall hk_PushNext(int index)
        {
            if (g_suppressPush) return;
            // The lobby closed while this player was choosing: the run would load for them alone (a guest: without saving).
            if (index == 9 && !g_releasing && InCoopFlow() && !coop::lobby::InLobby()) {
                TO1_LOG("[menu] the run does not load: the lobby is closed\n");
                ShowNote("The lobby is closed - press Back");
                return;
            }
            // a character that is really locked never loads while the override is off.
            // A load that is not held for the partner ends the override here (the held one ends at the release).
            if (index == 9 && !g_releasing) {
                const int32_t pending = PendingChar();
                if (coop::nrunlock::RefuseLoad(pending, g_kind && *g_kind == 2)) {   // a native daily run may use a locked character
                    TO1_LOG("[menu] character %d is locked outside MULTIPLAYER: not loaded\n", pending);
                    ShowNote("That character is locked outside Multiplayer");
                    return;
                }
                if (!(g_inCoopFlow && g_flowOk && coop::lobby::PartnerId() && !g_flow.launched))
                    coop::nrunlock::OnRunLoad();
            }
            // Only the run-load index is held. Index 4 is how difficulty opens character select.
            // With nobody else in the lobby there is no partner to wait for, so the load runs.
            if (!g_releasing && index == 9 && g_inCoopFlow && g_flowOk && coop::lobby::PartnerId()) {
                RefreshRole();
                const auto peer = g_flow.PeerNow(MapPhase(coop::link::PartnerPhase()), coop::link::StartAcked());
                if (g_flow.client && !g_flow.startValid) {
                    TO1_LOG("[menu] the run does not load: the host has not started one\n");
                    ShowNote("Waiting for host to select difficulty.");
                    return;
                }
                if (g_flow.OnLaunchRequested(GetTickCount64(), peer)) {
                    if (!g_flow.client) {
                        const int32_t prevCh = static_cast<int32_t>(DC::Call<"rogue-get-player-character">());
                        int32_t ch = prevCh;
                        if (g_pendingCharOk) {
                            const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
                            int32_t pending = -1;
                            if (SafeRW(base + kPendingCharRva, &pending, sizeof pending, false) && pending >= 0 && pending <= 14)
                                ch = pending;
                        }
                        const uint64_t hostSub = coop::setupflow::HideoutSubForCharacter(ch);
                        // Send HUB reliably BEFORE Phase::ReadyToLoad on the same channel so it arrives first.
                        coop::link::SendSharedHub(g_sharedHideout ? 1 : 0, coop::setupflow::kHideoutHubNode, hostSub, ch);
                        TO1_LOG("[menu] we locked character %d in, Hideout %s, shared hideout %s\n",
                            ch, coop::setupflow::HideoutFactionName(hostSub), g_sharedHideout ? "on" : "off");
                    }
                    coop::link::SetPhase(coop::link::Phase::ReadyToLoad);
                    OpenLockBox();
                    g_noteUntil = 0;                       // the "locked in" banner answers this press
                    TO1_LOG("[menu] ready, waiting for the partner (%s)\n", coop::setupflow::PeerReady(peer) ? "ready" : "not ready yet");
                    return;
                }
            }
            if (index == 9) g_flow.CancelHold();    // the partner left while we were locked in: no "waiting" over the load
            if (index == 9) NoteRunCommit(false);
            g_hkPushNext.unsafe_call<void>(index);
            if (index == 9) NoteRunCommit(true);
        }

        void hk_RogueAction(void* page, const uint64_t* action)
        {
            const uint64_t a = action ? *action : 0;
            const bool mp = g_pageVisible || g_inCoopFlow;
            if (mp) {
                if (a == kActDaily || a == kActCustomRun) {
                    TO1_LOG("[menu] swallowed %s\n", a == kActDaily ? "buttonDailyRun" : "buttonCustomRun");
                    ShowNote("Standard Run only in Multiplayer");
                    return;
                }
                if (a == kActCustomDiff) {
                    TO1_LOG("[menu] swallowed buttonNewRunCustom\n");
                    ShowNote("Custom difficulty is disabled in Multiplayer");
                    return;
                }
                if (const DiffBtn* d = FindDiff(a)) {
                    if (!coop::lobby::IsLobbyHost()) {
                        TO1_LOG("[menu] swallowed difficulty %s on the client\n", d->name);
                        ShowNote(coop::lobby::InLobby() ? "Waiting for host to select difficulty." : "The lobby is closed - press Back");
                        return;
                    }
                    HostPickDifficulty(d, page, action);
                    return;
                }
            }
            if ((a == kActNewRun || a == kActChallenges || a == kActRogueExtras || a == kActTutorials) && PageComing()) return;
            if (g_pageVisible) {
                // row 4 opens / pages / leaves CO-OP OPTIONS; rows 1-3 there are options
                const int row = a == kActNewRun ? 0 : a == kActChallenges ? 1 : a == kActRogueExtras ? 2 : a == kActTutorials ? 3 : -1;
                if (row == 3) { PressRow4(); return; }
                if (row >= 0 && g_optMode) { PressOptRow(row); return; }
                if (a == kActNewRun) {
                    if (coop::lobby::IsLobbyHost() || !coop::lobby::InLobby()) HostBeginStandard();   // host gone = we open our own lobby
                    else ClientOpenCharacterSelect(false);
                    return;
                }
                if (a == kActChallenges) {
                    Invite();
                    return;
                }
                if (a == kActRogueExtras) {
                    // SHARED HIDEOUT toggle; host-controlled.
                    if (coop::lobby::InLobby() && !coop::lobby::IsLobbyHost()) {
                        Message("Host controls Shared Hideout.");
                        return;
                    }
                    g_sharedHideout = !g_sharedHideout;
                    coop::link::SendSharedHub(g_sharedHideout ? 1 : 0, 0, 0);
                    TO1_LOG("[menu] shared hideout: %s\n", g_sharedHideout ? "on" : "off");
                    return;
                }
                if (a == kActResumeRun) return;   // hidden here, never ours
            }
            // the native Resume Run would play a run this game must not save or count.
            if (!g_pageVisible && a == kActResumeRun && coop::NativeResumeBlocked()) {
                TO1_LOG("[menu] swallowed native buttonResumeRun - borrowed or guest run in memory\n");
                ShowNote("Restart the game to resume your own run");
                return;
            }
            g_hkRogue.unsafe_call<void>(page, action);
        }

        // ---------------------------------------------------------------- per frame
        void AlignMainColumn();

        // The button the menu is drawing. The other two PlayStation buttons stay hidden
        // and never paint, which is why a borrowed hidden row never showed up.
        void TakeLiveRow()
        {
            struct Item { const char* rel; const char* leaf; };
            static const Item kLive[] = {
                { "anim-group.container.buttonPsnSignIn", "buttonPsnSignIn" },
                { "anim-group.container.buttonPsnLink", "buttonPsnLink" },
                { "anim-group.container.buttonPsnOverlay", "buttonPsnOverlay" },
            };
            if (!gui2::Widget(I.mainContainer)) return;
            const Item* live = nullptr;
            uint64_t liveId = 0;
            const Item* fallback = nullptr;
            uint64_t fallbackId = 0;
            bool any = false;
            for (const Item& it : kLive) {
                const uint64_t id = Id(kMainPage, it.rel);
                if (!gui2::Widget(id)) continue;
                any = true;
                if (!fallback) { fallback = &it; fallbackId = id; }
                if (gui2::Visible(id)) { live = &it; liveId = id; break; }
            }
            if (!any) {
                if (++g_adoptTries >= 6 && !g_rowGiveUp) {
                    g_rowGiveUp = true;
                    TO1_LOG("[menu] no PlayStation button on this menu\n");
                }
                return;
            }
            // Signed in, this PC draws none of the three. A hidden row never paints, so
            // force the first one on and keep it on (the menu turns it back off).
            // Wait 15 frames first: while the menu builds, Link / Overlay can show a frame late.
            if (live) {
                g_hiddenFrames = 0;
            } else {
                if (++g_hiddenFrames < 15) return;
                live = fallback;
                liveId = fallbackId;
                if (!g_forcedLogged) {
                    g_forcedLogged = true;
                    TO1_LOG("[menu] no PlayStation row is showing; forcing %s on as MULTIPLAYER\n", live->leaf);
                }
            }
            if (liveId == g_row && gui2::Widget(g_row)) return;
            g_row = liveId;
            std::string lab(live->rel);
            lab += ".label0";
            g_rowLabel = Id(kMainPage, lab.c_str());
            g_rowAction = ToStringId64(live->leaf);
            snprintf(g_rowName, sizeof(g_rowName), "%s", live->leaf);
            g_moveLogged = g_rowLit = false;
        }

        void DressMainMenu()
        {
            uint8_t* w = gui2::Widget(I.main);
            if (g_mainTracker.OnMainTick(w)) {       // a new main menu instance (keeps a page object its init actions brought)
                g_row = g_rowLabel = g_rowAction = 0;
                g_rowGiveUp = g_moveLogged = g_rowLit = false;
                g_forcedLogged = g_forceVisLogged = false;
                g_hiddenFrames = 0;
                g_adoptTries = 0;
                g_pitchReady = g_rectLogged = false;
                g_pitch = 0;
            }
            if (!w) return;
            if (g_row && !gui2::Widget(g_row)) g_row = 0;
            if (!g_rowGiveUp) TakeLiveRow();
            if (g_row) {
                // The menu writes its own PlayStation label back. SetText only writes
                // when the text differs, so this keeps MULTIPLAYER without a rewrite every frame.
                if (g_rowLabel) gui2::SetText(g_rowLabel, "MULTIPLAYER");
                // The menu hides the unused PlayStation rows every refresh. Put this one
                // back each frame, or the row stays in the list and never paints.
                const bool wasShown = gui2::Visible(g_row);
                if (!wasShown) gui2::SetVisible(g_row, true);
                if (g_rowLabel && !gui2::Visible(g_rowLabel)) gui2::SetVisible(g_rowLabel, true);
                if (!g_rowLit) {
                    gui2::SetAlpha(g_row, 1.f);
                    if (g_rowLabel) gui2::SetAlpha(g_rowLabel, 1.f);
                    g_rowLit = true;
                }
                if (!wasShown && !g_forceVisLogged) {
                    g_forceVisLogged = true;
                    TO1_LOG("[menu] MULTIPLAYER row was hidden; set visible\n");
                }
                if (Focused() == g_row)
                    gui2::SetText(I.mainTip, "Play No Return online with a Steam friend.");
            }
            if (g_row && gui2::Follows(I.story) != g_row) {
                const bool moved = gui2::MoveAfter(I.mainContainer, g_row, I.story);
                if (!moved && !g_moveLogged) {
                    TO1_LOG("[menu] WARNING: the MULTIPLAYER row could not be moved under STORY\n");
                    g_moveLogged = true;
                }
            }
            AlignMainColumn();
        }

        // The row's place in the child list is focus order only. Its rectangle is still down
        // by QUIT. Put it between STORY and NO RETURN and move the rows under STORY down by one.
        void AlignMainColumn()
        {
            gui2::Rect story, rogue, row;
            if (!gui2::GetRect(I.story, story) || !gui2::GetRect(I.rogueBtn, rogue))
                return;
            const bool haveRow = g_row && gui2::GetRect(g_row, row);
            if (!g_pitchReady) {
                const float pitch = rogue.t - story.t;
                const float rowH = story.h > rogue.h ? story.h : rogue.h;
                const bool column = fabsf(pitch) > rowH * 0.45f && fabsf(pitch) < rowH * 4.f
                    && fabsf(story.w - rogue.w) < story.w * 0.5f;
                if (!column) {
                    if (!g_rectLogged) {
                        g_rectLogged = true;
                        TO1_LOG("[menu] column rects are not a row stack (story %.1f,%.1f %.0fx%.0f  rogue %.1f,%.1f %.0fx%.0f  row %.1f,%.1f)\n",
                            story.l, story.t, story.w, story.h, rogue.l, rogue.t, rogue.w, rogue.h,
                            haveRow ? row.l : 0.f, haveRow ? row.t : 0.f);
                    }
                    return;
                }
                g_pitch = pitch;
                g_pitchReady = true;
            }
            if (!g_row) return;   // don't open a blank slot until the row exists
            const float pitch = g_pitch;
            const uint64_t down[] = { I.makingBtn, I.extrasBtn, I.optionsBtn, I.rogueBtn };
            for (int i = 0; i < 4; ++i) {
                gui2::Rect r;
                if (!gui2::GetRect(down[i], r)) continue;
                const float top = story.t + pitch * static_cast<float>(5 - i);   // making 5, extras 4, options 3, rogue 2
                if (fabsf(r.t - top) < 2.f && fabsf(r.l - story.l) < 2.f) continue;
                gui2::SetRect(down[i], story.l, top, r.w, r.h);
            }
            const float top = story.t + pitch;
            if (!g_row) return;
            if (haveRow && fabsf(row.t - top) < 2.f && fabsf(row.l - story.l) < 2.f && fabsf(row.w - story.w) < 2.f) return;
            gui2::SetRect(g_row, story.l, top, story.w, story.h);
        }

        void DropLobbyWidgets()
        {
            g_lob = {};
            g_showCreditsCard = false;
        }

        // The game window's client size, as a 720-tall virtual width. 16:9 is 1280; 21:9 is
        // about 1720. TextPrint uses that width while the debug rectangle stays 1280 wide.
        float TextScaleX()
        {
            float virtW = 1280.f;
            // the window is found once and re-found only when it is gone or hidden
            // (EnumWindows ran every frame before).
            static HWND s_hwnd = nullptr;
            if (!s_hwnd || !IsWindow(s_hwnd) || !IsWindowVisible(s_hwnd)) {
                struct Find { DWORD pid; HWND hwnd; };
                Find f{ GetCurrentProcessId(), nullptr };
                EnumWindows([](HWND w, LPARAM lp) -> BOOL {
                    auto* want = reinterpret_cast<Find*>(lp);
                    DWORD pid = 0;
                    GetWindowThreadProcessId(w, &pid);
                    if (pid != want->pid || !IsWindowVisible(w) || IsIconic(w)) return TRUE;
                    RECT rc{};
                    if (!GetClientRect(w, &rc) || rc.right < 64 || rc.bottom < 64) return TRUE;
                    want->hwnd = w;
                    return FALSE;
                }, reinterpret_cast<LPARAM>(&f));
                s_hwnd = f.hwnd;
            }
            RECT rc{};
            if (s_hwnd && GetClientRect(s_hwnd, &rc) && rc.bottom > 0 && rc.right > 0) {
                const float cw = static_cast<float>(rc.right);
                const float ch = static_cast<float>(rc.bottom);
                if (ch > 1.f) virtW = 720.f * (cw / ch);
            }
            if (!(virtW > 64.f)) virtW = 1280.f;
            return (std::max)(virtW / 1280.f, 1.f);   // narrower than 16:9 the engine keeps text 1280 wide
        }

        // Debug draw is the engine's 1280x720 space. The menu group is center-origin,
        // normally 3840x2160. The tutorial image does not paint a rectangle, so the
        // glass is drawn here, in the same rect as the words.
        // one card drawer for the lobby box and the credits card. Each line sits on a row;
        // rule[i] > 0 draws a separator of that alpha under row i.
        struct GlassLine { const char* text; int row; bool right; bool dim; };
        void DrawGlass(float L, float T, float W, float H, const gui2::Rect& group, float row, float gap,
                       const GlassLine* lines, int nLines, const uint8_t* rule, int nRules)
        {
            const float gw = group.w > 100.f ? group.w : 3840.f;
            const float gh = group.h > 100.f ? group.h : 2160.f;
            const float gl = group.w > 100.f ? group.l : -1920.f;
            const float gt = group.h > 100.f ? group.t : -1080.f;
            const float sx = 1280.f / gw;
            const float sy = 720.f / gh;
            const float x1 = (L - gl) * sx;
            const float y1 = (T - gt) * sy;
            const float x2 = (L + W - gl) * sx;
            const float y2 = (T + H - gt) * sy;
            if (!(x2 > x1) || !(y2 > y1)) return;
            DebugDrawCommon::DrawRectangle(x1, y1, x2, y2, _rgba(8, 8, 8, 175));
            // a 1 px translucent border, four thin edges.
            const uint32_t edge = _rgba(255, 255, 255, 45);
            DebugDrawCommon::DrawRectangle(x1, y1, x2, y1 + 1.f, edge);
            DebugDrawCommon::DrawRectangle(x1, y2 - 1.f, x2, y2, edge);
            DebugDrawCommon::DrawRectangle(x1, y1 + 1.f, x1 + 1.f, y2 - 1.f, edge);
            DebugDrawCommon::DrawRectangle(x2 - 1.f, y1 + 1.f, x2, y2 - 1.f, edge);
            const float pad = 36.f;
            const float innerL = L + pad;
            const float innerR = L + W - pad;
            for (int i = 0; i < nRules; ++i) {
                if (!rule[i]) continue;
                const float ruleTop = T + pad + (row + gap) * static_cast<float>(i) + row + gap * 0.45f;
                const float a = (ruleTop - gt) * sy;
                DebugDrawCommon::DrawRectangle((innerL - gl) * sx, a, (innerR - gl) * sx, a + 1.6f, _rgba(255, 255, 255, rule[i]));
            }
            // The rectangle is 1280 wide. TextPrint follows the window: virtW = 720 * (w/h),
            // so 16:9 stays 1280 and 21:9 lands near 1720 (the old 1718/1280 frame).
            // Y matches the rectangle. Drawn after the glass, so the words sit on it.
            const float font = 1.0f;
            const float textX = TextScaleX();
            const uint32_t ink = _rgb(245, 245, 245);
            const uint32_t dim = _rgb(190, 190, 190);
            auto vx = [&](float gui) { return (gui - gl) * sx; };
            auto vy = [&](float gui) { return (gui - gt) * sy; };
            const float rowV = row * sy;
            const float avail = (vx(innerR) - vx(innerL)) * textX;   // text space, like x below
            auto measure = [&](const char* s, float f, float* h) {
                const vec2 sz = DebugDrawCommon::GetTextWidthHeight(s, f);
                *h = sz.y;
                return (sz.x > 4.f && sz.x < 2000.f) ? sz.x : 10.f * f * static_cast<float>(std::strlen(s));
            };
            // Leave a small rounding margin. The full string is always drawn, including the attribution.
            auto line = [&](const char* s, float guiTop, bool right, uint32_t color) {
                if (!s || !s[0]) return;
                float useFont = font, h = 0.f;
                float width = measure(s, useFont, &h);
                if (avail <= 0.f) return;
                for (int pass = 0; pass < 3 && width > avail; ++pass) {
                    useFont *= (avail * .98f) / width;
                    width = measure(s, useFont, &h);
                }
                float x = vx(L + pad) * textX;
                if (right) x = vx(L + W - pad) * textX - width;
                const float y = vy(guiTop) + (rowV - h) * 0.5f;
                DebugDrawCommon::DrawTextPrintV(x, y, useFont, color, "%s", s);
            };
            for (int i = 0; i < nLines; ++i)
                line(lines[i].text, T + pad + (row + gap) * static_cast<float>(lines[i].row), lines[i].right, lines[i].dim ? dim : ink);
        }

        // Group space is the full screen (the column's rect is in that space). The cork board is
        // the right portion of it; the panel sits there, level with the rows.
        void PlaceLobby(const char* title, const char* count, const char* first, const char* second, const char* status)
        {
            const GlassLine lobby[] = {
                { title, 0, false, false }, { count, 0, true, false },
                { first, 1, false, false }, { second, 2, false, false }, { status, 3, false, true } };
            // rows 3-5 are Twelve Weeks' NOTICE attribution word for word, split so no row is cut with "...".
            const GlassLine credits[] = {
                { "CREDITS", 0, false, false },
                { "Psychies No Return Co-op", 1, false, false }, { "created by Psych, Copyright (C) 2026", 2, false, true },
                { "Based on Twelve Weeks by Kellie -", 3, false, false }, { "https://github.com/", 4, false, false },
                { "kelliex3/Twelve-Weeks", 5, false, false },
                { "Modified from TLOU2 Campaign Co-op", 6, false, false }, { "Copyright (C) cheese123113, Kellie and contributors", 7, false, true },
                { "safetyhook, Zydis, Zycore, NdGameSdk, icemesh", 8, false, true },
                { "No warranty. You may share and change it", 9, false, false },
                { "under the GNU GPL v3: gnu.org/licenses/gpl-3.0", 10, false, false },
                { "https://github.com/psychie007/", 11, false, false },
                { "tlou2-no-return-coop", 12, false, false },
                { "Unofficial fan project. Not", 13, false, true }, { "affiliated with Naughty Dog / SIE.", 14, false, true } };
            const uint8_t lobbyRules[] = { 55, 24, 24 };      // under the header, between the seats, above the status
            const uint8_t creditRules[] = { 55, 0, 24, 0, 0, 24, 0, 24 };   // rule under the cheese123113 rows
            const bool card = g_showCreditsCard;
            gui2::Rect group{}, col{};
            const bool haveG = gui2::GetRect(I.group, group);
            const bool haveC = gui2::GetRect(I.pageCont, col);
            float L, T, W, H;
            if (haveG && haveC && group.w > 1000.f && col.h > 40.f) {
                // The cork board on a 3440x1440 hideout. One panel, words inside it.
                L = group.l + group.w * 0.73f;
                T = col.t;
                W = group.w * 0.20f;
            }
            else {
                L = 300.f; T = -480.f; W = 900.f;
            }
            if (card && haveG && group.w > 1000.f) {
                // Keep the right edge fixed and allow enough room for the longest NOTICE line.
                const float wide = std::clamp(.315f / TextScaleX(), .20f, .38f) * group.w;
                L += W - wide;
                W = wide;
            }
            // Header, host, one other seat, then the link status. The box ends under that line.
            // Keep the expanded credits within the original panel height.
            constexpr int creditRows = sizeof(credits) / sizeof(credits[0]);
            const float pad = 36.f, row = card ? 40.f : 64.f, gap = card ? 5.f : 24.f;
            const int rows = card ? creditRows : 4;
            H = pad * 2.f + row * static_cast<float>(rows) + gap * static_cast<float>(rows - 1);
            gui2::Rect glassGroup = group;
            if (!haveG) { glassGroup.l = -1920.f; glassGroup.t = -1080.f; glassGroup.w = 3840.f; glassGroup.h = 2160.f; }
            if (card) DrawGlass(L, T, W, H, glassGroup, row, gap, credits, creditRows, creditRules, 8);
            else DrawGlass(L, T, W, H, glassGroup, row, gap, lobby, 5, lobbyRules, 3);
        }

        void ShowLobby()
        {
            // No spawned labels. A label's glyphs do not sit in the rect it is given,
            // and the glass is drawn after the menu, so it covers them.
            if (!g_lob.cardHidden) {
                g_lob.cardHidden = true;
                gui2::SetVisible(I.desc, false);
            }
            char count[32], first[80], second[80];
            const int members = coop::lobby::MemberCount();
            snprintf(count, sizeof(count), "%d/2", members > 0 ? members : 1);
            const char* me = net::steam::MyName();
            const uint64_t partner = coop::lobby::PartnerId();
            const char* other = partner ? net::steam::FriendName(partner) : nullptr;
            const bool weAreClient = coop::lobby::InLobby() && !coop::lobby::IsLobbyHost();
            coop::lobbyui::FormatSeats(weAreClient, me, other, first, sizeof(first), second, sizeof(second));
            // The partner's name is already a roster row above, so the panel's status leaves it
            // out ("connected to <long name> - ping NN ms" overran the glass).
            char status[64];
            const char* statusText = coop::link::StatusLine();
            if (coop::link::GetState() == coop::link::State::Up) {
                const int ping = coop::link::PingMs();
                if (ping >= 0) snprintf(status, sizeof(status), "connected - ping %d ms", ping);
                else snprintf(status, sizeof(status), "connected");
                statusText = status;
            }
            statusText = coop::lobbyui::LobbyStatus(weAreClient, members, statusText);
            PlaceLobby("LOBBY", count, first, second, statusText);
        }

        void DressPage()
        {
            const bool isClient = coop::lobby::InLobby() && !coop::lobby::IsLobbyHost();
            bool sharedOn = g_sharedHideout;
            if (isClient) {
                uint8_t peerEn = 1;
                if (coop::link::PeerSharedHub(&peerEn, nullptr, nullptr))
                    sharedOn = (peerEn != 0);
            }
            gui2::SetText(I.title, g_optMode ? "CO-OP OPTIONS" : "MULTIPLAYER");
            if (g_optMode) DressOptionRows();
            else {
                gui2::SetText(I.newRunLabel, "START");
                gui2::SetText(I.challengesLabel, "INVITE");
                gui2::SetText(I.extrasLabel, sharedOn ? "SHARED HIDEOUT: ON" : "SHARED HIDEOUT: OFF");
                gui2::SetText(I.tutorialsLabel, "CO-OP OPTIONS");
            }
            gui2::SetVisible(I.tutorials, true);
            // a blank option row is hidden. A gui2-hidden button fails Menu2Comp_IsFocusable exe+1FF8590
            // (vt+0x2F0), so focus gather exe+2005C80 and the mouse click exe+1FF8AD0 skip it. MULTIPLAYER rows: shown.
            for (int r = 0; r < 3; ++r)
                gui2::SetVisible(RowBtn(r), coop::lobbyui::OptRowShown(g_optMode, g_optPage, r, kOptCount));
            gui2::SetVisible(I.resume, false);                        // row 5 is unused
            gui2::SetVisible(I.cont, false);                          // a saved run shows it; it is never ours here

            // focus off CREDITS closes the credits card.
            const uint64_t focused = Focused();
            if (g_showCreditsCard && focused != CreditsBtn()) g_showCreditsCard = false;   // CREDITS row moves

            // The lobby card is spawned onto the page (the resume card does not draw). LOBBY,
            // the count, the host, then the open slot or the friend, over the cork board.
            ShowLobby();

            // the description line under the rows: a message, or what the focused row does
            const char* info = nullptr;
            if (g_msg[0] && g_now < g_msgUntil) info = g_msg;
            else if (g_optMode) info = OptRowInfo(focused, isClient);
            else if (focused == I.tutorials) info = "Co-op settings: Shared Loot, Co-op Difficulty, Downed, Credits.";
            else if (focused == I.extras) {
                if (isClient) info = "Host setting: join the host's character Hideout even on opposing factions.";
                else if (sharedOn) info = "Partners from either faction spawn in your character's Hideout.";
                else info = "Each player spawns in their own character's faction Hideout.";
            }
            else if (isClient) {
                if (g_flow.startUnlocked && g_pickedLine[0]) info = g_pickedLine;
                else if (coop::link::PartnerPhase() == coop::link::Phase::InRun) info = kFriendInRun;
                else if (coop::link::PartnerPhase() == coop::link::Phase::InSetup
                    || coop::link::PartnerPhase() == coop::link::Phase::ReadyToLoad)
                    info = "Host is choosing difficulty...";
                else if (focused == I.newRun) info = "Waiting for host to select difficulty.";
                else if (focused == I.challenges) info = "Only the host invites.";
            }
            else if (focused == I.newRun) info = "Start a No Return run together. Your friend's game follows yours.";
            else if (focused == I.challenges) info = coop::lobby::MemberCount() >= 2 ? "Your lobby is full (2/2)." : "Invite a Steam friend to your lobby.";
            if (info) gui2::SetText(I.info, info);
        }

        // Debug draw is 1280 wide. TextPrint follows the window (virtW = 720 * w/h), the
        // same scale the lobby glass uses, so the line stays put on 16:9 and 21:9.
        void DrawSetupBanner(const char* line1, const char* line2)
        {
            if (!line1 || !line1[0]) return;
            const float font = 0.85f;
            const float textX = TextScaleX();
            const float y1 = 628.f;
            const float y2 = (line2 && line2[0]) ? 708.f : 680.f;
            DebugDrawCommon::DrawRectangle(140.f, y1, 1140.f, y2, _rgba(8, 8, 8, 210));
            DebugDrawCommon::DrawTextPrintV(164.f * textX, y1 + 10.f, font, _rgb(245, 245, 245), "%s", line1);
            if (line2 && line2[0])
                DebugDrawCommon::DrawTextPrintV(164.f * textX, y1 + 42.f, font, _rgb(230, 205, 140), "%s", line2);
        }

        void DrawSetupNotes(uint64_t top, bool boxSaysIt)
        {
            if (g_note[0] && g_now < g_noteUntil) {
                DrawSetupBanner(g_note, nullptr);
                return;
            }
            if (g_flow.holding && !g_flow.launched) {
                if (boxSaysIt) return;
                char line[180];
                snprintf(line, sizeof(line), "Character locked in - waiting for %s (1/2)...", PartnerLabel());
                DrawSetupBanner(line, "Press Back to cancel ready.");
            }
            else if (g_flow.client && g_inCoopFlow && IsSetupPage(top) && (!g_flow.startValid || !IsHoldPage(top))) {
                // !IsHoldPage: he was on his own difficulty page when he accepted the invite
                DrawSetupBanner(g_flow.startValid ? "The host picked the difficulty." : "Waiting for the host to pick a difficulty.", "Press Back for MULTIPLAYER.");
            }
        }

        // Guest START. Difficulty is written with the following page push suppressed: Tick opens character select.
        // A re-pick drops the 2/2 hold; a guest who is already on character select stays there.
        void ApplyGuestStart(uint32_t startId, uint32_t seed, uint8_t difficulty)
        {
            RefreshRole();
            const bool wasHolding = g_flow.holding && !g_flow.launched;
            const auto effect = g_flow.OnStart(startId, seed, difficulty);
            if (effect != coop::setupflow::StartEffect::ApplyDifficultyNoPage) {
                TO1_LOG("[menu] the host's START %u came too late: our run already loads\n", startId);
                return;
            }
            if (!g_flowOk) {
                TO1_LOG("[menu] WARNING: the host's START %u cannot be used: this game version is not supported\n", startId);
                g_flow.startValid = false;
                g_flow.startUnlocked = false;
                ClearClientHubOverride();
                coop::ClearNoReturnSetup();
                return;
            }
            ClearClientHubOverride();
            WriteStandardKind();
            ApplyDifficulty(difficulty);
            LeaveOptions();   // START is on the MULTIPLAYER rows
            snprintf(g_pickedLine, sizeof(g_pickedLine), "Host picked %s - press START", DiffName(difficulty));
            char note[180];
            if (wasHolding) {
                coop::link::SetPhase(coop::link::Phase::InSetup);
                snprintf(note, sizeof(note), "Host changed the difficulty to %s - lock in again.", DiffName(difficulty));
                ShowNote(note);
                TO1_LOG("[menu] the host picked another difficulty: %s, seed %08X\n", DiffName(difficulty), seed);
            }
            else {
                snprintf(note, sizeof(note), "Host picked %s - choose your character.", DiffName(difficulty));
                ShowNote(note);
                TO1_LOG("[menu] the host picked %s, seed %08X: START is open for us\n", DiffName(difficulty), seed);
            }
        }
    }

    void Install()
    {
        if (g_installed) return;
        g_installed = true;
        InitIds();
        if (!gui2::Ready()) return;
        if (!Matches(kMainAction, kMainSig) || !Matches(kRogueAction, kRogueSig)) {
            TO1_LOG("[menu] the menu press handlers are not where game 1.6.0 has them - MULTIPLAYER menu off\n");
            return;
        }
        const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        g_hkMain = safetyhook::create_inline(reinterpret_cast<void*>(base + kMainAction), reinterpret_cast<void*>(hk_MainAction));
        g_hkRogue = safetyhook::create_inline(reinterpret_cast<void*>(base + kRogueAction), reinterpret_cast<void*>(hk_RogueAction));
        to1log::Hook("menu presses", g_hkMain && g_hkRogue);
        if (Matches(kRogueBack, kRogueBackSig))
            g_hkRogueBack = safetyhook::create_inline(reinterpret_cast<void*>(base + kRogueBack), reinterpret_cast<void*>(hk_RogueBack));
        to1log::Hook("menu Back", static_cast<bool>(g_hkRogueBack));

        const bool pages = Matches(kPushPage, kPushPageSig) && Matches(kPushNext, kPushNextSig) && Matches(kApplyDiff, kApplySig);
        const bool kinds = KindSite(kKindReadAt, kKindReadSig, kKindCur)
            && KindSite(kKindZeroAt, kKindZeroSig, kKindCur)
            && KindSite(kKindSaveAt, kKindSaveSig, kKindPrev);
        if (!pages || !kinds) {
            TO1_LOG("[menu] run-setup signatures do not match game 1.6.0 (PushPage %d, PushNext %d, ApplyDiff %d, kind globals %d) - multiplayer setup off\n",
                Matches(kPushPage, kPushPageSig) ? 1 : 0, Matches(kPushNext, kPushNextSig) ? 1 : 0,
                Matches(kApplyDiff, kApplySig) ? 1 : 0, kinds ? 1 : 0);
            return;
        }
        g_kind = reinterpret_cast<int32_t*>(base + kKindCur);
        g_prevKind = reinterpret_cast<int32_t*>(base + kKindPrev);
        g_pushPage = reinterpret_cast<FnInt>(base + kPushPage);
        g_applyDiff = reinterpret_cast<FnInt>(base + kApplyDiff);
        g_hkPushNext = safetyhook::create_inline(reinterpret_cast<void*>(base + kPushNext), reinterpret_cast<void*>(hk_PushNext));
        if (!g_hkPushNext) {
            TO1_LOG("[menu] PushNextPageForNewRunFlow hook failed - multiplayer setup off\n");
            g_pushPage = nullptr;
            g_applyDiff = nullptr;
            g_kind = nullptr;
            g_prevKind = nullptr;
            return;
        }
        g_flowOk = true;
        if (Matches(kQueuePop, kQueuePopSig))
            g_hkQueuePop = safetyhook::create_inline(reinterpret_cast<void*>(base + kQueuePop), reinterpret_cast<void*>(hk_QueuePop));
        to1log::Hook("menu box close", static_cast<bool>(g_hkQueuePop));
        coop::link::SetMenuPage("menu/other");   // started by an invite: a START waits for the first menu page

        // Shared Hideout hooks (SetHubForCharacter + SetHub).
        if (Matches(kSetHubForChar, kSetHubForCharSig))
            g_hkSetHubForChar = safetyhook::create_inline(reinterpret_cast<void*>(base + kSetHubForChar), reinterpret_cast<void*>(hk_SetHubForChar));
        if (Matches(kSetHub, kSetHubSig))
            g_hkSetHub = safetyhook::create_inline(reinterpret_cast<void*>(base + kSetHub), reinterpret_cast<void*>(hk_SetHub));
        if (Matches(kStackPushPage, kStackPushPageSig))
            g_hkStackPushPage = safetyhook::create_inline(reinterpret_cast<void*>(base + kStackPushPage), reinterpret_cast<void*>(hk_StackPushPage));
        g_pendingCharOk = KindSite(kCommitCallSiteRva, kCommitCallSig, kRogueRunInfoRva) && Matches(0x1043066, kPendingLoadSig);
        to1log::Hook("shared hideout", g_hkSetHubForChar && g_hkSetHub && g_hkStackPushPage && g_pendingCharOk);
    }

    void Tick(uint64_t nowMs)
    {
        g_now = nowMs;
        if (!g_hkMain || !g_hkRogue) return;
        const uint64_t top = MENU2::GET_TOP_PAGE_IN_STACK(MenuStack::main);
        if (top != I.rogue) LeaveOptions();   // setup, a run or the main menu

        // Setup and loading keep the lobby. A run can return directly to game select
        // after the multiplayer page has gone, so close before dressing the new menu.
        const bool justClosed = top == I.main && (g_inCoopFlow
            ? !g_openPending && !ENTITY::DOES_EXIST(SID("player"))
            : g_pageVisible);
        if (justClosed) {
            g_pageVisible = false;
            g_showCreditsCard = false;
            OnClosed();
        }
        else if (g_pageVisible && top != I.rogue) {
            g_showCreditsCard = false;
            if (IsSetupPage(top) || g_inCoopFlow) {
                g_pageVisible = false;
                g_inCoopFlow = true;
                g_leftRogue = true;
            }
        }

        if (top == I.main) {
            if (!justClosed) DressMainMenu();
        }
        else if (!gui2::Widget(I.main)) g_mainTracker.OnMainGone();   // never keep a destroyed menu's page object

        NoteMenuPage(top);

        if (g_openPending) {
            if (top == I.rogue) { g_openPending = false; g_pageVisible = true; OnOpened(); }
            else if (MENU2::IS_PAGE_ON_STACK(MenuStack::main, kLockSid)) g_pendingAt = g_now;   // the game's own OK box waits for the player
            else if (g_now - g_pendingAt > 5000) {
                g_openPending = false;
                TO1_LOG("[menu] the No Return page did not come up (top %016llX)\n", static_cast<unsigned long long>(top));
            }
        }

        // Host START sets the flow while the top page is still page-rogue for a frame
        // (the push has not switched yet). That frame is not a back-out.
        // A back-out is page-rogue after we have already been on setup, a load, or in the run.
        if (g_inCoopFlow && ((top && top != I.rogue) || ENTITY::DOES_EXIST(SID("player"))))
            g_leftRogue = true;

        // START went out and no page came: back to the MULTIPLAYER rows instead of a page that takes no press
        if (g_inCoopFlow && !g_leftRogue && top == I.rogue && g_now - g_flowAt > 3000) g_leftRogue = true;

        bool backOnLobby = false;
        // page-rogue with no player, after we left it. The load window
        // (launched, not yet in the run) is neither a back-out nor a finished run.
        const bool backGuard = top == I.rogue && g_inCoopFlow && g_leftRogue && !ENTITY::DOES_EXIST(SID("player"));
        if (backGuard && !g_flow.launched && !g_flow.reachedInRun) {
            TO1_LOG("[menu] back on the MULTIPLAYER page without a run\n");
            g_leftRogue = false;
            g_pageVisible = true;
            g_inCoopFlow = false;
            if (g_flow.holding) g_flow.CancelHold();
            if (!coop::lobby::InLobby() || coop::lobby::IsLobbyHost()) {   // not a guest: the host may have lost the lobby meanwhile
                g_flow.OnHostReturnedToLobby();
                coop::ClearNoReturnSetup();
                coop::link::SendSharedHub(g_sharedHideout ? 1 : 0, 0, 0);
            }
            ClearClientHubOverride();
            coop::link::SetPhase(coop::link::Phase::InLobby);
            DressPage();
            backOnLobby = true;
        }
        else if (backGuard && g_flow.reachedInRun) {
            TO1_LOG("[menu] back on the MULTIPLAYER page after a run\n");
            g_flow.OnReturnedToLobbyAfterRun();
            g_pickedLine[0] = 0;
            ClearClientHubOverride();
            coop::ClearNoReturnSetup();
            if (!coop::lobby::InLobby() || coop::lobby::IsLobbyHost())
                coop::link::SendSharedHub(g_sharedHideout ? 1 : 0, 0, 0);
            g_pageVisible = true;
            g_inCoopFlow = false;
            g_leftRogue = false;
            coop::link::SetPhase(coop::link::Phase::InLobby);
            DressPage();
            backOnLobby = true;
        }
        else if (top == I.rogue && g_pageVisible && !g_inCoopFlow) {
            coop::link::SetPhase(coop::link::Phase::InLobby);
            DressPage();
            backOnLobby = true;
        }

        // The lobby is gone while we are locked in (before RefreshRole, which would forget the lock without a word).
        if (g_flow.holding && !g_flow.launched && !coop::lobby::InLobby()) {
            DropHold("the lobby is closed");
            // "X closed the lobby" or "Joining your friend's lobby..." of this frame says it better and stays
            if (g_noteUntil < g_now + 3000) ShowNote("The lobby is closed - press Back");
        }
        RefreshRole();
        const auto peerPhase = g_flow.PeerNow(MapPhase(coop::link::PartnerPhase()), coop::link::StartAcked());

        // CANCEL closed the box, or character select was left another way, before the load: that drops the hold. Say so at
        // once: the SKINS page is no setup page, so nothing below would take our ReadyToLoad back and the friend would load
        // the run alone.
        if (OnLockBox(top)) g_lockSeen = true;
        if (g_flow.holding && !g_flow.launched && top) {
            // MayCancel also here: without the hook on the close the box can be gone too early, and then the lock stays
            const bool cancelled = g_lockSeen && top == I.pageChar && g_flow.MayCancel(g_now, peerPhase, coop::setupflow::SettleMs(coop::link::PingMs()));
            if (!IsHoldPage(top) && g_lockOpen && !g_lockSeen && !IsSetupPage(top) && top != I.rogue && top != I.main) {
                g_noLockBox = true;
                TO1_LOG("[menu] WARNING: the lock box is page %016llX, we got %016llX: no box any more, Back cancels\n",
                    static_cast<unsigned long long>(top), static_cast<unsigned long long>(g_lockPage));
            }
            if (cancelled || !IsHoldPage(top)) DropHold(cancelled ? "CANCEL" : "character select was left");
        }

        // Host backed all the way to the lobby. Not the return from a run already
        // underway: that one has released the load or reached InRun.
        if (g_flow.client && g_flow.OnPeerPhase(MapPhase(coop::link::PartnerPhase()))) {
            coop::ClearNoReturnSetup();
            ClearClientHubOverride();
            g_pickedLine[0] = 0;
            ShowNote("Host left the setup");
            TO1_LOG("[menu] the host left the setup\n");
        }

        bool boxSaysIt = false;
        if (g_lockOpen && !(g_flow.holding && !g_flow.launched)) {
            // CANCEL closed it; or the host left, picked again or closed the lobby; or a load is on its way.
            // Asked before our own pop: a page with a queued pop counts as gone, also when the pop is refused later.
            // Under another page the box stays ours until it is on top again. No pop until then: a queued one takes the
            // input from the page on top. !g_lockSeen: its page id is not the one we know, one try.
            if (!MENU2::IS_PAGE_ON_STACK(MenuStack::main, kLockSid)) g_lockOpen = g_lockSeen = false;
            else if (OnLockBox(top) || !g_lockSeen) { CloseLockBox(); g_lockSeen = true; }
        }
        else if (OnLockBox(top)) boxSaysIt = DressLockBox(coop::setupflow::PeerReady(peerPhase));

        // The host picked a difficulty: character select opens by itself, once the MULTIPLAYER page is up and still
        // (not in the frame it appears, nor while a Back is closing it).
        if (!(top == I.rogue && g_pageVisible && !g_inCoopFlow && StackShown())) g_readyAt = 0;
        else if (!g_readyAt) g_readyAt = g_now;
        if (g_flow.PollOpenCharacterSelect(g_inCoopFlow && IsHoldPage(top), g_readyAt && g_now - g_readyAt >= 300 && g_now - g_backAt >= 1000,
                coop::link::GetState() == coop::link::State::Up))
            ClientOpenCharacterSelect(true);

        // a friend whose link came up after the difficulty pick never got START (both sides waited forever)
        if (g_flow.PollStartResend(g_now, g_inCoopFlow && IsSetupPage(top) && coop::link::GetState() == coop::link::State::Up, coop::link::StartAcked()))
            coop::link::Start(g_flow.seed, g_flow.diff, coop::HostBoardRules());

        bool waitHostHub = false;
        if (g_flow.client && g_flow.holding && !g_flow.launched && coop::setupflow::PeerReady(peerPhase)) {
            uint8_t shEn = 0;
            uint64_t hNode = 0, hSub = 0;
            const bool shKnown = coop::link::PeerSharedHub(&shEn, &hNode, &hSub);
            if (g_hubWaitSince == 0 && coop::setupflow::ShouldWaitForHostHub(true, shKnown, shEn != 0, hSub, g_now, 0))
                g_hubWaitSince = g_now;
            waitHostHub = coop::setupflow::ShouldWaitForHostHub(true, shKnown, shEn != 0, hSub, g_now, g_hubWaitSince);
        }

        // only this flow's run: a regular No Return run left reachedInRun set and the next START was ignored
        const bool inRun = ENTITY::DOES_EXIST(SID("player")) && coop::InNoReturn() && g_inCoopFlow;
        if (inRun) g_flow.OnEnteredRun();   // coop::Tick sets the phase right after this, for the co-op run only
        else if (!backOnLobby && !waitHostHub && g_hkPushNext && g_flow.PollRelease(g_now, peerPhase, coop::setupflow::SettleMs(coop::link::PingMs()))) {
            g_hubWaitSince = 0;
            coop::nrunlock::OnRunLoad();   // off before the run world loads
            if (g_flow.client) {
                uint8_t shEn = 0;
                uint64_t hNode = 0, hSub = 0;
                if (coop::link::PeerSharedHub(&shEn, &hNode, &hSub) && shEn != 0 && hNode != 0 && hSub != 0) {
                    g_clientHubOverride = true;
                    g_clientHubNode = hNode;
                    g_clientHubSub = hSub;
                    g_lastLoggedHubSub = 0;
                }
                else {
                    ClearClientHubOverride();
                }
            }
            TO1_LOG("[menu] both players are ready: the run loads\n");
            CloseLockBox();   // with the load, the way BEGIN closes the overwrite box
            g_releasing = true;
            NoteRunCommit(false);
            g_hkPushNext.unsafe_call<void>(9);
            NoteRunCommit(true);
            g_releasing = false;
            if (ENTITY::DOES_EXIST(SID("player")) && coop::InNoReturn()) {
                g_flow.OnEnteredRun();
                coop::link::SetPhase(coop::link::Phase::InRun);
            }
            else {
                coop::link::SetPhase(coop::link::Phase::ReadyToLoad);
            }
        }
        else if (!backOnLobby && (g_flow.holding || g_flow.launched)) {
            // Stay ReadyToLoad after the release until the player exists in world-rogue. Later loads belong to the run.
            coop::link::SetPhase(g_flow.reachedInRun ? coop::link::Phase::InRun : coop::link::Phase::ReadyToLoad);
        }
        else if (!backOnLobby && g_inCoopFlow && IsSetupPage(top)) {
            coop::link::SetPhase(coop::link::Phase::InSetup);
        }

        // borrowed characters only in this flow's menus (never in the rogue world, not while a run loads)
        // and never again once this flow reached the run (the loads between Hideout and encounters and back
        // to the menu have no player and are not world-rogue yet: log 11:58:10-11:58:17, 12:02:16-18, 12:02:35-42)
        // the run latches the window itself (a role flip clears g_flow.reachedInRun, g_inCoopFlow stays)
        coop::nrunlock::Update(g_flowOk && g_inCoopFlow, ENTITY::DOES_EXIST(SID("player")) || coop::InNoReturn(), g_flow.reachedInRun);

        DrawSetupNotes(top, boxSaysIt);

        // a friend who accepted our invite lands on their own MULTIPLAYER page
        if (!g_pageVisible && !g_openPending && !g_inCoopFlow && coop::lobby::InLobby() && !coop::lobby::IsLobbyHost()) {
            if (top == I.main) OpenPage("joined a friend's lobby");
            // already on the game's own NO RETURN page: it is the same page object (exe+1E41820 finds it by path id), so it only needs our dress
            else if (top == I.rogue && !ENTITY::DOES_EXIST(SID("player"))) { g_pageVisible = true; OnOpened(); }
        }
    }

    bool PageOpen()
    {
        // In a run the co-op overlay has to draw. On the setup pages this is not our lobby page.
        if (ENTITY::DOES_EXIST(SID("player"))) return false;
        const uint64_t top = MENU2::GET_TOP_PAGE_IN_STACK(MenuStack::main);
        if (IsSetupPage(top)) return false;
        return g_pageVisible;
    }

    void OnGuestStart(uint32_t startId, uint32_t seed, uint8_t difficulty)
    {
        ApplyGuestStart(startId, seed, difficulty);
    }

    void SetSharedHideoutDefault(bool on)
    {
        g_sharedHideout = on;
    }

    bool InCoopFlow() { return g_flowOk && g_inCoopFlow; }   // cleared by OnClosed / the return to MULTIPLAYER

    bool OwnRun() { return g_flowOk && !g_inCoopFlow; }

    void Banner(const char* msg)   // no log line: it can hold the friend's name
    {
        snprintf(g_note, sizeof(g_note), "%s", msg);
        g_noteUntil = g_now + 4000;
    }

    bool IsDailyRun()
    {
        // RESUME RUN may bypass the kind selector.
        // rogue-is-daily-run is a script lambda ('rogue-get-overall-mode() == 2), not a native: it was always skipped.
        return DC::Call<"rogue-get-overall-mode">() == 2 || (g_kind && Rd<int32_t>(reinterpret_cast<uintptr_t>(g_kind)) == 2);
    }
}
