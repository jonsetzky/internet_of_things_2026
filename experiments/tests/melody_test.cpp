#include "../JblTone/Korobeiniki.h"

#include <cassert>
#include <cstdio>
#include <cstdlib>

int main() {
    Korobeiniki melody;
    int16_t pcm[2];
    int crossings[2] = {};
    int last = 0;
    // The opening E5 quarter note is followed by a B4 eighth note.
    for (int i = 0; i < 19845; ++i) {
        melody.fill(pcm, 1);
        assert(pcm[0] == pcm[1]);
        assert(std::abs(pcm[0]) <= 2048);
        if (i == 0 || i == 13230) {
            assert(pcm[0] == 0);
            last = 0;
        }
        if (pcm[0] > 0 && last <= 0) {
            ++crossings[i < 13230 ? 0 : 1];
        }
        last = pcm[0];
    }
    assert(crossings[0] >= 185 && crossings[0] <= 201);
    assert(crossings[1] >= 66 && crossings[1] <= 76);
    melody.reset();
    int16_t a[256];
    int16_t b[256];
    melody.fill(a, 128);
    melody.reset();
    for (int i = 0; i < 128; ++i) {
        melody.fill(b + 2 * i, 1);
        assert(a[2 * i] == b[2 * i]);
    }
    Korobeiniki handsFree(8000);
    last = 0;
    int count = 0;
    for (int i = 0; i < 2400; ++i) {
        handsFree.fill(pcm, 1);
        if (pcm[0] > 0 && last <= 0) {
            ++count;
        }
        last = pcm[0];
    }
    assert(count >= 190 && count <= 200);
    handsFree.fill(pcm, 1);
    assert(pcm[0] == 0); // Next note starts after 300 ms at 8 kHz.
    std::puts("Korobeiniki opening pitch and timing at 44.1 and 8 kHz, stereo output, and restart verified");
}
