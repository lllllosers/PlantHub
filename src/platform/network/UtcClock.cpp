#include "platform/network/UtcClock.h"

namespace planthub::platform {
namespace {

using core::MonotonicMs;
// 接受 2024 年至四位数日期上限。拒绝默认纪元和不可归档日期。
constexpr std::int64_t minimumUtcMs = 1'704'067'200'000;
constexpr std::int64_t maximumUtcMs = 253'402'300'799'999;
constexpr MonotonicMs maximumReplyAge = 20'000;
constexpr MonotonicMs verificationMinGap = 15'000;
constexpr MonotonicMs verificationMaxGap = 300'000;
constexpr std::int64_t correctionToleranceMs = 1'000;

std::optional<std::int64_t> project(NtpObservation anchor, MonotonicMs now) {
    if (now < anchor.monotonicMs || now - anchor.monotonicMs >
            static_cast<MonotonicMs>(maximumUtcMs - anchor.utcMs)) {
        return {};
    }
    return anchor.utcMs + static_cast<std::int64_t>(now - anchor.monotonicMs);
}

bool agrees(NtpObservation anchor, NtpObservation reply) {
    const auto estimate = project(anchor, reply.monotonicMs);
    return estimate && reply.utcMs >= *estimate - correctionToleranceMs &&
           reply.utcMs <= *estimate + correctionToleranceMs;
}

}  // namespace

void UtcClock::observeMonotonic(MonotonicMs now) {
    if (trust_ == UtcTrust::TimerFault) {
        return;
    }
    if (latest_ && now < *latest_) {
        trust_ = UtcTrust::TimerFault;
        reference_.reset();
        suspect_.reset();
        confirmationPending_ = false;
        return;
    }
    latest_ = now;
}

bool UtcClock::acceptNtp(MonotonicMs now, NtpObservation reply) {
    observeMonotonic(now);
    if (trust_ == UtcTrust::TimerFault || reply.monotonicMs > now ||
        now - reply.monotonicMs > maximumReplyAge || (lastReply_ && reply.monotonicMs <= *lastReply_)) {
        return false;
    }
    lastReply_ = reply.monotonicMs;
    if (reply.utcMs < minimumUtcMs || reply.utcMs > maximumUtcMs || !project(reply, now)) {
        reference_.reset();
        suspect_.reset();
        trust_ = UtcTrust::Rechecking;
        lastAttempt_ = SyncOutcome::Rejected;
        confirmationPending_ = false;
        return false;
    }

    if (reference_ && !agrees(*reference_, reply)) {
        reference_.reset();
        trust_ = UtcTrust::Rechecking;
    }
    if (trust_ == UtcTrust::Rechecking) {
        if (suspect_ && agrees(*suspect_, reply) && reply.monotonicMs - suspect_->monotonicMs < verificationMinGap) {
            return false;
        }
        if (!suspect_ || !agrees(*suspect_, reply) || reply.monotonicMs - suspect_->monotonicMs > verificationMaxGap) {
            suspect_ = reply;
            lastAttempt_ = SyncOutcome::Rejected;
            confirmationPending_ = false;
            return false;
        }
    }

    if (reference_) {
        const auto previous = project(*reference_, now);
        if (!utcFloor_ || (previous && *previous > *utcFloor_)) {
            utcFloor_ = previous;
        }
    } else {
        utcFloor_.reset();
        continuousSince_ = reply.monotonicMs;
    }
    // 小幅向后校准时短暂保持已发布时间，直至新时间线追上。
    reference_ = reply;
    suspect_.reset();
    trust_ = UtcTrust::Confirmed;
    lastAttempt_ = SyncOutcome::Confirmed;
    lastSuccess_ = core::ClockSample{reply.monotonicMs, reply.utcMs / 1'000};
    confirmationPending_ = true;
    return true;
}

core::ClockSample UtcClock::sample(MonotonicMs now) const {
    const auto utc = reference_ && (!latest_ || now >= *latest_) ? project(*reference_, now) : std::nullopt;
    return {now, utc ? std::optional{std::max(*utc, utcFloor_.value_or(*utc)) / 1'000} : std::nullopt};
}

UtcStatus UtcClock::status(MonotonicMs now) const {
    const auto current = sample(now);
    auto trust = trust_;
    if (latest_ && now < *latest_) {
        trust = UtcTrust::TimerFault;
    } else if (trust == UtcTrust::Confirmed && !current.utc) {
        trust = UtcTrust::Rechecking;
    }
    return {trust, current.utc && now - continuousSince_ >= core::clockConfirmationMs,
            lastAttempt_, lastSuccess_};
}

std::optional<core::ClockSample> UtcClock::takeConfirmation(MonotonicMs now) {
    if (!confirmationPending_) {
        return {};
    }
    confirmationPending_ = false;
    const auto current = sample(now);
    if (!current.utc || now < lastSuccess_->monotonicMs || now - lastSuccess_->monotonicMs > maximumReplyAge) {
        return {};
    }
    return current;
}

}  // namespace planthub::platform
