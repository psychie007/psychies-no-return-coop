// Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
#pragma once

#include <cstdint>

// The game session's datagrams over Steam peer-to-peer, channel 0. A peer's address is its Steam id.
namespace net::transport {

	bool EnableSteam();                                 // false when Steam is unavailable
	void Close();
	bool IsOpen();

	int  Send(uint64_t to, const void* data, int len);
	constexpr int kSendHeld = -2;   // Send held it (Steam session to that peer broken, see net-transport.cpp): not an error
	int  Recv(void* buf, int cap, uint64_t* from);

	int  LastError();                                   // EResult of the last failed Send

	inline bool SameAddr(uint64_t a, uint64_t b) { return a == b; }

}
