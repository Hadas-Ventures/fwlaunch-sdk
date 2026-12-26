// Typed facts to count and compare. Never put personal data in an event.
#pragma once

#include <cstddef>
#include <cstdint>

#include "pb.h"
#include "pw_bytes/span.h"

namespace fwlaunch::events {

inline constexpr size_t kMaxEventBytes = 128;

// Generated for every event: `kId`, `kMaxBytes` and `Fields()`.
template <typename Event>
struct Traits;

// Adds an already encoded event to the queue.
void LogEncoded(uint32_t id, pw::ConstByteSpan payload);

namespace internal {
void Log(uint32_t id, const pb_msgdesc_t* fields, const void* event);
}

// Never blocks on the network. While offline, the oldest events are dropped
// first and the number dropped is reported.
template <typename Event>
void Log(const Event& event) {
  static_assert(Traits<Event>::kMaxBytes <= kMaxEventBytes);
  internal::Log(Traits<Event>::kId, Traits<Event>::Fields(), &event);
}

}  // namespace fwlaunch::events
