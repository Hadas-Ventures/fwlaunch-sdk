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

namespace fwlaunch::zephyr {
namespace {

constexpr int kTimeoutMs = 10'000;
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
  char service[6];
  if (host.size() >= sizeof(name)) return pw::Status::InvalidArgument();
  std::memcpy(name, host.data(), host.size());
  name[host.size()] = '\0';
  std::snprintf(service, sizeof(service), "%u", port);
  zsock_addrinfo hints{};
  hints.ai_socktype = NET_SOCK_STREAM;
  zsock_addrinfo* found = nullptr;
  if (zsock_getaddrinfo(name, service, &hints, &found) != 0) return pw::Status::Unavailable();

  for (const zsock_addrinfo* address = found; address != nullptr; address = address->ai_next) {
    fd_ = zsock_socket(address->ai_family, NET_SOCK_STREAM,
                       tag ? int{NET_IPPROTO_TLS_1_2} : int{NET_IPPROTO_TCP});
    if (fd_ < 0) continue;
    // Without these the server would not be checked, so a failure ends the attempt.
    const int check = ZSOCK_TLS_PEER_VERIFY_REQUIRED;
    const bool ready =
        tag == nullptr ||
        (zsock_setsockopt(fd_, ZSOCK_SOL_TLS, ZSOCK_TLS_SEC_TAG_LIST, tag, sizeof(*tag)) == 0 &&
         zsock_setsockopt(fd_, ZSOCK_SOL_TLS, ZSOCK_TLS_HOSTNAME, name, host.size() + 1) == 0 &&
         zsock_setsockopt(fd_, ZSOCK_SOL_TLS, ZSOCK_TLS_PEER_VERIFY, &check, sizeof(check)) == 0);
    if (ready && zsock_connect(fd_, address->ai_addr, address->ai_addrlen) == 0) break;
    Close();
  }
  zsock_freeaddrinfo(found);
  return fd_ >= 0 ? pw::OkStatus() : pw::Status::Unavailable();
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
