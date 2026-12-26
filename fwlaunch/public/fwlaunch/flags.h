// Values the brand can change without a firmware release.
#pragma once

#include <bit>
#include <cstdint>
#include <type_traits>

#include "pw_span/span.h"

namespace fwlaunch::flags {

enum class Type : uint8_t { kInteger, kFloat };

// Every value travels through the SDK as 64 bits. A decimal is kept as its bits.
constexpr int64_t FromFloat(float value) { return std::bit_cast<uint32_t>(value); }
constexpr float ToFloat(int64_t value) {
  return std::bit_cast<float>(static_cast<uint32_t>(value));
}

// One flag, as compiled into the firmware. Generated from the brand's .proto.
struct Definition {
  uint32_t number;  // Field number in the brand's Flags message.
  int64_t default_value;
  int64_t min;
  int64_t max;
  Type type = Type::kInteger;  // Whole numbers, on or off, and choices from a list.

  constexpr bool Allows(int64_t value) const {
    if (type == Type::kInteger) return value >= min && value <= max;
    // Also refuses "not a number", which compares as false.
    return ToFloat(value) >= ToFloat(min) && ToFloat(value) <= ToFloat(max);
  }
};

// A typed handle. `index` is the flag's place in the generated table.
template <typename T>
struct Flag {
  uint32_t index;
  T default_value;
};

namespace internal {
int64_t Read(uint32_t index, int64_t default_value, bool used);

template <typename T>
T Read(Flag<T> flag, bool used) {
  if constexpr (std::is_same_v<T, float>) {
    return ToFloat(Read(flag.index, FromFloat(flag.default_value), used));
  } else {
    return static_cast<T>(Read(flag.index, static_cast<int64_t>(flag.default_value), used));
  }
}
}  // namespace internal

// The value now. Does not count as using it.
template <typename T>
T Get(Flag<T> flag) {
  return internal::Read(flag, false);
}

// The value now, for code that is about to act on it. If an experiment chose the
// value, this records that the device really used it.
template <typename T>
T Use(Flag<T> flag) {
  return internal::Read(flag, true);
}

}  // namespace fwlaunch::flags
