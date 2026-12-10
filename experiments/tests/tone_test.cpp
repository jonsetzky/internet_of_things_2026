#include "../JblTone/Tone.h"

#include <cassert>
#include <cmath>
#include <cstdio>

int main() {
    Tone tone;
    int16_t pcm[63 * 2];
    for (int start = 0; start < 44100; start += 63) {
        tone.fill(pcm, 63);
        for (int i = 0; i < 63; ++i) {
            const double time = (start + i) / 44100.0;
            const double expected = 2048 * std::sin(2 * 3.141592653589793 * 120 * time);
            assert(std::abs(pcm[2 * i] - expected) <= 0.51);
            assert(pcm[2 * i] == pcm[2 * i + 1]);
        }
    }
    std::puts("120 Hz stereo PCM verified across 44,100 frames");
}
