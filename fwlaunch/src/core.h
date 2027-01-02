#pragma once

#include <array>
#include <atomic>
#include <cstdint>

#include "fwlaunch/client.h"
#include "fwlaunch/crash.h"
#include "fwlaunch/events.h"
#include "fwlaunch/port.h"
#include "pw_rpc/server.h"
#include "record_queue.h"
#include "updater.h"

namespace fwlaunch {

inline constexpr size_t kMaxMessageBytes = 4096;
inline constexpr size_t kMaxFlags = 64;

// Everything except the network session: takes messages from the platform and
// produces messages for it. Tests drive it directly.
class Core {
 public:
  Core(Port& port, const Product& product);

  // --- Brand's code, from any thread ---
  int64_t ReadFlag(uint32_t index, int64_t default_value, bool used);
  void LogEvent(uint32_t id, pw::ConstByteSpan payload);
  void Log(uint32_t metadata, pw::ConstByteSpan tokenized);
  void RegisterService(pw::rpc::Service& service);
  void RecordCrash(uint32_t reason, pw::span<const uint64_t> frames);
  void SetCheckIn(uint32_t interval_ms) { check_in_ms_ = interval_ms; }
  void AskForCheckIn() { check_in_asked_ = true; }

  // --- The SDK's thread ---
  // Loads saved settings and finishes any update. Call once, before the rest.
  void Start(const Options& options);
  void Tick(bool online);
  // Whether a download is running. Until it ends, only call Tick().
  bool busy() const { return updater_.busy(); }
  // Whether to hang up now and call StartDownload(). Small chips have no memory for two TLS
  // connections, so the platform has to wait. Before installing, the device asks it once more.
  bool WantsDownload() const;
  void StartDownload() { updater_.StartDownload(); }

  void OnConnected();
  void HandleMessage(pw::ConstByteSpan message);
  // Encodes the next message to send, or returns an empty span. Call Delivered()
  // or NotDelivered() before asking for another.
  pw::ConstByteSpan NextMessage();
  void Delivered();
  void NotDelivered();

  uint32_t check_in_ms() const { return check_in_ms_; }
  bool TakeCheckInRequest() {
    // Two steps, because small chips have no instruction for both. A request in between is for
    // the check-in that starts now.
    if (!check_in_asked_) return false;
    check_in_asked_ = false;
    return true;
  }
  // Whether nothing waits on either side, so a check-in can end.
  bool Finished();

  Port& port() { return port_; }
  const Product& product() const { return product_; }
  const Options& options() const { return options_; }
  std::string_view product_id() const;

 private:
  class Guard {
   public:
    explicit Guard(Port& port) : port_(port) { port_.Lock(); }
    ~Guard() { port_.Unlock(); }

   private:
    Port& port_;
  };

  // Lives in memory that survives a crash.
  struct Retained {
    static constexpr uint32_t kMagic = 0x46574831;
    uint32_t magic;
    uint32_t reason;  // 0 means no crash was recorded.
    uint32_t frame_count;
    uint32_t reserved;
    uint64_t uptime_ms;
    uint64_t frames[crash::kMaxFrames];
    char firmware_version[kMaxVersionBytes + 1];
    RecordQueue::State log_state;
  };
  static constexpr size_t kLogOffset = (sizeof(Retained) + 7) & ~size_t{7};
  static constexpr size_t kLogBytes = kRetainedBytes - kLogOffset;

  struct FlagState {
    int64_t value;
    uint64_t assignment_id;
    // The assignment already reported as used since this start.
    uint64_t exposed_id;
  };
  struct SavedFlag {
    uint32_t number;
    uint32_t reserved;
    int64_t value;
    uint64_t assignment_id;
  };
  struct Exposure {
    uint64_t assignment_id;
    uint64_t uptime_ms;
  };
  struct Result {
    char id[kMaxIdBytes + 1];
    bool expired;
    uint16_t packet_size;
    std::array<std::byte, 320> packet;
  };
  struct EventHeader {
    uint32_t id;
    uint32_t reserved;
    uint64_t uptime_ms;
  };
  struct LogHeader {
    uint32_t level;
    uint32_t module;
    uint64_t uptime_ms;
  };

