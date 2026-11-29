#pragma once

#include "platform/esp32/board/BoardProfile.h"

#include <Wire.h>
#include <Arduino.h>

namespace planthub::platform {

class WireSensorBus {
public:
    bool begin() {
        Wire.setTimeOut(25);
        ready_ = Wire.begin(board::i2cSdaGpio, board::i2cSclGpio, board::i2cFrequencyHz);
        return ready_;
    }
    bool ready() const { return ready_; }
    std::uint8_t probe(std::uint8_t address) {
        if (!ready_) {
            return 4;
        }
        Wire.beginTransmission(address);
        return Wire.endTransmission();
    }
    void waitMs(std::uint32_t ms) { delay(ms); }

    template <std::size_t N>
    bool write(std::uint8_t address, const std::array<std::uint8_t, N>& bytes) {
        Wire.beginTransmission(address);
        const auto length = Wire.write(bytes.data(), N);
        const auto status = Wire.endTransmission();
        return length == N && status == 0;
    }

    template <std::size_t N>
    bool read(std::uint8_t address, std::array<std::uint8_t, N>& bytes) {
        if (Wire.requestFrom(address, N) != N) {
            return false;
        }
        for (auto& byte : bytes) {
            const int value = Wire.read();
            if (value < 0) {
                return false;
            }
            byte = static_cast<std::uint8_t>(value);
        }
        return true;
    }

    template <std::size_t N>
    bool writeRead(std::uint8_t address, std::uint8_t reg, std::array<std::uint8_t, N>& bytes) {
        Wire.beginTransmission(address);
        Wire.write(reg);
        return Wire.endTransmission(false) == 0 && read(address, bytes);
    }

private:
    bool ready_ = false;
};

}  // namespace planthub::platform
