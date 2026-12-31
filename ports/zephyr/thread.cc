#include "fwlaunch_zephyr/thread.h"

#include <cstring>

#include <openthread.h>
#include <openthread/dns_client.h>
#include <openthread/ip6.h>
#include <openthread/nat64.h>
#include <openthread/netdata.h>
#include <openthread/thread.h>

#include "internal.h"
#include "thread_names.h"

namespace fwlaunch::zephyr {
namespace {

// A sleeping radio or a busy mesh can lose a question, so each is asked twice.
constexpr uint32_t kAnswerMs = 3'000;
constexpr uint8_t kTries = 2;
// No new question after this. The connection to the platform waits while a download connects.
constexpr int64_t kGiveUpMs = 10'000;

// Google's public DNS, for border routers that offer none.
constexpr char kPublicDns4[] = "8.8.8.8";
constexpr char kPublicDns6[] = "2001:4860:4860::8888";

static_assert(sizeof(otIp6Address) == sizeof(Ip6Bytes));

class OpenThreadLock {
 public:
  OpenThreadLock() { openthread_mutex_lock(); }
  ~OpenThreadLock() { openthread_mutex_unlock(); }
  OpenThreadLock(const OpenThreadLock&) = delete;
  OpenThreadLock& operator=(const OpenThreadLock&) = delete;
};

// The functions below that take an instance need the lock.

bool HasNat64(otInstance* instance) {
  const otIp4Address any{};
  otIp6Address ignored;
  return otNat64SynthesizeIp6Address(instance, &any, &ignored) == OT_ERROR_NONE;
}

bool HasGlobalAddress(otInstance* instance) {
  for (const otNetifAddress* address = otIp6GetUnicastAddresses(instance); address != nullptr;
       address = address->mNext) {
    if (address->mValid && address->mPreferred && IsGlobal(address->mAddress.mFields.m8)) return true;
  }
  return false;
}

bool FindBorderRouterDns(otInstance* instance, otIp6Address& out) {
  otNetworkDataIterator iterator = OT_NETWORK_DATA_ITERATOR_INIT;
  otServiceConfig service;
  while (otNetDataGetNextService(instance, &iterator, &service) == OT_ERROR_NONE) {
    const auto address = BorderRouterDns(
        {.enterprise = service.mEnterpriseNumber,
         .id = service.mServiceId,
         .service_data = service.mServiceData,
         .service_size = service.mServiceDataLength,
         .server_data = service.mServerConfig.mServerData,
         .server_size = service.mServerConfig.mServerDataLength,
         .rloc16 = service.mServerConfig.mRloc16},
        otThreadGetMeshLocalPrefix(instance)->m8);
    if (!address) continue;
    std::memcpy(&out, address->data(), address->size());
    return true;
  }
  return false;
}

bool Synthesize(otInstance* instance, const char* ip4_text, otIp6Address& out) {
  otIp4Address ip4;
  return otIp4AddressFromString(ip4_text, &ip4) == OT_ERROR_NONE &&
         otNat64SynthesizeIp6Address(instance, &ip4, &out) == OT_ERROR_NONE;
}

// The border router first: it knows the home's own names, and a home may block the others.
enum Server : unsigned { kBorderRouter, kPublicOverNat64, kPublicOverIp6, kServers };

bool FindServer(otInstance* instance, unsigned server, otIp6Address& out) {
  switch (server) {
    case kBorderRouter:
      return FindBorderRouterDns(instance, out);
    case kPublicOverNat64:
      return Synthesize(instance, kPublicDns4, out);
    default:
      return HasGlobalAddress(instance) &&
             otIp6AddressFromString(kPublicDns6, &out) == OT_ERROR_NONE;
  }
}

struct Answer {
  k_sem done;
  pw::span<otIp6Address> out;
  size_t count = 0;
};

// OpenThread always calls this, also when nobody answers or the network goes away.
void OnAnswer(otError error, const otDnsAddressResponse* response, void* context) {
  Answer& answer = *static_cast<Answer*>(context);
  if (error == OT_ERROR_NONE) {
    while (answer.count < answer.out.size() &&
           otDnsAddressResponseGetAddress(response, static_cast<uint16_t>(answer.count),
                                          &answer.out[answer.count], nullptr) == OT_ERROR_NONE) {
      ++answer.count;
    }
  }
  k_sem_give(&answer.done);
}

// Asks one server for a host's IPv6 addresses, or for its IPv4 addresses as seen through NAT64.
size_t Ask(const otIp6Address& server, const char* host, bool nat64, pw::span<otIp6Address> out) {
  otDnsQueryConfig config{};
  config.mServerSockAddr.mAddress = server;
  config.mServerSockAddr.mPort = 53;
  config.mResponseTimeout = kAnswerMs;
  config.mMaxTxAttempts = kTries;
  config.mRecursionFlag = OT_DNS_FLAG_RECURSION_DESIRED;
  config.mNat64Mode = nat64 ? OT_DNS_NAT64_ALLOW : OT_DNS_NAT64_DISALLOW;
  Answer answer{.done = {}, .out = out};
  k_sem_init(&answer.done, 0, 1);
  {
    OpenThreadLock lock;
    otInstance* instance = openthread_get_default_instance();
    const otError error =
        nat64 ? otDnsClientResolveIp4Address(instance, host, OnAnswer, &answer, &config)
              : otDnsClientResolveAddress(instance, host, OnAnswer, &answer, &config);
    if (error != OT_ERROR_NONE) return 0;
  }
  k_sem_take(&answer.done, K_FOREVER);
  return answer.count;
}

size_t Lookup(const char* host, bool nat64, int64_t deadline, pw::span<otIp6Address> out) {
  // The server that last answered. Two threads may write it at once, which does no harm.
  static volatile unsigned last_good = kBorderRouter;
  const unsigned first = last_good;
  for (unsigned i = 0; i < kServers; ++i) {
    if (k_uptime_get() > deadline) return 0;
    const unsigned server = (first + i) % kServers;
    otIp6Address address;
    {
      OpenThreadLock lock;
      if (!FindServer(openthread_get_default_instance(), server, address)) continue;
    }
    if (const size_t count = Ask(address, host, nat64, out); count > 0) {
      last_good = server;
      return count;
    }
  }
  return 0;
}

void ToSocketAddress(const otIp6Address& address, uint16_t port, net_sockaddr_in6& out) {
  out = {};
  out.sin6_family = NET_AF_INET6;
  out.sin6_port = net_htons(port);
  std::memcpy(&out.sin6_addr, &address, sizeof(address));
}

}  // namespace

size_t FindOverThread(const char* host, uint16_t port, pw::span<net_sockaddr_in6> out) {
  if (out.empty()) return 0;
  bool nat64_first;
  bool has_nat64;
  {
    OpenThreadLock lock;
    otInstance* instance = openthread_get_default_instance();
    if (otThreadGetDeviceRole(instance) < OT_DEVICE_ROLE_CHILD) return 0;
    otIp6Address address;
    if (otIp6AddressFromString(host, &address) == OT_ERROR_NONE ||
        Synthesize(instance, host, address)) {
      ToSocketAddress(address, port, out[0]);
      return 1;
    }
    has_nat64 = HasNat64(instance);
    nat64_first = PreferNat64(HasGlobalAddress(instance), has_nat64);
  }
  const int64_t deadline = k_uptime_get() + kGiveUpMs;
  size_t count = 0;
  for (const bool nat64 : {nat64_first, !nat64_first}) {
    if (nat64 && !has_nat64) continue;
    // With NAT64 and no IPv6 to the internet, the other addresses lead nowhere.
    if (!nat64 && nat64_first && count > 0) break;
    otIp6Address address[1];
    if (count < out.size() && Lookup(host, nat64, deadline, address) > 0) {
      ToSocketAddress(address[0], port, out[count++]);
    }
  }
  return count;
}

bool ResolveOverThread(const char* host, uint16_t port, net_sockaddr_in6& out) {
  return FindOverThread(host, port, pw::span(&out, 1)) > 0;
}

ThreadReach GetThreadReach() {
  OpenThreadLock lock;
  otInstance* instance = openthread_get_default_instance();
  ThreadReach reach;
  reach.attached = otThreadGetDeviceRole(instance) >= OT_DEVICE_ROLE_CHILD;
  if (!reach.attached) return reach;
  otIp6Address ignored;
  reach.nat64 = HasNat64(instance);
  reach.global_ipv6 = HasGlobalAddress(instance);
  reach.dns = FindBorderRouterDns(instance, ignored);
  return reach;
}

}  // namespace fwlaunch::zephyr
