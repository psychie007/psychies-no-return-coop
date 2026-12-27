// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#pragma once
#include <cstdint>
namespace coop::world {
    // A sequence identifies a clip start. Revisions order samples within it.
    struct ClipOrder {
        uint16_t seq{}, revision{};
        bool final{};
        constexpr bool Accept(uint16_t next, uint16_t sample, bool done) {
            if (!sample) return false;
            if (revision) {
                if (next == seq) {
                    if (final || sample <= revision) return false;
                } else if (static_cast<uint16_t>(next - seq) >= 0x8000u) return false;
            }
            seq=next; revision=sample; final=done;
            return true;
        }
    };
    // A newer host box supersedes all earlier locations in this encounter.
    template<class Drops>
    void ConsumeSupplyDrops(Drops& pending, uint32_t epoch, uint16_t paired) {
        for (auto& drop : pending)
            if (drop.encEpoch == epoch && drop.seq <= paired) drop = {};
    }
    constexpr bool SameWorld(uint32_t sent, uint32_t current, bool inEncounter) {
        return sent == current && (!inEncounter || current != 0);
    }
}
