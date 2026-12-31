#include <cerrno>
#include <cstdio>
#include <cstring>

#include "internal.h"

// Zephyr's own values for these are too small. A Kconfig file cannot raise them for you.
#if CONFIG_MBEDTLS_SSL_IN_CONTENT_LEN < 16384
#error "Set CONFIG_MBEDTLS_SSL_IN_CONTENT_LEN=16384. File servers send that much at a time"
#endif
#if CONFIG_MBEDTLS_HEAP_SIZE < 70000
#error "Set CONFIG_MBEDTLS_HEAP_SIZE=80000, for a connection to the platform and a download"
#endif
#if defined(CONFIG_FWLAUNCH_OPENTHREAD) && CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT < 32
#error "Set CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT=32. Two TLS connections and OpenThread share them"
#endif

namespace fwlaunch::zephyr {
namespace {

#ifdef CONFIG_FWLAUNCH_OPENTHREAD
constexpr int kTimeoutMs = 30'000;  // Thread is slow, and slower through several devices.
#else
constexpr int kTimeoutMs = 10'000;
#endif
constexpr sec_tag_t kPlatformTag = CONFIG_FWLAUNCH_TLS_TAG;
constexpr sec_tag_t kDownloadTag = CONFIG_FWLAUNCH_TLS_TAG + 1;

bool Add(sec_tag_t tag, tls_credential_type type, std::string_view pem) {
  // PEM sizes include the zero at the end.
  const int error = tls_credential_add(tag, type, pem.data(), pem.size() + 1);
  return error == 0 || error == -EEXIST;
}

}  // namespace

bool ZephyrPort::InitCredentials() {
  return Add(kPlatformTag, TLS_CREDENTIAL_CA_CERTIFICATE, config_.gateway_ca_pem) &&
         Add(kPlatformTag, TLS_CREDENTIAL_PUBLIC_CERTIFICATE, config_.certificate_pem) &&
         Add(kPlatformTag, TLS_CREDENTIAL_PRIVATE_KEY, config_.private_key_pem) &&
         Add(kDownloadTag, TLS_CREDENTIAL_CA_CERTIFICATE, config_.download_ca_pem);
}

pw::Result<Connection*> ZephyrPort::Connect(ConnectionKind kind, std::string_view host,
                                            uint16_t port) {
  SocketConnection& connection = kind == ConnectionKind::kPlatform ? platform_ : download_;
  const sec_tag_t* tag = kind == ConnectionKind::kPlatform   ? &kPlatformTag
                         : kind == ConnectionKind::kDownload ? &kDownloadTag
                                                             : nullptr;
  if (pw::Status status = connection.Open(host, port, tag); !status.ok()) return status;
  return static_cast<Connection*>(&connection);
}

pw::Status SocketConnection::Open(std::string_view host, uint16_t port, const sec_tag_t* tag) {
  Close();
  char name[128];
  if (host.size() >= sizeof(name)) return pw::Status::InvalidArgument();
  std::memcpy(name, host.data(), host.size());
  name[host.size()] = '\0';
#ifdef CONFIG_FWLAUNCH_OPENTHREAD
  net_sockaddr_in6 addresses[2];
  const size_t count = FindOverThread(name, port, addresses);
  for (size_t i = 0; i < count && fd_ < 0; ++i) {
    TryAddress(reinterpret_cast<const net_sockaddr*>(&addresses[i]), sizeof(addresses[i]), name,
               tag);
  }
#else
  char service[6];
  std::snprintf(service, sizeof(service), "%u", port);
  zsock_addrinfo hints{};
  hints.ai_socktype = NET_SOCK_STREAM;
  zsock_addrinfo* found = nullptr;
  if (zsock_getaddrinfo(name, service, &hints, &found) != 0) return pw::Status::Unavailable();
  for (const zsock_addrinfo* address = found; address != nullptr && fd_ < 0;
       address = address->ai_next) {
    TryAddress(address->ai_addr, address->ai_addrlen, name, tag);
  }
  zsock_freeaddrinfo(found);
#endif
  return fd_ >= 0 ? pw::OkStatus() : pw::Status::Unavailable();
}

// Leaves fd_ open if it worked.
void SocketConnection::TryAddress(const net_sockaddr* address, net_socklen_t size,
                                  const char* name, const sec_tag_t* tag) {
  fd_ = zsock_socket(address->sa_family, NET_SOCK_STREAM,
                     tag ? int{NET_IPPROTO_TLS_1_2} : int{NET_IPPROTO_TCP});
  if (fd_ < 0) return;
#ifdef CONFIG_NET_TCP_KEEPALIVE
  // The platform's connection has its own pings. Without this, a download whose border router
  // restarted would wait for ever.
  if (tag == nullptr || *tag != kPlatformTag) {
    const int on = 1;
    zsock_setsockopt(fd_, ZSOCK_SOL_SOCKET, ZSOCK_SO_KEEPALIVE, &on, sizeof(on));
  }
#endif
  // Without these the server would not be checked, so a failure ends the attempt.
  const int check = ZSOCK_TLS_PEER_VERIFY_REQUIRED;
  const bool ready =
      tag == nullptr ||
      (zsock_setsockopt(fd_, ZSOCK_SOL_TLS, ZSOCK_TLS_SEC_TAG_LIST, tag, sizeof(*tag)) == 0 &&
       zsock_setsockopt(fd_, ZSOCK_SOL_TLS, ZSOCK_TLS_HOSTNAME, name, std::strlen(name) + 1) == 0 &&
       zsock_setsockopt(fd_, ZSOCK_SOL_TLS, ZSOCK_TLS_PEER_VERIFY, &check, sizeof(check)) == 0);
  if (!ready || zsock_connect(fd_, address, size) != 0) Close();
}

pw::StatusWithSize SocketConnection::Read(pw::ByteSpan out, uint32_t wait_ms) {
  if (fd_ < 0) return pw::StatusWithSize::OutOfRange();
  // For TLS, this also sees data that is already decrypted.
  zsock_pollfd waiting{.fd = fd_, .events = ZSOCK_POLLIN, .revents = 0};
  const int ready = zsock_poll(&waiting, 1, static_cast<int>(wait_ms));
  if (ready == 0) return pw::StatusWithSize(0);
  if (ready < 0) return pw::StatusWithSize::OutOfRange();
  const ssize_t result = zsock_recv(fd_, out.data(), out.size(), ZSOCK_MSG_DONTWAIT);
  if (result > 0) return pw::StatusWithSize(static_cast<size_t>(result));
  if (result < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return pw::StatusWithSize(0);
  return pw::StatusWithSize::OutOfRange();
}

pw::Status SocketConnection::Write(pw::ConstByteSpan data) {
  if (fd_ < 0) return pw::Status::OutOfRange();
  const int64_t deadline = k_uptime_get() + kTimeoutMs;
  while (!data.empty()) {
    const ssize_t result = zsock_send(fd_, data.data(), data.size(), ZSOCK_MSG_DONTWAIT);
    if (result > 0) {
      data = data.subspan(static_cast<size_t>(result));
    } else if ((result < 0 && errno != EAGAIN && errno != EWOULDBLOCK) ||
               k_uptime_get() > deadline) {
      return pw::Status::Unavailable();
    } else {
      zsock_pollfd waiting{.fd = fd_, .events = ZSOCK_POLLOUT, .revents = 0};
      zsock_poll(&waiting, 1, 100);
    }
  }
  return pw::OkStatus();
}

void SocketConnection::Close() {
  if (fd_ >= 0) zsock_close(fd_);
  fd_ = -1;
}

}  // namespace fwlaunch::zephyr
