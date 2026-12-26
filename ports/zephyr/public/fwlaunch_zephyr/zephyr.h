// The SDK on Zephyr 4.5, with MCUboot.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

struct arch_esf;

namespace fwlaunch::zephyr {

// Strings must stay valid while the SDK runs. PEM text must end with a zero byte.
struct Config {
  // Written by your factory, together with the certificate for the private key.
  std::string_view device_id;
  std::string_view certificate_pem;
  std::string_view private_key_pem;
  // Checks update instructions. P-256: the byte 4, then X, then Y.
  std::array<std::byte, 65> platform_key;

  // The same for every device.
  std::array<std::byte, 65> brand_key;
  std::string_view gateway_host;
  uint16_t gateway_port = 8883;
  // The certificate authorities that may vouch for the gateway, and for the server that
  // firmware comes from. Zephyr has no list of its own. Each may hold several certificates.
  std::string_view gateway_ca_pem;
  std::string_view download_ca_pem;
  // Empty uses the product ID in the generated code.
  std::string_view product_id = {};

  std::string_view revision;          // Board revision, such as "B".
  std::string_view hardware = {};     // Empty uses the chip, such as "esp32c3".
  int32_t (*signal_dbm)() = nullptr;  // Wi-Fi or Thread signal, if you like.
};

// Call before fwlaunch::Start(). The firmware's version is the one in MCUboot's image
// header, which comes from your VERSION file. Returns false if the flash layout does not
// suit updates, or settings cannot be stored.
bool Init(const Config& config);

// For your own k_sys_fatal_error_handler(), if CONFIG_FWLAUNCH_FATAL_HANDLER is off.
// Restart afterwards, and the platform gets a crash report.
void RecordFault(unsigned int reason, const arch_esf* frame);

// For a watchdog's callback, just before it restarts the device.
void RecordWatchdog();

}  // namespace fwlaunch::zephyr
