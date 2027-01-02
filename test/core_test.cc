#include <cstdio>
#include <limits>
#include <memory>
#include <optional>

#include "check_in.h"
#include "core.h"
#include "device/v1/device.pwpb.h"
#include "dusk.fwlaunch.h"
#include "dusk.rpc.pb.h"
#include "fake_port.h"
#include "pb_decode.h"
#include "pb_encode.h"
#include "pw_protobuf/decoder.h"
#include "pw_rpc/internal/hash.h"
#include "pw_rpc/internal/packet.h"
#include "pw_tokenizer/hash.h"
#include "pw_unit_test/framework.h"
#include "pw_unit_test/simple_printing_event_handler.h"

namespace fwlaunch {

namespace proto = ::fwlaunch::device::v1::pwpb;
using Kind = proto::DeviceMessage::Fields;

// The SDK's own logs go through these. The tests below use their own ports.
Port& GetPort() {
  static FakePort port;
  return port;
}

constexpr flags::Definition kFlags[] = {
    {1, 100, 40, 100},
    {2, 40000, 5000, 90000},
    {7, 1, 0, 1},
    {8, 0, -10, 10},
    {9, flags::FromFloat(0.5f), flags::FromFloat(-1.5f), flags::FromFloat(2.0f),
     flags::Type::kFloat}};
constexpr Product kProduct{"compiled_in", kFlags};
const Product& GetProduct() { return kProduct; }

namespace {

// One message from the device, with its fields by number.
struct Message {
  Kind kind;
  Bytes body;

  std::vector<Bytes> All(uint32_t number) const {
    std::vector<Bytes> out;
    pw::protobuf::Decoder decoder(body);
    while (decoder.Next().ok()) {
      pw::ConstByteSpan bytes;
      if (decoder.FieldNumber() == number && decoder.ReadBytes(&bytes).ok()) {
        out.emplace_back(bytes.begin(), bytes.end());
      }
    }
    return out;
  }
  std::string Text(uint32_t number) const {
    const auto all = All(number);
    if (all.empty()) return "";
    return std::string(reinterpret_cast<const char*>(all[0].data()), all[0].size());
  }
  uint64_t Int(uint32_t number) const {
    pw::protobuf::Decoder decoder(body);
    uint64_t value = 0;
    while (decoder.Next().ok()) {
      if (decoder.FieldNumber() == number) decoder.ReadUint64(&value).IgnoreError();
    }
    return value;
  }
};

template <typename Fill>
Bytes Platform(Fill&& fill) {
  std::byte buffer[4096];
  proto::PlatformMessage::MemoryEncoder encoder(buffer);
  fill(encoder);
  EXPECT_EQ(encoder.status(), pw::OkStatus());
  return Bytes(encoder.begin(), encoder.end());
}

// Firmware for the fake boot loader: its version, then filler.
Bytes Image(std::string_view version, size_t size = 200'000) {
  Bytes out(size);
  for (size_t i = 0; i < size; ++i) out[i] = static_cast<std::byte>(i * 31 >> 3);
  std::memset(out.data(), 0, 16);
  std::memcpy(out.data(), version.data(), version.size());
  return out;
}

struct Release {
  std::string id = "rel_1";
  std::string product = "prod_1";
  std::string hardware = "esp32c6";
  std::vector<std::string> revisions = {"A", "B"};
  std::string version = "2.2.0";
  uint32_t number = 2'002'000;
  uint32_t minimum = 0;
  Bytes image = Image("2.2.0");
  std::string url = "https://files.example/fw?sig=a%2Fb";
  uint64_t expires = 1'900'000'000'000;
  char brand_key = 'B';
  char platform_key = 'P';

  Bytes Offer() const {
    const Bytes sha = Sha256(image);
    std::string text = "fwlaunch-firmware-v1\n" + product + "\n" + hardware + "\n" + version + "\n";
    for (std::byte byte : sha) {
      char hex[3];
      std::snprintf(hex, sizeof(hex), "%02x", static_cast<unsigned>(byte));
      text += hex;
    }
    text += "\n";
    std::byte buffer[2048];
    proto::Manifest::MemoryEncoder manifest(buffer);
    manifest.WriteReleaseId(id).IgnoreError();
    manifest.WriteProductId(product).IgnoreError();
    manifest.WriteHardware(hardware).IgnoreError();
    for (const auto& revision : revisions) manifest.WriteRevisions(revision).IgnoreError();
    manifest.WriteVersion(version).IgnoreError();
    manifest.WriteVersionNumber(number).IgnoreError();
    manifest.WriteSize(static_cast<uint32_t>(image.size())).IgnoreError();
    manifest.WriteSha256(sha).IgnoreError();
    manifest.WriteUrl(url).IgnoreError();
    manifest.WriteExpiresAtMs(expires).IgnoreError();
    manifest.WriteBrandSignature(FakeSign(brand_key, ToBytes(text))).IgnoreError();
    manifest.WriteMinimumVersionNumber(minimum).IgnoreError();
    return Platform([&](auto& encoder) {
      auto update = encoder.GetUpdateEncoder();
      update.WriteManifest(manifest).IgnoreError();
      update.WriteSignature(FakeSign(platform_key, manifest)).IgnoreError();
    });
  }
};

const Bytes kNothingMore = Platform([](auto& encoder) { encoder.GetCaughtUpEncoder(); });

bool self_test_passes = true;

// A device that keeps running through restarts and power cuts, with a platform
// that answers update checks.
class Device {
 public:
  Device() { Start(StartReason::kPowerOn); }

  FakePort port;
  std::unique_ptr<Core> core;
  std::vector<Message> sent;
  std::optional<Release> offer;
  Options options{
      .self_test = [] { return self_test_passes ? pw::OkStatus() : pw::Status::Internal(); },
      .trial_ms = 1000};
  bool online = true;
  bool connected = false;
  bool says_caught_up = true;  // In answer to an update check, as the platform does.
  int starts = 0;

