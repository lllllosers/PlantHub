#include "platform/esp32/network/Esp32Network.h"

#include <esp_log.h>
#include <esp_wifi_default.h>

#include <cstring>

namespace planthub::platform {
namespace {

constexpr core::MonotonicMs provisioningWindow = 600'000;
constexpr core::MonotonicMs closeRetry = 2'000;

std::optional<esp_netif_ip_info_t> ipv4(esp_netif_t* netif) {
    esp_netif_ip_info_t info{};
    if (!netif || !esp_netif_is_netif_up(netif) || esp_netif_get_ip_info(netif, &info) != ESP_OK || !info.ip.addr) {
        return {};
    }
    return info;
}

void copyBytes(std::uint8_t* output, std::string_view value) {
    if (!value.empty()) {
        std::memcpy(output, value.data(), value.size());
    }
}

}  // namespace

Esp32Network::~Esp32Network() {
    release();
}

bool Esp32Network::begin(core::MonotonicMs now) {
    if (initialized_) {
        return running_ || startRadio(now);
    }
    if (esp_netif_init() != ESP_OK) {
        return false;
    }
    const auto loop = esp_event_loop_create_default();
    if (loop != ESP_OK && loop != ESP_ERR_INVALID_STATE) {
        return false;
    }
    // Wi-Fi 驱动连接日志可能包含 SSID，平台诊断只暴露连接状态。
    esp_log_level_set("wifi", ESP_LOG_NONE);
    wifi_init_config_t driver = WIFI_INIT_CONFIG_DEFAULT();
    if (esp_wifi_init(&driver) != ESP_OK) {
        return false;
    }
    driverOwned_ = true;
    const esp_netif_config_t staConfig = ESP_NETIF_DEFAULT_WIFI_STA();
    const esp_netif_config_t apConfig = ESP_NETIF_DEFAULT_WIFI_AP();
    sta_ = esp_netif_new(&staConfig);
    ap_ = esp_netif_new(&apConfig);
    wifi_config_t saved{};
    if (!sta_ || !ap_ || esp_netif_attach_wifi_station(sta_) != ESP_OK ||
        esp_netif_attach_wifi_ap(ap_) != ESP_OK || esp_wifi_set_default_wifi_sta_handlers() != ESP_OK ||
        esp_wifi_set_default_wifi_ap_handlers() != ESP_OK ||
        esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, receiveEvent, this,
                                            &wifiEvents_) != ESP_OK ||
        esp_event_handler_instance_register(IP_EVENT, ESP_EVENT_ANY_ID, receiveEvent, this,
                                            &ipEvents_) != ESP_OK ||
        esp_wifi_set_storage(WIFI_STORAGE_RAM) != ESP_OK || esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK ||
        esp_wifi_get_config(WIFI_IF_STA, &saved) != ESP_OK) {
        release();
        return false;
    }
    configured_ = saved.sta.ssid[0] != 0;
    initialized_ = true;
    return startRadio(now);
}

bool Esp32Network::startRadio(core::MonotonicMs now) {
    addressReady_ = false;
    retry_.reset(configured_, now);
    // 在启动射频前提交本次 AP 的 WPA2 参数，避免广播默认 AP。
    if (esp_wifi_set_storage(WIFI_STORAGE_RAM) != ESP_OK ||
        esp_wifi_set_mode(provisioning_ ? WIFI_MODE_APSTA : WIFI_MODE_STA) != ESP_OK ||
        (provisioning_ && esp_wifi_set_config(WIFI_IF_AP, &*provisioning_) != ESP_OK)) {
        return false;
    }
    running_ = esp_wifi_start() == ESP_OK;
    return running_;
}

bool Esp32Network::stopRadio() {
    if (running_) {
        const auto result = esp_wifi_stop();
        if (result != ESP_OK && result != ESP_ERR_WIFI_NOT_STARTED) {
            return false;
        }
    }
    running_ = false;
    addressReady_ = false;
    return true;
}

void Esp32Network::release() {
    if (!driverOwned_) {
        return;
    }
    stopRadio();
    if (ipEvents_) {
        esp_event_handler_instance_unregister(IP_EVENT, ESP_EVENT_ANY_ID, ipEvents_);
        ipEvents_ = nullptr;
    }
    if (wifiEvents_) {
        esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, wifiEvents_);
        wifiEvents_ = nullptr;
    }
    if (ap_) {
        esp_netif_destroy_default_wifi(ap_);
        ap_ = nullptr;
    }
    if (sta_) {
        esp_netif_destroy_default_wifi(sta_);
        sta_ = nullptr;
    }
    esp_wifi_deinit();
    driverOwned_ = initialized_ = running_ = false;
}

