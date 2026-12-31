// How names are looked up on a Thread network, apart from OpenThread itself, so the tests on a
// computer can check it.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace fwlaunch::zephyr {

using Ip6Bytes = std::array<uint8_t, 16>;

// One service from the Thread Network Data, as a border router publishes it.
struct ThreadService {
  uint32_t enterprise;
  uint8_t id;
  const uint8_t* service_data;
  size_t service_size;
  const uint8_t* server_data;
  size_t server_size;
  uint16_t rloc16;  // The border router's place in the mesh.
};

// The address of the DNS server in a border router, or nothing if the service is another kind.
// `mesh_prefix` is the first 8 bytes of the network's mesh-local addresses.
inline std::optional<Ip6Bytes> BorderRouterDns(const ThreadService& service,
                                               const uint8_t* mesh_prefix) {
  constexpr uint32_t kThreadGroup = 44970;
  constexpr uint8_t kAnycast = 0x5c;
  constexpr uint8_t kUnicast = 0x5d;
  constexpr uint16_t kServiceLocators = 0xfc10;

  if (service.enterprise != kThreadGroup || service.service_size == 0) return {};
  Ip6Bytes address{};
  // The address of a place in the mesh: the prefix, then 0000:00ff:fe00, then the place.
  const auto locator = [&](uint16_t place) {
    for (size_t i = 0; i < 8; ++i) address[i] = mesh_prefix[i];
    address[11] = 0xff;
    address[12] = 0xfe;
    address[14] = static_cast<uint8_t>(place >> 8);
    address[15] = static_cast<uint8_t>(place);
    return address;
  };
  const auto copy = [&](const uint8_t* bytes) {
    for (size_t i = 0; i < address.size(); ++i) address[i] = bytes[i];
    return address;
  };
  switch (service.service_data[0]) {
    case kAnycast:
      // A sequence number follows.
      if (service.service_size < 2) return {};
      return locator(static_cast<uint16_t>(kServiceLocators + service.id));
    case kUnicast:
      // An address and a port, in either place, or only a port. The port is for registering
      // names: DNS is always on 53.
      if (service.service_size >= 1 + 18) return copy(service.service_data + 1);
      if (service.server_size >= 18) return copy(service.server_data);
      if (service.server_size == 2) return locator(service.rloc16);
      return {};
    default:
      return {};
  }
}

// Whether to use a server's IPv4 addresses, through the border router's NAT64, before its IPv6
// ones. Many homes have no IPv6 to the internet. There, a server's IPv6 address leads nowhere.
inline bool PreferNat64(bool has_global_address, bool has_nat64) {
  return has_nat64 && !has_global_address;
}

// Addresses in 2000::/3 work on the whole internet.
inline bool IsGlobal(const uint8_t* address) { return (address[0] & 0xe0) == 0x20; }

}  // namespace fwlaunch::zephyr
