#include "download.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "pw_status/try.h"

namespace fwlaunch {
namespace {

// A connection can die without a word, for example when the Wi-Fi goes away. TLS gives
// nothing until a whole record arrived, up to 16 KB, so a slow network needs time.
constexpr uint32_t kSilenceMs = 60'000;

bool StartsWithIgnoringCase(std::string_view text, std::string_view lower) {
  if (text.size() < lower.size()) return false;
  for (size_t i = 0; i < lower.size(); ++i) {
    char c = text[i];
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    if (c != lower[i]) return false;
  }
  return true;
}

// Reads digits from the front of `text`. False if there are none or too many.
bool TakeNumber(std::string_view& text, uint32_t& out) {
  uint64_t value = 0;
  size_t i = 0;
  while (i < text.size() && text[i] >= '0' && text[i] <= '9' && i < 10) {
    value = value * 10 + static_cast<uint64_t>(text[i++] - '0');
  }
  if (i == 0 || value > UINT32_MAX) return false;
  text.remove_prefix(i);
  out = static_cast<uint32_t>(value);
  return true;
}

pw::ConstByteSpan Bytes(std::string_view text) {
  return pw::as_bytes(pw::span<const char>(text.data(), text.size()));
}

}  // namespace

pw::Status Download::Open(std::string_view url, uint32_t offset, uint32_t size) {
  Close();
  // Anything else could add lines to the request.
  for (char c : url) {
    if (c <= ' ' || c > '~') return pw::Status::InvalidArgument();
  }
  ConnectionKind kind;
  uint32_t port;
  if (url.starts_with("https://")) {
    url.remove_prefix(8);
    kind = ConnectionKind::kDownload;
    port = 443;
  } else if (url.starts_with("http://") && port_.identity().allow_plain_downloads) {
    url.remove_prefix(7);
    kind = ConnectionKind::kPlainDownload;
    port = 80;
  } else {
    return pw::Status::InvalidArgument();
  }
  const size_t slash = url.find('/');
  if (slash == std::string_view::npos) return pw::Status::InvalidArgument();
  const std::string_view authority = url.substr(0, slash);
  std::string_view path = url.substr(slash);
  path = path.substr(0, path.find('#'));
  std::string_view host = authority;
  if (const size_t colon = authority.find(':'); colon != std::string_view::npos) {
    host = authority.substr(0, colon);
    std::string_view digits = authority.substr(colon + 1);
    if (!TakeNumber(digits, port) || !digits.empty() || port == 0 || port > 65535) {
      return pw::Status::InvalidArgument();
    }
  }
  if (host.empty() || host.find('@') != std::string_view::npos) {
    return pw::Status::InvalidArgument();
  }

  offset_ = offset;
  size_ = size;
  skip_ = 0;
  status_ = 0;
  in_body_ = range_ok_ = false;
  line_size_ = 0;
  PW_TRY_ASSIGN(connection_, port_.Connect(kind, host, static_cast<uint16_t>(port)));

  char range[64];
  const int range_size = std::snprintf(range, sizeof(range), "\r\nRange: bytes=%lu-%lu\r\n",
                                       static_cast<unsigned long>(offset),
                                       static_cast<unsigned long>(size - 1));
  for (std::string_view part :
       {std::string_view("GET "), path, std::string_view(" HTTP/1.1\r\nHost: "), authority,
        std::string_view(range, static_cast<size_t>(range_size)),
        std::string_view("User-Agent: fwlaunch-device\r\nAccept-Encoding: identity\r\n"
                         "Connection: close\r\n\r\n")}) {
    if (pw::Status status = connection_->Write(Bytes(part)); !status.ok()) {
      Close();
      return status;
    }
  }
  heard_ms_ = port_.UptimeMs();
  return pw::OkStatus();
}

pw::StatusWithSize Download::Receive(pw::ByteSpan out, uint32_t wait_ms) {
  const pw::StatusWithSize result = connection_->Read(out, wait_ms);
  if (!result.ok()) return result;
  const uint64_t now = port_.UptimeMs();
  if (result.size() > 0) {
    heard_ms_ = now;
  } else if (now - heard_ms_ >= kSilenceMs) {
    return pw::StatusWithSize::DeadlineExceeded();
  }
  return result;
}

pw::Status Download::HeaderLine(std::string_view line) {
  if (status_ == 0) {
    // "HTTP/1.1 206 Partial Content"
    uint32_t code = 0;
    if (!line.starts_with("HTTP/1.") || line.size() < 12) return pw::Status::DataLoss();
    line.remove_prefix(9);
    if (!TakeNumber(line, code)) return pw::Status::DataLoss();
    status_ = static_cast<int>(code);
    return pw::OkStatus();
  }
  if (StartsWithIgnoringCase(line, "transfer-encoding:")) return pw::Status::Unimplemented();
  if (StartsWithIgnoringCase(line, "content-range: bytes ")) {
    line.remove_prefix(21);
    uint32_t first = 0;
    if (!TakeNumber(line, first) || first != offset_) return pw::Status::DataLoss();
    range_ok_ = true;
  }
  return pw::OkStatus();
}

pw::Status Download::ReadHeaders(uint32_t wait_ms) {
  // One byte at a time, so no part of the firmware is read by mistake. The port
  // buffers underneath.
  while (true) {
    std::byte next;
    const pw::StatusWithSize result = Receive(pw::ByteSpan(&next, 1), wait_ms);
    if (!result.ok()) return result.status();
    if (result.size() == 0) return pw::Status::Unavailable();
    const char c = static_cast<char>(next);
    if (c != '\n') {
      // Long lines are cut. None of the headers used here are long.
      if (c != '\r' && line_size_ < sizeof(line_)) line_[line_size_++] = c;
      continue;
    }
    const std::string_view line(line_, line_size_);
    line_size_ = 0;
    if (!line.empty()) {
      PW_TRY(HeaderLine(line));
      continue;
    }
    if (status_ >= 100 && status_ < 200) {
      status_ = 0;  // An interim answer. The real one follows.
      continue;
    }
    if (status_ == 401 || status_ == 403 || status_ == 404 || status_ == 410) {
      return pw::Status::PermissionDenied();
    }
    if (status_ == 200) {
      skip_ = offset_;
    } else if (status_ != 206 || !range_ok_) {
      return pw::Status::DataLoss();
    }
    in_body_ = true;
    return pw::OkStatus();
  }
}

pw::StatusWithSize Download::Read(pw::ByteSpan out, uint32_t wait_ms) {
  if (connection_ == nullptr) return pw::StatusWithSize::FailedPrecondition();
  if (!in_body_) {
    const pw::Status status = ReadHeaders(wait_ms);
    if (status.IsUnavailable()) return pw::StatusWithSize(0);
    if (!status.ok()) {
      Close();
      return pw::StatusWithSize(status, 0);
    }
  }
  const size_t wanted = skip_ > 0 ? std::min<size_t>(skip_, out.size()) : out.size();
  const pw::StatusWithSize result = Receive(out.first(wanted), wait_ms);
  if (!result.ok()) {
    Close();
    return pw::StatusWithSize(result.status(), 0);
  }
  if (skip_ > 0) {
    skip_ -= static_cast<uint32_t>(result.size());
    return pw::StatusWithSize(0);
  }
  return result;
}

void Download::Close() {
  if (connection_ != nullptr) connection_->Close();
  connection_ = nullptr;
}

}  // namespace fwlaunch
