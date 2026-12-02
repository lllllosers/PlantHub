#include <Arduino.h>
#include <esp_attr.h>

#include "application/services/IrrigationScheduler.h"
#include "platform/devices/RevBSensors.h"
#include "platform/esp32/commission/DeviceConsole.h"
#include "platform/esp32/devices/Esp32PumpController.h"
#include "platform/esp32/devices/WireSensorBus.h"
#include "platform/esp32/network/Esp32Clock.h"
#include "platform/esp32/network/Esp32Network.h"
#include "platform/esp32/storage/LittleFsHistory.h"
#include "platform/esp32/storage/NvsStores.h"
#include "platform/esp32/web/DeviceWeb.h"

static_assert(__cplusplus == 201703L, "PlantHub requires C++17");

namespace {

using namespace planthub;

platform::Esp32Clock deviceClock;

platform::Esp32PumpController& pumpController() {
    // YYNMOS-4 高有效候选，GPIO 带载和默认关断仍须实测。
    static DRAM_ATTR platform::Esp32PumpController pump{platform::PumpPolarity::ActiveHigh, deviceClock};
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
    platform::DeviceWeb web{scheduler, deviceClock, network, pumpController(), history};
    platform::DeviceConsole console{scheduler, bus, sensors, pumpController(), network, deviceClock, history, web,
                                    runtime};
    std::optional<core::MonotonicMs> lastTick;
};

Services& services() {
    static Services instance;
    return instance;
}

}  // namespace

void setup() {
    auto& pump = pumpController();
    pump.begin();
    auto& device = services();
    // 在加载配置和账本前沿用全局停止，旧自动规则须现场主动恢复。
    device.scheduler.irrigation().stopAll();
    device.console.begin();
    device.bus.begin();
    device.history.mount();
    device.network.begin(platform::Esp32Clock::monotonicMs());
    device.web.start();
}

void loop() {
    auto& device = services();
    device.network.service(platform::Esp32Clock::monotonicMs());
    deviceClock.service(device.network.status().stationIPv4.has_value());
    if (const auto confirmed = deviceClock.takeUtcConfirmation()) {
        device.history.confirmCleanupUtc(*confirmed);
        device.scheduler.irrigation().confirmReceiptUtc(*confirmed);
    }

    const auto now = platform::Esp32Clock::monotonicMs();
    if (!device.lastTick || now < *device.lastTick || now - *device.lastTick >= 1'000) {
        device.lastTick = now;
        device.scheduler.tick();
        if (!device.scheduler.irrigation().firmwareMaintenance()) {
            if (const auto* loaded = device.scheduler.configuration().current()) {
                device.history.maintain(loaded->config, deviceClock.now());
            }
        }
    }
    device.console.service();
    device.web.service();
    device.web.serviceMonitoringHistory();
    delay(20);
}
