#include "enhanced_ack.h"

#include <vector>

#include "pw_unit_test/framework.h"

namespace fwlaunch::zephyr {
namespace {

using Bytes = std::vector<uint8_t>;

Bytes Ack(const Bytes& frame, bool more_waiting = false) {
  Bytes ack(kEnhancedAckSize);
  ack.resize(WriteEnhancedAck(frame.data(), frame.size(), more_waiting, ack.data()));
  return ack;
}

TEST(EnhancedAck, ShortAddressesInOneNetwork) {
  // Asks for an answer, one network number, 2015, short to short. Then sequence, network, to, from.
  const Bytes frame = {0x61, 0xa8, 7, 0xb5, 0x0e, 0x01, 0x6c, 0x00, 0x6c, 0xaa, 0xbb};
  EXPECT_EQ(Ack(frame), (Bytes{0x02, 0x28, 7, 0xb5, 0x0e, 0x00, 0x6c}));
  EXPECT_EQ(Ack(frame, true), (Bytes{0x12, 0x28, 7, 0xb5, 0x0e, 0x00, 0x6c}));
}

TEST(EnhancedAck, AnswersToTheSendersNetwork) {
  const Bytes frame = {0x21, 0xa8, 7, 0xb5, 0x0e, 0x01, 0x6c, 0x11, 0x22, 0x00, 0x6c};
  EXPECT_EQ(Ack(frame), (Bytes{0x02, 0x28, 7, 0x11, 0x22, 0x00, 0x6c}));
}

TEST(EnhancedAck, LongAddresses) {
  const Bytes to = {1, 2, 3, 4, 5, 6, 7, 8};
  const Bytes from = {11, 12, 13, 14, 15, 16, 17, 18};
  Bytes frame = {0x21, 0xec, 9, 0xb5, 0x0e};
  frame.insert(frame.end(), to.begin(), to.end());
  frame.insert(frame.end(), from.begin(), from.end());
  Bytes want = {0x02, 0x2c, 9, 0xb5, 0x0e};
  want.insert(want.end(), from.begin(), from.end());
  EXPECT_EQ(Ack(frame), want);

  // Between two long addresses, this bit means that no network number is there at all.
  frame[0] = 0x61;
  frame.erase(frame.begin() + 3, frame.begin() + 5);
  want[0] = 0x42;
  want.erase(want.begin() + 3, want.begin() + 5);
  EXPECT_EQ(Ack(frame), want);
}

TEST(EnhancedAck, RefusesWhatItCannotAnswer) {
  const Bytes good = {0x61, 0xa8, 7, 0xb5, 0x0e, 0x01, 0x6c, 0x00, 0x6c};
  EXPECT_EQ(Ack(good).size(), 7u);
  for (size_t size = 0; size < good.size(); ++size) {
    EXPECT_TRUE(Ack(Bytes(good.begin(), good.begin() + size)).empty());
  }
  Bytes other = good;
  other[0] = 0x41;  // Asks for no answer.
  EXPECT_TRUE(Ack(other).empty());
  other = good;
  other[1] = 0x98;  // 2006, which the radio answers by itself.
  EXPECT_TRUE(Ack(other).empty());
  other = good;
  other[1] = 0xa9;  // No sequence number.
  EXPECT_TRUE(Ack(other).empty());
  other = good;
  other[1] = 0x28;  // No sender.
  EXPECT_TRUE(Ack(other).empty());
}

}  // namespace
}  // namespace fwlaunch::zephyr
