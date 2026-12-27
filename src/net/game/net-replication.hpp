// Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
#pragma once

#include "net-common.hpp"
#include "net-protocol.hpp"

namespace net::replication {

    bool CaptureLocalState(PlayerNetState& out);
    void HandleNetEvent(uint8_t senderSlot, uint8_t type, const uint8_t* data, uint8_t size);
    void ResetRuntime();
    void CoopTick(float dt);     // co-op: remote-puppet replication only

}
