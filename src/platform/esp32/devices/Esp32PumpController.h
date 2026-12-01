#pragma once

#include "platform/devices/PumpExecution.h"
#include "platform/esp32/board/BoardProfile.h"

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

namespace planthub::platform {

enum class PumpPolarity { Unconfirmed, ActiveLow, ActiveHigh };

// 单实例、固件全寿命。启动只由任务控制，截止中断和优先停止均可直接关输出。
class Esp32PumpController final : public application::PumpController {
public:
    static constexpr std::uint32_t stackBytes = 4096;
    Esp32PumpController(PumpPolarity polarity, const application::Clock& clock)
        : polarity_(polarity), clock_(clock) {}
    Esp32PumpController(const Esp32PumpController&) = delete;
    Esp32PumpController& operator=(const Esp32PumpController&) = delete;

    void begin();
    bool outputAvailable() const override;
    bool initializationFailed() const override;
    void start(const core::StartPermit& permit) override;
    void priorityStop(core::StopRequest request) override;
    bool allPumpsVerifiedOff() const override;
    std::optional<application::PumpEvent> pollEvent() override;
    std::optional<std::size_t> minimumStackBytes() const {
        return task_ ? std::optional<std::size_t>{uxTaskGetStackHighWaterMark(task_)} : std::nullopt;
    }

private:
    friend class PumpExecution;
    static void runTask(void* context);
    static void cutoffIsr(void* context);
    static void prepareRestart();
    void cutPriorityOutput();
    bool initializeOutputs();
    void run();

    core::MonotonicMs monotonicMs() const;
    bool alarmFired() const { return cutoffUs_ >= 0; }
    std::optional<core::MonotonicMs> start(core::LogicalChannel channel, core::MonotonicMs deadline);
    core::MonotonicMs stop();

    PumpPolarity polarity_;
    const application::Clock& clock_;
    TaskHandle_t task_ = nullptr;
    mutable portMUX_TYPE exchangeLock_ = portMUX_INITIALIZER_UNLOCKED;
    PumpExecution execution_{board::pumpGpios.size()};
    bool restarting_ = false;
    std::int64_t priorityOffUs_ = -1;  // 仅在 exchangeLock_ 内访问。
    // 仅同核任务（临界区内）与截止中断访问，位于内部 RAM。
    volatile std::int64_t cutoffUs_ = -1;
};

}  // namespace planthub::platform
