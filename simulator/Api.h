#pragma once

#include "HttpServer.h"
#include "HostPlatform.h"
#include "application/services/IrrigationScheduler.h"

namespace planthub::simulator {

class Api {
public:
    Api(app::IrrigationScheduler& scheduler, const HostClock& clock, HostSensors& sensors,
        const HostPump& pump, const HostStorage& storage, fs::path frontend)
        : scheduler_(scheduler), clock_(clock), sensors_(sensors), pump_(pump), storage_(storage),
          frontend_(std::move(frontend)) {}

    Response handle(const Request& request);
    bool shutdownRequested() const { return shutdown_; }

private:
    app::IrrigationScheduler& scheduler_;
    const HostClock& clock_;
    HostSensors& sensors_;
    const HostPump& pump_;
    const HostStorage& storage_;
    const fs::path frontend_;
    bool shutdown_ = false;
};

}  // namespace planthub::simulator
