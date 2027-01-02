#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

#include "fwlaunch/port.h"
#include "pw_bytes/span.h"

namespace fwlaunch {

inline constexpr size_t kMaxManifestBytes = 2048;
inline constexpr size_t kMaxIdBytes = 64;
inline constexpr size_t kMaxVersionBytes = 32;

// Same numbers as fwlaunch.device.v1.UpdateState and UpdateFailure.
enum class UpdateState : uint8_t {
  kNone = 0,
  kDownloading = 1,
  kInstalled = 2,
  kConfirmed = 3,
  kFailed = 4,
  kRolledBack = 5,
};
enum class UpdateFailure : uint8_t {
  kNone = 0,
  kManifestSignature = 1,
  kExpired = 2,
  kWrongHardware = 3,
  kOldVersion = 4,
  kDownload = 5,
  kHash = 6,
  kBrandSignature = 7,
  kFlash = 8,
  kSelfTest = 9,
  kNoPrevious = 10,
};

// Points into the bytes it was read from.
struct Manifest {
  std::string_view release_id;
  std::string_view product_id;
  std::string_view hardware;
  std::string_view version;
  std::string_view url;
  uint32_t version_number = 0;
  uint32_t minimum_version_number = 0;
  uint32_t size = 0;
  uint64_t expires_at_ms = 0;
  pw::ConstByteSpan sha256;
  pw::ConstByteSpan brand_signature;
  // Whether it lists this board's revision, or lists none.
  bool revision_matches = false;
};

// "2.10.3" becomes 2010003. Nothing for text that is not a version.
std::optional<uint32_t> VersionNumber(std::string_view version);

bool ParseManifest(pw::ConstByteSpan bytes, std::string_view revision, Manifest& out);

struct DeviceFacts {
  std::string_view product_id;
  std::string_view hardware;
  uint32_t running_version;
  uint32_t minimum_version;
};

// Checks both signatures and that the release is for this device, now.
// A device whose clock is not set treats every manifest as expired.
UpdateFailure CheckManifest(Port& port, const DeviceFacts& device, pw::ConstByteSpan bytes,
                            pw::ConstByteSpan signature, const Manifest& manifest);

}  // namespace fwlaunch
