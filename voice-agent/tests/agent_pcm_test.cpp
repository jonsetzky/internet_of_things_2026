#include "../firmware/AgentPcm.h"
#include <cassert>
#include <cstdio>

using namespace agent_pcm;

static void fifo() {
    Fifo<8> fifo;
    const uint8_t in[] = {1, 2, 3, 4, 5, 6, 7, 8, 9};
    uint8_t out[9] = {};
    assert(fifo.size() == 0 && fifo.space() == 8);
    assert(!fifo.push(in, 9));
    assert(fifo.push(in, 6));
    assert(fifo.pop(out, 4) == 4 && out[0] == 1 && out[3] == 4);
    // Wrap around the end of the buffer.
    assert(fifo.push(in + 6, 3) && fifo.size() == 5);
    assert(fifo.pop(out, 9) == 5);
    assert(out[0] == 5 && out[1] == 6 && out[2] == 7 && out[3] == 8 && out[4] == 9);
    assert(fifo.size() == 0 && fifo.pop(out, 1) == 0);
    fifo.push(in, 3);
    fifo.clear();
    assert(fifo.size() == 0 && fifo.space() == 8);
}

static void replies() {
    // Empty batch: no frames ready yet.
    assert(validReply(0, 0, -1, 0, 2));
    assert(!validReply(2, 0, -1, 0, 2));
    // Middle of a reply: every frame must be full.
    assert(validReply(2 * FrameBytes, 0, 5, 2, 2));
    assert(!validReply(2 * FrameBytes - 2, 0, 5, 2, 2));
    // Final batch: the last frame may be shorter, but not empty or odd-sized.
    assert(validReply(FrameBytes + 2, 4, 5, 2, 2));
    assert(validReply(2 * FrameBytes, 4, 5, 2, 2));
    assert(!validReply(FrameBytes, 4, 5, 2, 2));
    assert(!validReply(FrameBytes + 3, 4, 5, 2, 2));
    // Malformed headers.
    assert(!validReply(FrameBytes, -1, 5, 1, 2));
    assert(!validReply(3 * FrameBytes, 0, 5, 3, 2));
    assert(!validReply(0, 0, 5, 0, 2));
    assert(!validReply(2 * FrameBytes, 5, 5, 2, 2));
}

int main() {
    fifo();
    replies();
    std::puts("Agent PCM: FIFO wrap-around and reply batch validation verified");
}
