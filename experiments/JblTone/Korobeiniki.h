#pragma once

#include <cstddef>
#include <cstdint>
#include "Tone.h"

class Korobeiniki {
public:
    explicit Korobeiniki(uint32_t sampleRate = Tone::sampleRate) : sampleRate_(sampleRate) {}

    void reset() {
        note_ = 0;
        frame_ = 0;
    }

    void fill(int16_t *stereo, std::size_t frames) {
        // The traditional Korobeiniki melody, with durations in eighth notes.
        constexpr uint16_t E5 = 659, B4 = 494, C5 = 523, D5 = 587;
        constexpr uint16_t A4 = 440, F5 = 698, A5 = 880, G5 = 784, Gs4 = 415;
        struct Note { uint16_t hz; uint8_t beats; };
        static constexpr Note score[] = {
            {E5,2}, {B4,1}, {C5,1}, {D5,2}, {C5,1}, {B4,1},
            {A4,2}, {A4,1}, {C5,1}, {E5,2}, {D5,1}, {C5,1},
            {B4,3}, {C5,1}, {D5,2}, {E5,2}, {C5,2}, {A4,2}, {A4,2}, {0,2},
            {0,1}, {D5,2}, {F5,1}, {A5,2}, {G5,1}, {F5,1},
            {E5,3}, {C5,1}, {E5,2}, {D5,1}, {C5,1},
            {B4,2}, {B4,1}, {C5,1}, {D5,2}, {E5,2}, {C5,2}, {A4,2}, {A4,2}, {0,2},
            {E5,4}, {C5,4}, {D5,4}, {B4,4}, {C5,4}, {A4,4}, {Gs4,4}, {B4,4},
            {E5,4}, {C5,4}, {D5,4}, {B4,4}, {C5,2}, {E5,2}, {A5,4}, {0,4},
        };
        const uint32_t eighthFrames = sampleRate_ * 15 / 100;
        constexpr uint32_t fadeFrames = 128;
        for (std::size_t i = 0; i < frames; ++i) {
            const auto &note = score[note_];
            const uint32_t length = note.beats * eighthFrames;
            if (frame_ == 0) {
                phase_ = 0;
                step_ = static_cast<uint32_t>((static_cast<uint64_t>(note.hz) << 32) / sampleRate_);
            }

            int16_t sample = 0;
            if (note.hz != 0) {
                const int index = phase_ >> 24;
                const int wave = (index < 128 ? index : 255 - index) * 32 - 2048;
                const uint32_t remaining = length - 1 - frame_;
                const uint32_t edge = frame_ < remaining ? frame_ : remaining;
                const int gain = edge < fadeFrames ? edge : fadeFrames;
                sample = wave * gain / static_cast<int>(fadeFrames);
                phase_ += step_;
            }
            *stereo++ = sample;
            *stereo++ = sample;
            if (++frame_ == length) {
                frame_ = 0;
                note_ = (note_ + 1) % (sizeof(score) / sizeof(score[0]));
            }
        }
    }

private:
    const uint32_t sampleRate_;
    std::size_t note_ = 0;
    uint32_t frame_ = 0;
    uint32_t phase_ = 0;
    uint32_t step_ = 0;
};
