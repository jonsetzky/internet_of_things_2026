#pragma once
#include <stdint.h>
#include <stddef.h>

// 8 kHz, mono signed 16-bit PCM. Caller synchronizes input/next/reset.
class VoiceReplay {
 public:
  enum State { Listening, Recording, Playing };
  static constexpr size_t SampleRate = 8000;
  static constexpr size_t TriggerSamples = 800; // 100 ms RMS window

  void reset() {
    state_ = Listening;
    index_ = windowCount_ = 0;
    sumSquares_ = 0;
    cooldown_ = 0;
  }
  State state() const { return state_; }

  void input(int16_t sample) {
    if (state_ == Playing) return;
    if (state_ == Recording) {
      samples_[index_++] = sample;
      if (index_ == SampleRate) { index_ = 0; state_ = Playing; }
      return;
    }
    if (cooldown_) { --cooldown_; return; }
    const int32_t s = sample;
    sumSquares_ += static_cast<uint64_t>(s * s);
    if (++windowCount_ == TriggerSamples) {
      // -50 dBFS squared relative to 32768, rounded up for strict threshold.
      if (sumSquares_ > uint64_t{10737} * TriggerSamples) {
        state_ = Recording;
        index_ = 0;
      }
      sumSquares_ = 0;
      windowCount_ = 0;
    }
  }
  bool next(int16_t &sample) {
    if (state_ != Playing) return false;
    sample = samples_[index_++];
    if (index_ == SampleRate) {
      index_ = 0;
      state_ = Listening;
      cooldown_ = SampleRate; // Ignore delayed acoustic echo after playback.
    }
    return true;
  }
 private:
  int16_t samples_[SampleRate] = {};
  State state_ = Listening;
  size_t index_ = 0, windowCount_ = 0, cooldown_ = 0;
  uint64_t sumSquares_ = 0;
};
