// Generated from your service description. Do not edit.
#ifndef HADAS_VENTURES_LTD_TEST_BOARD_TEST_BOARD_FWLAUNCH_H_
#define HADAS_VENTURES_LTD_TEST_BOARD_TEST_BOARD_FWLAUNCH_H_

#include <stdint.h>

#include "test_board.pb.h"

// For fwlaunch_log_event() and fwlaunch_flag_get() in C.
#define hadas_ventures_ltd_test_board_RareEvent_event_id UINT32_C(0x528537f5)
#define hadas_ventures_ltd_test_board_Heartbeat_event_id UINT32_C(0x3e398a51)
#define hadas_ventures_ltd_test_board_ButtonPressed_event_id UINT32_C(0xbfb98561)
#define hadas_ventures_ltd_test_board_rare_event_one_in_flag 1
#define hadas_ventures_ltd_test_board_blink_period_ms_flag 2
#define hadas_ventures_ltd_test_board_led_brightness_pct_flag 3
#define hadas_ventures_ltd_test_board_led_pattern_flag 4
#define hadas_ventures_ltd_test_board_temperature_offset_c_flag 5

#ifdef __cplusplus

#include "fwlaunch/events.h"
#include "fwlaunch/flags.h"
#include "pw_tokenizer/hash.h"

namespace hadas_ventures_ltd::test_board {

namespace flags {
inline constexpr ::fwlaunch::flags::Flag<uint32_t> kRareEventOneIn{0, 20u};
inline constexpr ::fwlaunch::flags::Flag<uint32_t> kBlinkPeriodMs{1, 1000u};
inline constexpr ::fwlaunch::flags::Flag<uint32_t> kLedBrightnessPct{2, 30u};
enum class LedPattern : int32_t {
  kBlink = 0,
  kBreathe = 1,
  kOff = 2,
};
inline constexpr ::fwlaunch::flags::Flag<LedPattern> kLedPattern{3, LedPattern::kBlink};
inline constexpr ::fwlaunch::flags::Flag<float> kTemperatureOffsetC{4, 0.0f};
}  // namespace flags

// Events
using RareEvent = ::hadas_ventures_ltd_test_board_RareEvent;
using Heartbeat = ::hadas_ventures_ltd_test_board_Heartbeat;
using ButtonPressed = ::hadas_ventures_ltd_test_board_ButtonPressed;

// Whether a command is within the limits you described.
constexpr bool InRange(const ::hadas_ventures_ltd_test_board_BlinkRequest& request) {
  return request.times >= 1u && request.times <= 20u;
}
constexpr bool InRange(const ::hadas_ventures_ltd_test_board_SendRareEventRequest& request) {
  return request.count >= 1u && request.count <= 10u;
}

}  // namespace hadas_ventures_ltd::test_board

namespace fwlaunch::events {
template <>
struct Traits<::hadas_ventures_ltd_test_board_RareEvent> {
  static constexpr uint32_t kId = hadas_ventures_ltd_test_board_RareEvent_event_id;
  static constexpr size_t kMaxBytes = hadas_ventures_ltd_test_board_RareEvent_size;
  static const pb_msgdesc_t* Fields() { return hadas_ventures_ltd_test_board_RareEvent_fields; }
  static_assert(kId == ::pw::tokenizer::Hash("hadas_ventures_ltd.test_board.RareEvent"));
};
template <>
struct Traits<::hadas_ventures_ltd_test_board_Heartbeat> {
  static constexpr uint32_t kId = hadas_ventures_ltd_test_board_Heartbeat_event_id;
  static constexpr size_t kMaxBytes = hadas_ventures_ltd_test_board_Heartbeat_size;
  static const pb_msgdesc_t* Fields() { return hadas_ventures_ltd_test_board_Heartbeat_fields; }
  static_assert(kId == ::pw::tokenizer::Hash("hadas_ventures_ltd.test_board.Heartbeat"));
};
template <>
struct Traits<::hadas_ventures_ltd_test_board_ButtonPressed> {
  static constexpr uint32_t kId = hadas_ventures_ltd_test_board_ButtonPressed_event_id;
  static constexpr size_t kMaxBytes = hadas_ventures_ltd_test_board_ButtonPressed_size;
  static const pb_msgdesc_t* Fields() { return hadas_ventures_ltd_test_board_ButtonPressed_fields; }
  static_assert(kId == ::pw::tokenizer::Hash("hadas_ventures_ltd.test_board.ButtonPressed"));
};
}  // namespace fwlaunch::events

#endif  // __cplusplus
#endif
