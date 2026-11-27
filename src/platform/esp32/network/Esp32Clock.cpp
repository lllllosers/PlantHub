#include "platform/esp32/network/Esp32Clock.h"

#include <esp_netif_sntp.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/portmacro.h>

#include <limits>
#include <utility>

namespace planthub::platform {
namespace {

using core::MonotonicMs;
constexpr MonotonicMs replyTimeout = 20'000;
constexpr MonotonicMs shortInterval = 30'000;
constexpr MonotonicMs normalInterval = 3'600'000;

// lwIP 回调只复制固定大小样本，平台服务负责验证和应用。
portMUX_TYPE replyLock = portMUX_INITIALIZER_UNLOCKED;
std::optional<NtpObservation> pendingReply;

std::optional<NtpObservation> takeReply() {
    portENTER_CRITICAL(&replyLock);
    const auto reply = std::exchange(pendingReply, std::nullopt);
    portEXIT_CRITICAL(&replyLock);
    return reply;
}

void receiveSync(struct timeval* time) {
    if (!time) {
        return;
    }
    const auto stamp = Esp32Clock::monotonicMs();
    const bool representable = time->tv_sec > 0 &&
        time->tv_sec < std::numeric_limits<std::int64_t>::max() / 1'000 &&
        time->tv_usec >= 0 && time->tv_usec < 1'000'000;
    const auto millis = representable ? static_cast<std::int64_t>(time->tv_sec) * 1'000 + time->tv_usec / 1'000 : 0;
    portENTER_CRITICAL(&replyLock);
    pendingReply = NtpObservation{stamp, millis};
    portEXIT_CRITICAL(&replyLock);
}

}  // namespace

Esp32Clock::~Esp32Clock() {
    stopSntp();
}

MonotonicMs Esp32Clock::monotonicMs() {
    const auto micros = esp_timer_get_time();
    return micros >= 0 ? static_cast<MonotonicMs>(micros) / 1'000 : 0;
}

core::ClockSample Esp32Clock::now() const {
    return utc_.sample(monotonicMs());
}

UtcStatus Esp32Clock::status() const {
    return utc_.status(monotonicMs());
}

std::optional<core::ClockSample> Esp32Clock::takeUtcConfirmation() {
    return utc_.takeConfirmation(monotonicMs());
}

void Esp32Clock::stopSntp() {
    if (active_) {
        esp_netif_sntp_deinit();
        active_ = false;
        takeReply();
    }
}

void Esp32Clock::service(bool stationReady) {
    const auto now = monotonicMs();
    utc_.observeMonotonic(now);
    if (!stationReady || utc_.status(now).trust == UtcTrust::TimerFault) {
        if (active_) {
            stopSntp();
            utc_.noReply();
        }
        interval_ = shortInterval;
        return;
    }

    if (active_) {
        if (const auto reply = takeReply()) {
            // 回调可能在本轮采样之后到达，用新单调时刻消费。
            const bool accepted = utc_.acceptNtp(monotonicMs(), *reply);
            stopSntp();
            interval_ = accepted ? normalInterval : shortInterval;
        } else if (now - *lastRequest_ >= replyTimeout) {
            stopSntp();
            utc_.noReply();
            interval_ = shortInterval;
        }
        return;
    }

    if (lastRequest_ && now - *lastRequest_ < interval_) {
        return;
    }
    lastRequest_ = now;
    esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    config.wait_for_sync = false;
    config.sync_cb = receiveSync;
    active_ = esp_netif_sntp_init(&config) == ESP_OK;
    if (!active_) {
        utc_.noReply();
        interval_ = shortInterval;
    }
}

}  // namespace planthub::platform
