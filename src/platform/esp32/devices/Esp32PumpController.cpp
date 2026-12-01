#include "platform/esp32/devices/Esp32PumpController.h"

#include <driver/gpio.h>
#include <esp_attr.h>
#include <esp_intr_alloc.h>
#include <esp_private/periph_ctrl.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <hal/gpio_ll.h>
#include <hal/timer_ll.h>
#include <soc/interrupts.h>
#include <soc/rtc.h>

#include <atomic>

namespace {

using planthub::platform::Esp32PumpController;
using planthub::platform::PumpPolarity;

// S3 的 FreeRTOS 系统节拍使用 SYSTIMER。固件保留 TG1/T1 给泵控看门截止。
constexpr auto timerIndex = 1;
constexpr auto alarmMask = TIMER_LL_EVENT_ALARM(timerIndex);
constexpr auto gpioMask = (std::uint32_t{1} << planthub::board::pumpGpios[0]) |
                          (std::uint32_t{1} << planthub::board::pumpGpios[1]);
static_assert(planthub::board::pumpGpios.size() == 2 &&
              planthub::board::pumpGpios[0] < 32 && planthub::board::pumpGpios[1] < 32);
static_assert(sizeof(PumpPolarity) == sizeof(std::uint32_t));
// 单次写入对齐的字，先公布极性再启用输出。panic 读时对端已停核。
alignas(std::uint32_t) DRAM_ATTR volatile PumpPolarity panicPolarity = PumpPolarity::Unconfirmed;
std::atomic<Esp32PumpController*> restartOwner{nullptr};

__attribute__((always_inline)) inline void switchOff(PumpPolarity polarity) {
    if (polarity == PumpPolarity::ActiveLow) {
        GPIO.out_w1ts = gpioMask;
    } else {
        GPIO.out_w1tc = gpioMask;
    }
}

planthub::core::MonotonicMs asMilliseconds(std::int64_t micros) {
    return micros >= 0 ? static_cast<planthub::core::MonotonicMs>(micros) / 1'000 : 0;
}

}  // namespace

// 固定 ESP-IDF 仅从 panic 派发路径调用此入口，当时对端已停核。
extern "C" void __real_esp_ipc_isr_stall_abort();
extern "C" void IRAM_ATTR __wrap_esp_ipc_isr_stall_abort() {
    const auto polarity = panicPolarity;
    if (polarity == PumpPolarity::ActiveLow || polarity == PumpPolarity::ActiveHigh) {
        switchOff(polarity);
    }
    __real_esp_ipc_isr_stall_abort();
}

