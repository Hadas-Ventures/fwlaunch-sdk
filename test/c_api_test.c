/* Only checks that C firmware can include and link the SDK. */
#include "dusk.fwlaunch.h"
#include "fwlaunch/fwlaunch.h"

int main(int argc, char** argv) {
  (void)argv;
  if (argc < 2) return 0;
  fwlaunch_check_in_every(60000);
  fwlaunch_start(NULL);
  fwlaunch_check_in_now();
  fwlaunch_log_event(fernway_dusk_MoveFinished_event_id, NULL, 0);
  if (fwlaunch_flag_get(fernway_dusk_glare_action_flag) ==
      fernway_dusk_Flags_GlareAction_GLARE_ACTION_ONLY_REPORT) {
    return 1;
  }
  if (fwlaunch_flag_use_float(fernway_dusk_light_smoothing_flag) < 0.05f) return 1;
  return (int)fwlaunch_flag_use(fernway_dusk_motor_speed_pct_flag);
}
