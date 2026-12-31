// The answer that a radio frame of IEEE 802.15.4-2015 asks for, apart from the radio itself, so the
// tests on a computer can check it.
#pragma once

#include <cstddef>
#include <cstdint>

namespace fwlaunch::zephyr {

// The most that WriteEnhancedAck() writes.
constexpr size_t kEnhancedAckSize = 13;

// Writes the acknowledgement of `frame` to `ack`, and returns its size, or 0 if the frame cannot be
// acknowledged. Neither has the checksum at its end. The acknowledgement carries no information
// besides which frame it is for, so like the older kind it is not signed: OpenThread takes that.
// Always inlined, as it runs in the radio's interrupt, which must not wait for flash.
[[gnu::always_inline]] inline size_t WriteEnhancedAck(const uint8_t* frame, size_t size,
                                                      bool more_waiting, uint8_t* ack) {
  constexpr uint16_t kAckRequest = 1 << 5;
  constexpr uint16_t kPanCompression = 1 << 6;
  constexpr uint16_t kNoSequence = 1 << 8;
  constexpr uint16_t kVersion2015 = 2 << 12;
  constexpr uint16_t kShort = 2;
  constexpr uint16_t kExtended = 3;

  if (size < 3) return 0;
  const uint16_t control = static_cast<uint16_t>(frame[0] | (frame[1] << 8));
  const uint16_t to = (control >> 10) & 3;
  const uint16_t from = (control >> 14) & 3;
  const bool compressed = (control & kPanCompression) != 0;
  if ((control & (3 << 12)) != kVersion2015 || (control & kAckRequest) == 0 ||
      (control & kNoSequence) != 0 || to < kShort || from < kShort) {
    return 0;
  }

  // Which network numbers a frame carries depends on its two kinds of address.
  const bool both_extended = to == kExtended && from == kExtended;
  const bool has_to_pan = !both_extended || !compressed;
  const bool has_from_pan = !both_extended && !compressed;
  const size_t to_size = to == kShort ? 2 : 8;
  const size_t from_size = from == kShort ? 2 : 8;
  const size_t to_pan_at = 3;
  const size_t from_pan_at = to_pan_at + (has_to_pan ? 2 : 0) + to_size;
  const size_t from_at = from_pan_at + (has_from_pan ? 2 : 0);
  if (size < from_at + from_size) return 0;

  const uint16_t answer =
      static_cast<uint16_t>(2 | kVersion2015 | (from << 10) | (more_waiting ? 1 << 4 : 0) |
                            (has_to_pan ? 0 : kPanCompression));
  size_t at = 0;
  ack[at++] = static_cast<uint8_t>(answer);
  ack[at++] = static_cast<uint8_t>(answer >> 8);
  ack[at++] = frame[2];
  if (has_to_pan) {
    const size_t pan_at = has_from_pan ? from_pan_at : to_pan_at;
    ack[at++] = frame[pan_at];
    ack[at++] = frame[pan_at + 1];
  }
  for (size_t i = 0; i < from_size; ++i) ack[at++] = frame[from_at + i];
  return at;
}

}  // namespace fwlaunch::zephyr
