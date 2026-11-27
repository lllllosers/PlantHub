#pragma once

#include "core/model/Models.h"

#include <string_view>

namespace planthub::platform {

enum class StationState { SetupRequired, Waiting, Connecting, Online };
enum class StationAction { None, Connect, Disconnect };
enum class StationIssue { None, ConnectRejected, AddressTimeout, LinkLost };

bool validStationCredentials(std::string_view ssid, std::string_view secret);
bool validProvisioningCredentials(std::string_view ssid, std::string_view secret);

class StationRetry {
public:
    void reset(bool configured, core::MonotonicMs now);
    StationAction poll(core::MonotonicMs now, bool hasAddress);
    void connectFailed(core::MonotonicMs now);
    StationState state() const { return state_; }
    StationIssue issue() const { return issue_; }

private:
    void waitForRetry(core::MonotonicMs now, StationIssue issue);
    StationState state_ = StationState::SetupRequired;
    core::MonotonicMs since_ = 0;
    core::MonotonicMs wait_ = 0;
    core::MonotonicMs nextBackoff_ = 2'000;
    core::MonotonicMs lastPoll_ = 0;
    StationIssue issue_ = StationIssue::None;
};

}  // namespace planthub::platform
