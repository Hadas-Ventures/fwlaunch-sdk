// Zephyr 4.5's radio driver for Espressif chips leaves this function out. Routers with Thread 1.2
// or later ask for these acknowledgements, and without them give up on what they were sending,
// such as the list of ways out to the internet.
#include <esp_attr.h>
#include <esp_ieee802154.h>

#include "enhanced_ack.h"

extern "C" esp_err_t IRAM_ATTR esp_ieee802154_enh_ack_generator(uint8_t* frame,
                                                                esp_ieee802154_frame_info_t* info,
                                                                uint8_t* ack) {
  // The first byte is the size, which counts the 2 bytes of checksum that the radio adds.
  constexpr uint8_t kChecksum = 2;
  if (frame[0] < kChecksum) return ESP_FAIL;
  const size_t size = fwlaunch::zephyr::WriteEnhancedAck(
      frame + 1, frame[0] - kChecksum, info->pending, ack + 1);
  if (size == 0) return ESP_FAIL;
  ack[0] = static_cast<uint8_t>(size + kChecksum);
  return ESP_OK;
}
