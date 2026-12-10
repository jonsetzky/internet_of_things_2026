#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace agent_pcm {

constexpr size_t SampleRate = 8000;
constexpr size_t FrameBytes = SampleRate / 10 * sizeof(int16_t);
constexpr size_t ReplyFrames = 2;

// One writer and one reader, protected by the caller's short critical section.
template <size_t Capacity>
class Fifo {
 public:
  size_t size() const { return used_; }
  size_t space() const { return Capacity - used_; }
  void clear() { head_ = used_ = 0; }

  bool push(const uint8_t *data, size_t count) {
    if (count > space()) return false;
    const size_t tail = (head_ + used_) % Capacity;
    const size_t contiguous = count < Capacity - tail ? count : Capacity - tail;
    memcpy(data_ + tail, data, contiguous);
    if (count > contiguous) memcpy(data_, data + contiguous, count - contiguous);
    used_ += count;
    return true;
  }

  size_t pop(uint8_t *output, size_t count) {
    if (count > used_) count = used_;
    const size_t contiguous = count < Capacity - head_ ? count : Capacity - head_;
    memcpy(output, data_ + head_, contiguous);
    if (count > contiguous) memcpy(output + contiguous, data_, count - contiguous);
    head_ = (head_ + count) % Capacity;
    used_ -= count;
    return count;
  }

 private:
  uint8_t data_[Capacity];
  size_t head_ = 0;
  size_t used_ = 0;
};

inline bool validReply(size_t bytes, int first, int last, int count, size_t requested) {
  if (first < 0 || last < -1 || count < 0 || static_cast<size_t>(count) > requested) return false;
  if (first > last) return count == 0 && bytes == 0;
  const size_t available = static_cast<size_t>(last) - first + 1;
  if (count == 0 || static_cast<size_t>(count) > available) return false;
  const size_t fullBytes = static_cast<size_t>(count) * FrameBytes;
  if (static_cast<size_t>(count) < available) return bytes == fullBytes;
  return bytes > fullBytes - FrameBytes && bytes <= fullBytes && bytes % sizeof(int16_t) == 0;
}

}  // namespace agent_pcm
