// Generated from your service description. Do not edit.
#include "dusk.fwlaunch.h"

#include "fwlaunch/client.h"

namespace {
constexpr fwlaunch::flags::Definition kFlags[] = {
    // Number, default, minimum, maximum
    {1, 100, 40, 100},  // motor_speed_pct
    {2, 40000, 5000, 90000},  // glare_lux
    {3, 0, -10, 10},  // position_offset_pct
    {4, fwlaunch::flags::FromFloat(1.0f), fwlaunch::flags::FromFloat(0.05f), fwlaunch::flags::FromFloat(1.0f), fwlaunch::flags::Type::kFloat},  // light_smoothing
    {5, 1, 0, 2},  // glare_action
};
constexpr fwlaunch::Product kProduct{"dusk", kFlags};
}  // namespace

const fwlaunch::Product& fwlaunch::GetProduct() { return kProduct; }
