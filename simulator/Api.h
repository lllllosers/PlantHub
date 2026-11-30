#pragma once

#include "HttpServer.h"
#include "HostPlatform.h"
#include "application/services/IrrigationScheduler.h"
#include <random>

namespace planthub::simulator {

class Api {
public:
    Api(app::IrrigationScheduler& scheduler, HostClock& clock, HostSensors& sensors,
        const HostPump& pump, const HostStorage& storage, fs::path frontend)
        : scheduler_(scheduler), clock_(clock), sensors_(sensors), pump_(pump), storage_(storage),
          frontend_(std::move(frontend)) {}

    Response handle(const Request& request);
    bool shutdownRequested() const { return shutdown_; }

private:
    app::IrrigationScheduler& scheduler_;
    HostClock& clock_;
    HostSensors& sensors_;
    const HostPump& pump_;
    const HostStorage& storage_;
    const fs::path frontend_;
    web::RequestTickets requestTickets_{[] {
        std::random_device random;
        const auto high = static_cast<core::RequestId>(random());
        return (high << 32) | random();
    }};
    bool shutdown_ = false;
};

}  // namespace planthub::simulator