StationConfigResult Esp32Network::configureStation(std::string_view ssid, std::string_view secret,
                                                   core::MonotonicMs now) {
    if (!validStationCredentials(ssid, secret)) {
        return StationConfigResult::Invalid;
    }
    if (!initialized_ || !stopRadio()) {
        return StationConfigResult::Unavailable;
    }

    wifi_config_t candidate{};
    copyBytes(candidate.sta.ssid, ssid);
    copyBytes(candidate.sta.password, secret);
    candidate.sta.threshold.authmode = secret.empty() ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA2_PSK;
    configured_ = esp_wifi_set_storage(WIFI_STORAGE_FLASH) == ESP_OK &&
                  esp_wifi_set_config(WIFI_IF_STA, &candidate) == ESP_OK;
    closeOnConnect_ = configured_ && provisioning_.has_value();
    const bool started = startRadio(now);
    if (!configured_) {
        return StationConfigResult::SaveFailed;
    }
    return started ? StationConfigResult::Applied : StationConfigResult::SavedOffline;
}

bool Esp32Network::startProvisioning(std::string_view ssid, std::string_view secret, core::MonotonicMs now) {
    if (!initialized_ || !validProvisioningCredentials(ssid, secret) || !stopRadio()) {
        return false;
    }
    provisioning_.emplace();
    auto& ap = provisioning_->ap;
    copyBytes(ap.ssid, ssid);
    copyBytes(ap.password, secret);
    ap.ssid_len = static_cast<std::uint8_t>(ssid.size());
    ap.channel = 1;
    ap.authmode = WIFI_AUTH_WPA2_PSK;
    ap.max_connection = 2;
    provisioningStarted_ = now;
    closeAttempt_.reset();
    closeOnConnect_ = false;
    if (startRadio(now)) {
        return true;
    }
    provisioning_.reset();
    startRadio(now);
    return false;
}

bool Esp32Network::stopProvisioning(core::MonotonicMs now) {
    if (!provisioning_) {
        return true;
    }
    if (running_ && esp_wifi_set_mode(WIFI_MODE_STA) == ESP_OK) {
        provisioning_.reset();
        closeOnConnect_ = false;
        return true;
    }
    if (!stopRadio()) {
        return false;
    }
    provisioning_.reset();
    closeOnConnect_ = false;
    return startRadio(now);
}

std::optional<esp_netif_ip_info_t> Esp32Network::stationIPv4() const {
    wifi_ap_record_t accessPoint{};
    if (!running_ || !addressReady_ || esp_wifi_sta_get_ap_info(&accessPoint) != ESP_OK) {
        return {};
    }
    return ipv4(sta_);
}

NetworkStatus Esp32Network::status() const {
    const auto station = retry_.state();
    const bool provisioning = running_ && provisioning_.has_value();
    return {running_, station, retry_.issue(), provisioning,
            station == StationState::Online ? stationIPv4() : std::nullopt,
            provisioning ? ipv4(ap_) : std::nullopt};
}

void Esp32Network::service(core::MonotonicMs now) {
    if (!running_) {
        return;
    }
    const bool shouldClose = provisioning_ &&
        (now < provisioningStarted_ || now - provisioningStarted_ >= provisioningWindow ||
         (closeOnConnect_ && retry_.state() == StationState::Online && stationIPv4()));
    if (shouldClose && (!closeAttempt_ || now < *closeAttempt_ || now - *closeAttempt_ >= closeRetry)) {
        closeAttempt_ = now;
        stopProvisioning(now);
        if (!running_) {
            return;
        }
    }
    switch (retry_.poll(now, stationIPv4().has_value())) {
        case StationAction::Connect:
            addressReady_ = false;
            if (esp_wifi_connect() != ESP_OK) {
                retry_.connectFailed(now);
            }
            break;
        case StationAction::Disconnect:
            esp_wifi_disconnect();
            break;
        case StationAction::None:
            break;
    }
}

void Esp32Network::receiveEvent(void* context, esp_event_base_t base, std::int32_t event, void* data) {
    auto& network = *static_cast<Esp32Network*>(context);
    if ((base == WIFI_EVENT && (event == WIFI_EVENT_STA_DISCONNECTED || event == WIFI_EVENT_STA_STOP ||
                                event == WIFI_EVENT_STA_START)) ||
        (base == IP_EVENT && event == IP_EVENT_STA_LOST_IP)) {
        network.addressReady_ = false;
    } else if (base == IP_EVENT && event == IP_EVENT_STA_GOT_IP && data) {
        const auto& address = *static_cast<const ip_event_got_ip_t*>(data);
        if (address.esp_netif == network.sta_) {
            network.addressReady_ = true;
        }
    }
}

}  // namespace planthub::platform
