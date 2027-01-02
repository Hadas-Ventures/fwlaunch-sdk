#pragma once

#include <algorithm>
#include <cstdint>

namespace fwlaunch {

// Decides when a device that saves its battery is on the network. Without an interval it always
// is. It only counts time, so tests can drive it.
class CheckIn {
 public:
  // A check-in gives up after this long without reaching the platform, because a radio that
  // looks for a missing network uses the most power.
  static constexpr uint64_t kGiveUpMs = 60'000;
  // No check-in lasts longer, whatever it still has to do. An update continues in the next one.
  static constexpr uint64_t kLongestMs = 30 * 60'000;

  // Whether to be on the network now. `asked` starts a check-in early.
  bool Wanted(uint64_t now, uint32_t interval_ms, bool asked) {
    if (interval_ms != interval_ms_) {
      // Coming from always connected, the time until now does not count.
      if (interval_ms_ == 0) started_ms_ = reached_ms_ = now;
      next_ms_ = std::min(next_ms_, now + interval_ms);
      interval_ms_ = interval_ms;
    }
    if (!active_ && (interval_ms_ == 0 || asked || now >= next_ms_)) {
      active_ = true;
      started_ms_ = reached_ms_ = now;
    }
    return active_;
  }
  // Call while the platform or a download answers.
  void Reached(uint64_t now) { reached_ms_ = now; }
  bool Expired(uint64_t now) const {
    return active_ && interval_ms_ != 0 &&
           (now - reached_ms_ > kGiveUpMs || now - started_ms_ > kLongestMs);
  }
  // Ends a check-in. After a failure the next comes sooner, then less so each time.
  void End(uint64_t now, bool succeeded, uint32_t random) {
    active_ = false;
    failures_ = succeeded ? 0 : std::min<uint32_t>(failures_ + 1, 3);
    const uint32_t wait = succeeded ? interval_ms_ : interval_ms_ >> (3 - failures_);
    // Up to a tenth sooner, never later: a whole fleet can start at once after a power cut.
    next_ms_ = now + wait - random % (wait / 10 + 1);
  }
  uint64_t next_ms() const { return next_ms_; }

 private:
  bool active_ = false;
  uint32_t interval_ms_ = 0;
  uint32_t failures_ = 0;
  uint64_t next_ms_ = 0;
  uint64_t started_ms_ = 0;
  uint64_t reached_ms_ = 0;
};

}  // namespace fwlaunch
