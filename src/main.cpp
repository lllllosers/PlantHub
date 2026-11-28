#include <Arduino.h>
#include <esp_attr.h>

#include "application/services/IrrigationScheduler.h"
#include "platform/devices/RevBSensors.h"
#include "platform/esp32/devices/Esp32PumpController.h"
#include "platform/esp32/devices/WireSensorBus.h"
#include "platform/esp32/network/Esp32Clock.h"
#include "platform/esp32/network/Esp32Network.h"
#include "platform/esp32/storage/LittleFsHistory.h"
#include "platform/esp32/storage/NvsStores.h"

static_assert(__cplusplus == 201703L, "PlantHub requires C++17");

namespace {

using namespace planthub;

platform::Esp32Clock deviceClock;

platform::Esp32PumpController& pumpController() {
    // Rev B 的有效电平必须实测后另行评审。此版两路始终禁用输出。
    static DRAM_ATTR platform::Esp32PumpController pump{platform::PumpPolarity::Unconfirmed, deviceClock};
    return pump;
}

core::ChannelCapabilities capabilities() {
    core::ChannelCapabilities channels;
    for (core::LogicalChannel channel = 1; channel <= board::soilAdcChannels.size(); ++channel) {
        channels.soilChannels.push_back(channel);
    }
    for (core::LogicalChannel channel = 1; channel <= board::pumpGpios.size(); ++channel) {
        channels.pumpChannels.push_back(channel);
    }
    return channels;
}

struct Services {
    platform::WireSensorBus bus;
    platform::RevBSensors<platform::WireSensorBus> sensors{bus, deviceClock};
    platform::NvsConfigStore config;
    platform::NvsRuntimeStateStore runtime;
    platform::LittleFsHistory history;
    platform::Esp32Network network;
    application::IrrigationScheduler scheduler{capabilities(), deviceClock, sensors, pumpController(),
                                               config, runtime, history};
    std::optional<core::MonotonicMs> lastTick;
};

Services& services() {
    static Services instance;
    return instance;
}

#ifdef PLANTHUB_COMMISSION_STORAGE
constexpr bool storageCommissioningBuild = true;
#else
constexpr bool storageCommissioningBuild = false;
#endif

void requestNewStorage(platform::Esp32PumpController& pump) {
    // 仅授权调试构建可用。操作者须独立确认设备从未投入使用，且断开泵动力电源。
    constexpr char confirmation[] = "PROVISION NEW STORAGE";
    Serial.begin(115200);
    Serial.println("Authorized commissioning only. Pumps must be disconnected. Enter PROVISION NEW STORAGE.");
    std::size_t matched = 0;
    const auto opened = platform::Esp32Clock::monotonicMs();
    while (platform::Esp32Clock::monotonicMs() - opened < 30'000) {
        const int byte = Serial.read();
        if (byte == '\n' || byte == '\r') {
            if (matched == sizeof(confirmation) - 1) {
                const bool authorized = pump.allPumpsVerifiedOff() && platform::provisionNewStorage();
                Serial.println(authorized ? "Storage authorization recorded." : "Storage authorization rejected.");
                return;
            }
            matched = 0;
        } else if (byte >= 0) {
            matched = matched < sizeof(confirmation) - 1 && byte == confirmation[matched]
                ? matched + 1 : sizeof(confirmation);
        }
        delay(1);
    }
}

}  // namespace

void setup() {
    auto& pump = pumpController();
    pump.begin();
    if constexpr (storageCommissioningBuild) {
        requestNewStorage(pump);
    }
    auto& device = services();
    device.bus.begin();
    device.history.mount();
    device.network.begin(platform::Esp32Clock::monotonicMs());
}

void loop() {
    auto& device = services();
    device.network.service(platform::Esp32Clock::monotonicMs());
    deviceClock.service(device.network.status().stationIPv4.has_value());
    if (const auto confirmed = deviceClock.takeUtcConfirmation()) {
        device.history.confirmCleanupUtc(*confirmed);
    }

    const auto now = platform::Esp32Clock::monotonicMs();
    if (!device.lastTick || now < *device.lastTick || now - *device.lastTick >= 1'000) {
        device.lastTick = now;
        device.scheduler.tick();
        if (const auto* loaded = device.scheduler.configuration().current()) {
            device.history.maintain(loaded->config, deviceClock.now());
        }
    }
    delay(20);
}
