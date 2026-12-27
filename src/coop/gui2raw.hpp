// Widget walker based on Twelve Weeks (https://github.com/kelliex3/Twelve-Weeks, tools/ext/t2r-ext.c: g2_ok, g2_find, g2_name, hud_log_children). Copyright (C) Kellie and the Twelve Weeks contributors. GPL-3.0 with the attribution term in NOTICE.
// Modified for Psychies No Return Co-op since December 2026. Changes and the rest Copyright (C) 2026 Psych; attribution terms: NOTICE-PSYCHIES.
#pragma once

#include <cstdint>
#include <cstddef>
#include "safe-mem.hpp"   // Rd / SafeRW for MoveAfterNodes

// Psychies: direct access to the game's gui2 widget tree (game 1.6.0), for the MULTIPLAYER page.
//
// Widgets are named by path ids: the FNV-1a hash of the full dotted path, e.g.
// "canvas.menuRoot.main.menu/page-rogue.anim-group.titleGroup.menuTitle1" (checked against the
// menu probe's dump). The gui2 system is 0x1270A80(0x17, 0); a path's widget object is
// 0x1E8F190(system, path); first child / next sibling of a path are 0x1E8F5E0 / 0x1E8F700
// (&out, path) (as in Twelve Weeks' hud_log_children, GPL-3.0). A widget's tree node is at
// widget+0x80. Process-tree links (exe 0x1340B10 / 0x1340B50 / 0x1340C30, unlink 0x1572A30):
// node+0x08 = widget, node+0x28 = parent, node+0x30 = first child, node+0x38 = next sibling,
// node+0x40 = previous sibling. node+0x24 is depth, set when the node is linked; a same-parent
// reorder does not write it. The last child is found by walking (0x1E546D0).
namespace coop::gui2 {

    bool Ready();                                     // the functions above are where 1.6.0 has them
    uint8_t* Widget(uint64_t path);                   // widget object of a path id, or nullptr
    void Name(uint8_t* widget, char* out, size_t cap);
    uint64_t NextSibling(uint64_t path);

    // Move `item`, a child of `container`, to right after `after` in the container's child list.
    // Nothing is changed (false) unless the list reads exactly as expected.
    bool MoveAfter(uint64_t container, uint64_t item, uint64_t after);

    // The pointer splice MoveAfter runs once the widget nodes are known. Updates next (+0x38)
    // and prev (+0x40) only. The node before `itemNode` is found by walking next from the first
    // child; the stored prev is not trusted. False when the nodes are missing, item is after,
    // they are not both children of this parent, or the next chain does not end within 64 steps.
    // every load / store is a guarded SafeRW, in the same order as before. The first one
    // that fails stops all later stores and makes the result false -- what the old __try did.
    inline bool MoveAfterNodes(uintptr_t containerNode, uintptr_t itemNode, uintptr_t afterNode)
    {
        constexpr size_t kParent = 0x28, kFirst = 0x30, kNext = 0x38, kPrev = 0x40;
        if (!containerNode || !itemNode || !afterNode || itemNode == afterNode) return false;
        bool ok = true;
        const auto load = [&ok](uintptr_t at) -> uintptr_t {
            uintptr_t v = 0;
            if (ok && !SafeRW(at, &v, sizeof v, false)) { ok = false; v = 0; }
            return v;
        };
        const auto store = [&ok](uintptr_t at, uintptr_t v) {
            if (ok && !SafeRW(at, &v, sizeof v, true)) ok = false;
        };
        if (load(itemNode + kParent) != containerNode || load(afterNode + kParent) != containerNode)
            return false;

        uintptr_t prev = 0, cur = load(containerNode + kFirst), truePrev = 0;
        bool sawItem = false, sawAfter = false;
        int n = 0;
        for (; cur && n < 64; ++n) {
            if (cur == itemNode) { sawItem = true; truePrev = prev; }
            if (cur == afterNode) sawAfter = true;
            prev = cur;
            cur = load(cur + kNext);
        }
        if (!ok || !sawItem || !sawAfter || cur) return false;

        if (load(afterNode + kNext) == itemNode) {
            if (load(itemNode + kPrev) != afterNode) store(itemNode + kPrev, afterNode);
            return ok;
        }

        const uintptr_t oldNext = load(itemNode + kNext);
        if (truePrev) store(truePrev + kNext, oldNext);
        else store(containerNode + kFirst, oldNext);
        if (oldNext) store(oldNext + kPrev, truePrev);

        const uintptr_t afterNext = load(afterNode + kNext);
        store(itemNode + kPrev, afterNode);
        store(itemNode + kNext, afterNext);
        store(afterNode + kNext, itemNode);
        if (afterNext) store(afterNext + kPrev, itemNode);
        return ok;
    }
    // The child that follows `item` in its parent's list (0 if none / unreadable).
    uint64_t Follows(uint64_t item);

    // Text and visibility, written only when the widget's current value differs (the engine skips
    // draws of a text that is set every frame).
    void SetText(uint64_t path, const char* text);
    void SetVisible(uint64_t path, bool on);
    bool Visible(uint64_t path);
    void SetAlpha(uint64_t path, float alpha);        // 0 hides a widget the visible flag leaves up

    // The widget's rectangle in its parent's space: left, top, width, height. Sibling order does
    // not move a button; this does. False when the widget or the rect functions are not there.
    struct Rect { float l, t, w, h; };
    bool GetRect(uint64_t path, Rect& out);
    bool SetRect(uint64_t path, float l, float t, float w, float h);
}
