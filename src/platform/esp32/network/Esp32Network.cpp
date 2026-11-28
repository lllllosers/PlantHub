#include "platform/esp32/network/Esp32Network.h"
#include "platform/esp32/network/Esp32Clock.h"

#include <esp_log.h>
#include <esp_netif_net_stack.h>
#include <esp_wifi_default.h>
#include <lwip/dhcp.h>
#include <lwip/netif.h>
#include <lwip/tcpip.h>

#include <cstring>

namespace planthub::platform {
namespace {

static_assert(LWIP_NETIF_EXT_STATUS_CALLBACK && LWIP_TCPIP_CORE_LOCKING,
              "STA lifecycle requires lwIP IPv4 notifications and core locking");
constexpr core::MonotonicMs closeRetry = 2'000;
netif_ext_callback_t stationCallback;
Esp32Network* stationOwner = nullptr;  // 由 lwIP 核心锁保护。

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
        if (closeFailed_ && !running_ && !stopProvisioning(now)) {
            return false;
        }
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
        esp_wifi_set_storage(WIFI_STORAGE_RAM) != ESP_OK || esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK ||
        esp_wifi_get_config(WIFI_IF_STA, &saved) != ESP_OK) {
        release();
        return false;
    }
    staLwip_ = esp_netif_get_netif_impl(sta_);
    if (!staLwip_) {
        release();
        return false;
    }
    LOCK_TCPIP_CORE();
    stationOwner = this;
    netif_add_ext_callback(&stationCallback, [](netif* interface, netif_nsc_reason_t reason,
                                               const netif_ext_callback_args_t*) {
        auto& network = *stationOwner;
        if (interface == network.staLwip_ &&
            (reason & (LWIP_NSC_IPV4_ADDR_VALID | LWIP_NSC_IPV4_ADDRESS_CHANGED))) {
            const bool assigned = netif_is_up(interface) && dhcp_supplied_address(interface) &&
                                  !ip4_addr_isany(netif_ip4_addr(interface));
            portENTER_CRITICAL(&network.linkLock_);
            network.link_.address(Esp32Clock::monotonicMs(), assigned);
            portEXIT_CRITICAL(&network.linkLock_);
        }
    });
    UNLOCK_TCPIP_CORE();
    configured_ = saved.sta.ssid[0] != 0;
    initialized_ = true;
    return startRadio(now);
}

bool Esp32Network::startRadio(core::MonotonicMs now) {
    // 保存凭据和停止射频后重新核对截止时间，避免用旧轮询时刻恢复 AP。
    if (window_.shouldClose(Esp32Clock::monotonicMs(), false)) {
        provisioning_.reset();
        window_.closed();
        closeFailed_ = false;
    }
    retry_.reset(configured_, now);
    // 在启动射频前提交本次 AP 的 WPA2 参数，避免广播默认 AP。
    if (esp_wifi_set_storage(WIFI_STORAGE_RAM) != ESP_OK ||
        esp_wifi_set_mode(provisioning_ ? WIFI_MODE_APSTA : WIFI_MODE_STA) != ESP_OK ||
        (provisioning_ && esp_wifi_set_config(WIFI_IF_AP, &*provisioning_) != ESP_OK)) {
        return false;
    }
    portENTER_CRITICAL(&linkLock_);
    link_.starting();
    portEXIT_CRITICAL(&linkLock_);
    lifecycleAttempt_ = now;
    running_ = esp_wifi_start() == ESP_OK;
    stationEnabled_ = running_;
    stationStopRequired_ = false;
    if (!running_) {
        portENTER_CRITICAL(&linkLock_);
        link_.startFailed();
        portEXIT_CRITICAL(&linkLock_);
        if (provisioning_) {
            window_.requestClose();
            closeFailed_ = true;  // SDK 启动失败时仍须确认 AP 已停止。
        }
    }
    return running_;
}

bool Esp32Network::stopRadio() {
    if (running_ && (stationEnabled_ || provisioning_)) {
        portENTER_CRITICAL(&linkLock_);
        const bool pending = link_.waiting();
        if (!pending && stationEnabled_) {
            link_.stopping();
        }
        portEXIT_CRITICAL(&linkLock_);
        if (pending) {
            return false;
        }
        const auto result = esp_wifi_stop();
        if (result != ESP_OK && result != ESP_ERR_WIFI_NOT_STARTED) {
            if (stationEnabled_) {
                portENTER_CRITICAL(&linkLock_);
                link_.commandFailed();
                portEXIT_CRITICAL(&linkLock_);
                stationStopRequired_ = true;
                lifecycleLate_ = true;
            }
            return false;
        }
        if (result == ESP_ERR_WIFI_NOT_STARTED && stationEnabled_) {
            // 缺少停止确认时不允许重新启用地址接收。
            lifecycleLate_ = true;
        }
    }
    running_ = false;
    stationEnabled_ = false;
    stationStopRequired_ = false;
    return true;
}

