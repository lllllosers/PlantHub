#pragma once

#include "core/model/Models.h"

#include <string_view>

namespace planthub::platform {

enum class StationState { SetupRequired, Waiting, Connecting, Online };
enum class StationAction { None, Connect, Disconnect };
enum class StationIssue { None, ConnectRejected, AddressTimeout, LinkLost, Lifecycle, LifecycleFault };
enum class StationConfigResult { Invalid, Unauthorized, Unavailable, SaveFailed, SavedOffline, Applied };
enum class ProvisioningClose { Failed, StationKept, RadioStopped };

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
    void isolate();
    void address(core::MonotonicMs now, bool assigned);
    StationAction poll(StationRetry& retry, core::MonotonicMs now, bool liveAddress) const;
    bool ready() const;
    bool canScan(StationState state) const;
    bool waiting() const;
    bool awaitingStop() const;
    std::optional<core::MonotonicMs> addressAt() const { return addressAt_; }

private:
    enum class Phase { Off, Starting, Ready, Connecting, Lost, Stopping, Isolated };
    Phase phase_ = Phase::Off;
    bool restart_ = false;
    std::optional<core::MonotonicMs> addressAt_;
};

// 在普通服务上下文中推进。每轮调用至多执行一个恢复步骤。
class StationRecovery {
public:
    void begin(core::MonotonicMs now, bool stopAlreadyFailed = false);
    bool stationWorkReady(StationLink& link, bool running,
                          std::optional<core::MonotonicMs> lifecycleAttempt, core::MonotonicMs now);
    bool active() const { return phase_ != Phase::Idle; }
    bool faulted() const { return phase_ == Phase::Fault; }
    static bool overdue(core::MonotonicMs now, core::MonotonicMs since);

    template <typename StopAndFence, typename FencePassed, typename Rebuild, typename Started>
    void service(core::MonotonicMs now, StopAndFence stopAndFence, FencePassed fencePassed,
                 Rebuild rebuild, Started started) {
        switch (phase_) {
            case Phase::Stop:
                if (delay_ && !overdue(now, since_)) {
                    return;
                }
                ++attempts_;
                if (stopAndFence()) {
                    phase_ = Phase::Drain;
                    since_ = now;
                } else {
                    failed(now);
                }
                return;
            case Phase::Drain:
                if (fencePassed()) {
                    if (rebuild()) {
                        phase_ = Phase::Verify;
                        since_ = now;
                    } else {
                        failed(now);
                    }
                } else if (overdue(now, since_)) {
                    failed(now);
                }
                return;
            case Phase::Verify:
                if (started()) {
                    phase_ = Phase::Idle;
                } else if (overdue(now, since_)) {
                    failed(now);
                }
                return;
            case Phase::Idle:
            case Phase::Fault:
                return;
        }
    }

private:
    void failed(core::MonotonicMs now);

    enum class Phase { Idle, Stop, Drain, Verify, Fault };
    Phase phase_ = Phase::Idle;
    core::MonotonicMs since_ = 0;
    unsigned attempts_ = 0;
    bool delay_ = false;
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
    std::optional<std::uint64_t> currentAuthorization(core::MonotonicMs now) const {
        return usable(now) ? std::optional{authorization_} : std::nullopt;
    }
    bool accepts(std::optional<std::uint64_t> authorization, core::MonotonicMs now) const {
        return !authorization || (sameAuthorization(*authorization) && usable(now));
    }
    bool shouldClose(core::MonotonicMs now, bool online);

    template <typename DropAp, typename StopRadio>
    ProvisioningClose closeRadio(bool canKeepStation, DropAp dropAp, StopRadio stopRadio) {
        requestClose();
        if (canKeepStation && dropAp()) {
            return ProvisioningClose::StationKept;
        }
        if (stopRadio()) {
            return ProvisioningClose::RadioStopped;
        }
        noteCloseFailure();
        return ProvisioningClose::Failed;
    }

    // 空标识仅由已完成接口分流和同源检查的 STA 入口传入。
    template <typename Apply>
    StationConfigResult submitStation(std::optional<std::uint64_t> authorization, core::MonotonicMs now,
                                      Apply apply) {
        if (!accepts(authorization, now)) {
            return StationConfigResult::Unauthorized;
        }
        return apply();
    }

private:
    std::uint64_t authorization_ = 0;
    core::MonotonicMs opened_ = 0;
    bool active_ = false;
    bool closing_ = false;
    bool closeOnConnect_ = false;
    unsigned closeFailures_ = 0;
};

}  // namespace planthub::platform
