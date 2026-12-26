#include <execinfo.h>
#include <link.h>
#include <openssl/ecdsa.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <thread>

#include "internal.h"

namespace fwlaunch {

Port& GetPort() { return host::port(); }

namespace host {
namespace {

const auto start_time = std::chrono::steady_clock::now();

SSL_CTX* NewTls() {
  SSL_CTX* tls = SSL_CTX_new(TLS_client_method());
  SSL_CTX_set_min_proto_version(tls, TLS1_2_VERSION);
  SSL_CTX_set_verify(tls, SSL_VERIFY_PEER, nullptr);
  SSL_CTX_set_mode(tls, SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
  return tls;
}

std::array<std::byte, 65> LoadPublicKey(const std::string& path) {
  std::array<std::byte, 65> out;
  size_t size = 0;
  FILE* file = std::fopen(path.c_str(), "r");
  if (file == nullptr) Fail("Cannot open " + path);
  EVP_PKEY* key = PEM_read_PUBKEY(file, nullptr, nullptr, nullptr);
  std::fclose(file);
  if (key == nullptr ||
      EVP_PKEY_get_octet_string_param(key, "encoded-pub-key",
                                      reinterpret_cast<unsigned char*>(out.data()), out.size(),
                                      &size) != 1 ||
      size != out.size() || out[0] != std::byte{4}) {
    Fail(path + " is not an uncompressed P-256 public key");
  }
  EVP_PKEY_free(key);
  return out;
}

// Where the program was loaded, so that addresses match its ELF file.
uint64_t LoadAddress() {
  uint64_t address = 0;
  dl_iterate_phdr(
      [](dl_phdr_info* info, size_t, void* out) {
        *static_cast<uint64_t*>(out) = info->dlpi_addr;
        return 1;  // The program itself comes first.
      },
      &address);
  return address;
}

}  // namespace

HostPort& port() {
  static HostPort instance;
  return instance;
}

void HostPort::Init(const Config& config) {
  config_ = config;
  mkdir(config_.state_dir.c_str(), 0700);
  slots_.Boot(config_.state_dir, config_.firmware_version);
  version_ = slots_.Header(slots_.active, "version");

  platform_key_ = LoadPublicKey(config_.platform_key_file);
  brand_key_ = LoadPublicKey(config_.brand_key_file);
  identity_.device_id = config_.device_id;
  identity_.product_id = config_.product_id;
  identity_.gateway_host = config_.gateway_host;
  identity_.gateway_port = config_.gateway_port;
  identity_.firmware_version = version_;
  identity_.hardware = config_.hardware;
  identity_.revision = config_.revision;
  identity_.allow_plain_downloads = true;

  platform_tls_ = NewTls();
  if (SSL_CTX_load_verify_locations(platform_tls_, config_.ca_file.c_str(), nullptr) != 1) {
    Fail("Cannot read " + config_.ca_file);
  }
  if (SSL_CTX_use_certificate_chain_file(platform_tls_, config_.cert_file.c_str()) != 1 ||
      SSL_CTX_use_PrivateKey_file(platform_tls_, config_.key_file.c_str(), SSL_FILETYPE_PEM) != 1 ||
      SSL_CTX_check_private_key(platform_tls_) != 1) {
    Fail("The device's certificate and key do not match or cannot be read");
  }
  download_tls_ = NewTls();
  SSL_CTX_set_default_verify_paths(download_tls_);
  // Lets a test use its own file server.
  SSL_CTX_load_verify_locations(download_tls_, config_.ca_file.c_str(), nullptr);
}

uint64_t HostPort::UptimeMs() {
  return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::steady_clock::now() - start_time)
                                   .count());
}

uint64_t HostPort::UnixTimeMs() {
  return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::system_clock::now().time_since_epoch())
                                   .count());
}

uint32_t HostPort::Random() {
  uint32_t value = 0;
  RAND_bytes(reinterpret_cast<unsigned char*>(&value), sizeof(value));
  return value;
}

