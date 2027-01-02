#include "fwlaunch_zephyr/factory.h"

#include <zephyr/devicetree.h>
#include <zephyr/storage/flash_map.h>

#include "pw_bytes/span.h"
#include "pw_span/span.h"

#define PW_LOG_MODULE_NAME "FWLAUNCH"
#include "pw_log/log.h"

namespace fwlaunch::zephyr {
namespace {

// Reads the fields one after another, and keeps only the text there is.
class Reader {
 public:
  explicit Reader(const flash_area* area) : area_(area) {}
  bool ok() const { return ok_; }

  void Bytes(pw::ByteSpan out) {
    ok_ = ok_ && flash_area_read(area_, offset_, out.data(), out.size()) == 0;
    offset_ += static_cast<off_t>(out.size());
  }
  std::string_view Text(size_t room) {
    static char text[CONFIG_FWLAUNCH_FACTORY_TEXT_BYTES];
    const size_t start = used_;
    for (size_t at = 0; ok_; ++used_) {
      if (used_ == sizeof(text)) {
        PW_LOG_ERROR("Raise CONFIG_FWLAUNCH_FACTORY_TEXT_BYTES");
        ok_ = false;
        break;
      }
      // Text always ends, even if the factory filled the field.
      char part = '\0';
      if (at + 1 < room) ok_ = flash_area_read(area_, offset_ + at, &part, 1) == 0;
      text[used_] = part;
      if (part == '\0') break;
      ++at;
    }
    offset_ += static_cast<off_t>(room);
    if (!ok_) return {};
    return {&text[start], used_++ - start};
  }

 private:
  const flash_area* area_;
  off_t offset_ = 0;
  size_t used_ = 0;
  bool ok_ = true;
};

}  // namespace

const Factory* ReadFactory() {
#if PARTITION_EXISTS(factory_partition)
  static Factory factory;
  static bool read = false;
  if (read) return &factory;
  const flash_area* area = nullptr;
  if (flash_area_open(PARTITION_ID(factory_partition), &area) != 0) return nullptr;
  Reader reader(area);
  std::array<char, kFactoryMark.size()> mark;
  reader.Bytes(pw::as_writable_bytes(pw::span(mark)));
  if (reader.ok() && std::string_view(mark.data(), mark.size()) == kFactoryMark) {
    // `fwlaunch factory` writes these, in this order.
    factory.device_id = reader.Text(65);
    factory.product_id = reader.Text(65);
    factory.revision = reader.Text(17);
    factory.certificate = reader.Text(2048);
    factory.private_key = reader.Text(512);
    reader.Bytes(factory.platform_key);
    reader.Bytes(factory.brand_key);
    factory.gateway_host = reader.Text(128);
    factory.ca = reader.Text(1024);
    factory.time_server = reader.Text(128);
    read = reader.ok();
  }
  flash_area_close(area);
  return read ? &factory : nullptr;
#else
  return nullptr;
#endif
}

Config ConfigFrom(const Factory& factory, std::string_view roots,
                  std::string_view download_roots) {
  const bool own = !factory.ca.empty();
  const std::string_view ca = own ? factory.ca : roots;
  const std::string_view download_ca = own || download_roots.empty() ? ca : download_roots;
  return {
      .device_id = factory.device_id,
      .certificate_pem = factory.certificate,
      .private_key_pem = factory.private_key,
      .platform_key = factory.platform_key,
      .brand_key = factory.brand_key,
      .gateway_host = factory.gateway_host,
      .gateway_ca_pem = ca,
      .download_ca_pem = download_ca,
      .product_id = factory.product_id,
      .revision = factory.revision,
  };
}

}  // namespace fwlaunch::zephyr
