// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#pragma once
// partner presence cues (screen-edge pointer, "GRABBED!"). Pure, tested offline (psychies/tests/test_nrlook.cpp).
#include <algorithm>
#include <cmath>

namespace coop::presence {

    // How far to move a point along the camera forward so its forward part becomes max(|dot|, 10 % of dist): a point
    // behind the camera keeps its side and height (= the side to point to) and becomes projectable.
    inline float ForwardLift(float dot, float dist) { return (std::max)(std::fabs(dot), 0.1f * dist) - dot; }

    // Where the marker sits on the 1280x720 view for projected (sx, sy). Off screen: pushed out along the centre ray onto a
    // 40 px inset, arrow = the side it points to; on screen (past the tag range): where it is, no arrow.
    struct EdgePin { float x, y; char arrow; };
    inline EdgePin PinToEdge(float sx, float sy, bool onScreen)
    {
        float vx = sx - 640.0f, vy = sy - 360.0f;
        if (std::fabs(vx) < 1.0f && std::fabs(vy) < 1.0f) { vx = 0.0f; vy = 1.0f; }   // straight behind: bottom edge
        if (onScreen) return { sx, sy, 0 };
        const float ax = std::fabs(vx) / 600.0f, ay = std::fabs(vy) / 320.0f;
        const float t = 1.0f / (std::max)(ax, ay);
        return { 640.0f + vx * t, 360.0f + vy * t, ax >= ay ? (vx < 0.0f ? '<' : '>') : (vy < 0.0f ? '^' : 'v') };
    }

    // A melee move with the partner as its DEFENDER held for 1 s = grabbed / bitten / choked (an enemy punch is shorter).
    // since: 0 = not in one; now: any clock that only moves forward.
    inline bool GrabHeldStep(float& since, bool defender, float now)
    {
        if (!defender) { since = 0.0f; return false; }
        if (since == 0.0f) since = (std::max)(now, 0.001f);
        return now - since >= 1.0f;
    }
}
