/* For brands with C firmware. Commands still need one small C++ file, because
 * pw_rpc services are C++ classes. */
#ifndef FWLAUNCH_FWLAUNCH_H_
#define FWLAUNCH_FWLAUNCH_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  bool (*self_test)(void);        /* May be NULL. */
  bool (*ready_for_update)(void); /* May be NULL. */
  void (*network)(bool on);       /* May be NULL. See fwlaunch/client.h. */
} fwlaunch_options_t;

/* Returns whether the SDK started. `options` may be NULL. */
bool fwlaunch_start(const fwlaunch_options_t* options);
bool fwlaunch_connected(void);

/* For devices on a battery. See CheckInEvery() in fwlaunch/client.h. */
void fwlaunch_check_in_every(uint32_t interval_ms);
void fwlaunch_check_in_now(void);

/* `number` is the flag's field number. Returns 0 for an unknown flag, or one of
 * the other kind: decimals have their own functions. */
int64_t fwlaunch_flag_get(uint32_t number);
int64_t fwlaunch_flag_use(uint32_t number);
float fwlaunch_flag_get_float(uint32_t number);
float fwlaunch_flag_use_float(uint32_t number);

/* `id` comes from the generated header. `payload` is an encoded protobuf. */
void fwlaunch_log_event(uint32_t id, const void* payload, size_t size);

#ifdef __cplusplus
}
#endif
#endif