  void Start(StartReason reason) {
    ++starts;
    core.reset();
    port.locked = false;
    port.Boot(reason);
    core = std::make_unique<Core>(port, kProduct);
    core->Start(options);
    connected = online;
    if (online) core->OnConnected();
  }
  // Survives anything thrown by the port, as a real device would.
  void Try(const std::function<void()>& action) {
    std::optional<StartReason> reason;
    try {
      action();
    } catch (const Restarted& restarted) {
      reason = restarted.crashed ? StartReason::kCrash : StartReason::kRequested;
    } catch (const PowerCut&) {
      reason = StartReason::kPowerOn;
    }
    if (reason) Try([&] { Start(*reason); });
  }
  void Receive(const Bytes& message) {
    Try([&] { core->HandleMessage(message); });
  }
  void Run(int rounds = 400) {
    for (int i = 0; i < rounds; ++i) {
      Try([&] {
        port.uptime += 100;
        Step();
      });
    }
  }
  // The states reported for updates, such as "1 2 3" or "4/5" with a failure.
  std::string Updates() const {
    std::string out;
    for (const Message& message : sent) {
      if (message.kind != Kind::kUpdateStatus) continue;
      if (!out.empty()) out += ' ';
      out += std::to_string(message.Int(2));
      if (message.Int(3) != 0) out += "/" + std::to_string(message.Int(3));
    }
    return out;
  }
  std::vector<Message> Of(Kind kind) const {
    std::vector<Message> out;
    for (const Message& message : sent) {
      if (message.kind == kind) out.push_back(message);
    }
    return out;
  }
  Message First(Kind kind) const {
    const auto all = Of(kind);
    return all.empty() ? Message{kind, {}} : all.front();
  }
  // The newest message of a kind, or an empty one.
  Message Last(Kind kind) const {
    const auto all = Of(kind);
    return all.empty() ? Message{kind, {}} : all.back();
  }

