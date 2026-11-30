#pragma once

#include "application/ports/Devices.h"

#include <array>
#include <limits>

namespace planthub::platform {

// 负数表示该路径尚无关停时刻，已有两种证据时保留更早的实际关停。
inline std::int64_t firstPumpCut(std::int64_t deadlineCut, std::int64_t priorityCut) {
    if (deadlineCut < 0) {
        return priorityCut;
    }
    return priorityCut < 0 ? deadlineCut : std::min(deadlineCut, priorityCut);
}

// ESP32 适配器串行访问此状态。定时中断只切断设备输出并记录实际时刻。
class PumpExecution {
public:
    explicit PumpExecution(std::size_t channels) : channels_(channels) {}

    void ready(bool off) { initialization_ = off ? Initialization::Ready : Initialization::Failed; }
    bool initialized() const { return initialization_ == Initialization::Ready; }
    bool initializationFailed() const { return initialization_ == Initialization::Failed; }
    bool verifiedOff() const { return initialized() && !pending_ && !active_ && !stop_; }
    bool running() const { return active_.has_value(); }

    bool submit(const core::StartPermit& permit, core::ClockSample offered) {
        const auto id = permit.plan.executionId;
        if (!id || id <= lastOffered_) {
            return false;
        }
        lastOffered_ = id;
        if (!initialized() || pending_ || active_ || eventCount_) {
            return false;
        }
        pending_ = Pending{permit, offered};
        return true;
    }

    template <typename CutOutput>
    void priorityStop(core::StopRequest request, CutOutput cutOutput) {
        const auto matches = [&](core::ExecutionId id) { return !request.executionId || request.executionId == id; };
        const bool active = active_ && matches(active_->permit.plan.executionId);
        if (active && !stop_) {
            // 与启动共用串行化边界。先关输出，再发布已受理的停止。
            cutOutput();
        }
        revokedThrough_ = std::max(revokedThrough_, request.executionId);
        if (!request.executionId || active || (pending_ && matches(pending_->permit.plan.executionId))) {
            stop_ = true;
        }
    }

    std::optional<application::PumpEvent> pollEvent() {
        if (!eventCount_) {
            return {};
        }
        auto event = events_[0];
        --eventCount_;
        for (std::size_t index = 0; index < eventCount_; ++index) {
            events_[index] = events_[index + 1];
        }
        return event;
    }

    template <typename Output>
    void service(Output& outputs) {
        if (!initialized()) {
            return;
        }
        const auto now = outputs.monotonicMs();
        const bool regressed = lastTime_ && now < *lastTime_;
        clockFault_ = clockFault_ || regressed;
        lastTime_ = std::max(now, lastTime_.value_or(now));
        if (active_) {
            const auto& execution = *active_;
            if (stop_ || clockFault_ || outputs.alarmFired() || now >= execution.permit.plannedStopMs) {
                const auto off = outputs.stop();
                const auto id = execution.permit.plan.executionId;
                const auto started = execution.started;
                if (clockFault_ || off <= started ||
                    off - started > std::numeric_limits<core::DurationMs>::max()) {
                    emit(application::PumpFault{id});
                    emit(core::PumpStopped{id, std::max(off, started), core::StopEvidence::Unknown, {}});
                } else {
                    // 实测迟停交由 Core 识别最长时限与超额，保留原始时间证据。
                    emit(core::PumpStopped{id, off, core::StopEvidence::Measured,
                                           static_cast<core::DurationMs>(off - started)});
                }
                active_.reset();
            }
            stop_ = false;
            return;
        }
        if (!pending_) {
            if (stop_) {
                outputs.stop();
                stop_ = false;
            }
            return;
        }

        const auto pending = *pending_;
        pending_.reset();
        const auto& permit = pending.permit;
        const auto id = permit.plan.executionId;
        const bool revoked = stop_ || id <= revokedThrough_;
        stop_ = false;
        const bool valid = !clockFault_ && permit.plan.channel && permit.plan.channel <= channels_ &&
            permit.issuedAtMs <= now && now < permit.plannedStopMs &&
            permit.plannedStopMs <= permit.hardStopMs && permit.plan.plannedMs != 0 &&
            permit.plannedStopMs - permit.issuedAtMs == permit.plan.plannedMs &&
            permit.hardStopMs - permit.issuedAtMs == permit.plan.maximumMs;
        if (!revoked && valid) {
            if (const auto started = outputs.start(permit.plan.channel, permit.plannedStopMs)) {
                active_ = Active{permit, *started};
                emit(application::PumpStarted{id, {*started, *started == pending.offered.monotonicMs
                    ? pending.offered.utc : std::nullopt}});
                return;
            }
        }
        if (!revoked) {
            emit(application::PumpFault{id});
        }
        emit(core::PumpStopped{id, std::max(outputs.stop(), permit.issuedAtMs),
                               core::StopEvidence::NeverStarted, {}});
    }

private:
    enum class Initialization { Pending, Ready, Failed };
    struct Pending { core::StartPermit permit; core::ClockSample offered; };
    struct Active { core::StartPermit permit; core::MonotonicMs started; };

    void emit(application::PumpEvent event) { events_[eventCount_++] = event; }

    std::size_t channels_;
    Initialization initialization_ = Initialization::Pending;
    bool stop_ = false;
    bool clockFault_ = false;
    core::ExecutionId lastOffered_ = 0;
    core::ExecutionId revokedThrough_ = 0;
    std::optional<core::MonotonicMs> lastTime_;
    std::optional<Pending> pending_;
    std::optional<Active> active_;
    // 每次许可至多产生启动、故障和结束三个事件，清空前不能受理新许可。
    std::array<application::PumpEvent, 3> events_{};
    std::size_t eventCount_ = 0;
};

}  // namespace planthub::platform
