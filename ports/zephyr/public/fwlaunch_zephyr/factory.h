// What the factory writes to each device: who it is, and whom to trust. `fwlaunch factory`
// writes it, and the device reads it with ReadFactory(). None of it is in the firmware, so
// every device runs the same image.
//
// It goes in a partition with the node label factory_partition, of at least 8 KiB, which the
// firmware never writes:
//
//   &flash0 { partitions {
//     factory_partition: partition@3e0000 {
//       compatible = "zephyr,mapped-partition";
//       label = "factory";
//       reg = <0x3e0000 DT_SIZE_K(8)>;
//     };
//   }; };
//
// The partition starts with the 8 letters FWLFACT1, then the fields of Factory, one after
// another, each with the room named there. Text ends with a zero byte, and unused bytes are zero.
// Wi-Fi is not in it: the owner of the device chooses that.
#pragma once

#include <array>
#include <cstddef>
#include <string_view>

#include "fwlaunch_zephyr/zephyr.h"

namespace fwlaunch::zephyr {

inline constexpr std::string_view kFactoryMark = "FWLFACT1";

// A zero byte follows each text in memory too, so data() is a C string.
struct Factory {
  std::string_view device_id;     // Room for 65 bytes in the partition
  std::string_view product_id;    // 65
  std::string_view revision;      // 17
  std::string_view certificate;   // 2048, PEM
  std::string_view private_key;   // 512, PEM, PKCS #8
  std::array<std::byte, 65> platform_key;
  std::array<std::byte, 65> brand_key;
  std::string_view gateway_host;  // 128
  // Certificate authorities for the gateway and the download server, as PEM. Empty means
  // the firmware's own.
  std::string_view ca;            // 1024
  std::string_view time_server;   // 128
};

// Null if the partition is missing, does not hold factory data of this kind, or has more text
// than CONFIG_FWLAUNCH_FACTORY_TEXT_BYTES.
const Factory* ReadFactory();

// The settings for Init(). When the factory gave no certificate authority, the platform is checked
// against `roots` and downloads against `download_roots`, or `roots` if that is empty. Give each
// only what it needs: a connection keeps a copy of its roots in mbedTLS's heap.
Config ConfigFrom(const Factory& factory, std::string_view roots,
                  std::string_view download_roots = {});

}  // namespace fwlaunch::zephyr
