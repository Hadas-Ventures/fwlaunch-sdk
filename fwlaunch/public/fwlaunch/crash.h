// Reports why the firmware stopped. PW_CHECK and PW_CRASH use this already.
#pragma once

#include <cstddef>
#include <cstdint>

#include "pw_span/span.h"

namespace fwlaunch::crash {

inline constexpr size_t kMaxFrames = 16;

// For a port's fault handler. Only writes to retained memory, so it is safe when
// the rest of the system is broken. `reason` is a PW_TOKENIZE_STRING token. The
// report is sent after the next start.
void Record(uint32_t reason, pw::span<const uint64_t> frames);

}  // namespace fwlaunch::crash
