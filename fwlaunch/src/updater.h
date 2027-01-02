#pragma once

#include <array>
#include <cstdint>

#include "download.h"
#include "fwlaunch/client.h"
#include "fwlaunch/port.h"
#include "manifest.h"

namespace fwlaunch {

// Downloads, checks and installs firmware. Every step is saved, so a power cut
// at any point continues or falls back safely.
class Updater {
 public:
  struct Status {
    char release_id[kMaxIdBytes + 1] = {};
    UpdateState state = UpdateState::kNone;
    UpdateFailure failure = UpdateFailure::kNone;
  };

  // `block` holds kFlashBlockBytes. It is in use during a call, and while busy().
  Updater(Port& port, std::string_view product_id, const Options& options, pw::ByteSpan block)
      : port_(port), product_id_(product_id), options_(options), download_(port), block_(block) {}

  // Works out what happened before this start. Call once.
  void Boot();
  // Does at most a little work. `online` is whether we can reach the platform, and `telemetry`
  // whether some waits to be sent, which a restart would lose.
  void Tick(bool online, bool telemetry);
  // Whether a download is running. Call Tick again straight away.
  bool busy() const { return stage_ == Stage::kDownloading && download_.open(); }
  // Whether only StartDownload() is left to do.
  bool wants_download() const;
  void StartDownload();

  // Whether an update still needs the platform or a server now.
  bool wants_network() const;

  void OnConnected();
  void OnManifest(pw::ConstByteSpan manifest, pw::ConstByteSpan signature);
  void OnCancel(std::string_view release_id);
  void OnSwitchBack(std::string_view release_id, std::string_view to_version);

  // The oldest status not delivered yet, or null.
  const Status* pending_status() const { return status_count_ > 0 ? &statuses_[0] : nullptr; }
  void StatusDelivered();

  // Whether to ask the platform for the current update.
  bool wants_check() const { return wants_check_; }
  std::string_view check_release_id() const;
  void CheckSent() { wants_check_ = false; }

 private:
  // Saved, so only add at the end.
  enum class Stage : uint8_t {
    kIdle = 0,
    kDownloading = 1,
    kChecking = 2,    // Downloaded and correct. Waiting for a fresh manifest.
    kStarting = 3,    // About to restart into the new firmware.
    kRestarting = 4,  // Not saved: waiting to deliver a status first.
    kTrial = 5,       // Not saved: the new firmware is running on trial.
  };
  struct Progress {
    Stage stage = Stage::kIdle;
    uint8_t attempts = 0;  // Times we tried to start this firmware.
    uint8_t hash_failures = 0;
    uint8_t reserved = 0;
    uint32_t written = 0;
  };
  struct SwitchRecord {
    char release_id[kMaxIdBytes + 1];
    char to_version[kMaxVersionBytes + 1];
  };

  bool LoadManifest();
  bool SaveManifest(pw::ConstByteSpan manifest, pw::ConstByteSpan signature);
  void SaveProgress(Stage stage);
  void Forget();
  void Fail(UpdateFailure failure, bool remember);
  void Report(std::string_view release_id, UpdateState state,
              UpdateFailure failure = UpdateFailure::kNone);
  void RememberFailure(UpdateState state, UpdateFailure failure);
  void FinishConfirmed();
  void DownloadStep();
  void DownloadTrouble(pw::Status status);
  bool HashMatches();
  void InstallNow();
  void TrialStep();
  bool Ready() const {
    return options_.ready_for_update == nullptr || options_.ready_for_update();
  }
  DeviceFacts Facts();

  Port& port_;
  const std::string_view product_id_;
  const Options& options_;
  Download download_;

  Stage stage_ = Stage::kIdle;
  Progress progress_;
  bool started_writing_ = false;
  bool fresh_ = false;           // A manifest arrived after the download was checked.
  bool wants_check_ = false;
  bool waiting_for_clock_ = false;
  bool switching_ = false;
  uint64_t boot_ms_ = 0;
  uint64_t next_step_ms_ = 0;
  uint32_t trouble_ = 0;  // Failed attempts since the last progress.
  uint32_t minimum_version_ = 0;

  // The signature, then the manifest.
  std::array<std::byte, 64 + kMaxManifestBytes> stored_;
  size_t stored_size_ = 0;
  Manifest manifest_;
  SwitchRecord switch_{};
  char confirmed_[kMaxIdBytes + 1] = {};  // The last release reported as confirmed.

  const pw::ByteSpan block_;
  size_t block_size_ = 0;

  std::array<Status, 4> statuses_;
  size_t status_count_ = 0;
};

}  // namespace fwlaunch
