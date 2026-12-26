// Settings in NVS, and firmware in the two app slots that ESP-IDF's boot loader
// already knows how to try and return from.
#include <algorithm>
#include <cstdio>
#include <cstring>

#include "esp_ota_ops.h"
#include "internal.h"

#ifndef CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
#error "Set CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y, so a bad update can be undone"
#endif

namespace fwlaunch::esp_idf {
namespace {

// Set while the spare slot holds unfinished firmware, which may look complete.
constexpr char kUnfinished[] = "unfinished";
// Set when the next start should keep the spare slot's firmware without a trial.
constexpr char kKeep[] = "keep";

pw::Status ToStatus(esp_err_t error) {
  return error == ESP_OK ? pw::OkStatus() : pw::Status::Internal();
}

struct SettingName {
  explicit SettingName(Key key) { std::snprintf(text, sizeof(text), "s%u", static_cast<unsigned>(key)); }
  char text[8];
};

esp_ota_img_states_t State(const esp_partition_t* slot) {
  esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
  esp_ota_get_state_partition(slot, &state);
  return state;
}

}  // namespace

bool EspPort::InitStorage() {
  if (nvs_open("fwlaunch", NVS_READWRITE, &settings_) != ESP_OK) return false;
  spare_ = esp_ota_get_next_update_partition(nullptr);
  if (spare_ == nullptr || spare_ == esp_ota_get_running_partition()) return false;
  if (Flag(kKeep)) {
    // The boot loader always starts with a trial. This firmware passed its own
    // long ago, so running at all is enough.
    if (OnTrial() && !ConfirmRunning().ok()) return false;
    if (!SetFlag(kKeep, false).ok()) return false;
  }
  return true;
}

bool EspPort::Flag(const char* name) {
  uint8_t value = 0;
  return nvs_get_u8(settings_, name, &value) == ESP_OK && value != 0;
}

pw::Status EspPort::SetFlag(const char* name, bool on) {
  if (Flag(name) == on) return pw::OkStatus();
  if (nvs_set_u8(settings_, name, on ? 1 : 0) != ESP_OK) return pw::Status::Internal();
  return ToStatus(nvs_commit(settings_));
}

// --- Settings --------------------------------------------------------------------

pw::StatusWithSize EspPort::Load(Key key, pw::ByteSpan out) {
  size_t size = out.size();
  const esp_err_t error = nvs_get_blob(settings_, SettingName(key).text, out.data(), &size);
  if (error == ESP_ERR_NVS_NOT_FOUND) return pw::StatusWithSize::NotFound();
  return error == ESP_OK ? pw::StatusWithSize(size) : pw::StatusWithSize::Internal();
}

pw::Status EspPort::Save(Key key, pw::ConstByteSpan value) {
  // NVS keeps the old value until the new one is complete.
  if (nvs_set_blob(settings_, SettingName(key).text, value.data(), value.size()) != ESP_OK) {
    return pw::Status::Internal();
  }
  return ToStatus(nvs_commit(settings_));
}

pw::Status EspPort::Erase(Key key) {
  const esp_err_t error = nvs_erase_key(settings_, SettingName(key).text);
  if (error == ESP_ERR_NVS_NOT_FOUND) return pw::OkStatus();
  return error == ESP_OK ? ToStatus(nvs_commit(settings_)) : pw::Status::Internal();
}

// --- Slots -----------------------------------------------------------------------

pw::Status EspPort::ClearSpare() {
  if (pw::Status status = SetFlag(kUnfinished, true); !status.ok()) return status;
  // Without its first bytes, nothing can start this slot.
  return ToStatus(esp_partition_erase_range(spare_, 0, kFlashBlockBytes));
}

pw::Status EspPort::WriteSpare(uint32_t offset, pw::ConstByteSpan data) {
  static_assert(kFlashBlockBytes == 4096, "A flash sector");
  if (esp_partition_erase_range(spare_, offset, kFlashBlockBytes) != ESP_OK) {
    return pw::Status::Internal();
  }
  // Encrypted flash is written 16 bytes at a time, so fill up the last few.
  const size_t whole = data.size() / 16 * 16;
  if (esp_partition_write(spare_, offset, data.data(), whole) != ESP_OK) {
    return pw::Status::Internal();
  }
  if (whole == data.size()) return pw::OkStatus();
  alignas(4) std::byte last[16];
  std::fill(std::begin(last), std::end(last), std::byte{0xFF});
  std::copy(data.begin() + static_cast<ptrdiff_t>(whole), data.end(), last);
  return ToStatus(esp_partition_write(spare_, offset + whole, last, sizeof(last)));
}

pw::Status EspPort::ReadSpare(uint32_t offset, pw::ByteSpan out) {
  return ToStatus(esp_partition_read(spare_, offset, out.data(), out.size()));
}

SpareSlot EspPort::spare() {
  esp_app_desc_t description;
  if (Flag(kUnfinished) || esp_ota_get_partition_description(spare_, &description) != ESP_OK) {
    return SpareSlot::kEmpty;
  }
  const esp_ota_img_states_t state = State(spare_);
  return state == ESP_OTA_IMG_INVALID || state == ESP_OTA_IMG_ABORTED ? SpareSlot::kRejected
                                                                      : SpareSlot::kReady;
}

std::string_view EspPort::SpareVersion() {
  esp_app_desc_t description;
  if (Flag(kUnfinished) || esp_ota_get_partition_description(spare_, &description) != ESP_OK) {
    return {};
  }
  const size_t size = strnlen(description.version, sizeof(description.version));
  std::memcpy(spare_version_, description.version, size);
  return {spare_version_, size};
}

pw::Status EspPort::TrySpare(uint32_t) {
  if (pw::Status status = SetFlag(kUnfinished, false); !status.ok()) return status;
  // Also checks the image, and its signature when secure boot is on.
  return ToStatus(esp_ota_set_boot_partition(spare_));
}

pw::Status EspPort::UseSpare() {
  if (spare() != SpareSlot::kReady) return pw::Status::FailedPrecondition();
  if (pw::Status status = SetFlag(kKeep, true); !status.ok()) return status;
  return ToStatus(esp_ota_set_boot_partition(spare_));
}

bool EspPort::OnTrial() {
  return State(esp_ota_get_running_partition()) == ESP_OTA_IMG_PENDING_VERIFY;
}

pw::Status EspPort::ConfirmRunning() {
  return ToStatus(esp_ota_mark_app_valid_cancel_rollback());
}

}  // namespace fwlaunch::esp_idf
