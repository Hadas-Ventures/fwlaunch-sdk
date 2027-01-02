#include "core.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "device/v1/device.pwpb.h"
#include "pb_encode.h"
#include "pw_log_tokenized/metadata.h"
#include "pw_protobuf/decoder.h"
#include "pw_tokenizer/tokenize.h"

#define PW_LOG_MODULE_NAME "FWLAUNCH"
#include "pw_log/log.h"

namespace fwlaunch {
namespace {
namespace proto = ::fwlaunch::device::v1::pwpb;

// The platform puts this channel number in every pw_rpc packet.
constexpr uint32_t kRpcChannel = 1;
// Space for the fields around one event or log record in a batch.
constexpr size_t kRecordOverhead = 40;
constexpr size_t kMaxLogBytes = 256;

uint64_t HashId(std::string_view text) {
  uint64_t hash = 14695981039346656037u;
  for (char c : text) hash = (hash ^ static_cast<uint8_t>(c)) * 1099511628211u;
  return hash;
}

std::string_view Text(const char* text) { return text; }

}  // namespace

Core::Core(Port& port, const Product& product)
    : port_(port),
      product_(product),
      retained_(reinterpret_cast<Retained*>(port.RetainedMemory().data())),
      logs_(retained_->log_state, port.RetainedMemory().subspan(kLogOffset, kLogBytes)),
      updater_(port, product_id(), options_, message_),
      output_(*this),
      channels_{pw::rpc::Channel::Create<kRpcChannel>(&output_)},
      server_(channels_),
      events_(event_state_, event_storage_) {
  for (size_t i = 0; i < kMaxFlags; ++i) {
    flags_[i] = {i < product_.flags.size() ? product_.flags[i].default_value : 0, 0, 0};
  }
}

std::string_view Core::product_id() const {
  const std::string_view id = port_.identity().product_id;
  return id.empty() ? product_.product_id : id;
}

// --- Crashes and logs ----------------------------------------------------------

void Core::RecoverCrash() {
  const StartReason reason = port_.start_reason();
  const bool usable =
      reason != StartReason::kPowerOn && retained_->magic == Retained::kMagic && logs_.Valid();
  if (usable && (retained_->reason != 0 || reason != StartReason::kRequested)) {
    uint32_t token = retained_->reason;
    if (token == 0) {
      token = reason == StartReason::kWatchdog ? PW_TOKENIZE_STRING_EXPR("Watchdog timeout")
                                               : PW_TOKENIZE_STRING_EXPR("Crash");
    }
    retained_->firmware_version[kMaxVersionBytes] = '\0';
    std::string_view version = Text(retained_->firmware_version);
    if (version.empty()) version = port_.identity().firmware_version;  // Crashed before Start().
    const size_t frames = std::min<size_t>(retained_->frame_count, crash::kMaxFrames);
    const size_t size = EncodeCrash(token, pw::span(retained_->frames).first(frames),
                                    version, retained_->uptime_ms);
    if (size > 0) port_.Save(Key::kCrash, pw::ConstByteSpan(message_).first(size)).IgnoreError();
  }
  retained_->magic = 0;
  PrepareRetained();
  const std::string_view version = port_.identity().firmware_version;
  std::memcpy(retained_->firmware_version, version.data(),
              std::min(version.size(), kMaxVersionBytes));
}

void Core::PrepareRetained() {
  if (retained_->magic == Retained::kMagic && logs_.Valid()) return;
  std::memset(static_cast<void*>(retained_), 0, sizeof(Retained));
  retained_->magic = Retained::kMagic;
}

size_t Core::EncodeCrash(uint32_t reason, pw::span<const uint64_t> frames, std::string_view version,
                         uint64_t uptime_ms) {
  char id[33];
  for (int i = 0; i < 4; ++i) {
    std::snprintf(id + 8 * i, 9, "%08lx", static_cast<unsigned long>(port_.Random()));
  }
  // Keep the newest logs that fit.
  size_t budget = message_.size() - 512;
  std::byte record[sizeof(LogHeader) + kMaxLogBytes];
  size_t total = 0;
  for (auto cursor = logs_.Begin(); cursor.left > 0;) {
    total += logs_.Next(cursor, record) + kRecordOverhead;
  }
  auto cursor = logs_.Begin();
  while (cursor.left > 0 && total > budget) {
    total -= logs_.Next(cursor, record) + kRecordOverhead;
  }

  proto::DeviceMessage::MemoryEncoder encoder(message_);
  {
    auto crash = encoder.GetCrashEncoder();
    crash.WriteId(id).IgnoreError();
    crash.WriteFirmwareVersion(version).IgnoreError();
    crash.WriteReason(reason).IgnoreError();
    crash.WriteFrames(frames).IgnoreError();
    while (const size_t size = logs_.Next(cursor, record)) {
      LogHeader header;
      if (size < sizeof(header)) continue;
      std::memcpy(&header, record, sizeof(header));
      auto entry = crash.GetLogsEncoder();
      entry.WriteTokenized(pw::ConstByteSpan(record).subspan(sizeof(header), size - sizeof(header)))
          .IgnoreError();
      entry.WriteLevel(header.level).IgnoreError();
      entry.WriteModule(header.module).IgnoreError();
      entry.WriteUptimeMs(header.uptime_ms).IgnoreError();
    }
    crash.WriteUptimeMs(uptime_ms).IgnoreError();
  }
  return encoder.status().ok() ? encoder.size() : 0;
}

void Core::RecordCrash(uint32_t reason, pw::span<const uint64_t> frames) {
  if (!started_) PrepareRetained();
  if (retained_->reason != 0) return;  // Keep the first cause.
  retained_->frame_count = static_cast<uint32_t>(std::min(frames.size(), crash::kMaxFrames));
  std::copy_n(frames.begin(), retained_->frame_count, retained_->frames);
  retained_->uptime_ms = port_.UptimeMs();
  retained_->reason = reason;
}

void Core::AddLog(const LogHeader& header, pw::ConstByteSpan tokenized) {
  auto dropped = static_cast<uint32_t>(
      logs_.Push(pw::as_bytes(pw::span<const LogHeader, 1>(&header, 1)), tokenized));
  retained_->uptime_ms = header.uptime_ms;
  // The oldest records are ones to skip, then ones in the message being sent.
  const uint32_t skipped = std::min(logs_to_skip_, dropped);
  logs_to_skip_ -= skipped;
  dropped -= skipped;
  if (sent_ == Sent::kLogs) sent_evicted_ += std::min(dropped, sent_count_ - sent_evicted_);
}

void Core::Log(uint32_t metadata, pw::ConstByteSpan tokenized) {
  const pw::log_tokenized::Metadata fields(metadata);
  // The platform's highest level is critical.
  const uint32_t level = std::min<uint32_t>(fields.level(), PW_LOG_LEVEL_CRITICAL);
  const LogHeader header{level,
                         static_cast<uint32_t>(fields.module()), port_.UptimeMs()};
  tokenized = tokenized.first(std::min(tokenized.size(), kMaxLogBytes));
  if (fields.level() < PW_LOG_LEVEL_FATAL) {
    // Until Start() collects the last crash, new logs would overwrite its logs.
    if (!started_) return;
    Guard guard(port_);
    AddLog(header, tokenized);
    return;
  }

  // PW_CHECK and PW_CRASH log at this level and must not return. Skip the lock,
  // since the thread that crashed may hold it.
  if (!started_) PrepareRetained();
  AddLog(header, tokenized);
  uint32_t token = 0;
  std::memcpy(&token, tokenized.data(), std::min(tokenized.size(), sizeof(token)));
  uint64_t frames[crash::kMaxFrames];
  RecordCrash(token, pw::span<const uint64_t>(frames, port_.Backtrace(frames)));
  port_.Restart(true);
}

// --- Flags ---------------------------------------------------------------------

int64_t Core::ReadFlag(uint32_t index, int64_t default_value, bool used) {
  if (index >= product_.flags.size() || index >= kMaxFlags) return default_value;
  Guard guard(port_);
  FlagState& flag = flags_[index];
  if (used && flag.assignment_id != 0 && flag.exposed_id != flag.assignment_id &&
      exposure_count_ < exposures_.size()) {
    exposures_[exposure_count_++] = {flag.assignment_id, port_.UptimeMs()};
    flag.exposed_id = flag.assignment_id;
  }
  return flag.value;
}

// Saved as the version, then one SavedFlag for each flag.
void Core::LoadConfig() {
  const pw::StatusWithSize loaded = port_.Load(Key::kConfig, message_);
  if (!loaded.ok() || loaded.size() < sizeof(uint64_t)) return;
  std::memcpy(&config_version_, message_.data(), sizeof(uint64_t));
  for (size_t at = sizeof(uint64_t); at + sizeof(SavedFlag) <= loaded.size();
       at += sizeof(SavedFlag)) {
    SavedFlag saved;
    std::memcpy(&saved, &message_[at], sizeof(saved));
    for (size_t i = 0; i < product_.flags.size() && i < kMaxFlags; ++i) {
      const flags::Definition& definition = product_.flags[i];
      // New firmware may allow a different range.
      if (definition.number == saved.number && definition.Allows(saved.value)) {
        Guard guard(port_);
        flags_[i].value = saved.value;
        flags_[i].assignment_id = saved.assignment_id;
      }
    }
  }
}

void Core::HandleConfig(pw::ConstByteSpan message) {
  const size_t count = std::min(product_.flags.size(), kMaxFlags);
  uint64_t version = 0;
  size_t rejected_count = 0;
  // The buffer for messages to send is free to use: nothing is being encoded. The first half is
  // for the settings to save.
  constexpr size_t kHalf = kMaxMessageBytes / 2;
  static_assert(sizeof(uint64_t) + kMaxFlags * sizeof(SavedFlag) <= kHalf);
  static_assert(kMaxFlags * sizeof(FlagState) <= kHalf);
  auto* next = reinterpret_cast<FlagState*>(&message_[kHalf]);
  // A flag the platform leaves out goes back to the value in the firmware.
  for (size_t i = 0; i < count; ++i) next[i] = {product_.flags[i].default_value, 0, 0};

  pw::protobuf::Decoder decoder(message);
  pw::Status status;
  while ((status = decoder.Next()).ok()) {
    if (decoder.FieldNumber() == static_cast<uint32_t>(proto::Config::Fields::kVersion)) {
      if (!decoder.ReadUint64(&version).ok()) return;
    } else if (decoder.FieldNumber() == static_cast<uint32_t>(proto::Config::Fields::kFlags)) {
      pw::ConstByteSpan bytes;
      if (!decoder.ReadBytes(&bytes).ok()) return;
      uint32_t number = 0;
      int64_t whole = 0;
      float decimal = 0;
      uint64_t assignment_id = 0;
      pw::protobuf::Decoder flag(bytes);
      pw::Status flag_status;
      while ((flag_status = flag.Next()).ok()) {
        using Fields = proto::FlagValue::Fields;
        switch (static_cast<Fields>(flag.FieldNumber())) {
          case Fields::kNumber: flag_status = flag.ReadUint32(&number); break;
          case Fields::kValue: flag_status = flag.ReadInt64(&whole); break;
          case Fields::kAssignmentId: flag_status = flag.ReadUint64(&assignment_id); break;
          case Fields::kDecimalValue: flag_status = flag.ReadFloat(&decimal); break;
        }
        if (!flag_status.ok()) return;
      }
      if (!flag_status.IsOutOfRange()) return;
      for (size_t i = 0; i < count; ++i) {
        const flags::Definition& definition = product_.flags[i];
        if (definition.number != number) continue;
        const int64_t value =
            definition.type == flags::Type::kFloat ? flags::FromFloat(decimal) : whole;
        if (!definition.Allows(value)) {
          next[i] = flags_[i];  // Keep the last good value.
          if (rejected_count < rejected_.size()) rejected_[rejected_count++] = number;
        } else {
          next[i].value = value;
          next[i].assignment_id = assignment_id;
        }
      }
    }
  }
  if (!status.IsOutOfRange()) return;  // Damaged: ignore all of it.

  bool changed = version != config_version_;
  size_t size = sizeof(uint64_t);
  std::memcpy(message_.data(), &version, sizeof(version));
  {
    Guard guard(port_);
    for (size_t i = 0; i < count; ++i) {
      changed |= flags_[i].value != next[i].value ||
                 flags_[i].assignment_id != next[i].assignment_id;
      flags_[i].value = next[i].value;
      flags_[i].assignment_id = next[i].assignment_id;
      const SavedFlag flag{product_.flags[i].number, 0, next[i].value, next[i].assignment_id};
      std::memcpy(&message_[size], &flag, sizeof(flag));
      size += sizeof(flag);
    }
  }
  config_version_ = version;
  rejected_count_ = rejected_count;
  send_config_applied_ = true;
  if (changed) port_.Save(Key::kConfig, pw::ConstByteSpan(message_).first(size)).IgnoreError();
}

// --- Commands ------------------------------------------------------------------

void Core::RegisterService(pw::rpc::Service& service) { server_.RegisterService(service); }

pw::Status Core::ResultOutput::Send(pw::ConstByteSpan packet) {
  Result* result = core_.answering_;
  if (result == nullptr || packet.size() > result->packet.size()) {
    return pw::Status::FailedPrecondition();
  }
  std::copy(packet.begin(), packet.end(), result->packet.begin());
  result->packet_size = static_cast<uint16_t>(packet.size());
  return pw::OkStatus();
}

void Core::HandleCommand(pw::ConstByteSpan message) {
  std::string_view id;
  uint64_t expires_at_ms = 0;
  pw::ConstByteSpan packet;
  pw::protobuf::Decoder decoder(message);
  pw::Status status;
  while ((status = decoder.Next()).ok()) {
    using Fields = proto::Command::Fields;
    switch (static_cast<Fields>(decoder.FieldNumber())) {
      case Fields::kId: status = decoder.ReadString(&id); break;
      case Fields::kExpiresAtMs: status = decoder.ReadUint64(&expires_at_ms); break;
      case Fields::kRpcPacket: status = decoder.ReadBytes(&packet); break;
    }
    if (!status.ok()) return;
  }
  if (!status.IsOutOfRange() || id.empty() || id.size() > kMaxIdBytes) return;

  // MQTT may deliver a command twice. Never act on it twice.
  const uint64_t hash = HashId(id);
  if (std::find(recent_commands_.begin(), recent_commands_.end(), hash) != recent_commands_.end()) {
    return;
  }
  recent_commands_[next_recent_++ % recent_commands_.size()] = hash;

  if (result_count_ == results_.size()) {
    // Only possible if the platform sends faster than it takes answers.
    if (sent_ == Sent::kResult) sent_ = Sent::kNothing;
    std::copy(results_.begin() + 1, results_.end(), results_.begin());
    --result_count_;
  }
  Result& result = results_[result_count_++];
  std::memcpy(result.id, id.data(), id.size());
  result.id[id.size()] = '\0';
  result.packet_size = 0;
  // Without a clock we cannot tell, so do not act on it.
  const uint64_t now = port_.UnixTimeMs();
  result.expired = now == 0 || now >= expires_at_ms;
  if (result.expired) return;
  answering_ = &result;
  server_.ProcessPacket(packet).IgnoreError();
  answering_ = nullptr;
}

// --- Events --------------------------------------------------------------------

void Core::LogEvent(uint32_t id, pw::ConstByteSpan payload) {
  if (payload.size() > events::kMaxEventBytes) return;
  Guard guard(port_);
  const EventHeader header{id, 0, port_.UptimeMs()};
  auto dropped = static_cast<uint32_t>(
      events_.Push(pw::as_bytes(pw::span<const EventHeader, 1>(&header, 1)), payload));
  if (sent_ == Sent::kEvents) {
    // Events in the message being delivered are not lost unless it fails.
    const uint32_t in_flight = std::min(dropped, sent_count_ - sent_evicted_);
    sent_evicted_ += in_flight;
    dropped -= in_flight;
  }
  dropped_events_ += dropped;
}

// --- The SDK's thread ----------------------------------------------------------

void Core::Start(const Options& options) {
  options_ = options;
  RecoverCrash();
  started_ = true;
  LoadConfig();
  send_crash_ = port_.Load(Key::kCrash, message_).ok();
  updater_.Boot();
}

void Core::Tick(bool online) {
  updater_.Tick(online, TelemetryWaits());
  if (port_.UptimeMs() >= next_health_ms_) send_health_ = true;
  // Otherwise the platform would wrongly call the device silent, or never notice that it is.
  if (online && told_check_in_ms_ != check_in_ms_) send_hello_ = true;
}

bool Core::HasLogsToSend() {
  const uint64_t now = port_.UnixTimeMs();
  return now != 0 && logs_until_ms_ > now && logs_.count() > logs_to_skip_;
}

bool Core::Finished() {
  if (!caught_up_ || send_hello_ || send_config_applied_ || send_health_ || send_crash_ ||
      result_count_ > 0 || sent_ != Sent::kNothing || updater_.pending_status() != nullptr ||
      updater_.wants_check() || updater_.wants_network()) {
    return false;
  }
  if (TelemetryWaits()) return false;
  Guard guard(port_);
  return !HasLogsToSend();
}

bool Core::TelemetryWaits() {
  Guard guard(port_);
  return exposure_count_ > 0 || events_.count() > 0;
}

bool Core::WantsDownload() const {
  return caught_up_ && !send_hello_ && !send_config_applied_ && !send_crash_ &&
         result_count_ == 0 && sent_ == Sent::kNothing && updater_.wants_download();
}

void Core::OnConnected() {
  send_hello_ = true;
  send_health_ = true;
  caught_up_ = false;
  updater_.OnConnected();
}

void Core::HandleMessage(pw::ConstByteSpan message) {
  pw::protobuf::Decoder decoder(message);
  while (decoder.Next().ok()) {
    using Fields = proto::PlatformMessage::Fields;
    const auto field = static_cast<Fields>(decoder.FieldNumber());
    pw::ConstByteSpan body;
    if (!decoder.ReadBytes(&body).ok()) return;
    pw::protobuf::Decoder fields(body);
    pw::ConstByteSpan bytes[2];
    std::string_view text[2];
    switch (field) {
      case Fields::kConfig: HandleConfig(body); break;
      case Fields::kCommand: HandleCommand(body); break;
      case Fields::kUpdate:
        while (fields.Next().ok()) {
          const uint32_t number = fields.FieldNumber();
          if (number < 1 || number > 2) continue;
          if (!fields.ReadBytes(&bytes[number - 1]).ok()) return;
        }
        updater_.OnManifest(bytes[0], bytes[1]);
        break;
      case Fields::kCancelUpdate:
        while (fields.Next().ok()) {
          if (fields.FieldNumber() == 1 && !fields.ReadString(&text[0]).ok()) return;
        }
        updater_.OnCancel(text[0]);
        break;
      case Fields::kSwitchBack:
        while (fields.Next().ok()) {
          const uint32_t number = fields.FieldNumber();
          if (number < 1 || number > 2) continue;
          if (!fields.ReadString(&text[number - 1]).ok()) return;
        }
        updater_.OnSwitchBack(text[0], text[1]);
        break;
      case Fields::kLogUpload: {
        uint64_t until = 0;
        while (fields.Next().ok()) {
          if (fields.FieldNumber() == 1 && !fields.ReadUint64(&until).ok()) return;
        }
        Guard guard(port_);
        const bool active = logs_until_ms_ > port_.UnixTimeMs();
        // Only logs written after this request, unless one was already running. A device that
        // checks in would have hardly any, so it sends what it kept since the last time.
        if (!active) logs_to_skip_ = check_in_ms_ > 0 ? 0 : static_cast<uint32_t>(logs_.count());
        logs_until_ms_ = until;
        break;
      }
      case Fields::kCaughtUp: caught_up_ = true; break;
    }
  }
}

uint64_t Core::UnixTimeAt(uint64_t uptime_ms) {
  const uint64_t now = port_.UnixTimeMs();
  return now == 0 ? 0 : now - (port_.UptimeMs() - uptime_ms);
}

pw::ConstByteSpan Core::NextMessage() {
  proto::DeviceMessage::MemoryEncoder encoder(message_);
  Sent sending = Sent::kNothing;
  uint32_t count = 0;

  if (send_hello_) {
    sending = Sent::kHello;
    const Identity& identity = port_.identity();
    auto hello = encoder.GetHelloEncoder();
    hello.WriteFirmwareVersion(identity.firmware_version).IgnoreError();
    hello.WriteHardware(identity.hardware).IgnoreError();
    hello.WriteRevision(identity.revision).IgnoreError();
    hello.WriteSdkVersion(kSdkVersion).IgnoreError();
    hello.WriteConfigVersion(config_version_).IgnoreError();
    if (port_.spare() == SpareSlot::kReady) {
      hello.WritePreviousVersion(port_.SpareVersion()).IgnoreError();
    }
    told_check_in_ms_ = check_in_ms_;
    hello.WriteCheckInSeconds((told_check_in_ms_ + 999) / 1000).IgnoreError();
  } else if (result_count_ > 0) {
    sending = Sent::kResult;
    const Result& result = results_[0];
    auto body = encoder.GetCommandResultEncoder();
    body.WriteId(Text(result.id)).IgnoreError();
    if (result.packet_size > 0) {
      body.WriteRpcPacket(pw::ConstByteSpan(result.packet).first(result.packet_size)).IgnoreError();
    }
    body.WriteExpired(result.expired).IgnoreError();
  } else if (send_config_applied_) {
    sending = Sent::kConfigApplied;
    send_config_applied_ = false;  // A newer config may arrive before the answer does.
    auto body = encoder.GetConfigAppliedEncoder();
    body.WriteVersion(config_version_).IgnoreError();
    body.WriteRejected(pw::span<const uint32_t>(rejected_).first(rejected_count_)).IgnoreError();
  } else if (const Updater::Status* status = updater_.pending_status(); status != nullptr) {
    sending = Sent::kUpdateStatus;
    auto body = encoder.GetUpdateStatusEncoder();
    body.WriteReleaseId(Text(status->release_id)).IgnoreError();
    body.WriteState(static_cast<proto::UpdateState>(status->state)).IgnoreError();
    body.WriteFailure(static_cast<proto::UpdateFailure>(status->failure)).IgnoreError();
  } else if (send_crash_) {
    sending = Sent::kCrash;
    const pw::StatusWithSize loaded = port_.Load(Key::kCrash, message_);
    sent_ = sending;
    if (loaded.ok() && loaded.size() > 0) return pw::ConstByteSpan(message_).first(loaded.size());
    Delivered();  // Nothing useful was saved.
    return {};
  } else if (updater_.wants_check()) {
    sending = Sent::kUpdateCheck;
    updater_.CheckSent();
    caught_up_ = false;
    auto body = encoder.GetUpdateCheckEncoder();
    body.WriteReleaseId(updater_.check_release_id()).IgnoreError();
  } else if (send_health_) {
    sending = Sent::kHealth;
    send_health_ = false;
    next_health_ms_ = port_.UptimeMs() + options_.health_interval_ms;
    {
      Guard guard(port_);
      sent_dropped_ = dropped_events_;
    }
    auto health = encoder.GetHealthEncoder();
    health.WriteUptimeMs(port_.UptimeMs()).IgnoreError();
    health.WriteFreeMemoryBytes(port_.FreeMemoryBytes()).IgnoreError();
    health.WriteSignalDbm(port_.SignalDbm()).IgnoreError();
    health.WriteDroppedEvents(sent_dropped_).IgnoreError();
  } else {
    Guard guard(port_);
    if (exposure_count_ > 0) {
      sending = Sent::kExposures;
      auto batch = encoder.GetExposuresEncoder();
      for (; count < exposure_count_; ++count) {
        auto exposure = batch.GetExposuresEncoder();
        exposure.WriteAssignmentId(exposures_[count].assignment_id).IgnoreError();
        exposure.WriteTimeMs(UnixTimeAt(exposures_[count].uptime_ms)).IgnoreError();
      }
    } else if (events_.count() > 0) {
      sending = Sent::kEvents;
      std::byte record[sizeof(EventHeader) + events::kMaxEventBytes];
      size_t budget = message_.size() - 64;
      auto batch = encoder.GetEventsEncoder();
      for (auto cursor = events_.Begin(); cursor.left > 0; ++count) {
        const size_t size = events_.Next(cursor, record);
        if (size + kRecordOverhead > budget) break;
        budget -= size + kRecordOverhead;
        EventHeader header;
        std::memcpy(&header, record, sizeof(header));
        auto event = batch.GetEventsEncoder();
        event.WriteId(header.id).IgnoreError();
        event.WritePayload(pw::ConstByteSpan(record).subspan(sizeof(header), size - sizeof(header)))
            .IgnoreError();
        event.WriteTimeMs(UnixTimeAt(header.uptime_ms)).IgnoreError();
      }
    } else if (HasLogsToSend()) {
      sending = Sent::kLogs;
      std::byte record[sizeof(LogHeader) + kMaxLogBytes];
      size_t budget = message_.size() - 64;
      auto cursor = logs_.Begin();
      for (uint32_t i = 0; i < logs_to_skip_; ++i) logs_.Skip(cursor);
      auto batch = encoder.GetLogsEncoder();
      for (; cursor.left > 0; ++count) {
        const size_t size = logs_.Next(cursor, record);
        if (size + kRecordOverhead > budget) break;
        budget -= size + kRecordOverhead;
        LogHeader header;
        std::memcpy(&header, record, sizeof(header));
        auto entry = batch.GetEntriesEncoder();
        entry
            .WriteTokenized(
                pw::ConstByteSpan(record).subspan(sizeof(header), size - sizeof(header)))
            .IgnoreError();
        entry.WriteLevel(header.level).IgnoreError();
        entry.WriteModule(header.module).IgnoreError();
        entry.WriteUptimeMs(header.uptime_ms).IgnoreError();
      }
    } else {
      return {};
    }
    sent_ = sending;
    sent_count_ = count;
    sent_evicted_ = 0;
  }
  sent_ = sending;
  if (!encoder.status().ok()) {
    Delivered();  // Cannot be sent. Skip it rather than try forever.
    return {};
  }
  return encoder;
}

void Core::Delivered() {
  // Saved settings are changed without the lock, since that can be slow.
  if (sent_ == Sent::kUpdateStatus) updater_.StatusDelivered();
  if (sent_ == Sent::kCrash) {
    port_.Erase(Key::kCrash).IgnoreError();
    send_crash_ = false;
  }
  Guard guard(port_);
  switch (sent_) {
    case Sent::kNothing:
    case Sent::kConfigApplied:
    case Sent::kUpdateCheck: break;
    case Sent::kHello: send_hello_ = false; break;
    case Sent::kResult:
      std::copy(results_.begin() + 1, results_.begin() + result_count_, results_.begin());
      --result_count_;
      break;
    case Sent::kUpdateStatus:
    case Sent::kCrash: break;
    case Sent::kHealth: dropped_events_ -= sent_dropped_; break;
    case Sent::kExposures:
      std::copy(exposures_.begin() + sent_count_, exposures_.begin() + exposure_count_,
                exposures_.begin());
      exposure_count_ -= sent_count_;
      break;
    case Sent::kEvents: events_.Pop(sent_count_ - sent_evicted_); break;
    case Sent::kLogs: logs_to_skip_ += sent_count_ - sent_evicted_; break;
  }
  sent_ = Sent::kNothing;
}

void Core::NotDelivered() {
  Guard guard(port_);
  switch (sent_) {
    case Sent::kConfigApplied: send_config_applied_ = true; break;
    case Sent::kHealth: send_health_ = true; break;
    case Sent::kEvents: dropped_events_ += sent_evicted_; break;
    default: break;  // Still queued, so it is sent again.
  }
  sent_ = Sent::kNothing;
}

}  // namespace fwlaunch
