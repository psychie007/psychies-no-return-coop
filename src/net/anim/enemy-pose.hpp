// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#pragma once

#include "../protocol/net-protocol.hpp"
#include <atomic>
#include <cstring>
#include <mutex>

namespace posemap {
inline bool ValidPoseCount(int n) { return n > 0 && n <= kCoopPoseJoints; }

// One captured enemy. Atomic keys are cheap filters on unrelated animation jobs.
// Recheck them under the same lock as the sample, after reading the engine TRS.
// A stale worker cannot republish an old enemy after a slot change.
class EnemyCapture {
    std::mutex gate;
    int count = 0;
    long stampMs = 0;
    float root[3] = {};
    float joints[kCoopPoseJoints][4] = {};
public:
    std::atomic<uintptr_t> obj{ 0 };
    std::atomic<uint32_t> pid{ 0 };

    void Set(uintptr_t target, uint32_t id, bool keep)
    {
        std::lock_guard lock(gate);
        if (!target || !keep || (id && pid.load() != id)) count = 0;
        pid.store(target ? id : 0, std::memory_order_relaxed);
        obj.store(target, std::memory_order_release);
    }

    bool Publish(uintptr_t source, uint32_t id, int n, const float* t0, const float (*q)[4], long now)
    {
        std::unique_lock lock(gate, std::try_to_lock);
        if (!lock || !source || !ValidPoseCount(n)) return false;
        const uint32_t expected = pid.load(std::memory_order_relaxed);
        if (expected ? id != expected : source != obj.load(std::memory_order_relaxed)) return false;
        count = n;
        stampMs = now;
        std::memcpy(root, t0, sizeof root);
        std::memcpy(joints, q, sizeof(float) * 4 * n);
        return true;
    }

    bool Read(int* out, float* t0, float (*q)[4], long now)
    {
        std::unique_lock lock(gate, std::try_to_lock);
        if (!lock || !ValidPoseCount(count) || now - stampMs > 300) return false;
        std::memcpy(t0, root, sizeof root);
        std::memcpy(q, joints, sizeof(float) * 4 * count);
        *out = count;
        return true;
    }
};
}
