#include "updater.h"

#include <algorithm>
#include <cstring>

#define PW_LOG_MODULE_NAME "FWLAUNCH"
#include "pw_log/log.h"

namespace fwlaunch {
namespace {

constexpr uint32_t kSaveEveryBytes = 16 * kFlashBlockBytes;
constexpr uint32_t kMaxTrouble = 8;
constexpr uint32_t kMaxStartAttempts = 2;
constexpr uint32_t kCheckAgainMs = 60'000;
constexpr uint32_t kDeliveryWaitMs = 5'000;

// Remembers a release that must not be tried again.
struct FailedRelease {
  char release_id[kMaxIdBytes + 1];
  uint8_t state;
  uint8_t failure;
};

template <size_t kSize>
void Copy(char (&out)[kSize], std::string_view text) {
  const size_t size = std::min(text.size(), kSize - 1);
  std::memcpy(out, text.data(), size);
  std::memset(out + size, 0, kSize - size);
}

template <typename T>
pw::ByteSpan Raw(T& value) {
  return pw::as_writable_bytes(pw::span<T, 1>(&value, 1));
}

// Loads a fixed-size value. False if missing or saved in another shape.
template <typename T>
bool LoadValue(Port& port, Key key, T& out) {
  T loaded;
  const pw::StatusWithSize result = port.Load(key, Raw(loaded));
  if (!result.ok() || result.size() != sizeof(T)) return false;
  out = loaded;
  return true;
}

bool Final(UpdateState state) {
  return state == UpdateState::kConfirmed || state == UpdateState::kFailed ||
         state == UpdateState::kRolledBack;
}

}  // namespace

DeviceFacts Updater::Facts() {
  const Identity& identity = port_.identity();
  return {product_id_, identity.hardware, VersionNumber(identity.firmware_version).value_or(0),
          minimum_version_};
}

// --- Saved state ---------------------------------------------------------------

bool Updater::LoadManifest() {
  const pw::StatusWithSize result = port_.Load(Key::kManifest, stored_);
  stored_size_ = result.ok() ? result.size() : 0;
  if (stored_size_ <= 64) return false;
  return ParseManifest(pw::ConstByteSpan(stored_).subspan(64, stored_size_ - 64),
                       port_.identity().revision, manifest_);
}

bool Updater::SaveManifest(pw::ConstByteSpan manifest, pw::ConstByteSpan signature) {
  std::memcpy(stored_.data(), signature.data(), 64);
  std::memcpy(stored_.data() + 64, manifest.data(), manifest.size());
  stored_size_ = 64 + manifest.size();
  // Point manifest_ at our own copy.
  ParseManifest(pw::ConstByteSpan(stored_).subspan(64, manifest.size()), port_.identity().revision,
                manifest_);
  return port_.Save(Key::kManifest, pw::ConstByteSpan(stored_).first(stored_size_)).ok();
}

void Updater::SaveProgress(Stage stage) {
  stage_ = progress_.stage = stage;
  if (pw::Status status = port_.Save(Key::kProgress, Raw(progress_)); !status.ok()) {
    PW_LOG_ERROR("Could not save update progress: %d", static_cast<int>(status.code()));
  }
}

// Progress goes first, because it is what gives the manifest meaning.
void Updater::Forget() {
  download_.Close();
  port_.Erase(Key::kProgress).IgnoreError();
  port_.Erase(Key::kManifest).IgnoreError();
  stage_ = Stage::kIdle;
  progress_ = {};
  manifest_ = {};
  stored_size_ = block_size_ = 0;
  started_writing_ = fresh_ = false;
  trouble_ = 0;
  next_step_ms_ = 0;
}

void Updater::Report(std::string_view release_id, UpdateState state, UpdateFailure failure) {
  Status status;
  Copy(status.release_id, release_id);
  status.state = state;
  status.failure = failure;
  // Being offered the same release after every connection must not add up.
  if (status_count_ > 0) {
    const Status& last = statuses_[status_count_ - 1];
    if (last.state == state && last.failure == failure &&
        std::strcmp(last.release_id, status.release_id) == 0) {
      return;
    }
  }
  if (status_count_ == statuses_.size()) {
    // The first may be on its way right now, so drop the second.
    std::copy(statuses_.begin() + 2, statuses_.end(), statuses_.begin() + 1);
    --status_count_;
  }
  statuses_[status_count_++] = status;
  // How an update ended matters most, so it survives a power cut.
  if (Final(state)) port_.Save(Key::kStatus, Raw(status)).IgnoreError();
}

void Updater::StatusDelivered() {
  if (status_count_ == 0) return;
  if (Final(statuses_[0].state)) port_.Erase(Key::kStatus).IgnoreError();
  std::copy(statuses_.begin() + 1, statuses_.begin() + status_count_, statuses_.begin());
  --status_count_;
}

void Updater::RememberFailure(UpdateState state, UpdateFailure failure) {
  FailedRelease failed{};
  Copy(failed.release_id, manifest_.release_id);
  failed.state = static_cast<uint8_t>(state);
  failed.failure = static_cast<uint8_t>(failure);
  port_.Save(Key::kFailedRelease, Raw(failed)).IgnoreError();
}

void Updater::Fail(UpdateFailure failure, bool remember) {
  PW_LOG_ERROR("Update failed: %u", static_cast<unsigned>(failure));
  if (remember) RememberFailure(UpdateState::kFailed, failure);
  Report(manifest_.release_id, UpdateState::kFailed, failure);
  Forget();
}

// --- Starting up ---------------------------------------------------------------

void Updater::Boot() {
  boot_ms_ = port_.UptimeMs();
  LoadValue(port_, Key::kMinimumVersion, minimum_version_);
  if (Status status; LoadValue(port_, Key::kStatus, status)) {
    status.release_id[kMaxIdBytes] = '\0';
    statuses_[status_count_++] = status;
  }

  if (SwitchRecord record; LoadValue(port_, Key::kSwitchBack, record)) {
    record.release_id[kMaxIdBytes] = record.to_version[kMaxVersionBytes] = '\0';
    if (port_.identity().firmware_version == std::string_view(record.to_version)) {
      Report(record.release_id, UpdateState::kRolledBack);
    } else {
      Report(record.release_id, UpdateState::kFailed, UpdateFailure::kFlash);
    }
    port_.Erase(Key::kSwitchBack).IgnoreError();
  }

  Progress saved;
  if (!LoadValue(port_, Key::kProgress, saved) || saved.stage == Stage::kIdle || !LoadManifest()) {
    Forget();
    if (port_.OnTrial()) stage_ = Stage::kTrial;  // Installed some other way.
    return;
  }
  progress_ = saved;
  started_writing_ = saved.written > 0;

  if (saved.stage != Stage::kStarting) {
    // Continue the download. Ask first, since the release may be gone by now.
    stage_ = Stage::kDownloading;
    wants_check_ = true;
    return;
  }
  if (port_.identity().firmware_version == manifest_.version) {
    if (port_.OnTrial()) {
      stage_ = Stage::kTrial;
    } else {
      FinishConfirmed();  // The power went out just after confirming.
    }
  } else if (port_.spare() == SpareSlot::kRejected) {
    PW_LOG_ERROR("The new firmware did not start properly. Running the previous one");
    RememberFailure(UpdateState::kRolledBack, UpdateFailure::kSelfTest);
    Report(manifest_.release_id, UpdateState::kRolledBack, UpdateFailure::kSelfTest);
    Forget();
  } else if (saved.attempts >= kMaxStartAttempts) {
    Fail(UpdateFailure::kFlash, true);
  } else {
    // The power went out before the restart. Check everything again.
    stage_ = Stage::kDownloading;
    wants_check_ = true;
  }
}

void Updater::FinishConfirmed() {
  if (manifest_.minimum_version_number > minimum_version_) {
    minimum_version_ = manifest_.minimum_version_number;
    port_.Save(Key::kMinimumVersion, Raw(minimum_version_)).IgnoreError();
  }
  Copy(confirmed_, manifest_.release_id);
  Report(manifest_.release_id, UpdateState::kConfirmed);
  Forget();
}

void Updater::TrialStep() {
  if (port_.UptimeMs() - boot_ms_ < options_.trial_ms) return;
  const bool known = !manifest_.release_id.empty();
  if (options_.self_test == nullptr || options_.self_test().ok()) {
    if (!port_.ConfirmRunning().ok()) {
      // Try again soon. Until it works, a restart returns to the old firmware.
      boot_ms_ = port_.UptimeMs();
      return;
    }
    PW_LOG_INFO("New firmware confirmed");
    stage_ = Stage::kIdle;
    if (known) FinishConfirmed();
    wants_check_ = true;
    return;
  }
  PW_LOG_ERROR("Self-test failed. Returning to the previous firmware");
  if (known) {
    RememberFailure(UpdateState::kRolledBack, UpdateFailure::kSelfTest);
    Report(manifest_.release_id, UpdateState::kRolledBack, UpdateFailure::kSelfTest);
    Forget();
  }
  // Restarting without confirming makes the boot loader go back.
  port_.Restart(false);
}

// --- Messages from the platform ------------------------------------------------

std::string_view Updater::check_release_id() const { return manifest_.release_id; }

void Updater::OnConnected() {
  wants_check_ = stage_ != Stage::kTrial && stage_ != Stage::kRestarting;
  if (trouble_ == 0) next_step_ms_ = 0;
}

void Updater::OnManifest(pw::ConstByteSpan bytes, pw::ConstByteSpan signature) {
  if (stage_ == Stage::kTrial || stage_ == Stage::kRestarting || switching_) return;
  Manifest offered;
  if (bytes.size() > kMaxManifestBytes ||
      !ParseManifest(bytes, port_.identity().revision, offered)) {
    Report({}, UpdateState::kFailed, UpdateFailure::kManifestSignature);
    return;
  }
  if (port_.UnixTimeMs() == 0) {
    waiting_for_clock_ = true;  // We cannot tell whether it has expired.
    return;
  }
  const UpdateFailure failure = CheckManifest(port_, Facts(), bytes, signature, offered);
  if (failure != UpdateFailure::kNone) {
    PW_LOG_WARN("Refused an update: %u", static_cast<unsigned>(failure));
    Report(offered.release_id, UpdateState::kFailed, failure);
    return;
  }
  if (offered.version == port_.identity().firmware_version) {
    // Say so once, in case the platform never heard.
    if (offered.release_id != std::string_view(confirmed_)) {
      Copy(confirmed_, offered.release_id);
      Report(offered.release_id, UpdateState::kConfirmed);
    }
    if (stage_ != Stage::kIdle) Forget();
    return;
  }
  if (FailedRelease failed; LoadValue(port_, Key::kFailedRelease, failed)) {
    failed.release_id[kMaxIdBytes] = '\0';
    if (offered.release_id == std::string_view(failed.release_id)) {
      Report(offered.release_id, static_cast<UpdateState>(failed.state),
             static_cast<UpdateFailure>(failed.failure));
      return;
    }
  }

  // A new link or expiry for the firmware we are already fetching.
  const bool same = stage_ != Stage::kIdle && manifest_.size == offered.size &&
                    std::equal(manifest_.sha256.begin(), manifest_.sha256.end(),
                               offered.sha256.begin(), offered.sha256.end());
  if (same) {
    const bool renamed = manifest_.release_id != offered.release_id;
    SaveManifest(bytes, signature);
    if (renamed) Report(manifest_.release_id, UpdateState::kDownloading);
    fresh_ = stage_ == Stage::kChecking;
    if (trouble_ == 0) next_step_ms_ = 0;  // Otherwise, a server with a problem gets a rest.
    return;
  }
  Forget();
  if (!SaveManifest(bytes, signature)) {
    Fail(UpdateFailure::kFlash, false);
    return;
  }
  SaveProgress(Stage::kDownloading);
  Report(manifest_.release_id, UpdateState::kDownloading);
}

void Updater::OnCancel(std::string_view release_id) {
  if (stage_ != Stage::kDownloading && stage_ != Stage::kChecking) return;
  if (!release_id.empty() && release_id != manifest_.release_id) return;
  PW_LOG_INFO("Update cancelled");
  const bool wrote = started_writing_;
  Forget();
  if (wrote) port_.ClearSpare().IgnoreError();
}

void Updater::OnSwitchBack(std::string_view release_id, std::string_view to_version) {
  if (stage_ == Stage::kTrial || stage_ == Stage::kRestarting || switching_) return;
  if (to_version == port_.identity().firmware_version) {
    Report(release_id, UpdateState::kRolledBack);  // Already there.
    return;
  }
  if (release_id.size() > kMaxIdBytes || port_.spare() != SpareSlot::kReady ||
      stage_ != Stage::kIdle || port_.SpareVersion() != to_version) {
    Report(release_id, UpdateState::kFailed, UpdateFailure::kNoPrevious);
    return;
  }
  if (VersionNumber(to_version).value_or(0) < minimum_version_) {
    Report(release_id, UpdateState::kFailed, UpdateFailure::kOldVersion);
    return;
  }
  Copy(switch_.release_id, release_id);
  Copy(switch_.to_version, to_version);
  switching_ = true;
}

// --- Steady work ---------------------------------------------------------------

bool Updater::wants_network() const {
  switch (stage_) {
    case Stage::kIdle: return waiting_for_clock_ || (switching_ && Ready());
    // While the brand puts the update off, the battery matters more. It continues next time.
    case Stage::kDownloading:
    case Stage::kChecking: return Ready();
    // The platform hears soon how it went.
    case Stage::kStarting:
    case Stage::kRestarting:
    case Stage::kTrial: return true;
  }
  return false;
}

void Updater::Tick(bool online, bool telemetry) {
  const uint64_t now = port_.UptimeMs();
  if (waiting_for_clock_ && port_.UnixTimeMs() != 0) {
    waiting_for_clock_ = false;
    wants_check_ = true;
  }
  if (switching_) {
    if (!Ready()) return;
    if (!port_.Save(Key::kSwitchBack, Raw(switch_)).ok() || !port_.UseSpare().ok()) {
      switching_ = false;
      port_.Erase(Key::kSwitchBack).IgnoreError();
      Report(switch_.release_id, UpdateState::kFailed, UpdateFailure::kFlash);
      return;
    }
    port_.Restart(false);
  }
  switch (stage_) {
    case Stage::kIdle:
    case Stage::kStarting:
      return;
    case Stage::kTrial:
      TrialStep();
      return;
    case Stage::kDownloading:
      if (download_.open() || (progress_.written == manifest_.size && now >= next_step_ms_)) {
        DownloadStep();
      }
      return;
    case Stage::kChecking:
      if (fresh_) {
        if (Ready()) InstallNow();
      } else if (online && now >= next_step_ms_) {
        wants_check_ = true;
        next_step_ms_ = now + kCheckAgainMs;
      }
      return;
    case Stage::kRestarting:
      if ((status_count_ == 0 && !telemetry) || !online || now >= next_step_ms_) port_.Restart(false);
      return;
  }
}

void Updater::DownloadTrouble(pw::Status status) {
  download_.Close();
  block_size_ = 0;
  PW_LOG_WARN("Download interrupted at %u: %d", static_cast<unsigned>(progress_.written),
              static_cast<int>(status.code()));
  if (++trouble_ > kMaxTrouble || status.IsInvalidArgument()) {
    Fail(UpdateFailure::kDownload, false);
    return;
  }
  // The link has probably expired. Ask for a new one.
  if (status.IsPermissionDenied()) wants_check_ = true;
  next_step_ms_ = port_.UptimeMs() + (500u << std::min<uint32_t>(trouble_, 7));
}

bool Updater::wants_download() const {
  return stage_ == Stage::kDownloading && !download_.open() && !wants_check_ &&
         status_count_ == 0 && progress_.written < manifest_.size &&
         port_.UptimeMs() >= next_step_ms_ && Ready();
}

void Updater::StartDownload() {
  if (!started_writing_) {
    if (!port_.ClearSpare().ok()) {
      Fail(UpdateFailure::kFlash, false);
      return;
    }
    started_writing_ = true;
  }
  block_size_ = 0;
  if (pw::Status status = download_.Open(manifest_.url, progress_.written, manifest_.size);
      !status.ok()) {
    DownloadTrouble(status);
  }
}

void Updater::DownloadStep() {
  if (progress_.written < manifest_.size) {
    const size_t wanted = std::min<size_t>(kFlashBlockBytes, manifest_.size - progress_.written);
    const pw::StatusWithSize result =
        download_.Read(block_.first(wanted).subspan(block_size_), 100);
    if (!result.ok()) {
      DownloadTrouble(result.status());
      return;
    }
    block_size_ += result.size();
    if (block_size_ < wanted) return;
    if (!port_.WriteSpare(progress_.written, pw::ConstByteSpan(block_).first(wanted)).ok()) {
      Fail(UpdateFailure::kFlash, false);
      return;
    }
    progress_.written += static_cast<uint32_t>(wanted);
    block_size_ = 0;
    trouble_ = 0;
    if (progress_.written < manifest_.size) {
      if (progress_.written % kSaveEveryBytes == 0) SaveProgress(Stage::kDownloading);
      return;
    }
    SaveProgress(Stage::kDownloading);
  }

  download_.Close();
  if (!HashMatches()) {
    // A power cut can leave a damaged block, so start over once.
    if (progress_.hash_failures++ > 0) {
      Fail(UpdateFailure::kHash, true);
      return;
    }
    PW_LOG_WARN("Downloaded firmware is damaged. Starting over");
    progress_.written = 0;
    started_writing_ = false;
    SaveProgress(Stage::kDownloading);
    return;
  }
  // The release may have been stopped while we downloaded, so ask once more.
  SaveProgress(Stage::kChecking);
  fresh_ = false;
  next_step_ms_ = 0;
}

bool Updater::HashMatches() {
  port_.HashStart();
  for (uint32_t offset = 0; offset < manifest_.size;) {
    const size_t size = std::min<size_t>(block_.size(), manifest_.size - offset);
    if (!port_.ReadSpare(offset, block_.first(size)).ok()) return false;
    port_.HashUpdate(pw::ConstByteSpan(block_).first(size));
    offset += static_cast<uint32_t>(size);
  }
  std::byte digest[32];
  port_.HashFinish(digest);
  return std::equal(std::begin(digest), std::end(digest), manifest_.sha256.begin(),
                    manifest_.sha256.end());
}

void Updater::InstallNow() {
  // Time has passed since the manifest arrived, and flash can go wrong.
  const UpdateFailure failure =
      CheckManifest(port_, Facts(), pw::ConstByteSpan(stored_).subspan(64, stored_size_ - 64),
                    pw::ConstByteSpan(stored_).first(64), manifest_);
  if (failure == UpdateFailure::kExpired) {
    fresh_ = false;
    next_step_ms_ = 0;
    return;
  }
  if (failure != UpdateFailure::kNone) {
    Fail(failure, false);
    return;
  }
  if (!HashMatches()) {
    Fail(UpdateFailure::kHash, false);
    return;
  }
  ++progress_.attempts;
  SaveProgress(Stage::kStarting);
  if (!port_.TrySpare(manifest_.size).ok()) {
    Fail(UpdateFailure::kFlash, true);
    return;
  }
  PW_LOG_INFO("Restarting into the new firmware");
  Report(manifest_.release_id, UpdateState::kInstalled);
  stage_ = Stage::kRestarting;
  next_step_ms_ = port_.UptimeMs() + kDeliveryWaitMs;
}

}  // namespace fwlaunch
