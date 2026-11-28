#pragma once

#include "core/irrigation/Irrigation.h"

namespace planthub::platform {

struct NtpObservation {
    core::MonotonicMs monotonicMs;
    std::int64_t utcMs;
};

enum class UtcTrust { Unsynchronized, Confirmed, Rechecking, TimerFault };
enum class SyncOutcome { None, Confirmed, Failed, TimedOut, Rejected, Cancelled };

struct UtcStatus {
    UtcTrust trust;
    bool continuous;
    SyncOutcome lastAttempt;
    std::optional<core::ClockSample> lastSuccess;
};

// 单设备启动周期内使用。普通采样和网络状态均不能产生可信确认。
class UtcClock {
public:
    void observeMonotonic(core::MonotonicMs now);
    bool acceptNtp(core::MonotonicMs now, NtpObservation reply);
    void recordAttemptFailure(SyncOutcome outcome) { lastAttempt_ = outcome; }
    core::ClockSample sample(core::MonotonicMs now);
    UtcStatus status(core::MonotonicMs now);
    void rejected() { lastAttempt_ = SyncOutcome::Rejected; }
    std::optional<core::ClockSample> takeConfirmation(core::MonotonicMs now);

private:
    std::optional<core::MonotonicMs> latest_;
    std::optional<core::MonotonicMs> lastReply_;
    std::optional<NtpObservation> reference_;
    std::optional<std::int64_t> utcFloor_;
    core::MonotonicMs continuousSince_ = 0;
    std::optional<NtpObservation> suspect_;
    std::optional<core::ClockSample> lastSuccess_;
    UtcTrust trust_ = UtcTrust::Unsynchronized;
    SyncOutcome lastAttempt_ = SyncOutcome::None;
    bool confirmationPending_ = false;
};

}  // namespace planthub::platform
