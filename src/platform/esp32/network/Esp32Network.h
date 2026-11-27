#pragma once

#include "platform/network/StationRetry.h"

#include <esp_event.h>
#include <esp_netif.h>
#include <esp_wifi.h>

#include <atomic>

namespace planthub::platform {

struct NetworkStatus {
    bool available;
    StationState station;
    StationIssue issue;
    bool provisioning;
    std::optional<esp_netif_ip_info_t> stationIPv4;
    std::optional<esp_netif_ip_info_t> provisioningIPv4;
};

enum class StationConfigResult { Invalid, Unavailable, SaveFailed, SavedOffline, Applied };

// 本启动周期唯一 Wi-Fi 驱动所有者。由普通网络服务上下文顺序调用。
class Esp32Network {
public:
    Esp32Network() = default;
    ~Esp32Network();
    Esp32Network(const Esp32Network&) = delete;
    Esp32Network& operator=(const Esp32Network&) = delete;

    bool begin(core::MonotonicMs now);
    void service(core::MonotonicMs now);
    NetworkStatus status() const;

    // 仅供已授权的配网调用方使用。STA 凭据由 Wi-Fi 驱动的 NVS 配置持久化。
    StationConfigResult configureStation(std::string_view ssid, std::string_view secret, core::MonotonicMs now);
    bool startProvisioning(std::string_view ssid, std::string_view secret, core::MonotonicMs now);
    bool stopProvisioning(core::MonotonicMs now);

private:
    bool startRadio(core::MonotonicMs now);
    bool stopRadio();
    void release();
    std::optional<esp_netif_ip_info_t> stationIPv4() const;
    static void receiveEvent(void* context, esp_event_base_t base, std::int32_t event, void* data);

    esp_netif_t* sta_ = nullptr;
    esp_netif_t* ap_ = nullptr;
    esp_event_handler_instance_t wifiEvents_ = nullptr;
    esp_event_handler_instance_t ipEvents_ = nullptr;
    std::atomic<bool> addressReady_{false};
    bool driverOwned_ = false;
    bool initialized_ = false;
    bool running_ = false;
    bool configured_ = false;
    StationRetry retry_;
    std::optional<wifi_config_t> provisioning_;
    core::MonotonicMs provisioningStarted_ = 0;
    std::optional<core::MonotonicMs> closeAttempt_;
    bool closeOnConnect_ = false;
};

}  // namespace planthub::platform
