#pragma once

#include <cmath>
#include <cstdint>

class MicLevel {
public:
    void add(int16_t sample) {
        const int32_t value = sample;
        sumSquares_ += static_cast<uint32_t>(value * value);
        ++samples_;
    }

    uint32_t samples() const { return samples_; }

    double dbfs() const {
        if (!samples_ || !sumSquares_) {
            return -INFINITY;
        }
        return 10.0 * std::log10(static_cast<double>(sumSquares_) /
                                 (static_cast<double>(samples_) * 1073741824.0));
    }

private:
    uint64_t sumSquares_ = 0;
    uint32_t samples_ = 0;
};