  // Catches the answer to a command.
  class ResultOutput : public pw::rpc::ChannelOutput {
   public:
    explicit ResultOutput(Core& core) : ChannelOutput("fwlaunch"), core_(core) {}
    size_t MaximumTransmissionUnit() override { return sizeof(Result::packet); }
    pw::Status Send(pw::ConstByteSpan packet) override;

   private:
    Core& core_;
  };

  enum class Sent : uint8_t {
    kNothing,
    kHello,
    kResult,
    kConfigApplied,
    kUpdateStatus,
    kCrash,
    kUpdateCheck,
    kExposures,
    kHealth,
    kEvents,
    kLogs,
  };

  void RecoverCrash();
  // Makes the retained memory usable, unless it already holds valid content.
  void PrepareRetained();
  void LoadConfig();
  bool HasLogsToSend();
  bool TelemetryWaits();  // Events or exposures.
  void HandleConfig(pw::ConstByteSpan message);
  void HandleCommand(pw::ConstByteSpan message);
  void AddLog(const LogHeader& header, pw::ConstByteSpan tokenized);
  uint64_t UnixTimeAt(uint64_t uptime_ms);
  size_t EncodeCrash(uint32_t reason, pw::span<const uint64_t> frames, std::string_view version,
                     uint64_t uptime_ms);

  Port& port_;
  const Product& product_;
  Options options_;
  Retained* retained_;
  RecordQueue logs_;
  Updater updater_;

  // Flags.
  std::array<FlagState, kMaxFlags> flags_;
  uint64_t config_version_ = 0;
  std::array<uint32_t, kMaxFlags> rejected_;
  size_t rejected_count_ = 0;

  // Commands.
  ResultOutput output_;
  std::array<pw::rpc::Channel, 1> channels_;
  pw::rpc::Server server_;
  Result* answering_ = nullptr;
  std::array<Result, 4> results_;
  size_t result_count_ = 0;
  std::array<uint64_t, 16> recent_commands_{};
  size_t next_recent_ = 0;

  // Telemetry.
  RecordQueue::State event_state_;
  std::array<std::byte, 4096> event_storage_;
  RecordQueue events_;
  uint32_t dropped_events_ = 0;
  std::array<Exposure, 16> exposures_;
  size_t exposure_count_ = 0;
  uint64_t logs_until_ms_ = 0;
  uint32_t logs_to_skip_ = 0;  // Records in the ring already uploaded or not wanted.
  uint64_t next_health_ms_ = 0;

  // Check-ins.
  std::atomic<uint32_t> check_in_ms_ = 0;
  std::atomic<bool> check_in_asked_ = false;
  uint32_t told_check_in_ms_ = 0;  // What the last Hello said.
  bool caught_up_ = false;         // The platform has nothing more for us.

  bool started_ = false;
  bool send_hello_ = false;
  bool send_config_applied_ = false;
  bool send_health_ = false;
  bool send_crash_ = false;

  // The message being delivered.
  Sent sent_ = Sent::kNothing;
  uint32_t sent_count_ = 0;     // Events, logs or exposures in it.
  uint32_t sent_evicted_ = 0;   // Of those, how many the ring has pushed out since.
  uint32_t sent_dropped_ = 0;   // Dropped events it reported.
  // Free for other work once the message is handed to the session, which cannot send while a
  // download runs. So it also holds new flags while they are checked, and firmware on its way to
  // flash.
  alignas(8) std::array<std::byte, kMaxMessageBytes> message_;
  static_assert(kMaxMessageBytes >= kFlashBlockBytes);
};

// The one Core in the firmware, created on first use.
Core& GetCore();

}  // namespace fwlaunch
