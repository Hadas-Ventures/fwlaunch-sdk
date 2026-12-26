// Where every PW_LOG in the firmware ends up.
#include "pw_log_tokenized/handler.h"

#include "core.h"

extern "C" void pw_log_tokenized_HandleLog(uint32_t metadata, const uint8_t message[],
                                           size_t size) {
  fwlaunch::GetCore().Log(metadata, pw::as_bytes(pw::span<const uint8_t>(message, size)));
}
