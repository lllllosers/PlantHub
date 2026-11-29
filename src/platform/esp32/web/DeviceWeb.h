#pragma once

#include "WebCredentials.h"
#include "platform/esp32/devices/Esp32PumpController.h"
#include "platform/esp32/network/Esp32Clock.h"
#include "platform/esp32/network/Esp32Network.h"
#include "platform/esp32/storage/LittleFsHistory.h"
#include "web/HttpInput.h"
#include "web/WebAccess.h"
#include <WebServer.h>

namespace planthub::platform {

class DeviceWeb final : private WebServer {
public:
    DeviceWeb(application::IrrigationScheduler& scheduler, const Esp32Clock& clock, Esp32Network& network,
              const Esp32PumpController& pump, const LittleFsHistory& history)
        : WebServer(80), scheduler_(scheduler), clock_(clock), network_(network), pump_(pump), history_(history) {}

    void start();
    void service();
    bool adminReady() const { return credentials_.ready(); }
#ifdef PLANTHUB_COMMISSION_STORAGE
    bool enrollAdmin(std::string_view password) { return credentials_.enroll(password); }
    const char* authorizeProvisioning(std::uint64_t authorization);
#endif
    std::optional<StationConfigResult> lastStationResult() const { return lastStationResult_; }

private:
    struct StationChange {
        std::optional<std::uint64_t> authorization;
        std::string ssid;
        std::string password;
    };

    web::Interface currentInterface() const;
    void closeClient();
    void dispatch(const web::HttpInput& input);
    void reply(web::Response response);
    void prepare(int code, const char* type, std::size_t size);
    bool asset(std::string_view path, bool provisioning, const web::Headers& headers);
    web::Response queueStation(const web::Request& request, bool provisioning);
    void applyStation();
    bool idle() const;
    std::optional<web::HistoryPage> readHistory(std::optional<core::ExecutionId> before, std::size_t limit,
                                                bool latestPerZone) const;

    application::IrrigationScheduler& scheduler_;
    const Esp32Clock& clock_;
    Esp32Network& network_;
    const Esp32PumpController& pump_;
    const LittleFsHistory& history_;
    WebCredentials credentials_;
    std::string input_;
    String responseHeader_;
    std::string responseBody_;
    std::string_view flashBody_;
    std::size_t sent_ = 0;
    core::MonotonicMs deadline_ = 0;
    web::Interface sessionInterface_ = web::Interface::Denied;
    std::array<char, 33> setupCode_{};
    std::optional<std::uint64_t> setupAuthorization_;
    std::optional<StationChange> pending_;
    core::MonotonicMs applyAt_ = 0;
    std::optional<StationConfigResult> lastStationResult_;
};

}  // namespace planthub::platform
