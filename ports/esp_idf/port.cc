#include <sys/time.h>

#include <algorithm>
#include <array>

#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_memory_utils.h"
#include "esp_netif.h"
#include "esp_private/cache_utils.h"
#include "esp_private/panic_internal.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "fwlaunch/crash.h"
#include "internal.h"
#include "mbedtls/ecdsa.h"
#include "pw_tokenizer/tokenize.h"
#if CONFIG_IDF_TARGET_ARCH_XTENSA
#include "esp_cpu_utils.h"
#include "esp_debug_helpers.h"
#else
#include "riscv/rvruntime-frames.h"
#endif

namespace fwlaunch {
namespace esp_idf {
namespace {

// Kept when the chip restarts, but not when it loses power.
alignas(8) __NOINIT_ATTR std::array<std::byte, kRetainedBytes> retained;
__NOINIT_ATTR uint32_t crash_marker;
constexpr uint32_t kCrashed = 0x46574855;

// Dates before the SDK existed mean that the clock was never set.
constexpr time_t kEarliestTime = 1'750'000'000;

EspPort& port() {
  static EspPort instance;
  return instance;
}

StartReason ReadStartReason() {
  const bool crashed = crash_marker == kCrashed;
  crash_marker = 0;
  switch (esp_reset_reason()) {
    case ESP_RST_SW:
      return crashed ? StartReason::kCrash : StartReason::kRequested;
    case ESP_RST_PANIC:
    case ESP_RST_CPU_LOCKUP:
      return StartReason::kCrash;
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:
      return StartReason::kWatchdog;
    default:
      return StartReason::kPowerOn;
  }
}

#if CONFIG_IDF_TARGET_ARCH_XTENSA
size_t WalkStack(esp_backtrace_frame_t frame, pw::span<uint64_t> out) {
  size_t count = 0;
  do {
    out[count++] = esp_cpu_process_stack_pc(frame.pc);
  } while (count < out.size() && frame.next_pc != 0 && esp_backtrace_get_next_frame(&frame));
  return count;
}
#elif CONFIG_ESP_SYSTEM_USE_FRAME_POINTER
// Each function saves where to return to, and its caller's frame, just below its own frame.
size_t WalkStack(uint32_t frame, pw::span<uint64_t> out) {
  size_t count = 0;
  uint32_t last = 0;
  while (count < out.size() && frame > last && esp_stack_ptr_is_sane(frame)) {
    const auto* top = reinterpret_cast<const uint32_t*>(frame);
    if (top[-1] == 0) break;
    out[count++] = top[-1] - 1;  // The call is just before the place to return to.
    last = frame;
    frame = top[-2];
  }
  return count;
}
#endif

}  // namespace

// Runs in place of ESP-IDF's panic handler, and then calls it.
extern "C" void __real_esp_panic_handler(panic_info_t* info);
extern "C" void IRAM_ATTR __wrap_esp_panic_handler(panic_info_t* info) {
  // The code below is in flash, which cannot be read during a flash write.
  if (spi_flash_cache_enabled()) {
    std::array<uint64_t, crash::kMaxFrames> frames{};
    size_t count = 0;
#if CONFIG_IDF_TARGET_ARCH_XTENSA
    const auto* saved = static_cast<const XtExcFrame*>(info->frame);
    esp_backtrace_frame_t frame{};
    frame.pc = static_cast<uint32_t>(saved->pc);
    frame.sp = static_cast<uint32_t>(saved->a1);
    frame.next_pc = static_cast<uint32_t>(saved->a0);
    frame.exc_frame = saved;
    count = WalkStack(frame, frames);
#else
    const auto* saved = static_cast<const RvExcFrame*>(info->frame);
    frames[count++] = saved->mepc;
#if CONFIG_ESP_SYSTEM_USE_FRAME_POINTER
    // After a call to a bad address, only this says where the call was.
    if (!esp_ptr_executable(reinterpret_cast<void*>(saved->mepc))) frames[count++] = saved->ra;
    count += WalkStack(saved->s0, pw::span<uint64_t>(frames).subspan(count));
#else
    frames[count++] = saved->ra;
#endif
#endif
    uint32_t reason = PW_TOKENIZE_STRING_EXPR("Fault");
    if (info->exception == PANIC_EXCEPTION_ABORT) reason = PW_TOKENIZE_STRING_EXPR("Aborted");
    if (info->exception == PANIC_EXCEPTION_IWDT || info->exception == PANIC_EXCEPTION_TWDT) {
      reason = PW_TOKENIZE_STRING_EXPR("Watchdog timeout");
    }
    crash::Record(reason, pw::span<const uint64_t>(frames).first(count));
  }
  __real_esp_panic_handler(info);
}

bool Init(const Config& config) { return port().Init(config); }

bool EspPort::Init(const Config& config) {
  config_ = config;
  start_reason_ = ReadStartReason();
  identity_.device_id = config_.device_id;
  identity_.product_id = config_.product_id;
  identity_.gateway_host = config_.gateway_host;
  identity_.gateway_port = config_.gateway_port;
  identity_.firmware_version = esp_app_get_description()->version;
  identity_.hardware = config_.hardware.empty() ? CONFIG_IDF_TARGET : config_.hardware;
  identity_.revision = config_.revision;
  mbedtls_sha256_init(&hash_);
  // Opening a connection before this would crash. Calling it again does nothing.
  if (esp_netif_init() != ESP_OK) return false;
  return InitStorage();
}

uint64_t EspPort::UptimeMs() { return static_cast<uint64_t>(esp_timer_get_time()) / 1000; }

uint64_t EspPort::UnixTimeMs() {
  timeval now{};
  gettimeofday(&now, nullptr);
  if (now.tv_sec < kEarliestTime) return 0;
  return static_cast<uint64_t>(now.tv_sec) * 1000 + static_cast<uint64_t>(now.tv_usec) / 1000;
}

uint32_t EspPort::Random() { return esp_random(); }

void EspPort::SleepMs(uint32_t ms) { vTaskDelay(std::max<TickType_t>(1, pdMS_TO_TICKS(ms))); }

pw::Status EspPort::StartThread(void (*run)(void*), void* context) {
  return xTaskCreate(run, "fwlaunch", config_.stack_bytes, context, 5, nullptr) == pdPASS
             ? pw::OkStatus()
             : pw::Status::ResourceExhausted();
}

void EspPort::Restart(bool crashed) {
  crash_marker = crashed ? kCrashed : 0;
  esp_restart();
}

pw::ByteSpan EspPort::RetainedMemory() { return retained; }

size_t EspPort::Backtrace(pw::span<uint64_t> out) {
#if CONFIG_IDF_TARGET_ARCH_XTENSA
  esp_backtrace_frame_t frame{};
  esp_backtrace_get_start(&frame.pc, &frame.sp, &frame.next_pc);
  return WalkStack(frame, out);
#elif CONFIG_ESP_SYSTEM_USE_FRAME_POINTER
  return WalkStack(reinterpret_cast<uintptr_t>(__builtin_frame_address(0)), out);
#else
  out[0] = reinterpret_cast<uintptr_t>(__builtin_return_address(0));
  return 1;
#endif
}

uint32_t EspPort::FreeMemoryBytes() { return esp_get_free_heap_size(); }

void EspPort::HashStart() { mbedtls_sha256_starts(&hash_, 0); }

void EspPort::HashUpdate(pw::ConstByteSpan data) {
  mbedtls_sha256_update(&hash_, reinterpret_cast<const unsigned char*>(data.data()), data.size());
}

void EspPort::HashFinish(pw::span<std::byte, 32> sha256) {
  mbedtls_sha256_finish(&hash_, reinterpret_cast<unsigned char*>(sha256.data()));
}

bool EspPort::Verify(pw::span<const std::byte, 65> key, pw::span<const std::byte, 32> sha256,
                     pw::span<const std::byte, 64> signature) {
  const auto bytes = [](const std::byte* data) {
    return reinterpret_cast<const unsigned char*>(data);
  };
  mbedtls_ecp_group group;
  mbedtls_ecp_point point;
  mbedtls_mpi r;
  mbedtls_mpi s;
  mbedtls_ecp_group_init(&group);
  mbedtls_ecp_point_init(&point);
  mbedtls_mpi_init(&r);
  mbedtls_mpi_init(&s);
  const bool valid =
      mbedtls_ecp_group_load(&group, MBEDTLS_ECP_DP_SECP256R1) == 0 &&
      mbedtls_ecp_point_read_binary(&group, &point, bytes(key.data()), key.size()) == 0 &&
      mbedtls_ecp_check_pubkey(&group, &point) == 0 &&
      mbedtls_mpi_read_binary(&r, bytes(signature.data()), 32) == 0 &&
      mbedtls_mpi_read_binary(&s, bytes(signature.data()) + 32, 32) == 0 &&
      mbedtls_ecdsa_verify(&group, bytes(sha256.data()), sha256.size(), &point, &r, &s) == 0;
  mbedtls_mpi_free(&s);
  mbedtls_mpi_free(&r);
  mbedtls_ecp_point_free(&point);
  mbedtls_ecp_group_free(&group);
  return valid;
}

}  // namespace esp_idf

Port& GetPort() { return esp_idf::port(); }

}  // namespace fwlaunch
