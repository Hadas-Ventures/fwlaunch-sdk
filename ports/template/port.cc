// A starting point for your own chip. It compiles as it is, but every function
// marked TODO only fails. fwlaunch/port.h says exactly what each one must do, and
// ports/host, ports/esp_idf and ports/zephyr are complete examples.
#include <algorithm>
#include <array>
#include <cstdlib>

#include "fwlaunch/port.h"

namespace {

using fwlaunch::Key;

// TODO: put this where your linker script keeps memory through a restart.
alignas(8) std::array<std::byte, fwlaunch::kRetainedBytes> retained;

std::array<std::byte, 65> platform_key;  // TODO: from the factory.
std::array<std::byte, 65> brand_key;     // TODO: yours, the same in every device.

class MyPort : public fwlaunch::Port {
 public:
  const fwlaunch::Identity& identity() override { return identity_; }

  // --- Time, threads and restarts ---
  uint64_t UptimeMs() override { return 0; }                        // TODO
  uint64_t UnixTimeMs() override { return 0; }                      // TODO: from NTP or Matter.
  uint32_t Random() override { return 4; }                          // TODO: a hardware source.
  void SleepMs(uint32_t) override {}                                // TODO
  pw::Status StartThread(void (*)(void*), void*) override {         // TODO: about 10 KB of stack.
    return pw::Status::Unimplemented();
  }
  void Lock() override {}                                           // TODO
  void Unlock() override {}                                         // TODO
  [[noreturn]] void Restart(bool) override { std::abort(); }        // TODO
  fwlaunch::StartReason start_reason() override { return fwlaunch::StartReason::kPowerOn; }  // TODO
  pw::ByteSpan RetainedMemory() override { return retained; }

  // --- Network ---
  // TODO: TLS must check the server's certificate and name.
  pw::Result<fwlaunch::Connection*> Connect(fwlaunch::ConnectionKind, std::string_view,
                                         uint16_t) override {
    return pw::Status::Unimplemented();
  }

  // --- Storage ---
  pw::StatusWithSize Load(Key, pw::ByteSpan) override { return pw::StatusWithSize::NotFound(); }
  pw::Status Save(Key, pw::ConstByteSpan) override { return pw::Status::Unimplemented(); }
  pw::Status Erase(Key) override { return pw::Status::Unimplemented(); }

  // --- Firmware slots ---
  uint32_t SpareCapacity() override { return 0; }
  pw::Status ClearSpare() override { return pw::Status::Unimplemented(); }
  pw::Status WriteSpare(uint32_t, pw::ConstByteSpan) override {
    return pw::Status::Unimplemented();
  }
  pw::Status ReadSpare(uint32_t, pw::ByteSpan) override { return pw::Status::Unimplemented(); }
  fwlaunch::SpareSlot spare() override { return fwlaunch::SpareSlot::kEmpty; }
  std::string_view SpareVersion() override { return {}; }
  pw::Status TrySpare(uint32_t) override { return pw::Status::Unimplemented(); }
  pw::Status UseSpare() override { return pw::Status::Unimplemented(); }
  bool OnTrial() override { return false; }
  pw::Status ConfirmRunning() override { return pw::Status::Unimplemented(); }

  // --- Cryptography ---
  void HashStart() override {}
  void HashUpdate(pw::ConstByteSpan) override {}
  void HashFinish(pw::span<std::byte, 32> sha256) override {
    std::fill(sha256.begin(), sha256.end(), std::byte{0});
  }
  bool Verify(pw::span<const std::byte, 65>, pw::span<const std::byte, 32>,
              pw::span<const std::byte, 64>) override {
    return false;
  }

 private:
  fwlaunch::Identity identity_{
      .device_id = "",  // TODO: from the factory.
      .gateway_host = "",
      .firmware_version = "0.0.0",
      .hardware = "",
      .revision = "",
      .platform_key = platform_key,
      .brand_key = brand_key,
  };
};

}  // namespace

namespace fwlaunch {
Port& GetPort() {
  static MyPort port;
  return port;
}
}  // namespace fwlaunch
