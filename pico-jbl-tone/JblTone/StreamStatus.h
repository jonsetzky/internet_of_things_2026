#pragma once

#include <cstdint>

class StreamStatus {
public:
    bool update(uint32_t packetCount, uint32_t now) {
        if (packetCount != lastCount_) {
            lastCount_ = packetCount;
            lastSeen_ = now;
            active_ = true;
        } else if (now - lastSeen_ >= 1000) {
            active_ = false;
        }
        return active_;
    }

private:
    uint32_t lastCount_ = 0;
    uint32_t lastSeen_ = 0;
    bool active_ = false;
};
