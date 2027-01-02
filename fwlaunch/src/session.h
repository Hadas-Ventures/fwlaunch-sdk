#pragma once

#include <array>
#include <atomic>
#include <cstdint>

#include "check_in.h"
#include "core.h"
#include "core_mqtt.h"

namespace fwlaunch {

// The MQTT connection to the platform, and the SDK's main loop.
class Session {
 public:
  explicit Session(Core& core) : core_(core), port_(core.port()) {}

  // Never returns.
  void Run();
  bool connected() const { return connected_; }

 private:
  void Step();
  bool Connect();
  void Disconnect();
  void HangUp();  // Disconnects on purpose.
  void SetNetwork(bool on);
  void EndCheckIn(bool succeeded);
  bool Exchange();
  void OnPacket(MQTTPacketInfo_t* packet, MQTTDeserializedInfo_t* info);
  static int32_t Receive(NetworkContext_t* context, void* data, size_t size);
  static int32_t Send(NetworkContext_t* context, const void* data, size_t size);

  Core& core_;
  Port& port_;
  Connection* connection_ = nullptr;
  std::atomic<bool> connected_ = false;  // Subscribed, so both directions work.
  CheckIn check_in_;
  bool network_on_ = false;
  bool refused_ = false;
  uint32_t failures_ = 0;
  uint64_t next_attempt_ms_ = 0;
  uint64_t connected_at_ms_ = 0;
  uint32_t wait_ms_ = 0;
  uint16_t subscribe_id_ = 0;
  uint16_t publish_id_ = 0;  // 0 when nothing is waiting for an answer.
  uint64_t published_at_ms_ = 0;

  char up_topic_[72];
  char down_topic_[72];
  size_t up_size_ = 0;
  size_t down_size_ = 0;
  MQTTContext_t mqtt_{};
  std::array<MQTTPubAckInfo_t, 2> outgoing_{};
  std::array<MQTTPubAckInfo_t, 4> incoming_{};
  std::array<uint8_t, kMaxMessageBytes + 128> buffer_;
};

}  // namespace fwlaunch
