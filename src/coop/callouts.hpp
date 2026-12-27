// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#pragma once
#include <cstdint>
namespace coop::callouts {
    void Tick();
    void Reset();
    void OnWarning(uint8_t slot, const uint8_t* data, uint8_t size);
    bool ForwardIfWarning(uint64_t line, uint64_t voice);
    void ReviveLift();   // the reviver, after a finished hold
}
