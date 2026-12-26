// Everything the SDK needs from a chip and its operating system.
//
// A port implements `Port` and defines `fwlaunch::GetPort()`. Nothing else in the
// SDK may depend on a chip, an operating system or a TLS library.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

#include "pw_bytes/span.h"
#include "pw_result/result.h"
#include "pw_span/span.h"
#include "pw_status/status.h"
#include "pw_status/status_with_size.h"

namespace fwlaunch {

// What this device is. Strings must stay valid while the SDK runs.
struct Identity {
  std::string_view device_id = {};
  // Empty uses the product ID compiled into the generated code.
  std::string_view product_id = {};
  std::string_view gateway_host = {};
  uint16_t gateway_port = 8883;
  // Read from the running image, as "major.minor.patch".
  std::string_view firmware_version = {};
  // Chip family the firmware was built for, and the board revision.
  std::string_view hardware = {};
  std::string_view revision = {};
  // P-256 public keys: the byte 4, then X, then Y.
  pw::span<const std::byte, 65> platform_key;
  pw::span<const std::byte, 65> brand_key;
  // Accept http:// firmware links. Only for tests: the signatures still protect
  // the firmware, but anyone on the network can read it.
  bool allow_plain_downloads = false;
};

class Connection {
 public:
  virtual ~Connection() = default;
  // Waits up to `wait_ms` for data. OK with size 0 means nothing arrived yet.
  // Any error means the connection is finished.
  virtual pw::StatusWithSize Read(pw::ByteSpan out, uint32_t wait_ms) = 0;
  // Sends everything or fails.
  virtual pw::Status Write(pw::ConstByteSpan data) = 0;
  virtual void Close() = 0;
};

enum class ConnectionKind {
  // TLS to our platform, using the device's own certificate.
  kPlatform,
  // TLS to a file server, checked against public certificate authorities.
  kDownload,
  // No TLS. Only used when Identity::allow_plain_downloads is set.
  kPlainDownload,
};

enum class StartReason { kPowerOn, kRequested, kCrash, kWatchdog };

enum class SpareSlot {
  kEmpty,     // Nothing that can be started.
  kReady,     // Holds firmware that can be started.
  kRejected,  // Holds firmware that was tried and returned from.
};

// Settings the SDK stores. A port may use these as file or key names.
enum class Key : uint8_t {
  kConfig = 1,
  kManifest = 2,
  kProgress = 3,
  kStatus = 4,
  kFailedRelease = 5,
  kMinimumVersion = 6,
  kCrash = 7,
  kSwitchBack = 8,
};

// The largest value stored under any key.
inline constexpr size_t kMaxStoredBytes = 4096;
// Firmware is written in blocks of this size, except the last.
inline constexpr size_t kFlashBlockBytes = 4096;
// Memory that should survive a crash. See Port::RetainedMemory().
inline constexpr size_t kRetainedBytes = 4096;

class Port {
 public:
  virtual ~Port() = default;

  virtual const Identity& identity() = 0;

  // --- Time, threads and restarts ---
  virtual uint64_t UptimeMs() = 0;
  // Milliseconds since 1970, or 0 while the clock is not set.
  virtual uint64_t UnixTimeMs() = 0;
  virtual uint32_t Random() = 0;
  virtual void SleepMs(uint32_t ms) = 0;
  virtual pw::Status StartThread(void (*run)(void*), void* context) = 0;
  // One lock, held only for short copies. Need not be recursive.
  virtual void Lock() = 0;
  virtual void Unlock() = 0;
  // After this, StartReason must be kRequested, or kCrash if `crashed`.
  [[noreturn]] virtual void Restart(bool crashed) = 0;
  virtual StartReason start_reason() = 0;
  // At least kRetainedBytes, 8-byte aligned, that keep their content when the
  // firmware crashes or the watchdog fires. May hold anything after power on.
  virtual pw::ByteSpan RetainedMemory() = 0;
  // Return addresses of the caller, innermost first. Returns how many.
  virtual size_t Backtrace(pw::span<uint64_t>) { return 0; }

  // --- Health ---
  virtual uint32_t FreeMemoryBytes() { return 0; }
  virtual int32_t SignalDbm() { return 0; }

  // --- Network ---
  // At most one connection of each kind is open at a time. The connection
  // belongs to the port and is valid until Close().
  virtual pw::Result<Connection*> Connect(ConnectionKind kind,
                                          std::string_view host,
                                          uint16_t port) = 0;

  // --- Storage ---
  // Save must be atomic: after a power cut, Load returns the old or new value.
  virtual pw::StatusWithSize Load(Key key, pw::ByteSpan out) = 0;
  virtual pw::Status Save(Key key, pw::ConstByteSpan value) = 0;
  virtual pw::Status Erase(Key key) = 0;

  // --- Firmware slots ---
  virtual uint32_t SpareCapacity() = 0;
  // Makes the spare slot kEmpty, ready for writing from offset 0.
  virtual pw::Status ClearSpare() = 0;
  // Offsets are multiples of kFlashBlockBytes and only go up, except that after
  // a restart writing continues from an earlier block, which may already hold
  // data. The port erases as needed.
  virtual pw::Status WriteSpare(uint32_t offset, pw::ConstByteSpan data) = 0;
  virtual pw::Status ReadSpare(uint32_t offset, pw::ByteSpan out) = 0;
  virtual SpareSlot spare() = 0;
  // Version of the firmware in the spare slot, or empty.
  virtual std::string_view SpareVersion() = 0;
  // The next restart tries the spare slot. If that firmware restarts before
  // ConfirmRunning(), the boot loader must go back and mark it kRejected.
  virtual pw::Status TrySpare(uint32_t size) = 0;
  // The next restart uses the spare slot for good.
  virtual pw::Status UseSpare() = 0;
  // Whether the running firmware is on trial after TrySpare().
  virtual bool OnTrial() = 0;
  virtual pw::Status ConfirmRunning() = 0;

  // --- Cryptography, so a port can use the chip's hardware ---
  virtual void HashStart() = 0;
  virtual void HashUpdate(pw::ConstByteSpan data) = 0;
  virtual void HashFinish(pw::span<std::byte, 32> sha256) = 0;
  // ECDSA P-256. `signature` is r then s, 32 bytes each.
  virtual bool Verify(pw::span<const std::byte, 65> key,
                      pw::span<const std::byte, 32> sha256,
                      pw::span<const std::byte, 64> signature) = 0;
};

// Defined by the port.
Port& GetPort();

}  // namespace fwlaunch
