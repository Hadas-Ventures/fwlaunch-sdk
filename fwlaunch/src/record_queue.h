#pragma once

#include <cstddef>
#include <cstdint>

#include "pw_bytes/span.h"

namespace fwlaunch {

// A ring of records of different sizes. A new record pushes out the oldest ones.
// Its state can live in memory that survives a crash, so it never trusts it
// before Valid() says so.
class RecordQueue {
 public:
  struct State {
    uint32_t head = 0;  // Offset of the oldest record.
    uint32_t used = 0;
    uint32_t count = 0;
  };

  RecordQueue(State& state, pw::ByteSpan storage) : state_(state), storage_(storage) {}

  // The record is `a` followed by `b`. Returns how many old records were pushed
  // out. A record too big to ever fit counts as pushed out itself.
  size_t Push(pw::ConstByteSpan a, pw::ConstByteSpan b);
  void Pop(size_t count);
  void Clear() { state_ = {}; }
  size_t count() const { return state_.count; }

  // Goes through the records from the oldest.
  struct Cursor {
    uint32_t offset;
    uint32_t left;
  };
  Cursor Begin() const { return {state_.head, state_.count}; }
  // Copies the next record. Returns its size, or 0 at the end.
  size_t Next(Cursor& cursor, pw::ByteSpan out) const;
  void Skip(Cursor& cursor) const;

  bool Valid() const;

 private:
  uint32_t SizeAt(uint32_t offset) const;
  uint32_t Wrap(uint32_t offset) const {
    return offset >= storage_.size() ? offset - static_cast<uint32_t>(storage_.size()) : offset;
  }
  void Append(pw::ConstByteSpan data);

  State& state_;
  pw::ByteSpan storage_;
};

}  // namespace fwlaunch
