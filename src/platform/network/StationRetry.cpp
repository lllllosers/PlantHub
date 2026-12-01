#include "platform/network/StationRetry.h"

namespace planthub::platform {
namespace {

constexpr core::MonotonicMs connectTimeout = 20'000;
constexpr core::MonotonicMs minBackoff = 2'000;
constexpr core::MonotonicMs maxBackoff = 60'000;
constexpr core::MonotonicMs lifecycleWait = 2'000;
constexpr unsigned lifecycleAttempts = 3;

bool validSsid(std::string_view ssid) {
    return !ssid.empty() && ssid.size() <= 32 && ssid.find('\0') == std::string_view::npos;
}

bool validPassphrase(std::string_view secret) {
    return secret.size() >= 8 && secret.size() <= 63 &&
           std::all_of(secret.begin(), secret.end(), [](unsigned char c) { return c >= 0x20 && c <= 0x7e; });
}

bool hexDigit(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

}  // namespace

bool validStationCredentials(std::string_view ssid, std::string_view secret) {
    return validSsid(ssid) && (secret.empty() || validPassphrase(secret) ||
                               (secret.size() == 64 && std::all_of(secret.begin(), secret.end(), hexDigit)));
}

bool validProvisioningCredentials(std::string_view ssid, std::string_view secret) {
    return validSsid(ssid) && validPassphrase(secret);
}

void StationRetry::reset(bool configured, core::MonotonicMs now) {
    state_ = configured ? StationState::Waiting : StationState::SetupRequired;
    since_ = lastPoll_ = now;
    wait_ = 0;
    nextBackoff_ = minBackoff;
    issue_ = StationIssue::None;
}

void StationRetry::connectFailed(core::MonotonicMs now) {
    waitForRetry(now, StationIssue::ConnectRejected);
}

void StationRetry::waitForRetry(core::MonotonicMs now, StationIssue issue) {
    state_ = StationState::Waiting;
    issue_ = issue;
    since_ = now;
    wait_ = nextBackoff_;
    nextBackoff_ = std::min(nextBackoff_ * 2, maxBackoff);
}

bool StationRetry::ready(core::MonotonicMs now) const {
    return state_ == StationState::Waiting && now >= lastPoll_ && now >= since_ && now - since_ >= wait_;
}

StationAction StationRetry::poll(core::MonotonicMs now, std::optional<core::MonotonicMs> addressAt) {
    if (state_ == StationState::SetupRequired || now < lastPoll_) {
        return StationAction::None;
    }
    lastPoll_ = now;

    switch (state_) {
        case StationState::Waiting:
            if (ready(now)) {
                state_ = StationState::Connecting;
                since_ = now;
                return StationAction::Connect;
            }
            break;
        case StationState::Connecting:
            if (addressAt && *addressAt >= since_ && *addressAt <= now && *addressAt - since_ < connectTimeout) {
                state_ = StationState::Online;
                nextBackoff_ = minBackoff;
                issue_ = StationIssue::None;
            } else if (now - since_ >= connectTimeout) {
                waitForRetry(now, StationIssue::AddressTimeout);
                return StationAction::Disconnect;
            }
            break;
        case StationState::Online:
            if (!addressAt) {
                waitForRetry(now, StationIssue::LinkLost);
                return StationAction::Disconnect;
            }
            break;
        case StationState::SetupRequired:
            break;
    }
    return StationAction::None;
}

void StationLink::starting() {
    if (phase_ == Phase::Stopping) {
        restart_ = true;
    } else {
        phase_ = Phase::Starting;
    }
}

void StationLink::stopping() {
    phase_ = Phase::Stopping;
    restart_ = false;
    addressAt_.reset();
}

void StationLink::stopped() {
    if (phase_ == Phase::Stopping) {
        phase_ = restart_ ? Phase::Starting : Phase::Off;
        restart_ = false;
    }
}

void StationLink::commandFailed() {
    phase_ = Phase::Lost;
    restart_ = false;
    addressAt_.reset();
}

void StationLink::startFailed() {
    restart_ = false;
    if (phase_ == Phase::Starting) {
        phase_ = Phase::Off;
    }
}

void StationLink::started() {
    if (phase_ == Phase::Starting) {
        phase_ = Phase::Ready;
    }
}

void StationLink::connect() {
    if (phase_ == Phase::Ready) {
        phase_ = Phase::Connecting;
    }
}

void StationLink::lost() {
    if (phase_ == Phase::Connecting) {
        phase_ = Phase::Lost;
        addressAt_.reset();
    }
}

void StationLink::isolate() {
    phase_ = Phase::Isolated;
    restart_ = false;
    addressAt_.reset();
}

void StationLink::address(core::MonotonicMs now, bool assigned) {
    if (phase_ != Phase::Connecting) {
        return;
    }
    if (!assigned) {
        addressAt_.reset();
    } else if (!addressAt_) {
        addressAt_ = now;
    }
}

StationAction StationLink::poll(StationRetry& retry, core::MonotonicMs now, bool liveAddress) const {
    // 连接期限只依据同一锁内的 DHCP 事实。在线后再核对实际链路。
    return retry.poll(now, retry.state() == StationState::Connecting || liveAddress ? addressAt_ : std::nullopt);
}

bool StationLink::ready() const {
    return phase_ == Phase::Ready;
}

bool StationLink::canScan(StationState state) const {
    // DHCP 成功后仍保留 Connecting 阶段以接收后续断链事件。
    return state != StationState::Connecting &&
           (phase_ == Phase::Ready || (phase_ == Phase::Connecting && state == StationState::Online));
}

bool StationLink::waiting() const {
    return phase_ == Phase::Starting || phase_ == Phase::Stopping;
}

bool StationLink::awaitingStop() const {
    return phase_ == Phase::Stopping;
}

void StationRecovery::begin(core::MonotonicMs now, bool stopAlreadyFailed) {
    phase_ = Phase::Stop;
    since_ = now;
    attempts_ = stopAlreadyFailed ? 1 : 0;
    delay_ = stopAlreadyFailed;
}

bool StationRecovery::stationWorkReady(StationLink& link, bool running,
                                       std::optional<core::MonotonicMs> lifecycleAttempt, core::MonotonicMs now) {
    // 启动失败也可能仍在等待上一次 STA_STOP。
    if (link.waiting()) {
        if (lifecycleAttempt && overdue(now, *lifecycleAttempt)) {
            link.isolate();
            begin(now);
        }
        return false;
    }
    return running;
}

bool StationRecovery::overdue(core::MonotonicMs now, core::MonotonicMs since) {
    return now < since || now - since >= lifecycleWait;
}

void StationRecovery::failed(core::MonotonicMs now) {
    phase_ = attempts_ >= lifecycleAttempts ? Phase::Fault : Phase::Stop;
    since_ = now;
    delay_ = true;
}

void ProvisioningWindow::open(std::uint64_t authorization, core::MonotonicMs now) {
    authorization_ = authorization;
    opened_ = now;
    active_ = true;
    closing_ = closeOnConnect_ = false;
    closeFailures_ = 0;
}

void ProvisioningWindow::closed() {
    active_ = closing_ = closeOnConnect_ = false;
}

void ProvisioningWindow::noteCloseFailure() {
    if (autoClosePending()) {
        ++closeFailures_;
    }
}

bool ProvisioningWindow::usable(core::MonotonicMs now) const {
    return active_ && !closing_ && now >= opened_ && now - opened_ < 600'000;
}

bool ProvisioningWindow::shouldClose(core::MonotonicMs now, bool online) {
    if (!usable(now) || (closeOnConnect_ && online)) {
        requestClose();
    }
    return closing_;
}

}  // namespace planthub::platform
