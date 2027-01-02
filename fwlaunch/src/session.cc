#include "session.h"

#include <algorithm>
#include <cstdio>

#define PW_LOG_MODULE_NAME "FWLAUNCH"
#include "pw_log/log.h"

// coreMQTT leaves this type for us to define.
struct NetworkContext {
  fwlaunch::Session* session;
};

namespace fwlaunch {
namespace {

constexpr uint16_t kKeepAliveSeconds = 60;
constexpr uint32_t kAnswerTimeoutMs = 30'000;
constexpr uint32_t kIdleWaitMs = 50;
constexpr uint32_t kStableMs = 30'000;
// Between check-ins, the thread wakes this often to notice a change.
constexpr uint64_t kRestMs = 5'000;
// A check-in is short, so it tries again sooner than a device that stays connected.
constexpr uint32_t kCheckInRetryMs = 4'000;

Session* active_session = nullptr;
NetworkContext network_context;

uint32_t Now() { return static_cast<uint32_t>(GetPort().UptimeMs()); }

}  // namespace

int32_t Session::Receive(NetworkContext_t* context, void* data, size_t size) {
  Session& self = *context->session;
  const pw::StatusWithSize result =
      self.connection_->Read(pw::ByteSpan(static_cast<std::byte*>(data), size), self.wait_ms_);
  return result.ok() ? static_cast<int32_t>(result.size()) : -1;
}

int32_t Session::Send(NetworkContext_t* context, const void* data, size_t size) {
  const pw::ConstByteSpan bytes(static_cast<const std::byte*>(data), size);
  return context->session->connection_->Write(bytes).ok() ? static_cast<int32_t>(size) : -1;
}

void Session::OnPacket(MQTTPacketInfo_t* packet, MQTTDeserializedInfo_t* info) {
  if ((packet->type & 0xF0) == MQTT_PACKET_TYPE_PUBLISH) {
    const MQTTPublishInfo_t& publish = *info->pPublishInfo;
    core_.HandleMessage(pw::ConstByteSpan(static_cast<const std::byte*>(publish.pPayload),
                                          publish.payloadLength));
  } else if (packet->type == MQTT_PACKET_TYPE_PUBACK) {
    if (publish_id_ != 0 && info->packetIdentifier == publish_id_) {
      publish_id_ = 0;
      core_.Delivered();
    }
  } else if (packet->type == MQTT_PACKET_TYPE_SUBACK && info->packetIdentifier == subscribe_id_) {
    uint8_t* codes = nullptr;
    size_t count = 0;
    if (MQTT_GetSubAckStatusCodes(packet, &codes, &count) != MQTTSuccess || count != 1 ||
        codes[0] > 1) {
      refused_ = true;
      return;
    }
    PW_LOG_INFO("Connected");
    connected_ = true;
    connected_at_ms_ = port_.UptimeMs();
    core_.OnConnected();
  }
}

bool Session::Connect() {
  const Identity& identity = port_.identity();
  const pw::Result<Connection*> opened =
      port_.Connect(ConnectionKind::kPlatform, identity.gateway_host, identity.gateway_port);
  if (!opened.ok()) return false;
  connection_ = *opened;
  refused_ = false;
  publish_id_ = 0;
  wait_ms_ = kIdleWaitMs;

  network_context.session = this;
  TransportInterface_t transport{};
  transport.pNetworkContext = &network_context;
  transport.recv = &Session::Receive;
  transport.send = &Session::Send;
  const MQTTFixedBuffer_t buffer{buffer_.data(), buffer_.size()};
  mqtt_ = {};
  if (MQTT_Init(&mqtt_, &transport, &Now,
                [](MQTTContext_t*, MQTTPacketInfo_t* packet, MQTTDeserializedInfo_t* info) {
                  active_session->OnPacket(packet, info);
                },
                &buffer) != MQTTSuccess ||
      MQTT_InitStatefulQoS(&mqtt_, outgoing_.data(), outgoing_.size(), incoming_.data(),
                           incoming_.size()) != MQTTSuccess) {
    return false;
  }
  MQTTConnectInfo_t connect{};
  connect.cleanSession = true;
  connect.keepAliveSeconds = kKeepAliveSeconds;
  connect.pClientIdentifier = identity.device_id.data();
  connect.clientIdentifierLength = static_cast<uint16_t>(identity.device_id.size());
  bool session_present = false;
  if (MQTT_Connect(&mqtt_, &connect, nullptr, 10'000, &session_present) != MQTTSuccess) {
    return false;
  }
  MQTTSubscribeInfo_t subscribe{};
  subscribe.qos = MQTTQoS1;
  subscribe.pTopicFilter = down_topic_;
  subscribe.topicFilterLength = static_cast<uint16_t>(down_size_);
  subscribe_id_ = MQTT_GetPacketId(&mqtt_);
  published_at_ms_ = port_.UptimeMs();
  return MQTT_Subscribe(&mqtt_, &subscribe, 1, subscribe_id_) == MQTTSuccess;
}

void Session::Disconnect() {
  if (connection_ != nullptr) connection_->Close();
  connection_ = nullptr;
  const uint64_t now = port_.UptimeMs();
  if (connected_) {
    PW_LOG_WARN("Disconnected");
    if (now - connected_at_ms_ > kStableMs) failures_ = 0;
  }
  connected_ = false;
  publish_id_ = 0;
  core_.NotDelivered();
  // Wait a random time, longer after each failure, so that a whole fleet does
  // not come back at the same moment.
  uint32_t longest = core_.options().max_retry_ms;
  if (core_.check_in_ms() > 0) longest = std::min(longest, kCheckInRetryMs);
  const uint32_t limit =
      std::min<uint64_t>(longest, uint64_t{1000} << std::min<uint32_t>(failures_, 20));
  next_attempt_ms_ = now + limit / 4 + port_.Random() % (limit + 1);
  ++failures_;
}

void Session::HangUp() {
  MQTT_Disconnect(&mqtt_);  // So that the platform does not wait for us.
  connected_ = false;
  Disconnect();
}

void Session::SetNetwork(bool on) {
  if (on == network_on_) return;
  network_on_ = on;
  if (on) failures_ = 0, next_attempt_ms_ = 0;
  if (core_.options().network != nullptr) core_.options().network(on);
}

void Session::EndCheckIn(bool succeeded) {
  if (succeeded) {
    PW_LOG_INFO("Checked in");
    HangUp();
  } else {
    PW_LOG_WARN("Gave up this check-in");
    Disconnect();
  }
  check_in_.End(port_.UptimeMs(), succeeded, port_.Random());
  SetNetwork(false);
}

// One round of receiving and sending. False when the connection is finished.
bool Session::Exchange() {
  const MQTTStatus_t status = MQTT_ProcessLoop(&mqtt_);
  if ((status != MQTTSuccess && status != MQTTNeedMoreBytes) || refused_) return false;
  const uint64_t now = port_.UptimeMs();
  if (!connected_ || publish_id_ != 0) return now - published_at_ms_ < kAnswerTimeoutMs;

  const pw::ConstByteSpan message = core_.NextMessage();
  if (message.empty()) return true;
  MQTTPublishInfo_t publish{};
  publish.qos = MQTTQoS1;
  publish.pTopicName = up_topic_;
  publish.topicNameLength = static_cast<uint16_t>(up_size_);
  publish.pPayload = message.data();
  publish.payloadLength = message.size();
  publish_id_ = MQTT_GetPacketId(&mqtt_);
  published_at_ms_ = now;
  return MQTT_Publish(&mqtt_, &publish, publish_id_) == MQTTSuccess;
}

void Session::Step() {
  const uint64_t now = port_.UptimeMs();
  if (!check_in_.Wanted(now, core_.check_in_ms(), core_.TakeCheckInRequest())) {
    core_.Tick(false);
    const uint64_t left = check_in_.next_ms() > now ? check_in_.next_ms() - now : 0;
    port_.SleepMs(static_cast<uint32_t>(std::clamp<uint64_t>(left, 1, kRestMs)));
    return;
  }
  SetNetwork(true);
  if (connected_ || core_.busy()) check_in_.Reached(now);
  if (check_in_.Expired(now)) {
    EndCheckIn(false);
    return;
  }
  if (core_.busy()) {  // The download's connection does the waiting.
    core_.Tick(false);
    return;
  }
  if (connection_ == nullptr) {
    core_.Tick(false);
    if (port_.UptimeMs() < next_attempt_ms_) {
      port_.SleepMs(kIdleWaitMs);
    } else if (!Connect()) {
      Disconnect();
    }
    return;
  }
  if (!Exchange()) {
    Disconnect();
    return;
  }
  if (connected_ && publish_id_ == 0 && core_.WantsDownload()) {
    PW_LOG_INFO("Hanging up to download firmware");
    HangUp();
    // Come back as soon as it ends.
    failures_ = 0;
    next_attempt_ms_ = 0;
    core_.StartDownload();
    return;
  }
  core_.Tick(connected_);
  if (core_.check_in_ms() > 0 && connected_ && publish_id_ == 0 && core_.Finished()) {
    EndCheckIn(true);
  }
}

void Session::Run() {
  active_session = this;
  const std::string_view id = port_.identity().device_id;
  up_size_ = static_cast<size_t>(std::snprintf(up_topic_, sizeof(up_topic_), "d/%.*s/up",
                                               static_cast<int>(id.size()), id.data()));
  down_size_ = static_cast<size_t>(std::snprintf(down_topic_, sizeof(down_topic_), "d/%.*s/down",
                                                 static_cast<int>(id.size()), id.data()));
  while (true) Step();
}

}  // namespace fwlaunch
