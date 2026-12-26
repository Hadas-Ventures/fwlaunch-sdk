#include <sys/select.h>

#include <algorithm>

#include "esp_crt_bundle.h"
#include "esp_timer.h"
#include "internal.h"

namespace fwlaunch::esp_idf {
namespace {
constexpr int kTimeoutMs = 10'000;
}

pw::Result<Connection*> EspPort::Connect(ConnectionKind kind, std::string_view host,
                                         uint16_t port) {
  esp_tls_cfg_t tls{};
  tls.timeout_ms = kTimeoutMs;
  const std::string_view ca =
      kind == ConnectionKind::kPlatform ? config_.gateway_ca_pem : config_.download_ca_pem;
  if (kind == ConnectionKind::kPlainDownload) {
    tls.is_plain_tcp = true;
  } else if (!ca.empty()) {
    tls.cacert_buf = reinterpret_cast<const unsigned char*>(ca.data());
    tls.cacert_bytes = ca.size() + 1;  // PEM sizes include the zero at the end.
  } else {
    tls.crt_bundle_attach = esp_crt_bundle_attach;
  }
  if (kind == ConnectionKind::kPlatform) {
    tls.clientcert_buf = reinterpret_cast<const unsigned char*>(config_.certificate_pem.data());
    tls.clientcert_bytes = config_.certificate_pem.size() + 1;
    tls.clientkey_buf = reinterpret_cast<const unsigned char*>(config_.private_key_pem.data());
    tls.clientkey_bytes = config_.private_key_pem.size() + 1;
  }
  TlsConnection& connection = kind == ConnectionKind::kPlatform ? platform_ : download_;
  if (pw::Status status = connection.Open(host, port, tls); !status.ok()) return status;
  return static_cast<Connection*>(&connection);
}

pw::Status TlsConnection::Open(std::string_view host, uint16_t port, esp_tls_cfg_t& config) {
  Close();
  tls_ = esp_tls_init();
  if (tls_ == nullptr) return pw::Status::ResourceExhausted();
  if (esp_tls_conn_new_sync(host.data(), static_cast<int>(host.size()), port, &config, tls_) == 1) {
    return pw::OkStatus();
  }
  Close();
  return pw::Status::Unavailable();
}

bool TlsConnection::Wait(bool to_read, uint32_t wait_ms) {
  int fd = -1;
  if (esp_tls_get_conn_sockfd(tls_, &fd) != ESP_OK || fd < 0) return false;
  fd_set set;
  FD_ZERO(&set);
  FD_SET(fd, &set);
  timeval timeout{};
  timeout.tv_sec = static_cast<time_t>(wait_ms / 1000);
  timeout.tv_usec = static_cast<suseconds_t>(wait_ms % 1000 * 1000);
  return select(fd + 1, to_read ? &set : nullptr, to_read ? nullptr : &set, nullptr, &timeout) > 0;
}

pw::StatusWithSize TlsConnection::Read(pw::ByteSpan out, uint32_t wait_ms) {
  if (tls_ == nullptr) return pw::StatusWithSize::OutOfRange();
  // Part of a message may already be decrypted, which select() cannot see.
  if (esp_tls_get_bytes_avail(tls_) <= 0 && !Wait(true, wait_ms)) return pw::StatusWithSize(0);
  const ssize_t result = esp_tls_conn_read(tls_, out.data(), out.size());
  if (result > 0) return pw::StatusWithSize(static_cast<size_t>(result));
  if (result == ESP_TLS_ERR_SSL_WANT_READ || result == ESP_TLS_ERR_SSL_WANT_WRITE) {
    return pw::StatusWithSize(0);
  }
  return pw::StatusWithSize::OutOfRange();
}

pw::Status TlsConnection::Write(pw::ConstByteSpan data) {
  if (tls_ == nullptr) return pw::Status::OutOfRange();
  const int64_t deadline = esp_timer_get_time() + int64_t{kTimeoutMs} * 1000;
  while (!data.empty()) {
    const ssize_t result = esp_tls_conn_write(tls_, data.data(), data.size());
    if (result > 0) {
      data = data.subspan(static_cast<size_t>(result));
    } else if ((result != ESP_TLS_ERR_SSL_WANT_READ && result != ESP_TLS_ERR_SSL_WANT_WRITE) ||
               esp_timer_get_time() > deadline) {
      return pw::Status::Unavailable();
    } else {
      Wait(result == ESP_TLS_ERR_SSL_WANT_READ, 100);
    }
  }
  return pw::OkStatus();
}

void TlsConnection::Close() {
  if (tls_ != nullptr) esp_tls_conn_destroy(tls_);
  tls_ = nullptr;
}

}  // namespace fwlaunch::esp_idf
