#pragma once

#include <cstdint>
#include <string_view>

#include "fwlaunch/port.h"

namespace fwlaunch {

// Reads part of a file over HTTP/1.1, starting at any offset.
class Download {
 public:
  explicit Download(Port& port) : port_(port) {}
  ~Download() { Close(); }

  // Connects and sends the request. `size` is the expected size of the file.
  pw::Status Open(std::string_view url, uint32_t offset, uint32_t size);
  bool open() const { return connection_ != nullptr; }
  // OK with size 0 means nothing arrived yet. PermissionDenied means the server
  // refused the link, usually because it expired. DeadlineExceeded means nothing
  // arrived for so long that the connection must be dead.
  pw::StatusWithSize Read(pw::ByteSpan out, uint32_t wait_ms);
  void Close();

 private:
  pw::StatusWithSize Receive(pw::ByteSpan out, uint32_t wait_ms);
  pw::Status ReadHeaders(uint32_t wait_ms);
  pw::Status HeaderLine(std::string_view line);

  Port& port_;
  Connection* connection_ = nullptr;
  uint32_t offset_ = 0;
  uint32_t size_ = 0;
  uint64_t heard_ms_ = 0;  // When something last arrived.
  uint32_t skip_ = 0;  // Bytes to ignore if the server sent the whole file.
  int status_ = 0;
  bool in_body_ = false;
  bool range_ok_ = false;
  size_t line_size_ = 0;
  char line_[256];
};

}  // namespace fwlaunch
