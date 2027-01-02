// The public functions, on top of the one Core and Session.
#include <cstring>

#include "core.h"
#include "fwlaunch/fwlaunch.h"
#include "pb_encode.h"
#include "session.h"

namespace fwlaunch {
namespace {

std::atomic<bool> started = false;
std::atomic<Core*> created = nullptr;

Session& GetSession() {
  static Session session(GetCore());
  return session;
}

}  // namespace

Core& GetCore() {
  static Core core(GetPort(), GetProduct());
  created = &core;
  return core;
}

void RegisterService(pw::rpc::Service& service) { GetCore().RegisterService(service); }

pw::Status Start(const Options& options) {
  const Identity& identity = GetPort().identity();
  if (identity.device_id.empty() || identity.device_id.size() > kMaxIdBytes ||
      GetProduct().flags.size() > kMaxFlags) {
    return pw::Status::InvalidArgument();
  }
  // Not started.exchange(), because small chips such as the ESP32-C3 have no such instruction.
  GetPort().Lock();
  const bool again = started;
  started = true;
  GetPort().Unlock();
  if (again) return pw::Status::AlreadyExists();
  GetCore().Start(options);
  return GetPort().StartThread([](void*) { GetSession().Run(); }, nullptr);
}

bool Connected() { return started && GetSession().connected(); }

void CheckInEvery(uint32_t interval_ms) { GetCore().SetCheckIn(interval_ms); }
void RecordLog(uint32_t metadata, pw::ConstByteSpan message) { GetCore().Log(metadata, message); }
void CheckInNow() { GetCore().AskForCheckIn(); }

int64_t flags::internal::Read(uint32_t index, int64_t default_value, bool used) {
  return GetCore().ReadFlag(index, default_value, used);
}

void events::LogEncoded(uint32_t id, pw::ConstByteSpan payload) {
  GetCore().LogEvent(id, payload);
}

void events::internal::Log(uint32_t id, const pb_msgdesc_t* fields, const void* event) {
  std::byte buffer[kMaxEventBytes];
  pb_ostream_t stream =
      pb_ostream_from_buffer(reinterpret_cast<pb_byte_t*>(buffer), sizeof(buffer));
  if (!pb_encode(&stream, fields, event)) return;
  GetCore().LogEvent(id, pw::ConstByteSpan(buffer).first(stream.bytes_written));
}

void crash::Record(uint32_t reason, pw::span<const uint64_t> frames) {
  // Crash handlers may not take the locks that creating the core takes. Without a core the
  // device restarts with no report, which is better than never restarting.
  if (Core* core = created) core->RecordCrash(reason, frames);
}

}  // namespace fwlaunch

// --- C ---------------------------------------------------------------------------

namespace {
fwlaunch_options_t c_options;

int64_t ReadByNumber(uint32_t number, fwlaunch::flags::Type type, bool used) {
  const auto definitions = fwlaunch::GetProduct().flags;
  for (uint32_t i = 0; i < definitions.size(); ++i) {
    if (definitions[i].number == number && definitions[i].type == type) {
      return fwlaunch::flags::internal::Read(i, definitions[i].default_value, used);
    }
  }
  return 0;
}
}  // namespace

extern "C" bool fwlaunch_start(const fwlaunch_options_t* options) {
  fwlaunch::Options converted;
  if (options != nullptr) c_options = *options;
  if (c_options.self_test != nullptr) {
    converted.self_test = [] {
      return c_options.self_test() ? pw::OkStatus() : pw::Status::Internal();
    };
  }
  if (c_options.ready_for_update != nullptr) {
    converted.ready_for_update = [] { return c_options.ready_for_update(); };
  }
  converted.network = c_options.network;
  return fwlaunch::Start(converted).ok();
}

extern "C" bool fwlaunch_connected(void) { return fwlaunch::Connected(); }
extern "C" void fwlaunch_check_in_every(uint32_t interval_ms) {
  fwlaunch::CheckInEvery(interval_ms);
}
extern "C" void fwlaunch_check_in_now(void) { fwlaunch::CheckInNow(); }
extern "C" int64_t fwlaunch_flag_get(uint32_t number) {
  return ReadByNumber(number, fwlaunch::flags::Type::kInteger, false);
}
extern "C" int64_t fwlaunch_flag_use(uint32_t number) {
  return ReadByNumber(number, fwlaunch::flags::Type::kInteger, true);
}
extern "C" float fwlaunch_flag_get_float(uint32_t number) {
  return fwlaunch::flags::ToFloat(ReadByNumber(number, fwlaunch::flags::Type::kFloat, false));
}
extern "C" float fwlaunch_flag_use_float(uint32_t number) {
  return fwlaunch::flags::ToFloat(ReadByNumber(number, fwlaunch::flags::Type::kFloat, true));
}
extern "C" void fwlaunch_log_event(uint32_t id, const void* payload, size_t size) {
  fwlaunch::events::LogEncoded(id, pw::ConstByteSpan(static_cast<const std::byte*>(payload), size));
}
