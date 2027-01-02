// Fernway's Dusk blind from CUJ.md, running on a computer. The motor and light
// sensor are simulated. Everything else is what real firmware would do.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>

// Google Pigweed
#define PW_LOG_MODULE_NAME "DUSK"
#include "pw_assert/check.h"
#include "pw_log/log.h"
#include "pw_status/status.h"
// Our SDK
#include "fwlaunch/client.h"
#include "fwlaunch/events.h"
#include "fwlaunch/flags.h"
#include "fwlaunch_host/host.h"
// Generated from dusk.proto
#include "dusk.fwlaunch.h"
#include "dusk.rpc.pb.h"

namespace fernway {
namespace {

using std::chrono::milliseconds;

void SleepMs(long ms) { std::this_thread::sleep_for(milliseconds(ms)); }

// A motor that takes two seconds to cross the whole window at full speed.
class Motor {
 public:
  void Start() { std::thread(&Motor::Run, this).detach(); }

  void MoveTo(uint32_t percent, uint32_t speed) {
    std::lock_guard lock(mutex_);
    target_ = percent;
    speed_ = speed;
    moving_ = true;
    changed_.notify_one();
  }
  uint32_t position() const { return position_; }
  bool moving() const { return moving_; }
  std::atomic<bool> blocked = false;

 private:
  void Run() {
    std::unique_lock lock(mutex_);
    while (true) {
      changed_.wait(lock, [this] { return moving_.load(); });
      const uint32_t speed = speed_;
      const uint32_t distance = target_ > position_ ? target_ - position_ : position_ - target_;
      const uint32_t duration_ms = distance * 20 * 100 / speed;
      const uint32_t target = target_;
      lock.unlock();
      SleepMs(duration_ms);
      position_ = target;
      const uint32_t current_ma = 150 + 6 * speed + static_cast<uint32_t>(std::rand() % 20);
      PW_LOG_INFO("Moved to %u%% at speed %u", static_cast<unsigned>(target),
                  static_cast<unsigned>(speed));
      fwlaunch::events::Log(dusk::MoveFinished{duration_ms, current_ma});
      std::printf("[dusk] position %u speed %u\n", static_cast<unsigned>(target),
                  static_cast<unsigned>(speed));
      lock.lock();
      if (target == target_) moving_ = false;
    }
  }

