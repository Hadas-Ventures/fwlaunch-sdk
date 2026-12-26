// Generated from your service description. Do not edit.
#include "test_board.fwlaunch.h"

#include "fwlaunch/client.h"

namespace {
constexpr fwlaunch::flags::Definition kFlags[] = {
    // Number, default, minimum, maximum
    {1, 20, 1, 1000000},  // rare_event_one_in
    {2, 1000, 100, 10000},  // blink_period_ms
    {3, 30, 0, 100},  // led_brightness_pct
    {4, 0, 0, 2},  // led_pattern
    {5, fwlaunch::flags::FromFloat(0.0f), fwlaunch::flags::FromFloat(-5.0f), fwlaunch::flags::FromFloat(5.0f), fwlaunch::flags::Type::kFloat},  // temperature_offset_c
};
constexpr fwlaunch::Product kProduct{"b87e5dc6-8819-4a91-9564-b8d91f064550", kFlags};
}  // namespace

const fwlaunch::Product& fwlaunch::GetProduct() { return kProduct; }
