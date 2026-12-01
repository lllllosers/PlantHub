#pragma once

#include "platform/network/StationRetry.h"

#include <esp_event.h>
#include <esp_netif.h>
#include <esp_wifi.h>

#include <freertos/FreeRTOS.h>
#include <freertos/portmacro.h>

#include <string>
#include <vector>

namespace planthub::platform {

struct NetworkStatus {
    bool available;
    StationState station;
    StationIssue issue;
    bool provisioning;
    std::optional<esp_netif_ip_info_t> stationIPv4;
    std::optional<esp_netif_ip_info_t> provisioningIPv4;
    bool provisioningCloseFailed;
};

enum class ProvisioningScan { Idle, Scanning, Ready, Failed };

struct ScannedNetwork {
    std::string ssid;
    int rssi;
    bool encrypted;
};

struct ScanFailure {
    const char* reason = nullptr;
    esp_err_t sdkError = ESP_OK;
    std::optional<std::uint32_t> eventStatus;
};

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
    bool stationConfigured() const { return configured_; }
    std::optional<std::uint64_t> provisioningAuthorization(core::MonotonicMs now) const {
        return running_ && !recovery_.active() ? window_.currentAuthorization(now) : std::nullopt;
    }

    // 可信调用方先认证提交及来源，再从服务端授权上下文取编号。客户端输入本身不能授权。
    StationConfigResult configureStationFromProvisioning(std::uint64_t authorization, std::string_view ssid,
                                                         std::string_view secret);
    // 仅供已校验 STA 接口和同源写入的局域网页面调用。
    StationConfigResult configureStationFromLan(std::string_view ssid, std::string_view secret);
    bool requestProvisioningScan(core::MonotonicMs now);
    const char* scanStatusName() const;
    const ScanFailure& scanFailure() const { return scanFailure_; }
    esp_err_t scanCleanupError() const { return scanCleanupError_; }
    const std::vector<ScannedNetwork>& scannedNetworks() const { return scannedNetworks_; }
    // 调用方只为新授权分配严格递增的编号。同一授权重试必须复用原编号。
    bool startProvisioning(std::uint64_t authorization, std::string_view ssid, std::string_view secret,
                           core::MonotonicMs now);
    bool stopProvisioning(core::MonotonicMs now);

private:
    bool initializeRadio(bool loadSaved);
    bool startRadio(core::MonotonicMs now);
    bool stopRadio();
    bool forceRadioStop();
    esp_err_t setStationEnabled(bool enabled, core::MonotonicMs now);
    bool stopAndFence(core::MonotonicMs now);
    void serviceRecovery(core::MonotonicMs now);
    void destroyInterfaces();
    void release();
    StationConfigResult configureStation(std::optional<std::uint64_t> authorization, std::string_view ssid,
                                        std::string_view secret);
    void provisioningClosed();
    bool serviceProvisioningScan(core::MonotonicMs now);
    void cancelProvisioningScan(core::MonotonicMs now);
    void serviceScanCleanup(core::MonotonicMs now);
    void failScan(const char* reason, esp_err_t error = ESP_OK, std::optional<std::uint32_t> eventStatus = {});
    void readScanResults();
    StationLink linkSnapshot() const;
    std::optional<esp_netif_ip_info_t> stationIPv4() const;
    std::optional<core::MonotonicMs> stationAddressAt() const;
    static void receiveEvent(void* context, esp_event_base_t base, std::int32_t event, void* data);

    esp_netif_t* sta_ = nullptr;
    esp_netif_t* ap_ = nullptr;
    esp_event_handler_instance_t wifiEvents_ = nullptr;
    esp_event_handler_instance_t recoveryEvents_ = nullptr;
    void* staLwip_ = nullptr;
    mutable portMUX_TYPE linkLock_ = portMUX_INITIALIZER_UNLOCKED;
    StationLink link_;
    StationRecovery recovery_;
    std::uint64_t recoveryFence_ = 0;
    std::uint64_t passedFence_ = 0;  // 由 linkLock_ 保护。
    bool stationEnabled_ = false;
    bool stationStopRequired_ = false;
    std::optional<core::MonotonicMs> lifecycleAttempt_;
    bool lifecycleLate_ = false;
    bool driverOwned_ = false;
    bool initialized_ = false;
    bool running_ = false;
    bool configured_ = false;
    StationRetry retry_;
    std::optional<wifi_config_t> provisioning_;
    ProvisioningWindow window_;
    std::optional<core::MonotonicMs> closeAttempt_;
    bool closeFailed_ = false;
    ProvisioningScan scanStatus_ = ProvisioningScan::Idle;
    core::MonotonicMs scanDeadline_ = 0;
    core::MonotonicMs nextScanStart_ = 0;
    bool scanRunning_ = false;
    std::optional<std::uint32_t> scanDone_;  // 由 linkLock_ 保护。
    ScanFailure scanFailure_;
    esp_err_t scanStartError_ = ESP_OK;
    esp_err_t scanCleanupError_ = ESP_OK;
    bool scanCleanupPending_ = false;
    core::MonotonicMs nextScanCleanup_ = 0;
    std::uint64_t scanFence_ = 0;
    std::uint64_t passedScanFence_ = 0;  // 由 linkLock_ 保护。
    std::vector<ScannedNetwork> scannedNetworks_;
};

}  // namespace planthub::platform
