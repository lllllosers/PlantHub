#pragma once

#include "application/ports/Devices.h"
#include "platform/esp32/board/BoardProfile.h"

namespace planthub::platform {

inline constexpr double ads1115VoltsPerCount = 4.096 / 32768.0;
inline constexpr core::AdcCount ads1115MinRaw = 0;
inline constexpr core::AdcCount ads1115MaxRaw = 0x7ffe;

// 与实际 Wire 适配共用命令、校验和采样时刻。仅由普通服务调用。
template <typename Bus>
class RevBSensors final : public application::SensorSource {
public:
    RevBSensors(Bus& bus, const application::Clock& clock) : bus_(bus), clock_(clock) {}

    std::optional<application::SoilSample> readSoil(core::LogicalChannel channel) override {
        using application::Acquisition;
        constexpr auto address = board::ads1115Address;
        if (!bus_.ready() || !channel || channel > board::soilAdcChannels.size()) {
            return application::SoilSample{clock_.now(), Acquisition::Missing, {}};
        }
        const auto mux = 4 + board::soilAdcChannels[channel - 1];
        // 单端、±4.096 V、单次转换、128 SPS、关闭比较器。
        const auto config = static_cast<std::uint16_t>(0x8383 | (mux << 12));
        const auto failed = [&] { return application::SoilSample{clock_.now(), Acquisition::Failed, {}}; };
        // 以触发前的时刻保守标记数据，读回延迟不能使旧转换变新。
        const auto captured = clock_.now();
        if (!bus_.write(address, std::array<std::uint8_t, 3>{
                                    1, static_cast<std::uint8_t>(config >> 8), static_cast<std::uint8_t>(config)})) {
            return failed();
        }
        bus_.waitMs(9);
        for (unsigned attempt = 0; attempt < 4; ++attempt) {
            std::array<std::uint8_t, 2> bytes{};
            if (!bus_.writeRead(address, 1, bytes) || (word(bytes.data()) & 0x7fff) != (config & 0x7fff)) {
                return failed();
            }
            if (bytes[0] & 0x80) {
                if (!bus_.writeRead(address, 0, bytes)) {
                    return failed();
                }
                const auto raw = word(bytes.data());
                if (raw > ads1115MaxRaw) {
                    return application::SoilSample{captured, Acquisition::Invalid, {}};
                }
                return application::SoilSample{captured, Acquisition::Success, raw};
            }
            if (attempt < 3) {
                bus_.waitMs(2);
            }
        }
        return failed();
    }

    std::optional<application::AirSample> readAir() override {
        using application::Acquisition;
        constexpr auto address = board::sht31CandidateAddress;
        if (!bus_.ready()) {
            return application::AirSample{clock_.now(), Acquisition::Missing, {}, {}};
        }
        std::array<std::uint8_t, 6> bytes{};
        const auto captured = clock_.now();
        if (!bus_.write(address, std::array<std::uint8_t, 2>{0x24, 0x00})) {
            return application::AirSample{clock_.now(), Acquisition::Failed, {}, {}};
        }
        bus_.waitMs(16);
        if (!bus_.read(address, bytes)) {
            return application::AirSample{clock_.now(), Acquisition::Failed, {}, {}};
        }
        const float temperature = -45.0f + 175.0f * word(bytes.data()) / 65535.0f;
        if (!validCrc(bytes.data()) || !validCrc(bytes.data() + 3) || temperature < -40 || temperature > 125) {
            return application::AirSample{captured, Acquisition::Invalid, {}, {}};
        }
        return application::AirSample{captured, Acquisition::Success, temperature,
                                      100.0f * word(bytes.data() + 3) / 65535.0f};
    }

private:
    static std::uint16_t word(const std::uint8_t* bytes) {
        return static_cast<std::uint16_t>((bytes[0] << 8) | bytes[1]);
    }

    static bool validCrc(const std::uint8_t* bytes) {
        std::uint8_t crc = 0xff;
        for (unsigned i = 0; i < 2; ++i) {
            crc ^= bytes[i];
            for (unsigned bit = 0; bit < 8; ++bit) {
                crc = static_cast<std::uint8_t>((crc << 1) ^ (crc & 0x80 ? 0x31 : 0));
            }
        }
        return crc == bytes[2];
    }

    Bus& bus_;
    const application::Clock& clock_;
};

}  // namespace planthub::platform
