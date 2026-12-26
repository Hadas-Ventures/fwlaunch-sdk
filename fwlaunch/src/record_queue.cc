#include "record_queue.h"

#include <algorithm>
#include <cstring>

namespace fwlaunch {
namespace {
constexpr uint32_t kPrefix = 2;  // Record size, little-endian.
}

uint32_t RecordQueue::SizeAt(uint32_t offset) const {
  return static_cast<uint32_t>(storage_[offset]) |
         static_cast<uint32_t>(storage_[Wrap(offset + 1)]) << 8;
}

void RecordQueue::Append(pw::ConstByteSpan data) {
  const uint32_t tail = Wrap(state_.head + state_.used);
  const size_t first = std::min<size_t>(data.size(), storage_.size() - tail);
  if (first > 0) std::memcpy(&storage_[tail], data.data(), first);
  if (data.size() > first) std::memcpy(storage_.data(), data.data() + first, data.size() - first);
  state_.used += static_cast<uint32_t>(data.size());
}

size_t RecordQueue::Push(pw::ConstByteSpan a, pw::ConstByteSpan b) {
  const size_t size = a.size() + b.size();
  if (size == 0) return 0;
  if (size > UINT16_MAX || size + kPrefix > storage_.size()) return 1;
  size_t dropped = 0;
  while (state_.used + kPrefix + size > storage_.size()) {
    Pop(1);
    ++dropped;
  }
  const std::byte prefix[kPrefix] = {static_cast<std::byte>(size & 0xff),
                                     static_cast<std::byte>(size >> 8)};
  Append(prefix);
  Append(a);
  Append(b);
  ++state_.count;
  return dropped;
}

void RecordQueue::Pop(size_t count) {
  for (; count > 0 && state_.count > 0; --count) {
    const uint32_t bytes = kPrefix + SizeAt(state_.head);
    state_.head = Wrap(state_.head + bytes);
    state_.used -= bytes;
    --state_.count;
  }
}

size_t RecordQueue::Next(Cursor& cursor, pw::ByteSpan out) const {
  if (cursor.left == 0) return 0;
  const uint32_t size = SizeAt(cursor.offset);
  const uint32_t start = Wrap(cursor.offset + kPrefix);
  const size_t copied = std::min<size_t>(size, out.size());
  const size_t first = std::min<size_t>(copied, storage_.size() - start);
  std::memcpy(out.data(), &storage_[start], first);
  if (copied > first) std::memcpy(out.data() + first, storage_.data(), copied - first);
  Skip(cursor);
  return copied;
}

void RecordQueue::Skip(Cursor& cursor) const {
  if (cursor.left == 0) return;
  cursor.offset = Wrap(cursor.offset + kPrefix + SizeAt(cursor.offset));
  --cursor.left;
}

bool RecordQueue::Valid() const {
  if (state_.head >= storage_.size() || state_.used > storage_.size() ||
      state_.count > state_.used) {
    return false;
  }
  uint32_t offset = state_.head;
  uint32_t bytes = 0;
  for (uint32_t i = 0; i < state_.count; ++i) {
    if (bytes + kPrefix > state_.used) return false;
    const uint32_t size = SizeAt(offset);
    bytes += kPrefix + size;
    if (size == 0 || bytes > state_.used) return false;
    offset = Wrap(offset + kPrefix + size);
  }
  return bytes == state_.used;
}

}  // namespace fwlaunch