void HostPort::SleepMs(uint32_t ms) {
  std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

pw::Status HostPort::StartThread(void (*run)(void*), void* context) {
  std::thread(run, context).detach();
  return pw::OkStatus();
}

size_t HostPort::Backtrace(pw::span<uint64_t> out) {
  void* frames[32];
  const int count = backtrace(frames, 32);
  const uint64_t base = LoadAddress();
  size_t used = 0;
  // Skip this function itself.
  for (int i = 1; i < count && used < out.size(); ++i) {
    const auto address = reinterpret_cast<uint64_t>(frames[i]);
    out[used++] = address >= base ? address - base : address;
  }
  return used;
}

uint32_t HostPort::FreeMemoryBytes() {
  const uint64_t bytes = static_cast<uint64_t>(sysconf(_SC_AVPHYS_PAGES)) *
                         static_cast<uint64_t>(sysconf(_SC_PAGESIZE));
  return static_cast<uint32_t>(std::min<uint64_t>(bytes, UINT32_MAX));
}

pw::Result<Connection*> HostPort::Connect(ConnectionKind kind, std::string_view host,
                                          uint16_t port) {
  SocketConnection& connection = kind == ConnectionKind::kPlatform ? platform_ : download_;
  SSL_CTX* tls = kind == ConnectionKind::kPlatform   ? platform_tls_
                 : kind == ConnectionKind::kDownload ? download_tls_
                                                     : nullptr;
  if (pw::Status status = connection.Open(tls, std::string(host), port); !status.ok()) {
    return status;
  }
  return static_cast<Connection*>(&connection);
}

void HostPort::HashStart() {
  if (hash_ == nullptr) hash_ = EVP_MD_CTX_new();
  EVP_DigestInit_ex(hash_, EVP_sha256(), nullptr);
}

void HostPort::HashUpdate(pw::ConstByteSpan data) {
  EVP_DigestUpdate(hash_, data.data(), data.size());
}

void HostPort::HashFinish(pw::span<std::byte, 32> sha256) {
  EVP_DigestFinal_ex(hash_, reinterpret_cast<unsigned char*>(sha256.data()), nullptr);
}

bool HostPort::Verify(pw::span<const std::byte, 65> key, pw::span<const std::byte, 32> sha256,
                      pw::span<const std::byte, 64> signature) {
  const auto* raw = reinterpret_cast<const unsigned char*>(signature.data());
  ECDSA_SIG* parts = ECDSA_SIG_new();
  ECDSA_SIG_set0(parts, BN_bin2bn(raw, 32, nullptr), BN_bin2bn(raw + 32, 32, nullptr));
  unsigned char* der = nullptr;
  const int der_size = i2d_ECDSA_SIG(parts, &der);
  ECDSA_SIG_free(parts);

  EVP_PKEY* public_key = nullptr;
  EVP_PKEY_CTX* context = EVP_PKEY_CTX_new_from_name(nullptr, "EC", nullptr);
  char group[] = "P-256";
  OSSL_PARAM fields[] = {
      OSSL_PARAM_utf8_string("group", group, sizeof(group) - 1),
      OSSL_PARAM_octet_string("pub", const_cast<std::byte*>(key.data()), key.size()),
      OSSL_PARAM_END,
  };
  bool valid = der_size > 0 && EVP_PKEY_fromdata_init(context) == 1 &&
               EVP_PKEY_fromdata(context, &public_key, EVP_PKEY_PUBLIC_KEY, fields) == 1;
  if (valid) {
    EVP_PKEY_CTX* verify = EVP_PKEY_CTX_new(public_key, nullptr);
    valid = EVP_PKEY_verify_init(verify) == 1 &&
            EVP_PKEY_verify(verify, der, static_cast<size_t>(der_size),
                            reinterpret_cast<const unsigned char*>(sha256.data()),
                            sha256.size()) == 1;
    EVP_PKEY_CTX_free(verify);
  }
  EVP_PKEY_CTX_free(context);
  EVP_PKEY_free(public_key);
  OPENSSL_free(der);
  return valid;
}

}  // namespace host
}  // namespace fwlaunch
