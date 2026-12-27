// Widget walker based on Twelve Weeks (https://github.com/kelliex3/Twelve-Weeks, tools/ext/t2r-ext.c: g2_ok, g2_find, g2_name, hud_log_children). Copyright (C) Kellie and the Twelve Weeks contributors. GPL-3.0 with the attribution term in NOTICE.
// Modified for Psychies No Return Co-op since December 2026. Changes and the rest Copyright (C) 2026 Psych; attribution terms: NOTICE-PSYCHIES.
#include "coop/gui2raw.hpp"
#include "engine/script.hpp"
#include "log.hpp"
#include "safe-mem.hpp"

#include <Windows.h>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace coop::gui2 {

    namespace {
        constexpr uint32_t kSystem = 0x1270A80, kFind = 0x1E8F190, kChild = 0x1E8F5E0, kSibling = 0x1E8F700;
        constexpr size_t kNode = 0x80, kNodeWidget = 0x08;

        using fn_System = void* (*)(int, int);
        using fn_Find   = uint8_t* (*)(void*, uint64_t);
        using fn_Walk   = void (*)(uint64_t*, uint64_t);
        using fn_Name   = const char* (*)(uint8_t*);

        uintptr_t g_base = 0;

        bool Matches(uint32_t rva, const char* hex)
        {
            const uint8_t* p = reinterpret_cast<const uint8_t*>(g_base + rva);
            const size_t len = std::strlen(hex);              // "AA BB CC": byte i at hex[3i], hex[3i+1]
            for (size_t i = 0; i * 3 + 1 < len; ++i) {
                unsigned v = 0;
                if (sscanf_s(hex + i * 3, "%2x", &v) != 1 || p[i] != v) return false;
            }
            return true;
        }

        uint64_t Step(uint32_t rva, uint64_t path)
        {
            uint64_t out = 0;
            __try { reinterpret_cast<fn_Walk>(g_base + rva)(&out, path); }
            __except (EXCEPTION_EXECUTE_HANDLER) { out = 0; }
            return out;
        }
    }

    bool Ready()
    {
        static int ok = -1;
        if (ok >= 0) return ok == 1;
        g_base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        ok = Matches(kSystem, "8B C1 48 8D 0D 27 01 FE 02") && Matches(kFind, "40 53 48 83 EC 20 33 DB 48 B8") &&
             Matches(kChild, "48 89 5C 24 08 57 48 83 EC 30") && Matches(kSibling, "48 89 5C 24 08 57 48 83 EC 30") ? 1 : 0;
        if (!ok) TO1_LOG("[gui2] the widget functions are not where game 1.6.0 has them - menu changes off\n");
        return ok == 1;
    }

    uint8_t* Widget(uint64_t path)
    {
        if (!Ready() || !path) return nullptr;
        __try {
            void* sys = reinterpret_cast<fn_System>(g_base + kSystem)(0x17, 0);
            return sys ? reinterpret_cast<fn_Find>(g_base + kFind)(sys, path) : nullptr;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
    }

    void Name(uint8_t* w, char* out, size_t cap)
    {
        if (!cap) return;
        out[0] = 0;
        if (!w) return;
        const uintptr_t vt = Rd<uintptr_t>(reinterpret_cast<uintptr_t>(w));
        const uintptr_t fn = vt ? Rd<uintptr_t>(vt + 5 * sizeof(void*)) : 0;   // vtable slot 5: name
        if (!fn) { std::snprintf(out, cap, "?"); return; }
        const char* s = nullptr;
        __try { s = reinterpret_cast<fn_Name>(fn)(w); }                         // the call alone is guarded
        __except (EXCEPTION_EXECUTE_HANDLER) { std::snprintf(out, cap, "?"); return; }
        if (!s) return;
        CopyJointName(s, out, cap);                                             // a fault leaves "", a long name is cut
        for (char* p = out; *p; ++p) if (*p < 0x20 || *p >= 0x7F) *p = '?';
    }

    uint64_t NextSibling(uint64_t path) { return Ready() ? Step(kSibling, path) : 0; }

    bool MoveAfter(uint64_t container, uint64_t item, uint64_t after)
    {
        uint8_t* cw = Widget(container);
        uint8_t* iw = Widget(item);
        uint8_t* aw = Widget(after);
        if (!cw || !iw || !aw || iw == aw) return false;
        const uintptr_t cn = Rd<uintptr_t>(reinterpret_cast<uintptr_t>(cw) + kNode);
        const uintptr_t in = Rd<uintptr_t>(reinterpret_cast<uintptr_t>(iw) + kNode);
        const uintptr_t an = Rd<uintptr_t>(reinterpret_cast<uintptr_t>(aw) + kNode);
        if (!cn || !in || !an) return false;
        // each node must point back at its own widget, else the layout is not what we think
        if (Rd<uintptr_t>(in + kNodeWidget) != reinterpret_cast<uintptr_t>(iw) ||
            Rd<uintptr_t>(an + kNodeWidget) != reinterpret_cast<uintptr_t>(aw)) return false;
        return MoveAfterNodes(cn, in, an);   // guarded loads / stores, same splice order (gui2raw.hpp)
    }

    uint64_t Follows(uint64_t item) { return NextSibling(item); }

    namespace {
        bool SameText(uint64_t path, const char* want)
        {
            uint64_t r = 0;
            __try { r = DC::Call<"gui2-get-widget-text">(path); }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
            if (r <= 0x10000 || r == ~0ull) return false;
            char cur[512];
            CopyJointName(reinterpret_cast<const char*>(r), cur, sizeof cur);   // the game's text, copied guarded
            return std::strcmp(cur, want) == 0;
        }
    }

    void SetText(uint64_t path, const char* text)
    {
        // The game rewrites some labels on its own (the PlayStation row on a menu refresh), so the
        // widget's real text decides: written only when it differs (never every frame, which the
        // engine answers with skipped draws).
        if (!path || !text || SameText(path, text)) return;
        GUI2::SET_WIDGET_TEXT(path, text);
    }

    void SetVisible(uint64_t path, bool on)
    {
        if (!path) return;
        if (Visible(path) != on) GUI2::SET_WIDGET_VISIBLE(path, on);
    }

    bool Visible(uint64_t path)
    {
        if (!path) return false;
        const uint64_t r = DC::Call<"gui2-widget-visible?">(path);   // a script bool; ~0 = no such function
        return r != ~0ull && (r & 0xFF) != 0;
    }

    void SetAlpha(uint64_t path, float alpha)
    {
        if (!path) return;
        DC::Call<"gui2-set-widget-alpha">(path, alpha);
    }

    namespace {
        // gui2-rxfm-get-rect-ps / set-rect-ps (game 1.6.0). The rect lives on the widget at +0x188
        // (left = [+0x40]+[+0x48], top = [+0x44]+[+0x4C], width [+0x50], height [+0x54]). Get only
        // reads those floats. Set writes the anchor fields and marks the widget to be laid out.
        constexpr uint32_t kGetRect = 0x2002640, kSetRect = 0x2003540;
        constexpr size_t kRxfm = 0x188;
        using fn_GetRect = void (*)(uint8_t* rxfm, float* out4);
        using fn_SetRect = void (*)(uint8_t* rxfm, const float* rect4);

        bool RectFns()
        {
            static int ok = -1;
            if (ok >= 0) return ok == 1;
            ok = Matches(kGetRect, "8B 41 50 C5 FA 10 41 48") && Matches(kSetRect, "48 8B C4 48 89 58 08") ? 1 : 0;
            if (!ok) TO1_LOG("[gui2] the rect functions are not where game 1.6.0 has them - menu positions stay\n");
            return ok == 1;
        }

        uint8_t* Rxfm(uint64_t path)
        {
            uint8_t* w = Widget(path);
            if (!w || !RectFns()) return nullptr;
            uint8_t* rx = w + kRxfm;
            const uintptr_t head = Rd<uintptr_t>(reinterpret_cast<uintptr_t>(rx));
            return head >= 0x10000 ? rx : nullptr;
        }
    }

    bool GetRect(uint64_t path, Rect& out)
    {
        uint8_t* rx = Rxfm(path);
        if (!rx) return false;
        __try {
            float r[4] = {};
            reinterpret_cast<fn_GetRect>(g_base + kGetRect)(rx, r);
            if (!std::isfinite(r[0]) || !std::isfinite(r[1]) || !std::isfinite(r[2]) || !std::isfinite(r[3])) return false;
            if (!(r[2] > 0.f) || !(r[3] > 0.f)) return false;
            out = { r[0], r[1], r[2], r[3] };
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    }

    bool SetRect(uint64_t path, float l, float t, float w, float h)
    {
        uint8_t* rx = Rxfm(path);
        if (!rx || !std::isfinite(l) || !std::isfinite(t) || !(w > 0.f) || !(h > 0.f)) return false;
        __try {
            const float r[4] = { l, t, w, h };
            reinterpret_cast<fn_SetRect>(g_base + kSetRect)(rx, r);
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    }
}