namespace planthub::platform {

void Esp32PumpController::begin() {
    if (!task_ && xTaskCreatePinnedToCore(runTask, "ph-pump", stackBytes, this, configMAX_PRIORITIES - 3, &task_, 1) != pdPASS) {
        portENTER_CRITICAL(&exchangeLock_);
        execution_.ready(false);
        portEXIT_CRITICAL(&exchangeLock_);
    }
}

bool Esp32PumpController::outputAvailable() const {
    portENTER_CRITICAL(&exchangeLock_);
    const bool available = polarity_ != PumpPolarity::Unconfirmed && execution_.initialized() && !restarting_;
    portEXIT_CRITICAL(&exchangeLock_);
    return available;
}

bool Esp32PumpController::initializationFailed() const {
    portENTER_CRITICAL(&exchangeLock_);
    const bool failed = execution_.initializationFailed();
    portEXIT_CRITICAL(&exchangeLock_);
    return failed;
}

void Esp32PumpController::start(const core::StartPermit& permit) {
    const auto offered = clock_.now();
    portENTER_CRITICAL(&exchangeLock_);
    const bool queued = execution_.submit(permit, offered);
    portEXIT_CRITICAL(&exchangeLock_);
    if (queued && task_) {
        xTaskNotifyGive(task_);
    }
}

void Esp32PumpController::priorityStop(core::StopRequest request) {
    portENTER_CRITICAL(&exchangeLock_);
    execution_.priorityStop(request, [this] { cutPriorityOutput(); });
    portEXIT_CRITICAL(&exchangeLock_);
    if (task_) {
        xTaskNotifyGive(task_);
    }
}

bool Esp32PumpController::allPumpsVerifiedOff() const {
    portENTER_CRITICAL(&exchangeLock_);
    const bool off = execution_.verifiedOff();
    portEXIT_CRITICAL(&exchangeLock_);
    return off;
}

std::optional<application::PumpEvent> Esp32PumpController::pollEvent() {
    portENTER_CRITICAL(&exchangeLock_);
    auto event = execution_.pollEvent();
    portEXIT_CRITICAL(&exchangeLock_);
    return event;
}

bool Esp32PumpController::initializeOutputs() {
    gpio_config_t pins{};
    pins.pin_bit_mask = gpioMask;
    pins.mode = GPIO_MODE_DISABLE;
    if (gpio_config(&pins) != ESP_OK) {
        return false;
    }
    if (polarity_ == PumpPolarity::Unconfirmed) {
        // 只确认固件没有驱动引脚。断电、上电、复位及真实关泵由实物验收确认。
        return true;
    }

    PERIPH_RCC_ACQUIRE_ATOMIC(PERIPH_TIMG1_MODULE, referenceCount) {
        timer_ll_enable_bus_clock(1, true);  // 保持同组系统看门狗，禁止复位整组。
    }
    timer_ll_enable_counter(&TIMERG1, timerIndex, false);
    timer_ll_enable_alarm(&TIMERG1, timerIndex, false);
    timer_ll_enable_intr(&TIMERG1, alarmMask, false);
    timer_ll_clear_intr_status(&TIMERG1, alarmMask);
    timer_ll_set_clock_source(1, timerIndex, GPTIMER_CLK_SRC_XTAL);
    timer_ll_set_clock_prescale(&TIMERG1, timerIndex, rtc_clk_xtal_freq_get());  // 1 MHz
    timer_ll_set_count_direction(&TIMERG1, timerIndex, GPTIMER_COUNT_UP);
    timer_ll_enable_auto_reload(&TIMERG1, timerIndex, false);
    timer_ll_set_reload_value(&TIMERG1, timerIndex, 0);
    if (esp_intr_alloc(ETS_TG1_T1_LEVEL_INTR_SOURCE, ESP_INTR_FLAG_IRAM | ESP_INTR_FLAG_LEVEL1,
                       cutoffIsr, this, nullptr) != ESP_OK) {
        return false;
    }
    restartOwner.store(this, std::memory_order_release);
    if (esp_register_shutdown_handler(prepareRestart) != ESP_OK) {
        return false;
    }
    switchOff(polarity_);  // 先写关闭电平，再启用 GPIO 输出。
    panicPolarity = polarity_;
    asm volatile("memw" ::: "memory");
    pins.mode = GPIO_MODE_OUTPUT;
    if (gpio_config(&pins) != ESP_OK) {
        return false;
    }
    timer_ll_enable_intr(&TIMERG1, alarmMask, true);
    return true;
}

void Esp32PumpController::prepareRestart() {
    auto& controller = *restartOwner.load(std::memory_order_acquire);
    portENTER_CRITICAL(&controller.exchangeLock_);
    controller.restarting_ = true;
    controller.execution_.priorityStop({0, core::StopReason::Interrupted},
                                       [&] { controller.cutPriorityOutput(); });
    portEXIT_CRITICAL(&controller.exchangeLock_);
}

void IRAM_ATTR __attribute__((noinline)) Esp32PumpController::cutPriorityOutput() {
    if (polarity_ != PumpPolarity::Unconfirmed) {
        switchOff(polarity_);
        priorityOffUs_ = esp_timer_get_time();
    }
}

void Esp32PumpController::runTask(void* context) {
    static_cast<Esp32PumpController*>(context)->run();
}

void Esp32PumpController::run() {
    const bool off = initializeOutputs();
    portENTER_CRITICAL(&exchangeLock_);
    execution_.ready(off);
    portEXIT_CRITICAL(&exchangeLock_);
    for (;;) {
        portENTER_CRITICAL(&exchangeLock_);
        execution_.service(*this);
        const bool running = execution_.running();
        portEXIT_CRITICAL(&exchangeLock_);
        ulTaskNotifyTake(pdTRUE, running ? 1 : portMAX_DELAY);
    }
}

void IRAM_ATTR Esp32PumpController::cutoffIsr(void* context) {
    auto& controller = *static_cast<Esp32PumpController*>(context);
    switchOff(controller.polarity_);
    controller.cutoffUs_ = esp_timer_get_time();
    timer_ll_clear_intr_status(&TIMERG1, alarmMask);
}

core::MonotonicMs Esp32PumpController::monotonicMs() const {
    return asMilliseconds(esp_timer_get_time());
}

std::optional<core::MonotonicMs> Esp32PumpController::start(core::LogicalChannel channel,
                                                           core::MonotonicMs deadline) {
    if (restarting_ || polarity_ == PumpPolarity::Unconfirmed ||
        deadline > std::numeric_limits<std::int64_t>::max() / 1'000) {
        return {};
    }
    switchOff(polarity_);
    cutoffUs_ = -1;
    timer_ll_trigger_soft_reload(&TIMERG1, timerIndex);
    const auto deadlineUs = deadline * 1'000;
    const auto before = esp_timer_get_time();
    if (before < 0 || deadlineUs <= static_cast<std::uint64_t>(before) + 100) {
        return {};
    }
    timer_ll_set_alarm_value(&TIMERG1, timerIndex, deadlineUs - before);
    timer_ll_enable_alarm(&TIMERG1, timerIndex, true);
    timer_ll_enable_counter(&TIMERG1, timerIndex, true);
    const auto startedAt = esp_timer_get_time();
    if (startedAt < before || static_cast<std::uint64_t>(startedAt) >= deadlineUs) {
        stop();
        return {};
    }
    gpio_ll_set_level(&GPIO, board::pumpGpios[channel - 1], polarity_ == PumpPolarity::ActiveHigh);
    return asMilliseconds(startedAt);
}

core::MonotonicMs Esp32PumpController::stop() {
    if (polarity_ == PumpPolarity::Unconfirmed) {
        return monotonicMs();
    }
    switchOff(polarity_);
    auto stoppedAt = firstPumpCut(cutoffUs_, priorityOffUs_);
    if (stoppedAt < 0) {
        stoppedAt = esp_timer_get_time();
    }
    cutoffUs_ = priorityOffUs_ = -1;
    timer_ll_enable_alarm(&TIMERG1, timerIndex, false);
    timer_ll_enable_counter(&TIMERG1, timerIndex, false);
    timer_ll_clear_intr_status(&TIMERG1, alarmMask);
    return asMilliseconds(stoppedAt);
}

}  // namespace planthub::platform
