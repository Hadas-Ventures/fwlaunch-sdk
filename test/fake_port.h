// A device in memory, with a boot loader, a file server and a power switch.
#pragma once

#include <openssl/evp.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "fwlaunch/port.h"

namespace fwlaunch {

struct PowerCut {};
struct Restarted {
  bool crashed;
};

using Bytes = std::vector<std::byte>;

inline Bytes ToBytes(std::string_view text) {
  const auto* data = reinterpret_cast<const std::byte*>(text.data());
  return Bytes(data, data + text.size());
}

inline Bytes Sha256(pw::ConstByteSpan data) {
  Bytes out(32);
  EVP_Digest(data.data(), data.size(), reinterpret_cast<unsigned char*>(out.data()), nullptr,
             EVP_sha256(), nullptr);
  return out;
}

// Stands in for ECDSA. The host port's test uses the real thing.
inline Bytes FakeSign(char key, pw::ConstByteSpan message) {
  Bytes out = Sha256(message);
  for (std::byte& byte : out) byte ^= static_cast<std::byte>(key);
  out.resize(64, static_cast<std::byte>(key));
  return out;
}

class FileServer : public Connection {
 public:
  Bytes file;
  int status = 206;
  size_t drop_after = SIZE_MAX;  // Bytes of body before the connection breaks, once.
  size_t stall_after = SIZE_MAX;  // The same, but nothing says that it broke, once.
  std::vector<std::string> requests;

  void Open() { request_.clear(), response_.clear(), sent_ = 0, silent_ = false; }
  pw::StatusWithSize Read(pw::ByteSpan out, uint32_t) override {
    if (sent_ == response_.size()) {
      return silent_ ? pw::StatusWithSize(0) : pw::StatusWithSize::OutOfRange();
    }
    const size_t size = std::min({out.size(), response_.size() - sent_, size_t{1000}});
    std::copy_n(response_.begin() + static_cast<long>(sent_), size, out.begin());
    sent_ += size;
    return pw::StatusWithSize(size);
  }
  pw::Status Write(pw::ConstByteSpan data) override {
    request_.append(reinterpret_cast<const char*>(data.data()), data.size());
    if (request_.ends_with("\r\n\r\n")) Answer();
    return pw::OkStatus();
  }
  void Close() override {}

 private:
  void Answer() {
    requests.push_back(request_);
    const size_t offset = std::stoul(request_.substr(request_.find("bytes=") + 6));
    std::string head = "HTTP/1.1 " + std::to_string(status) + " X\r\nServer: test\r\n";
    size_t start = 0;
    if (status == 206) {
      head += "Content-Range: bytes " + std::to_string(offset) + "-" +
              std::to_string(file.size() - 1) + "/" + std::to_string(file.size()) + "\r\n";
      start = offset;
    }
    response_ = ToBytes(head + "\r\n");
    if (status >= 300) return;
    const size_t size = std::min({file.size() - start, drop_after, stall_after});
    silent_ = stall_after != SIZE_MAX;
    drop_after = stall_after = SIZE_MAX;
    response_.insert(response_.end(), file.begin() + static_cast<long>(start),
                     file.begin() + static_cast<long>(start + size));
  }

  std::string request_;
  Bytes response_;
  size_t sent_ = 0;
  bool silent_ = false;
};

class FakePort : public Port {
 public:
  FakePort() {
    platform_key[0] = brand_key[0] = std::byte{4};
    platform_key[1] = std::byte{'P'};
    brand_key[1] = std::byte{'B'};
    facts.device_id = "device-1";
    facts.product_id = "prod_1";
    facts.gateway_host = "gateway";
    facts.hardware = "esp32c6";
    facts.revision = "B";
    facts.firmware_version = slot_version[0];
    std::fill(std::begin(retained_), std::end(retained_), std::byte{0xA5});
  }

  std::array<std::byte, 65> platform_key{};
  std::array<std::byte, 65> brand_key{};
  Identity facts{.platform_key = platform_key, .brand_key = brand_key};
  uint64_t uptime = 1000;
  uint64_t unix_time = 1'800'000'000'000;  // 0 means the clock is not set.
  FileServer server;
  // Cuts the power at this many changes to flash from now. The change is lost
  // if `cut_before`, and otherwise done.
  int changes_until_cut = -1;
  bool cut_before = false;
  int changes = 0;
  bool fail_flash = false;

  // --- Boot loader ---
  Bytes slot[2];
  std::string slot_version[2] = {"2.1.0", ""};
  int active = 0;
  bool trial = false;
  bool starts = true;  // Whether new firmware can start at all.
  char next = 'n';
  SpareSlot spare_state = SpareSlot::kEmpty;
  StartReason reason = StartReason::kPowerOn;
  std::map<Key, Bytes> settings;

  void Boot(StartReason why) {
    reason = why;
    if (next != 'n') {
      active = 1 - active;
      trial = next == 't';
      spare_state = SpareSlot::kReady;
      if (trial && !starts) {
        active = 1 - active;
        trial = false;
        spare_state = SpareSlot::kRejected;
      }
    } else if (trial) {
      active = 1 - active;
      trial = false;
      spare_state = SpareSlot::kRejected;
    }
    next = 'n';
    uptime = 1000;
    facts.firmware_version = slot_version[active];
    if (why == StartReason::kPowerOn) {
      std::fill(std::begin(retained_), std::end(retained_), std::byte{0x5A});
    }
  }