 private:
  // The same order as in Session::Step().
  void Step() {
    if (!online || core->busy()) {
      connected = false;
      core->Tick(false);
      return;
    }
    if (!connected) {
      connected = true;
      core->NotDelivered();
      core->OnConnected();
    }
    Exchange();
    if (core->WantsDownload()) {
      connected = false;
      core->StartDownload();
      return;
    }
    core->Tick(true);
  }
  void Exchange() {
    const pw::ConstByteSpan bytes = core->NextMessage();
    if (bytes.empty()) return;
    pw::protobuf::Decoder decoder(bytes);
    pw::ConstByteSpan body;
    EXPECT_TRUE(decoder.Next().ok());
    const auto kind = static_cast<Kind>(decoder.FieldNumber());
    EXPECT_TRUE(decoder.ReadBytes(&body).ok());
    sent.push_back({kind, Bytes(body.begin(), body.end())});
    core->Delivered();
    if (sent.back().kind != Kind::kUpdateCheck) return;
    if (offer) core->HandleMessage(offer->Offer());
    if (says_caught_up) core->HandleMessage(kNothingMore);
  }
};

void Serve(Device& device, const Release& release) {
  device.port.server.file = release.image;
  device.offer = release;
  device.Receive(release.Offer());
}

// --- Updates ---------------------------------------------------------------------

TEST(Update, InstallsAndConfirms) {
  self_test_passes = true;
  Device device;
  Release release;
  release.minimum = 2'001'000;
  Serve(device, release);
  device.Run();
  EXPECT_EQ(device.Updates(), "1 2 3");
  EXPECT_EQ(device.port.identity().firmware_version, "2.2.0");
  EXPECT_FALSE(device.port.trial);
  // It asked again before installing, and says which version it can go back to.
  EXPECT_EQ(device.Of(Kind::kUpdateCheck).size() >= 2, true);
  EXPECT_EQ(device.Last(Kind::kHello).Text(1), "2.2.0");
  EXPECT_EQ(device.Last(Kind::kHello).Text(6), "2.1.0");
}

struct Refusal {
  const char* name;
  std::function<void(Release&)> change;
  const char* updates;
};

TEST(Update, RefusesWhatItShould) {
  const Refusal refusals[] = {
      {"platform signature", [](Release& r) { r.platform_key = 'X'; }, "4/1"},
      {"version text and number differ", [](Release& r) { r.number = 2'003'000; }, "4/1"},
      {"expired", [](Release& r) { r.expires = 1'800'000'000'500; }, "4/2"},
      {"other product", [](Release& r) { r.product = "prod_2"; }, "4/3"},
      {"other chip", [](Release& r) { r.hardware = "esp32s3"; }, "4/3"},
      {"other board", [](Release& r) { r.revisions = {"A"}; }, "4/3"},
      {"older version", [](Release& r) { r.version = "2.0.9", r.number = 2'000'009; }, "4/4"},
      {"below its own minimum", [](Release& r) { r.minimum = 2'003'000; }, "4/4"},
      {"brand signature", [](Release& r) { r.brand_key = 'X'; }, "4/7"},
      {"too big", [](Release& r) { r.image = Image("2.2.0", (1 << 20) + 1); }, "4/8"},
  };
  for (const Refusal& refusal : refusals) {
    std::printf("  %s\n", refusal.name);
    Device device;
    Release release;
    refusal.change(release);
    device.Run(10);
    device.port.server.file = release.image;
    device.Receive(release.Offer());
    device.Run(50);
    EXPECT_EQ(device.Updates(), refusal.updates);
    EXPECT_TRUE(device.port.server.requests.empty());
    EXPECT_EQ(device.starts, 1);
  }
}

TEST(Update, KeepsTheMinimumVersion) {
  self_test_passes = true;
  Device device;
  Release release;
  release.minimum = 2'002'000;
  Serve(device, release);
  device.Run();
  device.offer.reset();
  device.sent.clear();
  // Going back would pass a fixed security hole.
  device.Receive(Platform([](auto& encoder) {
    auto back = encoder.GetSwitchBackEncoder();
    back.WriteReleaseId("rel_1").IgnoreError();
    back.WriteToVersion("2.1.0").IgnoreError();
  }));
  device.Run(50);
  EXPECT_EQ(device.Updates(), "4/4");
  EXPECT_EQ(device.port.identity().firmware_version, "2.2.0");
}

TEST(Update, WaitsForTheClock) {
  self_test_passes = true;
  Device device;
  device.port.unix_time = 0;
  Serve(device, Release{});
  device.Run(50);
  EXPECT_EQ(device.Updates(), "");
  device.port.unix_time = 1'800'000'000'000;
  device.Run();
  EXPECT_EQ(device.Updates(), "1 2 3");
}

TEST(Update, ContinuesABrokenDownload) {
  self_test_passes = true;
  Device device;
  device.port.server.drop_after = 150'000;
  Serve(device, Release{});
  device.Run();
  EXPECT_EQ(device.Updates(), "1 2 3");
  ASSERT_EQ(device.port.server.requests.size(), 2u);
  // The last whole block before the break.
  EXPECT_NE(device.port.server.requests[1].find("bytes=147456-199999"), std::string::npos);
}

// The Wi-Fi can go away without a word, so nothing says that the connection is dead.
TEST(Update, ContinuesASilentDownload) {
  self_test_passes = true;
  // Halfway through the firmware, and before the server answered at all.
  for (size_t body : {size_t{150'000}, size_t{0}}) {
    Device device;
    device.port.server.stall_after = body;
    Serve(device, Release{});
    device.Run(300);  // Half a minute is not long enough to give up on a slow network.
    EXPECT_EQ(device.port.server.requests.size(), 1u);
    device.Run(1000);
    EXPECT_EQ(device.Updates(), "1 2 3");
    EXPECT_EQ(device.port.server.requests.size(), 2u);
  }
}

TEST(Update, WorksWithoutRangeSupport) {
  self_test_passes = true;
  Device device;
  device.port.server.status = 200;
  device.port.server.drop_after = 150'000;
  Serve(device, Release{});
  device.Run(1000);
  EXPECT_EQ(device.Updates(), "1 2 3");
}

TEST(Update, GivesUpOnABrokenServer) {
  Device device;
  device.port.server.status = 500;
  Serve(device, Release{});
  device.offer.reset();
  device.Run(3000);
  EXPECT_EQ(device.Updates(), "1 4/5");
}

TEST(Update, AsksForANewLinkWhenRefused) {
  self_test_passes = true;
  Device device;
  device.Run(20);
  device.port.server.status = 403;
  Serve(device, Release{});
  device.Run(2);
  device.port.server.status = 206;
  const size_t before = device.Of(Kind::kUpdateCheck).size();
  device.Run();
  EXPECT_GT(device.Of(Kind::kUpdateCheck).size(), before + 1);
  EXPECT_EQ(device.Updates(), "1 2 3");
}

// Two TLS connections do not fit on small chips, and the memory for messages is shared too.
TEST(Update, HangsUpToDownload) {
  self_test_passes = true;
  Device device;
  device.says_caught_up = false;
  Serve(device, Release{});
  device.Run(20);
  EXPECT_TRUE(device.port.server.requests.empty());  // The answer to its check is on its way.
  EXPECT_EQ(device.Updates(), "1");
  device.Receive(kNothingMore);
  for (int i = 0; i < 100 && !device.core->busy(); ++i) device.Run(1);
  ASSERT_TRUE(device.core->busy());
  EXPECT_FALSE(device.connected);
  const size_t hellos = device.Of(Kind::kHello).size();
  device.core->LogEvent(1, {});
  device.says_caught_up = true;
  device.Run();
  EXPECT_EQ(device.Updates(), "1 2 3");
  EXPECT_GT(device.Of(Kind::kHello).size(), hellos);
  EXPECT_EQ(device.Of(Kind::kEvents).size(), 1u);
}

TEST(Update, RefusesTheWrongFile) {
  Device device;
  Release release;
  Serve(device, release);
  device.port.server.file[5000] ^= std::byte{1};
  device.Run(1000);
  EXPECT_EQ(device.Updates().substr(0, 5), "1 4/6");
  EXPECT_EQ(device.port.identity().firmware_version, "2.1.0");
  // It tried twice, then remembered not to try this release again.
  EXPECT_EQ(device.port.server.requests.size(), 2u);
  device.Receive(release.Offer());
  device.Run(100);
  EXPECT_EQ(device.port.server.requests.size(), 2u);
}

TEST(Update, ReportsBadFlash) {
  Device device;
  device.port.fail_flash = true;
  Serve(device, Release{});
  device.offer.reset();
  device.Run(100);
  EXPECT_EQ(device.Updates(), "1 4/8");
}

TEST(Update, ReturnsAfterAFailedSelfTest) {
  self_test_passes = false;
  Device device;
  Release release;
  Serve(device, release);
  device.Run();
  EXPECT_EQ(device.Updates().substr(0, 7), "1 2 5/9");
  EXPECT_EQ(device.port.identity().firmware_version, "2.1.0");
  EXPECT_EQ(device.starts, 3);
  // Offered again, it does not try again.
  device.Receive(release.Offer());
  device.Run();
  EXPECT_EQ(device.starts, 3);
  EXPECT_EQ(device.port.server.requests.size(), 1u);
  self_test_passes = true;
}

TEST(Update, ReturnsWhenNewFirmwareCannotStart) {
  Device device;
  device.port.starts = false;
  Serve(device, Release{});
  device.Run();
  EXPECT_EQ(device.Updates().substr(0, 7), "1 2 5/9");
  EXPECT_EQ(device.port.identity().firmware_version, "2.1.0");
}

TEST(Update, SelfTestNeedsNoPlatform) {
  self_test_passes = true;
  Device device;
  Serve(device, Release{});
  for (int i = 0; i < 1000 && device.starts == 1; ++i) device.Run(1);
  device.online = false;
  device.Start(StartReason::kRequested);
  // That extra start, before confirming, already returned to the old firmware.
  EXPECT_EQ(device.port.identity().firmware_version, "2.1.0");

  Device second;
  Serve(second, Release{});
  while (second.port.next != 't') second.Run(1);
  second.online = false;
  second.Run();
  EXPECT_FALSE(second.port.trial);
  EXPECT_EQ(second.port.identity().firmware_version, "2.2.0");
}

TEST(Update, CancelStopsIt) {
  Device device;
  Serve(device, Release{});
  device.offer.reset();
  device.Run(100);  // Downloaded, and waiting for a fresh manifest.
  EXPECT_EQ(device.Updates(), "1");
  device.Receive(Platform([](auto& encoder) {
    encoder.GetCancelUpdateEncoder().WriteReleaseId("rel_1").IgnoreError();
  }));
  device.Run();
  EXPECT_EQ(device.Updates(), "1");
  EXPECT_EQ(device.starts, 1);
  EXPECT_FALSE(device.port.settings.contains(Key::kManifest));
  EXPECT_EQ(device.port.spare_state, SpareSlot::kEmpty);
}

// The platform says this whenever it has nothing to offer.
Bytes NothingToOffer() {
  return Platform([](auto& encoder) { encoder.GetCancelUpdateEncoder().WriteReleaseId("").IgnoreError(); });
}
Bytes SwitchBack(std::string_view version) {
  return Platform([&](auto& encoder) {
    auto back = encoder.GetSwitchBackEncoder();
    back.WriteReleaseId("rel_1").IgnoreError();
    back.WriteToVersion(version).IgnoreError();
  });
}

TEST(Update, CancelledInAnswerToTheLastCheck) {
  Device device;
  Release release;
  device.port.server.file = release.image;
  device.Run(10);
  const size_t before = device.Of(Kind::kUpdateCheck).size();
  device.Receive(release.Offer());
  for (int i = 0; i < 400 && device.Of(Kind::kUpdateCheck).size() == before; ++i) device.Run(1);
  EXPECT_EQ(device.Last(Kind::kUpdateCheck).Text(1), "rel_1");
  EXPECT_EQ(device.port.slot[1].size(), release.image.size());
  device.Receive(NothingToOffer());
  EXPECT_TRUE(device.port.slot[1].empty());
  EXPECT_EQ(device.port.spare_state, SpareSlot::kEmpty);
  EXPECT_FALSE(device.port.settings.contains(Key::kManifest));
  EXPECT_FALSE(device.port.settings.contains(Key::kProgress));
  device.Run();
  EXPECT_EQ(device.starts, 1);
  // Idle again, so a new offer starts from the beginning.
  self_test_passes = true;
  Serve(device, release);
  device.Run();
  EXPECT_EQ(device.port.identity().firmware_version, "2.2.0");
}

TEST(Update, SwitchesBackRightAfterACancel) {
  self_test_passes = true;
  Device device;
  Serve(device, Release{});
  device.Run();
  device.offer.reset();
  device.sent.clear();
  device.Receive(NothingToOffer());
  device.Receive(SwitchBack("2.1.0"));
  device.Run(50);
  EXPECT_EQ(device.Updates(), "5");
  EXPECT_EQ(device.port.identity().firmware_version, "2.1.0");
}

TEST(Update, CancelChangesNothingWhenIdleOrOnTrial) {
  self_test_passes = true;
  Device device;
  device.Run(10);
  const int changes = device.port.changes;
  device.Receive(NothingToOffer());
  EXPECT_EQ(device.port.changes, changes);

  Serve(device, Release{});
  for (int i = 0; i < 1000 && !device.port.trial; ++i) device.Run(1);
  ASSERT_TRUE(device.port.trial);
  device.Receive(NothingToOffer());
  EXPECT_TRUE(device.port.trial);
  EXPECT_EQ(device.port.spare_state, SpareSlot::kReady);
  device.Run();
  EXPECT_EQ(device.Updates(), "1 2 3");
  // Confirmed and idle, and still able to go back.
  const int confirmed = device.port.changes;
  device.Receive(NothingToOffer());
  EXPECT_EQ(device.port.changes, confirmed);
  EXPECT_EQ(device.port.spare_state, SpareSlot::kReady);
}

TEST(Update, WaitsUntilTheBrandIsReady) {
  self_test_passes = true;
  static bool ready;
  ready = false;
  Device device;
  device.options.ready_for_update = [] { return ready; };
  device.Start(StartReason::kPowerOn);
  Serve(device, Release{});
  device.Run();
  EXPECT_TRUE(device.port.server.requests.empty());
  ready = true;
  device.Run();
  EXPECT_EQ(device.Updates(), "1 2 3");
}

TEST(Update, SwitchesBack) {
  self_test_passes = true;
  Device device;
  Serve(device, Release{});
  device.Run();
  device.offer.reset();
  device.sent.clear();
  const auto back = [&](const char* version) {
    device.Receive(Platform([&](auto& encoder) {
      auto message = encoder.GetSwitchBackEncoder();
      message.WriteReleaseId("rel_1").IgnoreError();
      message.WriteToVersion(version).IgnoreError();
    }));
    device.Run(50);
  };
  back("2.0.0");
  EXPECT_EQ(device.Updates(), "4/10");
  back("2.1.0");
  EXPECT_EQ(device.Updates(), "4/10 5");
  EXPECT_EQ(device.port.identity().firmware_version, "2.1.0");
}

// Cuts the power at every single change to flash, one run each, and checks that
// the device always ends up running good firmware and saying so.
TEST(Update, SurvivesPowerCutsAnywhere) {
  self_test_passes = true;
  int changes = 0;
  {
    Device device;
    Serve(device, Release{});
    device.Run();
    changes = device.port.changes;
    EXPECT_EQ(device.Updates(), "1 2 3");
  }
  std::printf("  %d places to cut\n", changes);
  EXPECT_GT(changes, 50);
  int installed = 0;
  for (bool before : {true, false}) {
    for (int at = 1; at <= changes; ++at) {
      Device device;
      device.port.changes_until_cut = at;
      device.port.cut_before = before;
      Serve(device, Release{});
      device.Run(1200);
      const std::string updates = device.Updates();
      const std::string_view version = device.port.identity().firmware_version;
      const bool good = version == "2.2.0" && !device.port.trial && updates.ends_with("3");
      // Losing power during the trial looks just like a crash, so going back is
      // right there, and the platform must hear about it.
      const bool went_back = version == "2.1.0" && updates.find("5/9") != std::string::npos;
      if (!good && !went_back) {
        std::printf("  cut %d (%s): running %s, reported %s\n", at, before ? "before" : "after",
                    std::string(version).c_str(), updates.c_str());
      }
      EXPECT_TRUE(good || went_back);
      installed += good;
    }
  }
  std::printf("  %d of %d installed, the rest went back\n", installed, 2 * changes);
  EXPECT_GT(installed, 2 * changes - 10);
}

// --- Flags -----------------------------------------------------------------------

struct Value {
  uint32_t number;
  int64_t value;
  uint64_t assignment;
  float decimal = 0;
};
Bytes Config(uint64_t version, std::vector<Value> values) {
  return Platform([&](auto& encoder) {
    auto config = encoder.GetConfigEncoder();
    config.WriteVersion(version).IgnoreError();
    for (const Value& value : values) {
      auto flag = config.GetFlagsEncoder();
      flag.WriteNumber(value.number).IgnoreError();
      flag.WriteValue(value.value).IgnoreError();
      flag.WriteAssignmentId(value.assignment).IgnoreError();
      flag.WriteDecimalValue(value.decimal).IgnoreError();
    }
  });
}

TEST(Flags, KeepsGoodValuesAndRefusesOthers) {
  Device device;
  EXPECT_EQ(device.core->ReadFlag(0, 0, false), 100);
  device.Receive(Config(5, {{1, 70, 0}, {2, 6000, 0}}));
  EXPECT_EQ(device.core->ReadFlag(0, 0, false), 70);
  // Out of range, negative, and unknown.
  device.Receive(Config(6, {{1, 101, 0}, {2, -1, 0}, {99, 1, 0}}));
  EXPECT_EQ(device.core->ReadFlag(0, 0, false), 70);
  EXPECT_EQ(device.core->ReadFlag(1, 0, false), 6000);
  device.Run(10);
  const Message applied = device.Last(Kind::kConfigApplied);
  EXPECT_EQ(applied.Int(1), 6u);
  ASSERT_EQ(applied.All(2).size(), 1u);  // Packed numbers.
  EXPECT_EQ(applied.All(2)[0], (Bytes{std::byte{1}, std::byte{2}}));

  // They survive losing power, without a connection.
  device.online = false;
  device.Start(StartReason::kPowerOn);
  EXPECT_EQ(device.core->ReadFlag(0, 0, false), 70);
  // Left out means back to the firmware's own value.
  device.Receive(Config(7, {}));
  EXPECT_EQ(device.core->ReadFlag(0, 0, false), 100);
}

TEST(Flags, NegativeAndDecimalValues) {
  Device device;
  const auto decimal = [&] { return flags::ToFloat(device.core->ReadFlag(4, 0, false)); };
  EXPECT_EQ(decimal(), 0.5f);
  device.Receive(Config(5, {{8, -7, 0}, {9, 0, 0, -0.1f}}));
  EXPECT_EQ(device.core->ReadFlag(3, 0, false), -7);
  EXPECT_EQ(decimal(), -0.1f);
  // Out of range on both sides, and not a number. Each keeps the last good value.
  for (const float bad : {-1.6f, 2.1f, std::numeric_limits<float>::quiet_NaN(),
                          std::numeric_limits<float>::infinity()}) {
    device.Receive(Config(6, {{8, -11, 0}, {9, 0, 0, bad}}));
    EXPECT_EQ(device.core->ReadFlag(3, 0, false), -7);
    EXPECT_EQ(decimal(), -0.1f);
  }
  device.Run(10);
  EXPECT_EQ(device.Last(Kind::kConfigApplied).All(2)[0], (Bytes{std::byte{8}, std::byte{9}}));
  // The ends of the range are allowed, and values survive losing power.
  device.Receive(Config(7, {{8, 10, 0}, {9, 0, 0, -1.5f}}));
  device.online = false;
  device.Start(StartReason::kPowerOn);
  EXPECT_EQ(device.core->ReadFlag(3, 0, false), 10);
  EXPECT_EQ(decimal(), -1.5f);
}

TEST(Flags, IgnoresADamagedMessage) {
  Device device;
  Bytes message = Config(5, {{1, 70, 0}, {2, 6000, 0}});
  message.resize(message.size() - 3);
  device.Receive(message);
  EXPECT_EQ(device.core->ReadFlag(0, 0, false), 100);
}

TEST(Flags, SavesOnlyChanges) {
  Device device;
  device.Receive(Config(5, {{1, 70, 0}}));
  const int changes = device.port.changes;
  device.Receive(Config(5, {{1, 70, 0}}));
  EXPECT_EQ(device.port.changes, changes);
}

TEST(Flags, OnlyUseCountsAsExposure) {
  Device device;
  device.Receive(Config(5, {{1, 70, 0xF000'0000'0000'0001u}}));
  device.core->ReadFlag(0, 0, false);
  device.Run(10);
  EXPECT_TRUE(device.Of(Kind::kExposures).empty());
  for (int i = 0; i < 3; ++i) device.core->ReadFlag(0, 0, true);
  device.core->ReadFlag(1, 0, true);  // Not part of an experiment.
  device.Run(10);
  ASSERT_EQ(device.Of(Kind::kExposures).size(), 1u);
  const auto exposures = device.Of(Kind::kExposures)[0].All(1);
  ASSERT_EQ(exposures.size(), 1u);
  EXPECT_EQ((Message{Kind::kExposures, exposures[0]}.Int(1)), 0xF000'0000'0000'0001u);
}

// --- Events ----------------------------------------------------------------------

TEST(Events, DropsTheOldestAndCountsThem) {
  Device device;
  device.Run(10);
  device.online = false;
  const Bytes payload(20);
  for (uint32_t id = 1; id <= 1000; ++id) device.core->LogEvent(id, payload);
  device.sent.clear();
  device.online = true;
  device.core->OnConnected();
  device.Run(100);
  uint32_t received = 0;
  uint32_t last = 0;
  for (const Message& batch : device.Of(Kind::kEvents)) {
    for (const Bytes& event : batch.All(1)) {
      pw::protobuf::Decoder decoder(event);
      uint32_t id = 0;
      ASSERT_TRUE(decoder.Next().ok() && decoder.ReadFixed32(&id).ok());
      if (last != 0) EXPECT_EQ(id, last + 1);
      last = id;
      ++received;
    }
  }
  EXPECT_EQ(last, 1000u);
  EXPECT_EQ(received + device.First(Kind::kHealth).Int(4), 1000u);
  EXPECT_GT(received, 80u);
}

TEST(Events, AreSentAgainIfNotDelivered) {
  Device device;
  device.Run(10);
  device.core->LogEvent(1, {});
  EXPECT_FALSE(device.core->NextMessage().empty());
  // Pushed out while the message was on its way.
  for (uint32_t id = 2; id <= 500; ++id) device.core->LogEvent(id, Bytes(20));
  device.core->NotDelivered();
  device.sent.clear();
  device.core->OnConnected();
  device.Run(50);
  size_t received = 0;
  for (const Message& batch : device.Of(Kind::kEvents)) received += batch.All(1).size();
  EXPECT_EQ(received + device.First(Kind::kHealth).Int(4), 500u);
}

TEST(Events, PopsOnlyWhatWasDelivered) {
  Device device;
  device.Run(10);
  for (uint32_t id = 1; id <= 5; ++id) device.core->LogEvent(id, Bytes(20));
  EXPECT_FALSE(device.core->NextMessage().empty());
  device.core->LogEvent(6, Bytes(20));
  device.core->Delivered();
  device.sent.clear();
  device.Run(5);
  ASSERT_EQ(device.Of(Kind::kEvents).size(), 1u);
  EXPECT_EQ(device.Of(Kind::kEvents)[0].All(1).size(), 1u);
}

// --- Commands --------------------------------------------------------------------

class TestDusk : public fernway::dusk::pw_rpc::nanopb::Dusk::Service<TestDusk> {
 public:
  pw::Status SetPosition(const fernway_dusk_SetPositionRequest& request,
                         fernway_dusk_SetPositionResponse&) {
    ++calls;
    position = request.percent_closed;
    return fernway::dusk::InRange(request) ? pw::OkStatus() : pw::Status::InvalidArgument();
  }
  pw::Status SetGlareGuard(const fernway_dusk_SetGlareGuardRequest&,
                           fernway_dusk_SetGlareGuardResponse&) {
    return pw::OkStatus();
  }
  pw::Status RunMotorSelfTest(const fernway_dusk_RunMotorSelfTestRequest&,
                              fernway_dusk_RunMotorSelfTestResponse&) {
    return pw::OkStatus();
  }
  int calls = 0;
  uint32_t position = 0;
};

Bytes Command(const char* id, uint64_t expires, uint32_t percent, const char* method) {
  uint8_t payload[16];
  pb_ostream_t stream = pb_ostream_from_buffer(payload, sizeof(payload));
  const fernway_dusk_SetPositionRequest request{percent};
  pb_encode(&stream, fernway_dusk_SetPositionRequest_fields, &request);
  const pw::rpc::internal::Packet packet(
      pw::rpc::internal::pwpb::PacketType::REQUEST, 1,
      pw::rpc::internal::Hash("fernway.dusk.Dusk"), pw::rpc::internal::Hash(method), 1,
      pw::as_bytes(pw::span<const uint8_t>(payload, stream.bytes_written)));
  std::byte buffer[128];
  const auto encoded = packet.Encode(buffer);
  EXPECT_TRUE(encoded.ok());
  return Platform([&](auto& encoder) {
    auto command = encoder.GetCommandEncoder();
    command.WriteId(id).IgnoreError();
    command.WriteExpiresAtMs(expires).IgnoreError();
    command.WriteRpcPacket(*encoded).IgnoreError();
  });
}

pw::Status ResultStatus(const Message& message) {
  const Bytes bytes = message.All(2).at(0);
  const auto packet = pw::rpc::internal::Packet::FromBuffer(bytes);
  EXPECT_TRUE(packet.ok());
  return packet->status();
}

TEST(Commands, RunOnceAndAnswer) {
  Device device;
  TestDusk dusk;
  device.core->RegisterService(dusk);
  constexpr uint64_t kLater = 1'900'000'000'000;
  device.Receive(Command("c1", kLater, 40, "SetPosition"));
  device.Receive(Command("c1", kLater, 40, "SetPosition"));  // MQTT may repeat.
  EXPECT_EQ(dusk.calls, 1);
  EXPECT_EQ(dusk.position, 40u);
  device.Receive(Command("c2", kLater, 101, "SetPosition"));
  device.Receive(Command("c3", kLater, 0, "NoSuchMethod"));
  device.Run(10);
  const auto results = device.Of(Kind::kCommandResult);
  ASSERT_EQ(results.size(), 3u);
  EXPECT_EQ(results[0].Text(1), "c1");
  EXPECT_EQ(ResultStatus(results[0]), pw::OkStatus());
  EXPECT_EQ(ResultStatus(results[1]), pw::Status::InvalidArgument());
  EXPECT_EQ(ResultStatus(results[2]), pw::Status::NotFound());
}

TEST(Commands, Expire) {
  Device device;
  TestDusk dusk;
  device.core->RegisterService(dusk);
  device.Receive(Command("c1", 1'800'000'000'000, 40, "SetPosition"));
  device.port.unix_time = 0;  // Unknown time counts as too late.
  device.Receive(Command("c2", 1'900'000'000'000, 40, "SetPosition"));
  device.Run(10);
  EXPECT_EQ(dusk.calls, 0);
  const auto results = device.Of(Kind::kCommandResult);
  ASSERT_EQ(results.size(), 2u);
  EXPECT_EQ(results[0].Int(3), 1u);
  EXPECT_TRUE(results[0].All(2).empty());
  EXPECT_EQ(results[1].Int(3), 1u);
}

// --- Logs and crashes ------------------------------------------------------------

constexpr uint32_t kInfo = 2;
constexpr uint32_t kFatal = 7;

TEST(Logs, StayOnTheDeviceUntilAskedFor) {
  Device device;
  device.core->Log(kInfo, ToBytes("before"));
  device.Run(20);
  EXPECT_TRUE(device.Of(Kind::kLogs).empty());
  const uint64_t until = device.port.UnixTimeMs() + 5000;
  device.Receive(Platform([&](auto& encoder) {
    encoder.GetLogUploadEncoder().WriteUntilMs(until).IgnoreError();
  }));
  device.core->Log(kInfo, ToBytes("during"));
  device.Run(10);
  ASSERT_EQ(device.Of(Kind::kLogs).size(), 1u);
  const auto entries = device.Of(Kind::kLogs)[0].All(1);
  ASSERT_EQ(entries.size(), 1u);
  EXPECT_EQ((Message{Kind::kLogs, entries[0]}.Text(1)), "during");
  device.Run(50);
  device.core->Log(kInfo, ToBytes("after"));
  device.Run(20);
  EXPECT_EQ(device.Of(Kind::kLogs).size(), 1u);
}

// --- Check-ins -------------------------------------------------------------------


TEST(CheckIn, EndsOnceNothingWaits) {
  Device device;
  device.says_caught_up = false;
  device.core->SetCheckIn(3'600'500);
  device.Run(5);
  EXPECT_EQ(device.Last(Kind::kHello).Int(7), 3601u);
  // The platform may still have something.
  EXPECT_FALSE(device.core->Finished());
  device.Receive(kNothingMore);
  EXPECT_TRUE(device.core->Finished());
  device.core->LogEvent(1, {});
  EXPECT_FALSE(device.core->Finished());
  device.Run(5);
  EXPECT_TRUE(device.core->Finished());
  // The platform learns about a new interval before the device goes.
  device.core->SetCheckIn(60'000);
  device.Try([&] { device.core->Tick(true); });
  EXPECT_FALSE(device.core->Finished());
  device.Run(5);
  EXPECT_EQ(device.Last(Kind::kHello).Int(7), 60u);
  EXPECT_TRUE(device.core->Finished());
  // Every connection asks again.
  device.core->OnConnected();
  device.Run(5);
  EXPECT_FALSE(device.core->Finished());
}

bool brand_is_ready = true;

TEST(CheckIn, WaitsForAnUpdateUnlessTheBrandPutsItOff) {
  self_test_passes = true;
  brand_is_ready = true;
  Device device;
  device.options.ready_for_update = [] { return brand_is_ready; };
  device.Start(StartReason::kPowerOn);
  device.core->SetCheckIn(60'000);
  device.Run(5);
  Serve(device, Release());
  EXPECT_FALSE(device.core->Finished());
  brand_is_ready = false;
  device.Run(3);
  EXPECT_TRUE(device.core->Finished());
  brand_is_ready = true;
  device.Run();
  EXPECT_EQ(device.Updates(), "1 2 3");
}

TEST(CheckIn, SendsTheLogsItKept) {
  Device device;
  device.core->SetCheckIn(60'000);
  device.core->Log(kInfo, ToBytes("before"));
  device.Run(5);
  const uint64_t until = device.port.UnixTimeMs() + 5000;
  device.Receive(Platform([&](auto& encoder) {
    encoder.GetLogUploadEncoder().WriteUntilMs(until).IgnoreError();
  }));
  device.Run(5);
  ASSERT_EQ(device.Of(Kind::kLogs).size(), 1u);
  EXPECT_GE(device.Of(Kind::kLogs)[0].All(1).size(), 1u);
}

TEST(CheckIn, KeepsTime) {
  constexpr uint32_t kDay = 24 * 3'600'000;
  CheckIn timer;
  // Without an interval it is always on the network, for however long.
  EXPECT_TRUE(timer.Wanted(0, 0, false));
  EXPECT_FALSE(timer.Expired(5 * uint64_t{kDay}));
  // Unplugged: the time before that does not count.
  uint64_t now = 5 * uint64_t{kDay};
  EXPECT_TRUE(timer.Wanted(now, kDay, false));
  EXPECT_FALSE(timer.Expired(now));
  timer.End(now, true, 0);
  EXPECT_FALSE(timer.Wanted(now + kDay - 1, kDay, false));
  now += kDay;
  EXPECT_TRUE(timer.Wanted(now, kDay, false));
  // No network: it gives up after a minute, and tries again sooner than in a day.
  EXPECT_FALSE(timer.Expired(now + 60'000));
  EXPECT_TRUE(timer.Expired(now + 60'001));
  for (const uint32_t wait : {kDay / 4, kDay / 2, kDay, kDay}) {
    timer.End(now, false, 0);
    EXPECT_FALSE(timer.Wanted(now + wait - 1, kDay, false));
    now += wait;
    EXPECT_TRUE(timer.Wanted(now, kDay, false));
  }
  // Something answers all the time, and still it ends.
  for (int minute = 0; minute <= 30; ++minute) {
    EXPECT_FALSE(timer.Expired(now + minute * 60'000u));
    timer.Reached(now + minute * 60'000u);
  }
  EXPECT_TRUE(timer.Expired(now + 30 * 60'000u + 1));
  // At random up to a tenth sooner, and never later.
  timer.End(now, true, kDay / 10);
  EXPECT_FALSE(timer.Wanted(now + kDay - kDay / 10 - 1, kDay, false));
  EXPECT_TRUE(timer.Wanted(now + kDay - kDay / 10, kDay, false));
  // Asked for, a shorter interval, and plugged in.
  timer.End(now, true, 0);
  EXPECT_TRUE(timer.Wanted(now + 1, kDay, true));
  timer.End(now, true, 0);
  EXPECT_FALSE(timer.Wanted(now, 1000, false));
  EXPECT_TRUE(timer.Wanted(now + 1000, 1000, false));
  timer.End(now, true, 0);
  EXPECT_TRUE(timer.Wanted(now, 0, false));
}

TEST(Crash, IsReportedOnceWithItsLogs) {
  Device device;
  for (int i = 0; i < 500; ++i) device.core->Log(kInfo, ToBytes("log " + std::to_string(i)));
  device.online = false;
  device.Try([&] { device.core->Log(kFatal, ToBytes("DEADbeef")); });
  EXPECT_EQ(device.starts, 2);
  device.Try([&] { device.Start(StartReason::kPowerOn); });  // Kept in flash by now.
  device.online = true;
  device.core->OnConnected();
  device.Run(20);
  ASSERT_EQ(device.Of(Kind::kCrash).size(), 1u);
  const Message crash = device.Of(Kind::kCrash)[0];
  EXPECT_EQ(crash.Text(1).size(), 32u);
  EXPECT_EQ(crash.Text(2), "2.1.0");
  uint32_t reason = 0;
  pw::protobuf::Decoder decoder(crash.body);
  while (decoder.Next().ok()) {
    if (decoder.FieldNumber() == 3) decoder.ReadFixed32(&reason).IgnoreError();
  }
  EXPECT_EQ(reason, 0x44414544u);  // "DEAD", little-endian.
  const auto logs = crash.All(5);
  ASSERT_GT(logs.size(), 50u);
  EXPECT_EQ((Message{Kind::kCrash, logs.back()}.Text(1)), "DEADbeef");
  EXPECT_EQ((Message{Kind::kCrash, logs[logs.size() - 2]}.Text(1)), "log 499");
}

TEST(Crash, SurvivesLogsBeforeTheStart) {
  FakePort port;
  auto core = std::make_unique<Core>(port, kProduct);
  core->Log(kInfo, ToBytes("early"));  // Nothing to write to yet.
  try {
    core->Log(kFatal, ToBytes("DEAD"));
  } catch (const Restarted&) {
  }
  port.Boot(StartReason::kCrash);
  core = std::make_unique<Core>(port, kProduct);
  core->Log(kInfo, ToBytes("early again"));
  core->Start({});
  ASSERT_TRUE(port.settings.contains(Key::kCrash));
  const Bytes& report = port.settings[Key::kCrash];
  const std::string text(reinterpret_cast<const char*>(report.data()), report.size());
  EXPECT_NE(text.find("DEAD"), std::string::npos);
  EXPECT_NE(text.find("2.1.0"), std::string::npos);
  EXPECT_EQ(text.find("early"), std::string::npos);
}

TEST(Crash, NothingAfterANormalRestart) {
  Device device;
  device.core->Log(kInfo, ToBytes("hello"));
  device.Start(StartReason::kRequested);
  device.Run(20);
  device.Start(StartReason::kPowerOn);
  device.Run(20);
  EXPECT_TRUE(device.Of(Kind::kCrash).empty());
}

TEST(Crash, WatchdogWithoutARecordIsStillReported) {
  Device device;
  device.Start(StartReason::kWatchdog);
  device.Run(20);
  EXPECT_EQ(device.Of(Kind::kCrash).size(), 1u);
}

// --- Small parts -----------------------------------------------------------------

TEST(Version, Numbers) {
  EXPECT_EQ(VersionNumber("2.10.3"), 2'010'003u);
  for (const char* bad : {"", "2", "2.1", "2.1.", "2..1", "2.1.0-rc1", "2.1.1000", "v2.1.0",
                          "2.1.0.0", " 2.1.0"}) {
    EXPECT_FALSE(VersionNumber(bad).has_value());
  }
}

// The TypeScript side checks the same numbers: packages/sdkgen/test.
TEST(Hash, MatchesThePlatform) {
  EXPECT_EQ(pw::rpc::internal::Hash("fernway.dusk.Dusk"), 0x3934999du);
  EXPECT_EQ(pw::rpc::internal::Hash("SetPosition"), 0xb8269c20u);
  EXPECT_EQ(pw::tokenizer::Hash("fernway.dusk.MoveFinished"), 0x797357abu);
}

TEST(RecordQueue, WrapsAndNoticesDamage) {
  std::byte storage[64];
  RecordQueue::State state;
  RecordQueue queue(state, storage);
  for (int i = 0; i < 100; ++i) {
    const Bytes record(static_cast<size_t>(i % 17 + 1), static_cast<std::byte>(i));
    queue.Push(record, {});
    ASSERT_TRUE(queue.Valid());
  }
  std::byte out[32];
  auto cursor = queue.Begin();
  size_t last = 0;
  for (int i = 100 - static_cast<int>(queue.count()); i < 100; ++i) {
    last = queue.Next(cursor, out);
    EXPECT_EQ(last, static_cast<size_t>(i % 17 + 1));
    EXPECT_EQ(out[last - 1], static_cast<std::byte>(i));
  }
  EXPECT_EQ(queue.Next(cursor, out), 0u);
  EXPECT_EQ(queue.Push(Bytes(100), {}), 1u);  // Can never fit.
  state.used += 1;
  EXPECT_FALSE(queue.Valid());
  state = {5000, 1, 1};
  EXPECT_FALSE(queue.Valid());
}

}  // namespace
}  // namespace fwlaunch

int main() {
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  pw::unit_test::SimplePrintingEventHandler handler(
      [](std::string_view text, bool newline) {
        std::printf("%.*s%s", static_cast<int>(text.size()), text.data(), newline ? "\n" : "");
      });
  pw::unit_test::RegisterEventHandler(&handler);
  return RUN_ALL_TESTS();
}
