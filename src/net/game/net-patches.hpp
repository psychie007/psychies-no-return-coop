// Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
#pragma once

#include "net-common.hpp"

namespace net::patch {
   
	void FlushMaterialPatchQueue();

}

extern "C" void NetPatch();
