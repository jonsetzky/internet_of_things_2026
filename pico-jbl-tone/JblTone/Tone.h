#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>

class Tone {
public:
    static constexpr int sampleRate = 44100;
    static constexpr int frequency = 120;
    static constexpr int amplitude = 2048;

    Tone() {
        for (std::size_t i = 0; i < periodFrames; ++i) {
            const double phase = 6.283185307179586 * frequency * i / sampleRate;
            waveform_[i] = static_cast<int16_t>(std::lround(amplitude * std::sin(phase)));
        }
    }

    void fill(int16_t *stereo, std::size_t frames) {
        for (std::size_t i = 0; i < frames; ++i) {
            const int16_t sample = waveform_[cursor_];
            *stereo++ = sample;
            *stereo++ = sample;
            if (++cursor_ == periodFrames) {
                cursor_ = 0;
            }
        }
    }

private:
    // At 44.1 kHz, 735 frames contain exactly two cycles of 120 Hz.
    static constexpr std::size_t periodFrames = 2 * sampleRate / frequency;
    static_assert(periodFrames * frequency == 2 * sampleRate, "Waveform must loop cleanly");
    int16_t waveform_[periodFrames];
    std::size_t cursor_ = 0;
};
