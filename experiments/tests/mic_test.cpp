#include "../JblTone/MicLevel.h"
#include <cassert>
#include <cmath>
#include <cstdio>

int main() {
    MicLevel level;
    assert(level.samples() == 0);
    level.add(0);
    assert(std::isinf(level.dbfs()) && level.dbfs() < 0);
    level = {};
    level.add(-16384);
    level.add(16384);
    assert(std::abs(level.dbfs() - (-6.0206)) < 0.01);
    level = {};
    for (int i = 0; i < 8000; ++i) {
        level.add(i % 2 ? -32768 : 0);
    }
    assert(level.samples() == 8000);
    assert(std::abs(level.dbfs() - (-3.0103)) < 0.01);
    std::puts("Mic RMS: silence, half-scale, mixed power, and full-second accumulation verified");
}
