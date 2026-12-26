#pragma once

#include "esp_partition.h"
#include "esp_tls.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "fwlaunch/port.h"
#include "fwlaunch_esp_idf/esp_idf.h"
#include "mbedtls/sha256.h"
#include "nvs.h"

namespace fwlaunch::esp_idf {

class TlsConnection : public Connection {
 public:
  pw::Status Open(std::string_view host, uint16_t port, esp_tls_cfg_t& config);
  pw::StatusWithSize Read(pw::ByteSpan out, uint32_t wait_ms) override;
  pw::Status Write(pw::ConstByteSpan data) override;
  void Close() override;

 private:
  bool Wait(bool to_read, uint32_t wait_ms);

  esp_tls_t* tls_ = nullptr;
};

class EspPort : public Port {
 public:
  bool Init(const Config& config);

  const Identity& identity() override { return identity_; }
  uint64_t UptimeMs() override;
  uint64_t UnixTimeMs() override;
  uint32_t Random() override;
  void SleepMs(uint32_t ms) override;
  pw::Status StartThread(void (*run)(void*), void* context) override;
  void Lock() override { xSemaphoreTake(mutex_, portMAX_DELAY); }
  void Unlock() override { xSemaphoreGive(mutex_); }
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
  uint32_t SpareCapacity() override { return spare_->size; }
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
  bool InitStorage();
  bool Flag(const char* name);
  pw::Status SetFlag(const char* name, bool on);

  Config config_{};
  Identity identity_{.platform_key = config_.platform_key, .brand_key = config_.brand_key};
  StartReason start_reason_ = StartReason::kPowerOn;
  StaticSemaphore_t mutex_memory_;
  SemaphoreHandle_t mutex_ = xSemaphoreCreateMutexStatic(&mutex_memory_);
  nvs_handle_t settings_ = 0;
  const esp_partition_t* spare_ = nullptr;
  char spare_version_[33] = {};
  mbedtls_sha256_context hash_;
  TlsConnection platform_;
  TlsConnection download_;
};

}  // namespace fwlaunch::esp_idf
