#include <algorithm>
#include <array>
#include <cstring>

#include <zephyr/drivers/hwinfo.h>
#include <zephyr/fatal.h>
#include <zephyr/linker/linker-defs.h>
#include <zephyr/logging/log_ctrl.h>
#include <zephyr/random/random.h>
#include <zephyr/sys/clock.h>
#include <zephyr/sys/mem_stats.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/sys/sys_heap.h>

#include "fwlaunch/crash.h"
#include "internal.h"
#include "pw_tokenizer/tokenize.h"

#if K_HEAP_MEM_POOL_SIZE > 0 && defined(CONFIG_SYS_HEAP_RUNTIME_STATS)
extern "C" struct k_heap _system_heap;
#endif

namespace fwlaunch {
namespace zephyr {
namespace {

// Kept when the chip restarts, but not when it loses power.
struct Kept {
  alignas(8) std::byte memory[kRetainedBytes];
  uint32_t crash_marker;
};
#if DT_HAS_CHOSEN(fwlaunch_retained_memory)
// For chips whose boot loader would use the memory of ordinary variables.
static_assert(DT_REG_SIZE(DT_CHOSEN(fwlaunch_retained_memory)) >= sizeof(Kept));
static_assert(DT_REG_ADDR(DT_CHOSEN(fwlaunch_retained_memory)) % 8 == 0);
Kept& kept = *reinterpret_cast<Kept*>(DT_REG_ADDR(DT_CHOSEN(fwlaunch_retained_memory)));
#else
__noinit Kept kept;
#endif
constexpr uint32_t kCrashed = 0x46574855;

// Dates before the SDK existed mean that the clock was never set.
constexpr time_t kEarliestTime = 1'750'000'000;

K_THREAD_STACK_DEFINE(stack, CONFIG_FWLAUNCH_STACK_SIZE);

ZephyrPort& port() {
  static ZephyrPort instance;
  return instance;
}

StartReason ReadStartReason() {
  const bool crashed = kept.crash_marker == kCrashed;
  kept.crash_marker = 0;
  uint32_t cause = 0;
  if (hwinfo_get_reset_cause(&cause) != 0) cause = 0;
  hwinfo_clear_reset_cause();  // Some chips add each cause to the earlier ones.
  if (cause & RESET_POR) return StartReason::kPowerOn;
  if (crashed || (cause & RESET_CPU_LOCKUP)) return StartReason::kCrash;
  if (cause & RESET_WATCHDOG) return StartReason::kWatchdog;
  if (cause & RESET_SOFTWARE) return StartReason::kRequested;
  return StartReason::kPowerOn;
}

struct Frames {
  pw::span<uint64_t> out;
  uintptr_t first = 0;  // Leaves out everything before this address.
  size_t count = 0;
};

bool AddFrame(void* cookie, unsigned long address) {
  Frames& frames = *static_cast<Frames*>(cookie);
  if (frames.count == 0 && frames.first != 0 && address != frames.first) return true;
  if (frames.count == frames.out.size()) return false;
  frames.out[frames.count++] = address;
  return true;
}

// Addresses of calls, not of where they return to: that may be the next function.
void ToCalls(pw::span<uint64_t> frames) {
  for (uint64_t& frame : frames) --frame;
}

}  // namespace

void RecordFault(unsigned int reason, const arch_esf* frame) {
  std::array<uint64_t, crash::kMaxFrames> memory{};
  Frames frames{memory};
#ifdef CONFIG_ARCH_STACKWALK
  arch_stack_walk(AddFrame, &frames, k_current_get(), frame);
  // The first is where the fault was, not a call.
  if (frames.count > 1) ToCalls(frames.out.subspan(1, frames.count - 1));
#endif
  uint32_t token = PW_TOKENIZE_STRING_EXPR("Fault");
  if (reason == K_ERR_STACK_CHK_FAIL) token = PW_TOKENIZE_STRING_EXPR("Stack overflow");
  if (reason == K_ERR_KERNEL_OOPS || reason == K_ERR_KERNEL_PANIC) {
    token = PW_TOKENIZE_STRING_EXPR("Aborted");
  }
  crash::Record(token, frames.out.first(frames.count));
  kept.crash_marker = kCrashed;
}

void RecordWatchdog() {
  crash::Record(PW_TOKENIZE_STRING_EXPR("Watchdog timeout"), {});
  kept.crash_marker = kCrashed;
}

bool Init(const Config& config) { return port().Init(config); }

bool ZephyrPort::Init(const Config& config) {
  config_ = config;
  start_reason_ = ReadStartReason();
  if (psa_crypto_init() != PSA_SUCCESS || !InitStorage() || !InitCredentials()) return false;
  identity_.device_id = config_.device_id;
  identity_.product_id = config_.product_id;
  identity_.gateway_host = config_.gateway_host;
  identity_.gateway_port = config_.gateway_port;
  identity_.firmware_version = running_version_;
  identity_.hardware = config_.hardware.empty() ? CONFIG_SOC : config_.hardware;
  identity_.revision = config_.revision;
  return true;
}

uint64_t ZephyrPort::UptimeMs() { return static_cast<uint64_t>(k_uptime_get()); }

uint64_t ZephyrPort::UnixTimeMs() {
  timespec now{};
  if (sys_clock_gettime(SYS_CLOCK_REALTIME, &now) != 0 || now.tv_sec < kEarliestTime) return 0;
  return static_cast<uint64_t>(now.tv_sec) * 1000 + static_cast<uint64_t>(now.tv_nsec) / 1'000'000;
}

uint32_t ZephyrPort::Random() { return sys_rand32_get(); }

void ZephyrPort::SleepMs(uint32_t ms) { k_msleep(static_cast<int32_t>(std::max<uint32_t>(ms, 1))); }

pw::Status ZephyrPort::StartThread(void (*run)(void*), void* context) {
  const auto entry = [](void* function, void* argument, void*) {
    reinterpret_cast<void (*)(void*)>(function)(argument);
  };
  k_thread_create(&thread_, stack, K_THREAD_STACK_SIZEOF(stack), entry,
                  reinterpret_cast<void*>(run), context, nullptr, CONFIG_FWLAUNCH_THREAD_PRIORITY,
                  0, K_NO_WAIT);
  k_thread_name_set(&thread_, "fwlaunch");
  return pw::OkStatus();
}

void ZephyrPort::Restart(bool crashed) {
  kept.crash_marker = crashed ? kCrashed : 0;
  sys_reboot(SYS_REBOOT_WARM);
  CODE_UNREACHABLE;
}

pw::ByteSpan ZephyrPort::RetainedMemory() { return kept.memory; }

size_t ZephyrPort::Backtrace(pw::span<uint64_t> out) {
  const auto caller = reinterpret_cast<uintptr_t>(__builtin_return_address(0));
  Frames frames{out, caller};
#ifdef CONFIG_ARCH_STACKWALK
  arch_stack_walk(AddFrame, &frames, k_current_get(), nullptr);
#endif
  if (frames.count == 0) AddFrame(&frames, caller);
  ToCalls(out.first(frames.count));
  return frames.count;
}

uint32_t ZephyrPort::FreeMemoryBytes() {
#if K_HEAP_MEM_POOL_SIZE > 0 && defined(CONFIG_SYS_HEAP_RUNTIME_STATS)
  sys_memory_stats stats{};
  if (sys_heap_runtime_stats_get(&_system_heap.heap, &stats) == 0) return stats.free_bytes;
#endif
  return 0;
}

// --- Cryptography ------------------------------------------------------------------

namespace {
const uint8_t* Bytes(const std::byte* data) { return reinterpret_cast<const uint8_t*>(data); }
}  // namespace

void ZephyrPort::HashStart() {
  psa_hash_abort(&hash_);
  psa_hash_setup(&hash_, PSA_ALG_SHA_256);
}

void ZephyrPort::HashUpdate(pw::ConstByteSpan data) {
  psa_hash_update(&hash_, Bytes(data.data()), data.size());
}

void ZephyrPort::HashFinish(pw::span<std::byte, 32> sha256) {
  size_t size = 0;
  // An error in any step ends here too. All zeros match no real hash.
  if (psa_hash_finish(&hash_, reinterpret_cast<uint8_t*>(sha256.data()), sha256.size(), &size) !=
      PSA_SUCCESS) {
    std::fill(sha256.begin(), sha256.end(), std::byte{0});
  }
}

bool ZephyrPort::Verify(pw::span<const std::byte, 65> key, pw::span<const std::byte, 32> sha256,
                        pw::span<const std::byte, 64> signature) {
  psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
  psa_set_key_type(&attributes, PSA_KEY_TYPE_ECC_PUBLIC_KEY(PSA_ECC_FAMILY_SECP_R1));
  psa_set_key_bits(&attributes, 256);
  psa_set_key_usage_flags(&attributes, PSA_KEY_USAGE_VERIFY_HASH);
  psa_set_key_algorithm(&attributes, PSA_ALG_ECDSA(PSA_ALG_SHA_256));
  psa_key_id_t id = PSA_KEY_ID_NULL;
  if (psa_import_key(&attributes, Bytes(key.data()), key.size(), &id) != PSA_SUCCESS) return false;
  const bool valid = psa_verify_hash(id, PSA_ALG_ECDSA(PSA_ALG_SHA_256), Bytes(sha256.data()),
                                     sha256.size(), Bytes(signature.data()),
                                     signature.size()) == PSA_SUCCESS;
  psa_destroy_key(id);
  return valid;
}

}  // namespace zephyr

Port& GetPort() { return zephyr::port(); }

}  // namespace fwlaunch

#ifdef CONFIG_FWLAUNCH_FATAL_HANDLER
// Runs in place of Zephyr's own, which would stop the device for good.
extern "C" void k_sys_fatal_error_handler(unsigned int reason, const arch_esf* frame) {
  fwlaunch::zephyr::RecordFault(reason, frame);
  LOG_PANIC();
  sys_reboot(SYS_REBOOT_WARM);
}
#endif
