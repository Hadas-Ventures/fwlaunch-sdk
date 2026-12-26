#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/tcp.h>
#include <openssl/err.h>
#include <openssl/x509v3.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>

#include "internal.h"

namespace fwlaunch::host {
namespace {
constexpr uint32_t kTimeoutMs = 10'000;
}

bool SocketConnection::Wait(short events, uint32_t wait_ms) {
  pollfd item{fd_, events, 0};
  int result;
  do {
    result = poll(&item, 1, static_cast<int>(wait_ms));
  } while (result < 0 && errno == EINTR);
  return result > 0;
}

pw::Status SocketConnection::Open(SSL_CTX* tls, const std::string& host, uint16_t port) {
  Close();
  addrinfo hints{};
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* found = nullptr;
  if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &found) != 0) {
    return pw::Status::Unavailable();
  }
  for (addrinfo* address = found; address != nullptr && fd_ < 0; address = address->ai_next) {
    fd_ = socket(address->ai_family, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd_ < 0) continue;
    int error = 0;
    socklen_t size = sizeof(error);
    if ((connect(fd_, address->ai_addr, address->ai_addrlen) != 0 && errno != EINPROGRESS) ||
        !Wait(POLLOUT, kTimeoutMs) ||
        getsockopt(fd_, SOL_SOCKET, SO_ERROR, &error, &size) != 0 || error != 0) {
      close(fd_);
      fd_ = -1;
    }
  }
  freeaddrinfo(found);
  if (fd_ < 0) return pw::Status::Unavailable();
  const int one = 1;
  setsockopt(fd_, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
  if (tls == nullptr) return pw::OkStatus();

  ssl_ = SSL_new(tls);
  SSL_set_fd(ssl_, fd_);
  in6_addr ignored;
  const bool is_address = inet_pton(AF_INET, host.c_str(), &ignored) == 1 ||
                          inet_pton(AF_INET6, host.c_str(), &ignored) == 1;
  // Check that the certificate is for the server we asked for.
  if (is_address) {
    X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(ssl_), host.c_str());
  } else {
    SSL_set_tlsext_host_name(ssl_, host.c_str());
    SSL_set1_host(ssl_, host.c_str());
  }
  while (true) {
    const int result = SSL_connect(ssl_);
    if (result == 1) return pw::OkStatus();
    const int error = SSL_get_error(ssl_, result);
    const bool waiting = (error == SSL_ERROR_WANT_READ && Wait(POLLIN, kTimeoutMs)) ||
                         (error == SSL_ERROR_WANT_WRITE && Wait(POLLOUT, kTimeoutMs));
    if (waiting) continue;
    std::fprintf(stderr, "[host] TLS to %s failed: %s\n", host.c_str(),
                 ERR_reason_error_string(ERR_peek_last_error()));
    ERR_clear_error();
    Close();
    return pw::Status::Unauthenticated();
  }
}

int SocketConnection::ReadSome(uint32_t wait_ms) {
  for (bool waited = false;; waited = true) {
    bool wants_more = false;
    if (ssl_ != nullptr) {
      ERR_clear_error();
      const int result = SSL_read(ssl_, buffer_.data(), static_cast<int>(buffer_.size()));
      if (result > 0) return result;
      wants_more = SSL_get_error(ssl_, result) == SSL_ERROR_WANT_READ;
    } else {
      const ssize_t result = recv(fd_, buffer_.data(), buffer_.size(), 0);
      if (result > 0) return static_cast<int>(result);
      wants_more = result < 0 && (errno == EAGAIN || errno == EINTR);
    }
    if (!wants_more) return -1;
    if (waited || !Wait(POLLIN, wait_ms)) return 0;
  }
}

pw::StatusWithSize SocketConnection::Read(pw::ByteSpan out, uint32_t wait_ms) {
  if (fd_ < 0) return pw::StatusWithSize::OutOfRange();
  if (start_ == end_) {
    const int size = ReadSome(wait_ms);
    if (size < 0) return pw::StatusWithSize::OutOfRange();
    start_ = 0;
    end_ = static_cast<size_t>(size);
  }
  const size_t size = std::min(out.size(), end_ - start_);
  std::memcpy(out.data(), buffer_.data() + start_, size);
  start_ += size;
  return pw::StatusWithSize(size);
}

pw::Status SocketConnection::Write(pw::ConstByteSpan data) {
  if (fd_ < 0) return pw::Status::OutOfRange();
  while (!data.empty()) {
    ssize_t result;
    bool wants_more;
    if (ssl_ != nullptr) {
      ERR_clear_error();
      result = SSL_write(ssl_, data.data(), static_cast<int>(data.size()));
      wants_more = result <= 0 &&
                   SSL_get_error(ssl_, static_cast<int>(result)) == SSL_ERROR_WANT_WRITE;
    } else {
      result = send(fd_, data.data(), data.size(), MSG_NOSIGNAL);
      wants_more = result < 0 && (errno == EAGAIN || errno == EINTR);
    }
    if (result > 0) {
      data = data.subspan(static_cast<size_t>(result));
    } else if (!wants_more || !Wait(POLLOUT, kTimeoutMs)) {
      return pw::Status::Unavailable();
    }
  }
  return pw::OkStatus();
}

void SocketConnection::Close() {
  if (ssl_ != nullptr) SSL_free(ssl_);
  if (fd_ >= 0) close(fd_);
  ssl_ = nullptr;
  fd_ = -1;
  start_ = end_ = 0;
}

}  // namespace fwlaunch::host
