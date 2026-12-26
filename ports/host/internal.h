#pragma once

#include <openssl/evp.h>
#include <openssl/ssl.h>

#include <array>
#include <map>
#include <memory>
#include <mutex>
#include <string>

#include "fwlaunch/port.h"
#include "fwlaunch_host/host.h"

namespace fwlaunch::host {

// Shared with the supervisor, so it survives the firmware's crash.
struct SharedMemory {
  StartReason reason = StartReason::kPowerOn;
  alignas(8) std::array<std::byte, kRetainedBytes> retained;
};
extern SharedMemory* shared;

// Stops the program with a message. Only for wrong command-line options.
[[noreturn]] void Fail(const std::string& message);
std::string ReadFile(const std::string& path);
// Replaces the file in one step.
bool WriteFile(const std::string& path, const void* data, size_t size);

class SocketConnection : public Connection {
 public:
  pw::Status Open(SSL_CTX* tls, const std::string& host, uint16_t port);
  pw::StatusWithSize Read(pw::ByteSpan out, uint32_t wait_ms) override;
  pw::Status Write(pw::ConstByteSpan data) override;
  void Close() override;

 private:
  bool Wait(short events, uint32_t wait_ms);
  // Bytes read, 0 if nothing is there, or -1 when finished.
  int ReadSome(uint32_t wait_ms);

  int fd_ = -1;
  SSL* ssl_ = nullptr;
  std::array<std::byte, 4096> buffer_;
  size_t start_ = 0;
  size_t end_ = 0;
};

// Two firmware slots and what the boot loader knows about them.
class Slots {
 public:
  // Does what a boot loader does: picks the slot to run.
  void Boot(const std::string& dir, const std::string& first_version);

  std::string Header(int slot, const std::string& name) const;
  int active = 0;
  bool trial = false;
  SpareSlot spare = SpareSlot::kEmpty;
  // What to do at the next start: 'n' nothing, 't' try the spare, 'u' use it.
  char next = 'n';
  std::string spare_version;

  std::string Path(int slot) const { return dir_ + "/slot" + std::to_string(slot) + ".img"; }
  bool Save();
  void ReadSpareVersion();

 private:
  std::string dir_;
};

class HostPort : public Port {
 public:
  void Init(const Config& config);
  Slots& slots() { return slots_; }

  const Identity& identity() override { return identity_; }
  uint64_t UptimeMs() override;
  uint64_t UnixTimeMs() override;
  uint32_t Random() override;
  void SleepMs(uint32_t ms) override;
  pw::Status StartThread(void (*run)(void*), void* context) override;
  void Lock() override { mutex_.lock(); }
  void Unlock() override { mutex_.unlock(); }
  [[noreturn]] void Restart(bool crashed) override;
  StartReason start_reason() override { return shared->reason; }
  pw::ByteSpan RetainedMemory() override { return shared->retained; }
  size_t Backtrace(pw::span<uint64_t> out) override;
  uint32_t FreeMemoryBytes() override;
  int32_t SignalDbm() override { return -50; }
  pw::Result<Connection*> Connect(ConnectionKind kind, std::string_view host,
                                  uint16_t port) override;
  pw::StatusWithSize Load(Key key, pw::ByteSpan out) override;
  pw::Status Save(Key key, pw::ConstByteSpan value) override;
  pw::Status Erase(Key key) override;
  uint32_t SpareCapacity() override { return 16 << 20; }
  pw::Status ClearSpare() override;
  pw::Status WriteSpare(uint32_t offset, pw::ConstByteSpan data) override;
  pw::Status ReadSpare(uint32_t offset, pw::ByteSpan out) override;
  SpareSlot spare() override { return slots_.spare; }
  std::string_view SpareVersion() override { return slots_.spare_version; }
  pw::Status TrySpare(uint32_t size) override;
  pw::Status UseSpare() override;
  bool OnTrial() override { return slots_.trial; }
  pw::Status ConfirmRunning() override;
  void HashStart() override;
  void HashUpdate(pw::ConstByteSpan data) override;
  void HashFinish(pw::span<std::byte, 32> sha256) override;
  bool Verify(pw::span<const std::byte, 65> key, pw::span<const std::byte, 32> sha256,
              pw::span<const std::byte, 64> signature) override;

 private:
  std::string KeyPath(Key key) const;

  Config config_;
  std::string version_;
  std::array<std::byte, 65> platform_key_{};
  std::array<std::byte, 65> brand_key_{};
  Identity identity_{.platform_key = platform_key_, .brand_key = brand_key_};
  std::mutex mutex_;
  Slots slots_;
  SSL_CTX* platform_tls_ = nullptr;
  SSL_CTX* download_tls_ = nullptr;
  SocketConnection platform_;
  SocketConnection download_;
  EVP_MD_CTX* hash_ = nullptr;
};

HostPort& port();

}  // namespace fwlaunch::host
