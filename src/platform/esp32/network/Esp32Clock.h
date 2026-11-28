#pragma once

#include "application/ports/Devices.h"
#include "platform/network/UtcClock.h"

namespace planthub::platform {

// 本启动周期唯一 SNTP 所有者。service、now、status 与确认消费由同一服务上下文顺序调用。
class Esp32Clock final : public application::Clock {
public:
    Esp32Clock() = default;
    ~Esp32Clock() override;
    Esp32Clock(const Esp32Clock&) = delete;
    Esp32Clock& operator=(const Esp32Clock&) = delete;

    static core::MonotonicMs monotonicMs();
    core::ClockSample now() const override;
    UtcStatus status() const;

    // 有 STA 地址后才发起请求。轮询有界通知槽，无等待联网或校时的循环。
    void service(bool stationReady);
    std::optional<core::ClockSample> takeUtcConfirmation();

private:
    void stopSntp();

    mutable UtcClock utc_;
    std::optional<core::MonotonicMs> lastRequest_;
    core::MonotonicMs interval_ = 0;
    std::uint32_t active_ = 0;
};

}  // namespace planthub::platform
