// Runs the SDK on a computer, for tests and development.
#pragma once

#include <cstdint>
#include <functional>
#include <string>

namespace fwlaunch::host {

struct Config {
  std::string state_dir;  // Flash and settings live here.
  std::string device_id;
  std::string product_id;
  std::string gateway_host;
  uint16_t gateway_port = 8883;
  std::string ca_file;
  std::string cert_file;
  std::string key_file;
  std::string platform_key_file;  // P-256 public keys, as PEM.
  std::string brand_key_file;
  // Used only the first time, before there is an image in `state_dir`.
  std::string firmware_version;
  std::string hardware;
  std::string revision;
};

// Runs `firmware` in a child process and starts it again when it restarts or
// crashes, like a chip does. Returns when the child exits any other way. Use the
// SDK only inside `firmware`.
int RunDevice(const Config& config, const std::function<int()>& firmware);

// A line "name=value" from the running image's header, or empty.
std::string ImageValue(const std::string& name);
// Whether this start came after losing power, rather than a restart or crash.
bool ColdStart();

}  // namespace fwlaunch::host
