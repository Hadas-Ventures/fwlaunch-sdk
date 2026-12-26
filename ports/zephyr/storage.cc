// Values in Zephyr's settings, and firmware in the two slots that MCUboot already knows
// how to try and return from.
#include <algorithm>
#include <cstdio>
#include <cstring>

#include <bootutil/bootutil_public.h>
#include <zephyr/dfu/mcuboot.h>
#include <zephyr/drivers/flash.h>
#include <zephyr/settings/settings.h>

#include "internal.h"

#if !defined(CONFIG_MCUBOOT_BOOTLOADER_MODE_SWAP_USING_MOVE) && \
    !defined(CONFIG_MCUBOOT_BOOTLOADER_MODE_SWAP_SCRATCH)
#error "Set SB_CONFIG_MCUBOOT_MODE_SWAP_USING_MOVE=y in sysbuild.conf, so a bad update can be undone"
#endif
#ifdef CONFIG_MCUBOOT_BOOTLOADER_NO_DOWNGRADE
#error "The platform must be able to return devices to an older version"
#endif

namespace fwlaunch::zephyr {
namespace {

// There while the spare slot holds unfinished firmware, which may look complete.
constexpr char kUnfinished[] = "fwlaunch/unfinished";

constexpr uint8_t kRunningId = PARTITION_ID(slot0_partition);
constexpr uint8_t kSpareId = PARTITION_ID(slot1_partition);

pw::Status ToStatus(int error) { return error == 0 ? pw::OkStatus() : pw::Status::Internal(); }

// Every kind of settings storage takes values up to SETTINGS_MAX_VAL_LEN. A longer one is
// split into parts. There are two sets of parts, and the head says which one counts. Writing
// the head last makes the whole change happen at once.
struct Head {
  uint8_t set;  // 0 means the value itself follows.
  uint8_t reserved;
  uint16_t size;
};
struct Record {
  Head head;
  std::byte value[SETTINGS_MAX_VAL_LEN - sizeof(Head)];
};
static_assert(sizeof(Record) == SETTINGS_MAX_VAL_LEN);
constexpr size_t kPartBytes = SETTINGS_MAX_VAL_LEN;

struct Name {
  explicit Name(Key key) {
    std::snprintf(text, sizeof(text), "fwlaunch/v%u", static_cast<unsigned>(key));
  }
  Name(Key key, unsigned set, size_t part) {
    std::snprintf(text, sizeof(text), "fwlaunch/p%u-%u-%u", static_cast<unsigned>(key), set,
                  static_cast<unsigned>(part));
  }
  char text[32];
};

constexpr size_t Parts(size_t size) { return (size + kPartBytes - 1) / kPartBytes; }

// False if there is no usable value.
bool ReadRecord(Key key, Record& record) {
  const ssize_t size = settings_load_one(Name(key).text, &record, sizeof(record));
  return size >= static_cast<ssize_t>(sizeof(Head)) &&
         (record.head.set != 0 || record.head.size == size - sizeof(Head));
}

void DeleteParts(Key key, const Head& head) {
  if (head.set == 0) return;
  for (size_t part = 0; part < Parts(head.size); ++part) {
    settings_delete(Name(key, head.set, part).text);
  }
}

template <size_t kSize>
bool ReadVersion(uint8_t slot, char (&out)[kSize]) {
  mcuboot_img_header header{};
  if (boot_read_bank_header(slot, &header, sizeof(header)) != 0) return false;
  const mcuboot_img_sem_ver& version = header.h.v1.sem_ver;
  std::snprintf(out, kSize, "%u.%u.%u", version.major, version.minor, version.revision);
  return true;
}

// Whether blocks of kFlashBlockBytes can be erased one by one.
bool BlocksFit(const flash_area* area) {
  for (uint32_t offset : {uint32_t{0}, static_cast<uint32_t>(area->fa_size) - 1}) {
    flash_pages_info page;
    if (flash_get_page_info_by_offs(flash_area_get_device(area),
                                    static_cast<off_t>(area->fa_off + offset), &page) != 0 ||
        kFlashBlockBytes % page.size != 0) {
      return false;
    }
  }
  return true;
}

}  // namespace

bool ZephyrPort::InitStorage() {
  if (settings_subsys_init() != 0 || flash_area_open(kSpareId, &spare_) != 0) return false;
  const ssize_t trailer = boot_get_trailer_status_offset(spare_->fa_size);
  if (trailer < static_cast<ssize_t>(2 * kFlashBlockBytes) || !BlocksFit(spare_)) return false;
  // MCUboot needs one free block to move firmware out of the way.
  capacity_ = static_cast<uint32_t>(trailer) / kFlashBlockBytes * kFlashBlockBytes - kFlashBlockBytes;
  uint8_t value = 0;
  unfinished_ = settings_load_one(kUnfinished, &value, sizeof(value)) > 0;
  return ReadVersion(kRunningId, running_version_);
}

// --- Values ----------------------------------------------------------------------

pw::StatusWithSize ZephyrPort::Load(Key key, pw::ByteSpan out) {
  Record record;
  if (!ReadRecord(key, record)) return pw::StatusWithSize::NotFound();
  const size_t size = record.head.size;
  if (size > out.size()) return pw::StatusWithSize::ResourceExhausted();
  if (record.head.set == 0) {
    std::memcpy(out.data(), record.value, size);
    return pw::StatusWithSize(size);
  }
  for (size_t part = 0; part < Parts(size); ++part) {
    const size_t at = part * kPartBytes;
    const size_t wanted = std::min(kPartBytes, size - at);
    const ssize_t got =
        settings_load_one(Name(key, record.head.set, part).text, out.data() + at, wanted);
    if (got != static_cast<ssize_t>(wanted)) return pw::StatusWithSize::Internal();
  }
  return pw::StatusWithSize(size);
}

pw::Status ZephyrPort::Save(Key key, pw::ConstByteSpan value) {
  if (value.size() > kMaxStoredBytes) return pw::Status::InvalidArgument();
  Record record;
  const Head old = ReadRecord(key, record) ? record.head : Head{};
  size_t size = sizeof(Head);
  if (value.size() <= sizeof(record.value)) {
    record.head = {.set = 0, .reserved = 0, .size = static_cast<uint16_t>(value.size())};
    std::memcpy(record.value, value.data(), value.size());
    size += value.size();
  } else {
    const uint8_t set = old.set == 1 ? 2 : 1;
    for (size_t part = 0; part < Parts(value.size()); ++part) {
      const size_t at = part * kPartBytes;
      const size_t bytes = std::min(kPartBytes, value.size() - at);
      if (settings_save_one(Name(key, set, part).text, value.data() + at, bytes) != 0) {
        return pw::Status::Internal();
      }
    }
    record.head = {.set = set, .reserved = 0, .size = static_cast<uint16_t>(value.size())};
  }
  if (settings_save_one(Name(key).text, &record, size) != 0) return pw::Status::Internal();
  DeleteParts(key, old);
  return pw::OkStatus();
}

pw::Status ZephyrPort::Erase(Key key) {
  Record record;
  if (!ReadRecord(key, record)) return pw::OkStatus();
  if (settings_delete(Name(key).text) != 0) return pw::Status::Internal();
  DeleteParts(key, record.head);
  return pw::OkStatus();
}

// --- Slots -----------------------------------------------------------------------

pw::Status ZephyrPort::ClearSpare() {
  const uint8_t yes = 1;
  if (!unfinished_ && settings_save_one(kUnfinished, &yes, sizeof(yes)) != 0) {
    return pw::Status::Internal();
  }
  unfinished_ = true;
  // Without its first bytes, nothing can start this slot. The end is where MCUboot keeps
  // whether to try it.
  if (flash_area_erase(spare_, 0, kFlashBlockBytes) != 0) return pw::Status::Internal();
  const uint32_t end = capacity_ + kFlashBlockBytes;
  return ToStatus(flash_area_erase(spare_, static_cast<off_t>(end), spare_->fa_size - end));
}

pw::Status ZephyrPort::WriteSpare(uint32_t offset, pw::ConstByteSpan data) {
  if (offset + data.size() > capacity_) return pw::Status::OutOfRange();
  if (flash_area_erase(spare_, static_cast<off_t>(offset), kFlashBlockBytes) != 0) {
    return pw::Status::Internal();
  }
  // Flash is written a few bytes at a time, so fill up the last few.
  alignas(8) std::byte last[32];
  const size_t unit = flash_area_align(spare_);
  if (unit > sizeof(last)) return pw::Status::Unimplemented();
  const size_t whole = data.size() / unit * unit;
  if (whole > 0 && flash_area_write(spare_, static_cast<off_t>(offset), data.data(), whole) != 0) {
    return pw::Status::Internal();
  }
  if (whole == data.size()) return pw::OkStatus();
  std::fill(std::begin(last), std::end(last), std::byte{0xFF});
  std::copy(data.begin() + static_cast<ptrdiff_t>(whole), data.end(), last);
  return ToStatus(flash_area_write(spare_, static_cast<off_t>(offset + whole), last, unit));
}

pw::Status ZephyrPort::ReadSpare(uint32_t offset, pw::ByteSpan out) {
  return ToStatus(flash_area_read(spare_, static_cast<off_t>(offset), out.data(), out.size()));
}

SpareSlot ZephyrPort::spare() {
  if (SpareVersion().empty()) return SpareSlot::kEmpty;
  // After going back, MCUboot leaves a note about it next to the running firmware.
  boot_swap_state state{};
  if (boot_read_swap_state_by_id(kRunningId, &state) != 0) return SpareSlot::kEmpty;
  return state.magic == BOOT_MAGIC_GOOD && state.swap_type == BOOT_SWAP_TYPE_REVERT
             ? SpareSlot::kRejected
             : SpareSlot::kReady;
}

std::string_view ZephyrPort::SpareVersion() {
  if (unfinished_ || !ReadVersion(kSpareId, spare_version_)) return {};
  return spare_version_;
}

pw::Status ZephyrPort::TrySpare(uint32_t) {
  if (unfinished_ && settings_delete(kUnfinished) != 0) return pw::Status::Internal();
  unfinished_ = false;
  // The boot loader checks the image before it starts it.
  return ToStatus(boot_request_upgrade(BOOT_UPGRADE_TEST));
}

pw::Status ZephyrPort::UseSpare() {
  if (spare() != SpareSlot::kReady) return pw::Status::FailedPrecondition();
  return ToStatus(boot_request_upgrade(BOOT_UPGRADE_PERMANENT));
}

bool ZephyrPort::OnTrial() { return !boot_is_img_confirmed(); }

pw::Status ZephyrPort::ConfirmRunning() { return ToStatus(boot_write_img_confirmed()); }

}  // namespace fwlaunch::zephyr
