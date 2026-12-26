// Generated from your service description. Do not edit.
#ifndef FERNWAY_DUSK_DUSK_FWLAUNCH_H_
#define FERNWAY_DUSK_DUSK_FWLAUNCH_H_

#include <stdint.h>

#include "dusk.pb.h"

// For fwlaunch_log_event() and fwlaunch_flag_get() in C.
#define fernway_dusk_MoveFinished_event_id UINT32_C(0x797357ab)
#define fernway_dusk_GlareGuardAdjusted_event_id UINT32_C(0x32e3a370)
#define fernway_dusk_MoveBlocked_event_id UINT32_C(0x86790388)
#define fernway_dusk_motor_speed_pct_flag 1
#define fernway_dusk_glare_lux_flag 2
#define fernway_dusk_position_offset_pct_flag 3
#define fernway_dusk_light_smoothing_flag 4
#define fernway_dusk_glare_action_flag 5

#ifdef __cplusplus

#include "fwlaunch/events.h"
#include "fwlaunch/flags.h"
#include "pw_tokenizer/hash.h"

namespace fernway::dusk {

namespace flags {
inline constexpr ::fwlaunch::flags::Flag<uint32_t> kMotorSpeedPct{0, 100u};
inline constexpr ::fwlaunch::flags::Flag<uint32_t> kGlareLux{1, 40000u};
inline constexpr ::fwlaunch::flags::Flag<int32_t> kPositionOffsetPct{2, 0};
inline constexpr ::fwlaunch::flags::Flag<float> kLightSmoothing{3, 1.0f};
enum class GlareAction : int32_t {
  kOnlyReport = 0,
  kClosePartly = 1,
  kCloseFully = 2,
};
inline constexpr ::fwlaunch::flags::Flag<GlareAction> kGlareAction{4, GlareAction::kClosePartly};
}  // namespace flags

// Events
using MoveFinished = ::fernway_dusk_MoveFinished;
using GlareGuardAdjusted = ::fernway_dusk_GlareGuardAdjusted;
using MoveBlocked = ::fernway_dusk_MoveBlocked;

// Whether a command is within the limits you described.
constexpr bool InRange(const ::fernway_dusk_SetPositionRequest& request) {
  return request.percent_closed <= 100u;
}
constexpr bool InRange(const ::fernway_dusk_RunMotorSelfTestRequest& request) {
  return request.seconds >= 1u && request.seconds <= 30u;
}

}  // namespace fernway::dusk

namespace fwlaunch::events {
template <>
struct Traits<::fernway_dusk_MoveFinished> {
  static constexpr uint32_t kId = fernway_dusk_MoveFinished_event_id;
  static constexpr size_t kMaxBytes = fernway_dusk_MoveFinished_size;
  static const pb_msgdesc_t* Fields() { return fernway_dusk_MoveFinished_fields; }
  static_assert(kId == ::pw::tokenizer::Hash("fernway.dusk.MoveFinished"));
};
template <>
struct Traits<::fernway_dusk_GlareGuardAdjusted> {
  static constexpr uint32_t kId = fernway_dusk_GlareGuardAdjusted_event_id;
  static constexpr size_t kMaxBytes = fernway_dusk_GlareGuardAdjusted_size;
  static const pb_msgdesc_t* Fields() { return fernway_dusk_GlareGuardAdjusted_fields; }
  static_assert(kId == ::pw::tokenizer::Hash("fernway.dusk.GlareGuardAdjusted"));
};
template <>
struct Traits<::fernway_dusk_MoveBlocked> {
  static constexpr uint32_t kId = fernway_dusk_MoveBlocked_event_id;
  static constexpr size_t kMaxBytes = fernway_dusk_MoveBlocked_size;
  static const pb_msgdesc_t* Fields() { return fernway_dusk_MoveBlocked_fields; }
  static_assert(kId == ::pw::tokenizer::Hash("fernway.dusk.MoveBlocked"));
};
}  // namespace fwlaunch::events

#endif  // __cplusplus
#endif