  std::mutex mutex_;
  std::condition_variable changed_;
  std::atomic<bool> moving_ = false;
  std::atomic<uint32_t> position_ = 0;
  uint32_t target_ = 0;
  uint32_t speed_ = 100;
};
Motor motor;
std::atomic<bool> glare_guard = false;
bool fail_self_test = false;

// The only way to move the motor. Matter, our API and Glare Guard all use it.
pw::Status MoveBlind(uint32_t percent_closed) {
  if (motor.blocked) {  // Safety is never a flag.
    PW_LOG_WARN("Blocked at %u%%", static_cast<unsigned>(motor.position()));
    fwlaunch::events::Log(dusk::MoveBlocked{motor.position()});
    return pw::Status::FailedPrecondition();
  }
  // Use() also records that this blind really used its variant.
  const int32_t offset = fwlaunch::flags::Use(dusk::flags::kPositionOffsetPct);
  const int32_t target = std::clamp(static_cast<int32_t>(percent_closed) + offset, 0, 100);
  motor.MoveTo(static_cast<uint32_t>(target), fwlaunch::flags::Use(dusk::flags::kMotorSpeedPct));
  return pw::OkStatus();
}

// Commands from our platform. No strings are sent or compared.
class DuskService : public dusk::pw_rpc::nanopb::Dusk::Service<DuskService> {
 public:
  pw::Status SetPosition(const fernway_dusk_SetPositionRequest& request,
                         fernway_dusk_SetPositionResponse&) {
    if (!dusk::InRange(request)) return pw::Status::InvalidArgument();
    return MoveBlind(request.percent_closed);
  }
  pw::Status SetGlareGuard(const fernway_dusk_SetGlareGuardRequest& request,
                           fernway_dusk_SetGlareGuardResponse&) {
    glare_guard = request.enabled;
    std::printf("[dusk] glare guard %s\n", request.enabled ? "on" : "off");
    return pw::OkStatus();
  }
  pw::Status RunMotorSelfTest(const fernway_dusk_RunMotorSelfTestRequest& request,
                              fernway_dusk_RunMotorSelfTestResponse&) {
    if (!dusk::InRange(request)) return pw::Status::InvalidArgument();
    return motor.blocked ? pw::Status::Internal() : pw::OkStatus();
  }
};
DuskService dusk_service;

// Glare Guard needs no hub, cloud or internet.
void OnLightChange(uint32_t lux) {
  if (!glare_guard) return;
  // At 1, only the newest reading counts. Lower values ignore short flashes of light.
  static float smooth_lux = 0;
  const float weight = fwlaunch::flags::Use(dusk::flags::kLightSmoothing);
  smooth_lux += weight * (static_cast<float>(lux) - smooth_lux);
  if (smooth_lux <= static_cast<float>(fwlaunch::flags::Use(dusk::flags::kGlareLux))) return;
  fwlaunch::events::Log(dusk::GlareGuardAdjusted{static_cast<uint32_t>(smooth_lux)});
  switch (fwlaunch::flags::Use(dusk::flags::kGlareAction)) {
    case dusk::flags::GlareAction::kOnlyReport: break;
    case dusk::flags::GlareAction::kClosePartly: MoveBlind(70).IgnoreError(); break;
    case dusk::flags::GlareAction::kCloseFully: MoveBlind(100).IgnoreError(); break;
  }
}

pw::Status SelfTest() {
  const bool pass = !fail_self_test && !motor.blocked;
  std::printf("[dusk] self-test %s\n", pass ? "passed" : "failed");
  return pass ? pw::OkStatus() : pw::Status::Internal();
}

[[noreturn]] void Crash() {
  PW_LOG_ERROR("About to crash, position %u", static_cast<unsigned>(motor.position()));
  PW_CRASH("Crashed on purpose at %u%%", static_cast<unsigned>(motor.position()));
}

// Lines typed into the program stand in for the world around the blind.
void ReadCommands() {
  std::string line;
  while (std::getline(std::cin, line)) {
    std::istringstream words(line);
    std::string command;
    uint32_t value = 0;
    words >> command >> value;
    if (command == "move") MoveBlind(value > 100 ? 100 : value).IgnoreError();
    if (command == "light") OnLightChange(value);
    if (command == "stay") fwlaunch::CheckInEvery(0);
    if (command == "check-in") fwlaunch::CheckInNow();
    if (command == "block") motor.blocked = value != 0;
    if (command == "crash") Crash();
  }
}

long Number(const std::string& text, long otherwise) {
  return text.empty() ? otherwise : std::strtol(text.c_str(), nullptr, 10);
}

void CrashAfter(long ms) {
  if (ms > 0) std::thread([ms] { SleepMs(ms), Crash(); }).detach();
}

int Main(std::map<std::string, std::string>& options) {
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  std::printf("[dusk] started %s\n", fwlaunch::host::ImageValue("version").c_str());
  std::srand(static_cast<unsigned>(std::chrono::system_clock::now().time_since_epoch().count()));
  fail_self_test = !options["fail-self-test"].empty() ||
                   fwlaunch::host::ImageValue("self_test") == "fail";
  // From the option, only once. From the image, every time, like a real bug.
  if (fwlaunch::host::ColdStart()) CrashAfter(Number(options["crash-after"], 0));
  CrashAfter(Number(fwlaunch::host::ImageValue("crash_after_ms"), 0));

  motor.Start();
  fwlaunch::RegisterService(dusk_service);
  fwlaunch::CheckInEvery(static_cast<uint32_t>(Number(options["check-in"], 0)));
  const pw::Status status = fwlaunch::Start({
      .self_test = SelfTest,
      .ready_for_update = [] { return !motor.moving(); },
      .trial_ms = static_cast<uint32_t>(Number(options["trial-ms"], 2000)),
      .health_interval_ms = static_cast<uint32_t>(Number(options["health-every"], 300'000)),
      .max_retry_ms = static_cast<uint32_t>(Number(options["retry-max"], 5000)),
      .network = [](bool on) { std::printf("[dusk] network %s\n", on ? "on" : "off"); },
  });
  PW_CHECK_OK(status);

  std::thread(ReadCommands).detach();
  const long move_every = Number(options["move-every"], 0);
  bool was_connected = false;
  for (long elapsed = 0;; elapsed += 50) {
    SleepMs(50);
    if (move_every > 0 && elapsed % move_every < 50 && elapsed > 0) {
      MoveBlind(static_cast<uint32_t>(std::rand() % 101)).IgnoreError();
    }
    if (fwlaunch::Connected() != was_connected) {
      was_connected = !was_connected;
      std::printf("[dusk] %s\n", was_connected ? "connected" : "disconnected");
    }
  }
}

}  // namespace
}  // namespace fernway

int main(int argc, char** argv) {
  static constexpr const char* kNeeded[] = {
      "host",         "port",      "ca",    "cert",             "key",      "device-id", "product-id",
      "platform-key", "brand-key", "state", "firmware-version", "hardware", "revision"};
  static constexpr const char* kOptional[] = {"crash-after", "fail-self-test", "move-every",
                                              "trial-ms",    "health-every",   "retry-max",
                                              "check-in"};
  std::map<std::string, std::string> options;
  for (int i = 1; i < argc; ++i) {
    std::string name = argv[i];
    bool known = false;
    name = name.starts_with("--") ? name.substr(2) : "";
    for (const char* item : kNeeded) known |= name == item;
    for (const char* item : kOptional) known |= name == item;
    if (!known) {
      std::fprintf(stderr, "Unknown option: %s\n", argv[i]);
      return 2;
    }
    if (name == "fail-self-test") {
      options[name] = "yes";
    } else if (++i < argc) {
      options[name] = argv[i];
    }
  }
  for (const char* item : kNeeded) {
    if (options[item].empty()) {
      std::fprintf(stderr, "Missing --%s. See sdk/README.md.\n", item);
      return 2;
    }
  }
  return fwlaunch::host::RunDevice(
      {
          .state_dir = options["state"],
          .device_id = options["device-id"],
          .product_id = options["product-id"],
          .gateway_host = options["host"],
          .gateway_port = static_cast<uint16_t>(std::strtoul(options["port"].c_str(), nullptr, 10)),
          .ca_file = options["ca"],
          .cert_file = options["cert"],
          .key_file = options["key"],
          .platform_key_file = options["platform-key"],
          .brand_key_file = options["brand-key"],
          .firmware_version = options["firmware-version"],
          .hardware = options["hardware"],
          .revision = options["revision"],
      },
      [&options] { return fernway::Main(options); });
}