  const Identity& identity() override { return facts; }
  uint64_t UptimeMs() override { return uptime; }
  uint64_t UnixTimeMs() override { return unix_time == 0 ? 0 : unix_time + uptime; }
  uint32_t Random() override { return random_ = random_ * 1103515245 + 12345; }
  void SleepMs(uint32_t ms) override { uptime += ms; }
  pw::Status StartThread(void (*)(void*), void*) override { return pw::Status::Unimplemented(); }
  void Lock() override {
    if (locked) std::abort();  // Would hang on a real device.
    locked = true;
  }
  void Unlock() override { locked = false; }
  bool locked = false;
  [[noreturn]] void Restart(bool crashed) override { throw Restarted{crashed}; }
  StartReason start_reason() override { return reason; }
  pw::ByteSpan RetainedMemory() override { return retained_; }
  size_t Backtrace(pw::span<uint64_t> out) override {
    out[0] = 0x4000, out[1] = 0x5000;
    return 2;
  }
  pw::Result<Connection*> Connect(ConnectionKind, std::string_view, uint16_t) override {
    server.Open();
    return static_cast<Connection*>(&server);
  }
  pw::StatusWithSize Load(Key key, pw::ByteSpan out) override {
    if (!settings.contains(key)) return pw::StatusWithSize::NotFound();
    const Bytes& value = settings[key];
    const size_t size = std::min(value.size(), out.size());
    std::copy_n(value.begin(), size, out.begin());
    return pw::StatusWithSize(size);
  }
  pw::Status Save(Key key, pw::ConstByteSpan value) override {
    return Change([&] { settings[key] = Bytes(value.begin(), value.end()); });
  }
  pw::Status Erase(Key key) override {
    return Change([&] { settings.erase(key); });
  }
  uint32_t SpareCapacity() override { return 1 << 20; }
  pw::Status ClearSpare() override {
    return Change([&] {
      spare_state = SpareSlot::kEmpty;
      SpareBytes().clear();
      slot_version[1 - active].clear();
    });
  }
  pw::Status WriteSpare(uint32_t offset, pw::ConstByteSpan data) override {
    if (fail_flash) return pw::Status::Internal();
    return Change(
        [&] {
          Bytes& bytes = SpareBytes();
          bytes.resize(std::max(bytes.size(), offset + data.size()));
          std::copy(data.begin(), data.end(), bytes.begin() + offset);
        },
        // A write cut short leaves the block half written.
        [&] {
          Bytes& bytes = SpareBytes();
          bytes.resize(std::max(bytes.size(), offset + data.size()), std::byte{0xFF});
          std::copy_n(data.begin(), data.size() / 2, bytes.begin() + offset);
        });
  }
  pw::Status ReadSpare(uint32_t offset, pw::ByteSpan out) override {
    const Bytes& bytes = SpareBytes();
    if (offset + out.size() > bytes.size()) return pw::Status::OutOfRange();
    std::copy_n(bytes.begin() + offset, out.size(), out.begin());
    return pw::OkStatus();
  }
  SpareSlot spare() override { return spare_state; }
  std::string_view SpareVersion() override { return slot_version[1 - active]; }
  pw::Status TrySpare(uint32_t size) override {
    return Change([&] {
      SpareBytes().resize(size);
      const char* text = reinterpret_cast<const char*>(SpareBytes().data());
      slot_version[1 - active] = std::string(text, strnlen(text, 16));  // See Image().
      next = 't';
      spare_state = SpareSlot::kReady;
    });
  }
  pw::Status UseSpare() override {
    return Change([&] { next = 'u'; });
  }
  bool OnTrial() override { return trial; }
  pw::Status ConfirmRunning() override {
    return Change([&] { trial = false; });
  }
  void HashStart() override { hashed_.clear(); }
  void HashUpdate(pw::ConstByteSpan data) override {
    hashed_.insert(hashed_.end(), data.begin(), data.end());
  }
  void HashFinish(pw::span<std::byte, 32> out) override {
    const Bytes digest = Sha256(hashed_);
    std::copy(digest.begin(), digest.end(), out.begin());
  }
  bool Verify(pw::span<const std::byte, 65> key, pw::span<const std::byte, 32> sha256,
              pw::span<const std::byte, 64> signature) override {
    for (size_t i = 0; i < 64; ++i) {
      if (signature[i] != (i < 32 ? sha256[i] ^ key[1] : key[1])) return false;
    }
    return true;
  }

 private:
  Bytes& SpareBytes() { return slot[1 - active]; }
  template <typename Do, typename Half>
  pw::Status Change(Do&& change, Half&& half) {
    ++changes;
    if (changes_until_cut > 0 && --changes_until_cut == 0) {
      changes_until_cut = -1;
      cut_before ? half() : change();
      throw PowerCut{};
    }
    change();
    return pw::OkStatus();
  }
  template <typename Do>
  pw::Status Change(Do&& change) {
    return Change(change, [] {});
  }

  alignas(8) std::byte retained_[kRetainedBytes];
  Bytes hashed_;
  uint32_t random_ = 1;
};

}  // namespace fwlaunch
