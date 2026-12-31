#include "thread_names.h"

#include <vector>

#include "pw_unit_test/framework.h"

namespace fwlaunch::zephyr {
namespace {

using Bytes = std::vector<uint8_t>;

constexpr uint8_t kMesh[8] = {0xfd, 1, 2, 3, 4, 5, 6, 7};
constexpr uint32_t kThreadGroup = 44970;

std::optional<Ip6Bytes> Dns(const Bytes& service, const Bytes& server,
                            uint32_t enterprise = kThreadGroup) {
  return BorderRouterDns({.enterprise = enterprise,
                          .id = 3,
                          .service_data = service.data(),
                          .service_size = service.size(),
                          .server_data = server.data(),
                          .server_size = server.size(),
                          .rloc16 = 0x6c00},
                         kMesh);
}

// 2001:db8::1 and port 53535.
const Bytes kAddressAndPort = {0x20, 1, 0xd, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0xd1, 0x1f};
const Ip6Bytes kAddress = {0x20, 1, 0xd, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};

TEST(BorderRouterDns, AddressInEitherPlace) {
  Bytes service = {0x5d};
  EXPECT_EQ(Dns(service, kAddressAndPort), kAddress);
  service.insert(service.end(), kAddressAndPort.begin(), kAddressAndPort.end());
  EXPECT_EQ(Dns(service, {}), kAddress);
  // Newer border routers add a version at the end.
  service.push_back(1);
  EXPECT_EQ(Dns(service, {}), kAddress);
}

TEST(BorderRouterDns, OnlyAPortMeansTheBorderRouterItself) {
  const Ip6Bytes expected = {0xfd, 1, 2, 3, 4, 5, 6, 7, 0, 0, 0, 0xff, 0xfe, 0, 0x6c, 0x00};
  EXPECT_EQ(Dns({0x5d}, {0xd1, 0x1f}), expected);
}

TEST(BorderRouterDns, AnycastUsesTheServiceNumber) {
  const Ip6Bytes expected = {0xfd, 1, 2, 3, 4, 5, 6, 7, 0, 0, 0, 0xff, 0xfe, 0, 0xfc, 0x13};
  EXPECT_EQ(Dns({0x5c, 9}, {}), expected);
}

TEST(BorderRouterDns, IgnoresOtherServicesAndBrokenOnes) {
  EXPECT_FALSE(Dns({0x01}, kAddressAndPort));  // Backbone router.
  EXPECT_FALSE(Dns({0x5d}, kAddressAndPort, 1));
  EXPECT_FALSE(Dns({}, kAddressAndPort));
  EXPECT_FALSE(Dns({0x5c}, {}));
  EXPECT_FALSE(Dns({0x5d}, {}));
  EXPECT_FALSE(Dns({0x5d, 0x20, 1}, {1, 2, 3}));
}

TEST(PreferNat64, OnlyWithoutIpv6ToTheInternet) {
  EXPECT_TRUE(PreferNat64(false, true));
  EXPECT_FALSE(PreferNat64(true, true));
  EXPECT_FALSE(PreferNat64(true, false));
  EXPECT_FALSE(PreferNat64(false, false));
}

TEST(IsGlobal, OnlyAddressesOfTheInternet) {
  EXPECT_TRUE(IsGlobal(kAddress.data()));
  const uint8_t private_address[16] = {0xfd};
  const uint8_t link_local[16] = {0xfe, 0x80};
  EXPECT_FALSE(IsGlobal(private_address));
  EXPECT_FALSE(IsGlobal(link_local));
}

}  // namespace
}  // namespace fwlaunch::zephyr