bool Esp32Network::setStationEnabled(bool enabled, core::MonotonicMs now) {
    portENTER_CRITICAL(&linkLock_);
    if (enabled) {
        link_.starting();
    } else {
        link_.stopping();
    }
    portEXIT_CRITICAL(&linkLock_);
    lifecycleAttempt_ = now;
    const auto result = provisioning_ ? esp_wifi_set_mode(enabled ? WIFI_MODE_APSTA : WIFI_MODE_AP)
                                      : (enabled ? esp_wifi_start() : esp_wifi_stop());
    if (result == ESP_OK) {
        stationEnabled_ = enabled;
        return true;
    }
    portENTER_CRITICAL(&linkLock_);
    if (enabled) {
        link_.startFailed();
    } else {
        link_.commandFailed();
    }
    portEXIT_CRITICAL(&linkLock_);
    return false;
}

void Esp32Network::release() {
    if (!driverOwned_) {
        return;
    }
    if (staLwip_) {
        LOCK_TCPIP_CORE();
        netif_remove_ext_callback(&stationCallback);
        stationOwner = nullptr;
        UNLOCK_TCPIP_CORE();
        staLwip_ = nullptr;
    }
    if (wifiEvents_) {
        esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, wifiEvents_);
        wifiEvents_ = nullptr;
    }
    esp_wifi_stop();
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
    if (window_.shouldClose(now, false) && !stopProvisioning(now)) {
        return StationConfigResult::Unavailable;
    }
    if (!initialized_ || !stopRadio()) {
        return StationConfigResult::Unavailable;
    }

    wifi_config_t candidate{};
    copyBytes(candidate.sta.ssid, ssid);
    copyBytes(candidate.sta.password, secret);
    candidate.sta.threshold.authmode = secret.empty() ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA2_PSK;
    configured_ = esp_wifi_set_mode(provisioning_ ? WIFI_MODE_APSTA : WIFI_MODE_STA) == ESP_OK &&
                  esp_wifi_set_storage(WIFI_STORAGE_FLASH) == ESP_OK &&
                  esp_wifi_set_config(WIFI_IF_STA, &candidate) == ESP_OK;
    if (configured_) {
        window_.savedStation();
    } else {
        window_.stationSaveFailed();
    }
    const bool started = startRadio(now);
    if (!configured_) {
        return StationConfigResult::SaveFailed;
    }
    return started ? StationConfigResult::Applied : StationConfigResult::SavedOffline;
}

