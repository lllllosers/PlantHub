#pragma once

#include "application/services/IrrigationScheduler.h"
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
    std::optional<core::MonotonicMs> remainingMs;
    std::optional<double> estimatedVolumeMl;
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

struct ApiContext {
    application::IrrigationScheduler& scheduler;
    const application::Clock& clock;
    const core::ChannelCapabilities& channels;
    PumpView pump;
    StatusView status;
    std::function<std::optional<HistoryPage>(std::optional<core::ExecutionId>, std::size_t, bool)> history;
};

Response handleApi(const Request& request, const ApiContext& context);

}  // namespace planthub::web
