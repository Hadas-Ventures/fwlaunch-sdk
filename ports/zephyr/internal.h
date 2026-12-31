#pragma once

#include <psa/crypto.h>
#include <zephyr/kernel.h>
#include <zephyr/net/socket.h>
#include <zephyr/net/tls_credentials.h>
#include <zephyr/storage/flash_map.h>

#include "fwlaunch/port.h"
#include "fwlaunch_zephyr/zephyr.h"

namespace fwlaunch::zephyr {

#ifdef CONFIG_FWLAUNCH_OPENTHREAD
// The addresses to try for a server, best first, and how many there are. In thread.cc.
size_t FindOverThread(const char* host, uint16_t port, pw::span<net_sockaddr_in6> out);
#endif

class SocketConnection : public Connection {
 public:
  // No tag means no TLS.
  pw::Status Open(std::string_view host, uint16_t port, const sec_tag_t* tag);
  pw::StatusWithSize Read(pw::ByteSpan out, uint32_t wait_ms) override;
  pw::Status Write(pw::ConstByteSpan data) override;
  void Close() override;

 private:
  void TryAddress(const net_sockaddr* address, net_socklen_t size, const char* name,
                  const sec_tag_t* tag);

  int fd_ = -1;
};

class ZephyrPort : public Port {
 public:
  bool Init(const Config& config);

  const Identity& identity() override { return identity_; }
  uint64_t UptimeMs() override;
  uint64_t UnixTimeMs() override;
  uint32_t Random() override;
  void SleepMs(uint32_t ms) override;
  pw::Status StartThread(void (*run)(void*), void* context) override;
  void Lock() override { k_mutex_lock(&mutex_, K_FOREVER); }
  void Unlock() override { k_mutex_unlock(&mutex_); }
  [[noreturn]] void Restart(bool crashed) override;
  StartReason start_reason() override { return start_reason_; }
  pw::ByteSpan RetainedMemory() override;
  size_t Backtrace(pw::span<uint64_t> out) override;
  uint32_t FreeMemoryBytes() override;
  int32_t SignalDbm() override { return config_.signal_dbm ? config_.signal_dbm() : 0; }
  pw::Result<Connection*> Connect(ConnectionKind kind, std::string_view host,
                                  uint16_t port) override;
  pw::StatusWithSize Load(Key key, pw::ByteSpan out) override;
  pw::Status Save(Key key, pw::ConstByteSpan value) override;
  pw::Status Erase(Key key) override;
  uint32_t SpareCapacity() override { return capacity_; }
  pw::Status ClearSpare() override;
  pw::Status WriteSpare(uint32_t offset, pw::ConstByteSpan data) override;
  pw::Status ReadSpare(uint32_t offset, pw::ByteSpan out) override;
  SpareSlot spare() override;
  std::string_view SpareVersion() override;
  pw::Status TrySpare(uint32_t size) override;
  pw::Status UseSpare() override;
  bool OnTrial() override;
  pw::Status ConfirmRunning() override;
  void HashStart() override;
  void HashUpdate(pw::ConstByteSpan data) override;
  void HashFinish(pw::span<std::byte, 32> sha256) override;
  bool Verify(pw::span<const std::byte, 65> key, pw::span<const std::byte, 32> sha256,
              pw::span<const std::byte, 64> signature) override;

 private:
  // "65535.65535.65535" and a zero byte.
  using Version = char[18];

  bool InitStorage();
  bool InitCredentials();

  Config config_{};
  Identity identity_{.platform_key = config_.platform_key, .brand_key = config_.brand_key};
  StartReason start_reason_ = StartReason::kPowerOn;
  k_mutex mutex_ = Z_MUTEX_INITIALIZER(mutex_);
  k_thread thread_;
  const flash_area* spare_ = nullptr;
  uint32_t capacity_ = 0;
  bool unfinished_ = false;
  Version running_version_ = {};
  Version spare_version_ = {};
  psa_hash_operation_t hash_ = PSA_HASH_OPERATION_INIT;
  SocketConnection platform_;
  SocketConnection download_;
};

}  // namespace fwlaunch::zephyr