bool Esp32Network::startProvisioning(std::uint64_t authorization, std::string_view ssid, std::string_view secret,
                                     core::MonotonicMs now) {
    if (!initialized_ || !validProvisioningCredentials(ssid, secret)) {
        return false;
    }
    if (window_.sameAuthorization(authorization)) {
        const auto& ap = provisioning_->ap;
        return running_ && window_.usable(now) &&
               ssid == std::string_view(reinterpret_cast<const char*>(ap.ssid), ap.ssid_len) &&
               secret == reinterpret_cast<const char*>(ap.password);
    }
    if (!window_.canOpen(authorization) || !stopRadio()) {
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
    window_.open(authorization, now);
    closeAttempt_.reset();
    closeFailed_ = false;
    if (startRadio(now)) {
        return window_.usable(Esp32Clock::monotonicMs());
    }
    stopProvisioning(now);
    return false;
}

bool Esp32Network::stopProvisioning(core::MonotonicMs now) {
    if (!provisioning_) {
        return true;
    }
    window_.requestClose();
    if (closeFailed_ && closeAttempt_ && now >= *closeAttempt_ && now - *closeAttempt_ < closeRetry) {
        return false;
    }
    closeAttempt_ = now;
    const bool keepStationBackoff = running_ && !stationEnabled_;
    const bool dropped = running_ && stationEnabled_ && esp_wifi_set_mode(WIFI_MODE_STA) == ESP_OK;
    bool stopped = dropped;
    if (!dropped && !running_ && closeFailed_) {
        const auto result = esp_wifi_stop();
        stopped = result == ESP_OK || result == ESP_ERR_WIFI_NOT_STARTED;
    } else if (!dropped) {
        stopped = stopRadio();
    }
    if (!stopped) {
        closeFailed_ = true;
        window_.noteCloseFailure();
        return false;
    }
    provisioning_.reset();
    window_.closed();
    closeFailed_ = false;
    if (keepStationBackoff && esp_wifi_set_mode(WIFI_MODE_STA) == ESP_OK) {
        // AP 已停止。到达原退避期限后再开启 STA。
        running_ = true;
    } else if (!dropped) {
        startRadio(now);
    }
    return true;
}

std::optional<esp_netif_ip_info_t> Esp32Network::stationIPv4() const {
    wifi_ap_record_t accessPoint{};
    if (!running_ || !stationAddressAt() || esp_wifi_sta_get_ap_info(&accessPoint) != ESP_OK) {
        return {};
    }
    return ipv4(sta_);
}

std::optional<core::MonotonicMs> Esp32Network::stationAddressAt() const {
    portENTER_CRITICAL(&linkLock_);
    const auto stamp = link_.addressAt();
    portEXIT_CRITICAL(&linkLock_);
    return stamp;
}

NetworkStatus Esp32Network::status() const {
    const auto station = retry_.state();
    const auto address = station == StationState::Online ? stationIPv4() : std::nullopt;
    const bool provisioning = provisioning_.has_value() && (running_ || closeFailed_);
    return {running_, station == StationState::Online && !address ? StationState::Waiting : station,
            lifecycleLate_ ? StationIssue::Lifecycle : retry_.issue(), provisioning, address,
            provisioning ? ipv4(ap_) : std::nullopt, closeFailed_};
}

void Esp32Network::service(core::MonotonicMs now) {
    if (window_.shouldClose(now, retry_.state() == StationState::Online && stationIPv4()) && window_.autoClosePending() &&
        (!closeAttempt_ || now < *closeAttempt_ || now - *closeAttempt_ >= closeRetry)) {
        stopProvisioning(now);
    }
    if (!running_) {
        return;
    }
    portENTER_CRITICAL(&linkLock_);
    const auto link = link_;
    portEXIT_CRITICAL(&linkLock_);
    if (link.waiting()) {
        if (lifecycleAttempt_ && now >= *lifecycleAttempt_ && now - *lifecycleAttempt_ >= closeRetry) {
            lifecycleLate_ = true;
        }
        return;
    }
    if (stationStopRequired_ || (!stationEnabled_ && retry_.ready(now))) {
        if (!lifecycleAttempt_ || now < *lifecycleAttempt_ || now - *lifecycleAttempt_ >= closeRetry) {
            lifecycleLate_ = !setStationEnabled(!stationStopRequired_, now);
            if (!lifecycleLate_) {
                stationStopRequired_ = false;
            }
        }
        return;
    }
    lifecycleLate_ = false;
    if (retry_.state() == StationState::Waiting && !link.ready()) {
        return;
    }
    const auto addressAt = stationIPv4() ? stationAddressAt() : std::nullopt;
    const auto observedAt = Esp32Clock::monotonicMs();
    const bool connecting = retry_.state() == StationState::Connecting;
    switch (retry_.poll(observedAt, addressAt)) {
        case StationAction::Connect:
            portENTER_CRITICAL(&linkLock_);
            link_.connect();
            portEXIT_CRITICAL(&linkLock_);
            if (esp_wifi_connect() != ESP_OK) {
                retry_.connectFailed(observedAt);
                stationStopRequired_ = true;
            }
            break;
        case StationAction::Disconnect:
            stationStopRequired_ = true;
            portENTER_CRITICAL(&linkLock_);
            link_.lost();
            portEXIT_CRITICAL(&linkLock_);
            break;
        case StationAction::None:
            break;
    }
    if (connecting && retry_.state() == StationState::Online && window_.shouldClose(now, true) &&
        window_.autoClosePending()) {
        stopProvisioning(now);
    }
}

void Esp32Network::receiveEvent(void* context, esp_event_base_t, std::int32_t event, void*) {
    auto& network = *static_cast<Esp32Network*>(context);
    // SDK 默认处理器先运行。STA_STOP 之后 DHCP 已退出，下一次 STA_START 才开放连接。
    portENTER_CRITICAL(&network.linkLock_);
    if (event == WIFI_EVENT_STA_STOP) {
        network.link_.stopped();
    } else if (event == WIFI_EVENT_STA_START) {
        network.link_.started();
    } else if (event == WIFI_EVENT_STA_DISCONNECTED) {
        network.link_.lost();
    }
    portEXIT_CRITICAL(&network.linkLock_);
}

}  // namespace planthub::platform
