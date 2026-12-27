// Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
#pragma once
#include "engine/script.hpp"
#include "engine/draw.hpp"
#include "sid/sid.hpp"
#include "sid/sidbase.hpp"
#include "loader/boot.hpp"
#include <safetyhook.hpp>

#include <Windows.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <string>
#include <vector>
#include <algorithm>
#include <functional>


extern uintptr_t g_base;

// Convenience for the many "function at RVA" casts.
template <typename Fn>
inline Fn GameFn(uint32_t rva)
{
    return reinterpret_cast<Fn>(g_base + rva);
}

inline bool AllFinite(const float* p, size_t n)
{
    for (size_t i = 0; i < n; ++i)
        if (!std::isfinite(p[i])) return false;
    return true;
}

inline bool IsUnitQuat(const float* q)
{
    if (!AllFinite(q, 4)) return false;
    const float len2 = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
    return len2 > 0.81f && len2 < 1.21f;      // |q| in [0.9, 1.1]
}
