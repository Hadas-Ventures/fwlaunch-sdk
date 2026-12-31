// Reaching servers over a Thread network, with CONFIG_FWLAUNCH_OPENTHREAD. The SDK uses this
// for its own connections. Your firmware can use it for others, such as a time server.
//
// Thread carries only IPv6. A server that has only an IPv4 address, such as fwlaunch.com, is
// reached through NAT64 in the border router, which Thread 1.4 asks every border router to have.
#pragma once

#include <cstdint>

struct net_sockaddr_in6;

namespace fwlaunch::zephyr {

// Finds a server's address by its name, or by an address as text. Waits for the answer, so do
// not call it from OpenThread's callbacks. False if the network gives no way to reach the server.
bool ResolveOverThread(const char* host, uint16_t port, net_sockaddr_in6& out);

// What the Thread network offers right now.
struct ThreadReach {
  bool attached = false;
  bool nat64 = false;        // A border router translates to IPv4.
  bool global_ipv6 = false;  // This device has an address that works on the internet.
  bool dns = false;          // A border router offers DNS.
};
ThreadReach GetThreadReach();

}  // namespace fwlaunch::zephyr
