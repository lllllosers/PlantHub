#pragma once

#include "application/services/IrrigationScheduler.h"
#include <array>
#include <functional>
#include <string_view>

namespace planthub::web {

struct Request {
    std::string method;
    std::string target;
    std::string body;
};

struct Response {
    int status;
    std::string body;
    const char* contentType = "application/json; charset=utf-8";
};

struct PumpView {
    bool verifiedOff;
};

struct StatusView {
    std::string_view mode;
    std::string_view timeSource;
    std::string_view networkState;
    std::string_view stationIp;
    std::string_view networkIssue;
    std::optional<unsigned> pid;
    std::optional<int> clockRate;
    std::optional<bool> historyMounted;
};

struct HistoryPage {
    std::vector<std::string> rows;
    bool limited = false;
};

struct HardwareView {
    double soilVoltsPerCount = 0;
    core::AdcCount soilMinRaw = 0;
    core::AdcCount soilMaxRaw = 0;
    const std::array<int, 2>* soilAdcInputs = nullptr;
    const std::array<int, 2>* pumpGpios = nullptr;
};

class RequestTickets {
public:
    explicit RequestTickets(std::function<core::RequestId()> seed) : seed_(std::move(seed)) {}
    std::optional<core::RequestId> issue(core::MonotonicMs now);
    bool consume(core::RequestId id, core::MonotonicMs now);

private:
    struct Ticket {
        core::RequestId id = 0;
        core::MonotonicMs issued = 0;
    };
    void expire(core::MonotonicMs now);
    std::array<Ticket, 16> tickets_{};
    std::function<core::RequestId()> seed_;
    core::MonotonicMs lastNow_ = 0;
};

struct ApiContext {
    application::IrrigationScheduler& scheduler;
    const application::Clock& clock;
    const core::ChannelCapabilities& channels;
    PumpView pump;
    StatusView status;
    std::function<std::optional<HistoryPage>(std::optional<core::ExecutionId>, std::size_t, bool)> history;
    RequestTickets* requestTickets = nullptr;
    HardwareView hardware{};
    std::function<Response(application::MonitoringQuery, core::UtcSeconds, core::DurationMs)> monitoringHistory{};
};

Response handleApi(const Request& request, const ApiContext& context);
Response renderMonitoringHistory(core::UtcSeconds start, core::UtcSeconds end, bool limited,
                                 const std::vector<application::MonitoringPoint>& points);

}  // namespace planthub::web
