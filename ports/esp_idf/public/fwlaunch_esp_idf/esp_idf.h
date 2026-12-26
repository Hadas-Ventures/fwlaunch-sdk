// The SDK on Espressif chips, with ESP-IDF 5.5.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace fwlaunch::esp_idf {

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
  // Empty uses the public certificate authorities that ESP-IDF includes.
  std::string_view gateway_ca_pem = {};
  // The same for firmware downloads. Set it to test with your own server.
  std::string_view download_ca_pem = {};
  // Empty uses the product ID in the generated code.
  std::string_view product_id = {};

  std::string_view revision;                     // Board revision, such as "B".
  std::string_view hardware = {};                // Empty uses the chip, such as "esp32c6".
  int32_t (*signal_dbm)() = nullptr;             // Wi-Fi or Thread signal, if you like.
  uint32_t stack_bytes = 10 * 1024;              // For the SDK's task.
};

// Call before fwlaunch::Start(), after nvs_flash_init(). The firmware's version is
// the one in its ESP-IDF app description (PROJECT_VER). Returns false if the
// partition table has no second app slot, or settings cannot be stored.
bool Init(const Config& config);

}  // namespace fwlaunch::esp_idf
