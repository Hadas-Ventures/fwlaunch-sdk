#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <fstream>
#include <sstream>

#include "internal.h"

namespace fwlaunch::host {
namespace {
constexpr char kMagic[] = "FWLAUNCH-IMAGE 1";
}

std::string ReadFile(const std::string& path) {
  std::ifstream file(path, std::ios::binary);
  std::ostringstream text;
  text << file.rdbuf();
  return text.str();
}

bool WriteFile(const std::string& path, const void* data, size_t size) {
  const std::string temporary = path + ".new";
  const int fd = open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  if (fd < 0) return false;
  bool ok = write(fd, data, size) == static_cast<ssize_t>(size) && fsync(fd) == 0;
  ok = close(fd) == 0 && ok;
  return ok && rename(temporary.c_str(), path.c_str()) == 0;
}

// --- Slots -----------------------------------------------------------------------

std::string Slots::Header(int slot, const std::string& name) const {
  std::ifstream file(Path(slot), std::ios::binary);
  std::string line;
  if (!std::getline(file, line) || line != kMagic) return "";
  // The header ends at the first empty line.
  for (int i = 0; i < 32 && std::getline(file, line) && !line.empty(); ++i) {
    if (line.starts_with(name + "=")) return line.substr(name.size() + 1);
  }
  return "";
}

bool Slots::Save() {
  std::ostringstream text;
  text << active << ' ' << trial << ' ' << static_cast<int>(spare) << ' ' << next << '\n';
  const std::string line = text.str();
  return WriteFile(dir_ + "/boot", line.data(), line.size());
}

void Slots::ReadSpareVersion() {
  spare_version = spare == SpareSlot::kEmpty ? "" : Header(1 - active, "version");
}

void Slots::Boot(const std::string& dir, const std::string& first_version) {
  dir_ = dir;
  if (std::ifstream file(dir_ + "/boot"); file) {
    int saved_spare = 0;
    file >> active >> trial >> saved_spare >> next;
    active = active == 1 ? 1 : 0;
    spare = static_cast<SpareSlot>(saved_spare);
  } else {
    const std::string image = std::string(kMagic) + "\nversion=" + first_version + "\n\n";
    if (!WriteFile(Path(0), image.data(), image.size())) Fail("Cannot write to " + dir_);
  }
  if (next == 't' && Header(1 - active, "version").empty()) {
    spare = SpareSlot::kRejected;  // Not something that can start.
  } else if (next != 'n') {
    active = 1 - active;
    trial = next == 't';
    spare = SpareSlot::kReady;
  } else if (trial) {
    // It restarted before confirming that it works.
    active = 1 - active;
    trial = false;
    spare = SpareSlot::kRejected;
  }
  next = 'n';
  if (!Save()) Fail("Cannot write to " + dir_);
  ReadSpareVersion();
}

pw::Status HostPort::ClearSpare() {
  slots_.spare = SpareSlot::kEmpty;
  slots_.spare_version.clear();
  if (!slots_.Save()) return pw::Status::Internal();
  const int fd = open(slots_.Path(1 - slots_.active).c_str(),
                      O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  if (fd < 0) return pw::Status::Internal();
  close(fd);
  return pw::OkStatus();
}

pw::Status HostPort::WriteSpare(uint32_t offset, pw::ConstByteSpan data) {
  const int fd = open(slots_.Path(1 - slots_.active).c_str(), O_WRONLY | O_CLOEXEC);
  if (fd < 0) return pw::Status::Internal();
  const bool ok = pwrite(fd, data.data(), data.size(), offset) == static_cast<ssize_t>(data.size());
  close(fd);
  return ok ? pw::OkStatus() : pw::Status::Internal();
}

pw::Status HostPort::ReadSpare(uint32_t offset, pw::ByteSpan out) {
  const int fd = open(slots_.Path(1 - slots_.active).c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) return pw::Status::Internal();
  const bool ok = pread(fd, out.data(), out.size(), offset) == static_cast<ssize_t>(out.size());
  close(fd);
  return ok ? pw::OkStatus() : pw::Status::Internal();
}

pw::Status HostPort::TrySpare(uint32_t size) {
  if (truncate(slots_.Path(1 - slots_.active).c_str(), size) != 0) return pw::Status::Internal();
  slots_.next = 't';
  slots_.spare = SpareSlot::kReady;
  return slots_.Save() ? pw::OkStatus() : pw::Status::Internal();
}

pw::Status HostPort::UseSpare() {
  if (slots_.spare != SpareSlot::kReady) return pw::Status::FailedPrecondition();
  slots_.next = 'u';
  return slots_.Save() ? pw::OkStatus() : pw::Status::Internal();
}

pw::Status HostPort::ConfirmRunning() {
  slots_.trial = false;
  if (slots_.Save()) return pw::OkStatus();
  slots_.trial = true;
  return pw::Status::Internal();
}

// --- Settings --------------------------------------------------------------------

std::string HostPort::KeyPath(Key key) const {
  return config_.state_dir + "/setting" + std::to_string(static_cast<int>(key));
}

pw::StatusWithSize HostPort::Load(Key key, pw::ByteSpan out) {
  std::ifstream file(KeyPath(key), std::ios::binary);
  if (!file) return pw::StatusWithSize::NotFound();
  file.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(out.size()));
  return pw::StatusWithSize(static_cast<size_t>(file.gcount()));
}

pw::Status HostPort::Save(Key key, pw::ConstByteSpan value) {
  return WriteFile(KeyPath(key), value.data(), value.size()) ? pw::OkStatus()
                                                             : pw::Status::Internal();
}

pw::Status HostPort::Erase(Key key) {
  return unlink(KeyPath(key).c_str()) == 0 || errno == ENOENT ? pw::OkStatus()
                                                              : pw::Status::Internal();
}

}  // namespace fwlaunch::host
