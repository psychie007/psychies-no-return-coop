// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#pragma once

#include <cstddef>
#include <cstdio>
#include <cstring>

// pure rules for the MULTIPLAYER lobby box text, offline-tested
// in psychies/tests/test_lobby.cpp. coop.cpp and mpmenu.cpp feed them the live state.
namespace coop::lobbyui {

    // Seat 1 is the lobby host, tagged "(HOST)"; seat 2 the guest or "OPEN SLOT". A long Steam
    // name is cut here (not by the box's width fit) so the "(HOST)" tag always survives.
    constexpr size_t kSeatNameMax = 20;

    inline void SeatName(char* out, size_t cap, const char* name)
    {
        if (!name || !name[0]) name = "...";
        if (std::strlen(name) > kSeatNameMax) {
            size_t n = kSeatNameMax - 3;
            while (n && (name[n] & 0xC0) == 0x80) --n;     // not through the middle of a letter
            std::snprintf(out, cap, "%.*s...", static_cast<int>(n), name);
        }
        else std::snprintf(out, cap, "%s", name);
    }

    // weAreClient: we joined someone's lobby (they are the host). other = the partner's name or null.
    inline void FormatSeats(bool weAreClient, const char* me, const char* other,
                            char* first, size_t firstCap, char* second, size_t secondCap)
    {
        char host[32], guest[32];
        SeatName(host, sizeof(host), weAreClient ? other : me);
        if (weAreClient) SeatName(guest, sizeof(guest), me);
        else if (other && other[0]) SeatName(guest, sizeof(guest), other);
        else std::snprintf(guest, sizeof(guest), "OPEN SLOT");
        std::snprintf(first, firstCap, "+ %s  (HOST)", host);
        std::snprintf(second, secondCap, "+ %s", guest);
    }

    // The dim line under the seats: the link status, or a hint while the host is alone.
    inline const char* LobbyStatus(bool weAreClient, int members, const char* linkStatus)
    {
        const bool empty = !linkStatus || !linkStatus[0];
        if (!weAreClient && members <= 1 && empty) return "Press INVITE to add a friend";
        return empty ? "" : linkStatus;
    }

    // the main menu's page object, the one that opens NO RETURN's page. page-game-select
    // fires its init actions into the press handler before our first tick on that menu instance,
    // so a page object caught then belongs to the widget we are about to dress and must survive
    // that tick. Clearing it there made a Steam invite accepted before any input push page-rogue
    // the crashing way.
    struct MainPageObjTracker {
        void* pageObj = nullptr;        // from the press handler
        void* pageWidget = nullptr;     // the main menu widget live when pageObj was caught
        void* dressedWidget = nullptr;  // the main menu widget the last tick saw

        void OnMainAction(void* page, void* currentMainWidget)
        {
            if (!page) return;
            pageObj = page;
            pageWidget = currentMainWidget;
        }

        // true on a new main menu instance (the caller resets its per-instance state)
        bool OnMainTick(void* currentMainWidget)
        {
            if (currentMainWidget == dressedWidget) return false;
            dressedWidget = currentMainWidget;
            if (!currentMainWidget || pageWidget != currentMainWidget) pageObj = nullptr;
            return true;
        }

        void OnMainGone() { pageObj = pageWidget = dressedWidget = nullptr; }
        void* PageObj() const { return pageObj; }
    };

    // CO-OP OPTIONS pages. The page has four rows every PC draws: rows 1-3 hold options,
    // row 4 is MORE (to the next page) or BACK (on the last page).
    constexpr int kOptRowsPerPage = 3;
    inline int OptPages(int n) { return n <= kOptRowsPerPage ? 1 : (n + kOptRowsPerPage - 1) / kOptRowsPerPage; }
    // The option on row 0..2 of a page, or -1 (a blank row, the nav row, or out of range).
    inline int OptEntryAt(int page, int row, int n)
    {
        if (page < 0 || row < 0 || row >= kOptRowsPerPage) return -1;
        const int i = page * kOptRowsPerPage + row;
        return i < n ? i : -1;
    }
    // rows 1-3 drawn (and focusable) on the page: all of them on the MULTIPLAYER rows; on CO-OP OPTIONS
    // only the rows that hold an option (page 2/2 of 4 options is CREDITS alone, its two spare rows are hidden).
    inline bool OptRowShown(bool optMode, int page, int row, int n) { return !optMode || OptEntryAt(page, row, n) >= 0; }
}
