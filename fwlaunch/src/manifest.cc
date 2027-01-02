#include "manifest.h"

#include "device/v1/device.pwpb.h"
#include "pw_protobuf/decoder.h"

namespace fwlaunch {
namespace {
namespace proto = ::fwlaunch::device::v1::pwpb;

pw::ConstByteSpan Bytes(std::string_view text) {
  return pw::as_bytes(pw::span<const char>(text.data(), text.size()));
}

// The brand signs this text rather than the manifest, so its key can stay in
// its own build system.
bool BrandSignatureValid(Port& port, const Manifest& manifest) {
  static constexpr char kHex[] = "0123456789abcdef";
  char hex[64];
  for (size_t i = 0; i < 32; ++i) {
    hex[2 * i] = kHex[static_cast<uint8_t>(manifest.sha256[i]) >> 4];
    hex[2 * i + 1] = kHex[static_cast<uint8_t>(manifest.sha256[i]) & 15];
  }
  port.HashStart();
  for (std::string_view part :
       {std::string_view("fwlaunch-firmware-v1\n"), manifest.product_id, std::string_view("\n"),
        manifest.hardware, std::string_view("\n"), manifest.version, std::string_view("\n"),
        std::string_view(hex, sizeof(hex)), std::string_view("\n")}) {
    port.HashUpdate(Bytes(part));
  }
  std::byte digest[32];
  port.HashFinish(digest);
  return port.Verify(port.identity().brand_key, digest, manifest.brand_signature.first<64>());
}
}  // namespace

std::optional<uint32_t> VersionNumber(std::string_view version) {
  uint32_t parts[3] = {};
  size_t part = 0;
  size_t digits = 0;
  for (char c : version) {
    if (c == '.') {
      if (digits == 0 || ++part > 2) return std::nullopt;
      digits = 0;
    } else if (c >= '0' && c <= '9' && ++digits <= 4) {
      parts[part] = parts[part] * 10 + static_cast<uint32_t>(c - '0');
    } else {
      return std::nullopt;
    }
  }
  if (part != 2 || digits == 0 || parts[1] > 999 || parts[2] > 999 || parts[0] > 4000) {
    return std::nullopt;
  }
  return parts[0] * 1'000'000 + parts[1] * 1000 + parts[2];
}

bool ParseManifest(pw::ConstByteSpan bytes, std::string_view revision, Manifest& out) {
  using Fields = proto::Manifest::Fields;
  out = {};
  bool any_revision = false;
  pw::protobuf::Decoder decoder(bytes);
  pw::Status status;
  while ((status = decoder.Next()).ok()) {
    std::string_view text;
    switch (static_cast<Fields>(decoder.FieldNumber())) {
      case Fields::kReleaseId: status = decoder.ReadString(&out.release_id); break;
      case Fields::kProductId: status = decoder.ReadString(&out.product_id); break;
      case Fields::kHardware: status = decoder.ReadString(&out.hardware); break;
      case Fields::kRevisions:
        status = decoder.ReadString(&text);
        any_revision = true;
        out.revision_matches |= status.ok() && text == revision;
        break;
      case Fields::kVersion: status = decoder.ReadString(&out.version); break;
      case Fields::kVersionNumber: status = decoder.ReadUint32(&out.version_number); break;
      case Fields::kSize: status = decoder.ReadUint32(&out.size); break;
      case Fields::kSha256: status = decoder.ReadBytes(&out.sha256); break;
      case Fields::kUrl: status = decoder.ReadString(&out.url); break;
      case Fields::kExpiresAtMs: status = decoder.ReadUint64(&out.expires_at_ms); break;
      case Fields::kBrandSignature: status = decoder.ReadBytes(&out.brand_signature); break;
      case Fields::kMinimumVersionNumber:
        status = decoder.ReadUint32(&out.minimum_version_number);
        break;
      default: break;
    }
    if (!status.ok()) return false;
  }
  if (!any_revision) out.revision_matches = true;
  return status.IsOutOfRange() && out.release_id.size() <= kMaxIdBytes && !out.release_id.empty() &&
         out.version.size() <= kMaxVersionBytes;
}

UpdateFailure CheckManifest(Port& port, const DeviceFacts& device, pw::ConstByteSpan bytes,
                            pw::ConstByteSpan signature, const Manifest& manifest) {
  if (signature.size() != 64 || manifest.sha256.size() != 32 ||
      manifest.brand_signature.size() != 64 || manifest.size == 0) {
    return UpdateFailure::kManifestSignature;
  }
  port.HashStart();
  port.HashUpdate(bytes);
  std::byte digest[32];
  port.HashFinish(digest);
  if (!port.Verify(port.identity().platform_key, digest, signature.first<64>())) {
    return UpdateFailure::kManifestSignature;
  }
  // The number must match the text, because only the text is signed by the brand.
  if (VersionNumber(manifest.version) != manifest.version_number) {
    return UpdateFailure::kManifestSignature;
  }
  const uint64_t now = port.UnixTimeMs();
  if (now == 0 || now >= manifest.expires_at_ms) return UpdateFailure::kExpired;
  if (manifest.product_id != device.product_id || manifest.hardware != device.hardware ||
      !manifest.revision_matches) {
    return UpdateFailure::kWrongHardware;
  }
  if (manifest.version_number < device.running_version ||
      manifest.version_number < device.minimum_version ||
      manifest.version_number < manifest.minimum_version_number) {
    return UpdateFailure::kOldVersion;
  }
  if (!BrandSignatureValid(port, manifest)) return UpdateFailure::kBrandSignature;
  if (manifest.size > port.SpareCapacity()) return UpdateFailure::kFlash;
  return UpdateFailure::kNone;
}

}  // namespace fwlaunch
