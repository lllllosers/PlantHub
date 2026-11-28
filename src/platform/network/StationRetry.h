#pragma once

#include "core/model/Models.h"

#include <string_view>

namespace planthub::platform {

enum class StationState { SetupRequired, Waiting, Connecting, Online };
enum class StationAction { None, Connect, Disconnect };
enum class StationIssue { None, ConnectRejected, AddressTimeout, LinkLost, Lifecycle };

bool validStationCredentials(std::string_view ssid, std::string_view secret);
bool validProvisioningCredentials(std::string_view ssid, std::string_view secret);

class StationRetry {
public:
    void reset(bool configured, core::MonotonicMs now);
    StationAction poll(core::MonotonicMs now, std::optional<core::MonotonicMs> addressAt);
    bool ready(core::MonotonicMs now) const;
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

// 只有 SDK 的 STA_STOP / STA_START 清理边界和本次 DHCP 实际赋址能建立地址事实。
class StationLink {
public:
    void starting();
    void stopping();
    void stopped();
    void commandFailed();
    void startFailed();
    void started();
    void connect();
    void lost();
    void address(core::MonotonicMs now, bool assigned);
    bool ready() const;
    bool waiting() const;
    bool awaitingStop() const;
    std::optional<core::MonotonicMs> addressAt() const { return addressAt_; }

private:
    enum class Phase { Off, Starting, Ready, Connecting, Lost, Stopping };
    Phase phase_ = Phase::Off;
    bool restart_ = false;
    std::optional<core::MonotonicMs> addressAt_;
};

class ProvisioningWindow {
public:
    bool canOpen(std::uint64_t authorization) const { return !active_ && authorization > authorization_; }
    bool sameAuthorization(std::uint64_t authorization) const { return active_ && authorization_ == authorization; }
    void open(std::uint64_t authorization, core::MonotonicMs now);
    void savedStation() { closeOnConnect_ = active_; }
    void stationSaveFailed() { closeOnConnect_ = false; }
    void requestClose() { closing_ = active_; }
    void noteCloseFailure();
    bool autoClosePending() const { return closing_ && closeFailures_ < 3; }
    void closed();
    bool active() const { return active_; }
    bool usable(core::MonotonicMs now) const;
    bool shouldClose(core::MonotonicMs now, bool online);

private:
    std::uint64_t authorization_ = 0;
    core::MonotonicMs opened_ = 0;
    bool active_ = false;
    bool closing_ = false;
    bool closeOnConnect_ = false;
    unsigned closeFailures_ = 0;
};

}  // namespace planthub::platform
