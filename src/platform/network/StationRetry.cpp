#include "platform/network/StationRetry.h"

namespace planthub::platform {
namespace {

constexpr core::MonotonicMs connectTimeout = 20'000;
constexpr core::MonotonicMs minBackoff = 2'000;
constexpr core::MonotonicMs maxBackoff = 60'000;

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

StationAction StationRetry::poll(core::MonotonicMs now, bool hasAddress) {
    if (state_ == StationState::SetupRequired || now < lastPoll_) {
        return StationAction::None;
    }
    lastPoll_ = now;

    switch (state_) {
        case StationState::Waiting:
            if (now - since_ >= wait_) {
                state_ = StationState::Connecting;
                since_ = now;
                return StationAction::Connect;
            }
            break;
        case StationState::Connecting:
            if (hasAddress) {
                state_ = StationState::Online;
                nextBackoff_ = minBackoff;
                issue_ = StationIssue::None;
            } else if (now - since_ >= connectTimeout) {
                waitForRetry(now, StationIssue::AddressTimeout);
                return StationAction::Disconnect;
            }
            break;
        case StationState::Online:
            if (!hasAddress) {
                waitForRetry(now, StationIssue::LinkLost);
                return StationAction::Disconnect;
            }
            break;
        case StationState::SetupRequired:
            break;
    }
    return StationAction::None;
}

}  // namespace planthub::platform
