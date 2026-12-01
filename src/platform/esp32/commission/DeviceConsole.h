#pragma once

#include "application/services/IrrigationScheduler.h"
#include "platform/esp32/commission/CommissionLine.h"
#include "platform/esp32/devices/Esp32PumpController.h"
#include "platform/esp32/devices/WireSensorBus.h"
#include "platform/esp32/network/Esp32Clock.h"
#include "platform/esp32/network/Esp32Network.h"
#include "platform/esp32/storage/LittleFsHistory.h"

namespace planthub::platform {

class DeviceWeb;
class NvsRuntimeStateStore;

class DeviceConsole {
public:
    DeviceConsole(application::IrrigationScheduler& app, WireSensorBus& bus, application::SensorSource& sensors,
                  Esp32PumpController& pumps, Esp32Network& network, Esp32Clock& clock, LittleFsHistory& history,
                  DeviceWeb& web, const NvsRuntimeStateStore& runtime)
        : app_(app), bus_(bus), sensors_(sensors), pumps_(pumps), network_(network), clock_(clock), history_(history),
          web_(web), runtime_(runtime) {}

    void begin();
    void service();

private:
    void status(Print& out);
    void resources(Print& out);
    void command(Stream& out, std::string_view line);
    void read(Stream& port, CommissionLine& parser);
    void scan(Print& out);
    void sample(Print& out);
    CommissionLine uartLine_;
    CommissionLine usbLine_;
    std::uint64_t authorization_ = 0;
    application::IrrigationScheduler& app_;
    WireSensorBus& bus_;
    application::SensorSource& sensors_;
    Esp32PumpController& pumps_;
    Esp32Network& network_;
    Esp32Clock& clock_;
    LittleFsHistory& history_;
    DeviceWeb& web_;
    const NvsRuntimeStateStore& runtime_;
    bool bootReported_ = false;
    std::uint32_t printedStation_ = 0;
    std::optional<StationConfigResult> printedStationResult_;
};

}  // namespace planthub::platform
