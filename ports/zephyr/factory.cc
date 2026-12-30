#include "fwlaunch_zephyr/factory.h"

#include <cstring>

#include <zephyr/devicetree.h>
#include <zephyr/storage/flash_map.h>

namespace fwlaunch::zephyr {

static_assert(alignof(Factory) == 1);
// `fwlaunch factory` writes exactly this many bytes after the mark.
static_assert(sizeof(Factory) == 4117);

const Factory* ReadFactory() {
#if PARTITION_EXISTS(factory_partition)
  static Factory factory;
  static bool read = false;
  if (read) return &factory;
  const flash_area* area = nullptr;
  if (flash_area_open(PARTITION_ID(factory_partition), &area) != 0) return nullptr;
  char mark[kFactoryMark.size()];
  const bool ok = flash_area_read(area, 0, mark, sizeof(mark)) == 0 &&
                  std::string_view(mark, sizeof(mark)) == kFactoryMark &&
                  flash_area_read(area, sizeof(mark), &factory, sizeof(factory)) == 0;
  flash_area_close(area);
  if (!ok) return nullptr;
  // Text always ends, even if the factory filled a field.
  factory.device_id[sizeof(factory.device_id) - 1] = '\0';
  factory.product_id[sizeof(factory.product_id) - 1] = '\0';
  factory.revision[sizeof(factory.revision) - 1] = '\0';
  factory.certificate[sizeof(factory.certificate) - 1] = '\0';
  factory.private_key[sizeof(factory.private_key) - 1] = '\0';
  factory.gateway_host[sizeof(factory.gateway_host) - 1] = '\0';
  factory.ca[sizeof(factory.ca) - 1] = '\0';
  factory.time_server[sizeof(factory.time_server) - 1] = '\0';
  read = true;
  return &factory;
#else
  return nullptr;
#endif
}

Config ConfigFrom(const Factory& factory, std::string_view roots,
                  std::string_view download_roots) {
  const bool own = factory.ca[0] != '\0';
  const std::string_view ca = own ? std::string_view(factory.ca) : roots;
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
