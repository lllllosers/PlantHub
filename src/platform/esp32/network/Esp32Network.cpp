#include "platform/esp32/network/Esp32Network.h"
#include "platform/esp32/network/Esp32Clock.h"

#include <esp_log.h>
#include <esp_netif_net_stack.h>
#include <esp_wifi_default.h>
#include <lwip/dhcp.h>
#include <lwip/netif.h>
#include <lwip/tcpip.h>

#include <algorithm>
#include <cstring>
#include <utility>

namespace planthub::platform {
namespace {

static_assert(LWIP_NETIF_EXT_STATUS_CALLBACK && LWIP_TCPIP_CORE_LOCKING,
              "STA lifecycle requires lwIP IPv4 notifications and core locking");
constexpr core::MonotonicMs closeRetry = 2'000;
constexpr core::MonotonicMs scanRequestTimeout = 30'000;
constexpr core::MonotonicMs scanTimeout = 10'000;
constexpr core::MonotonicMs scanRetryDelay = 400;
constexpr std::uint16_t scanRecordLimit = 24;
constexpr std::int32_t recoveryDrainEvent = 0;
constexpr std::int32_t scanDrainEvent = 1;
netif_ext_callback_t stationCallback;
Esp32Network* stationOwner = nullptr;  // 由 lwIP 核心锁保护。
ESP_EVENT_DEFINE_BASE(PLANTHUB_WIFI_DRAIN);
std::uint64_t nextFence = 0;  // 唯一网络所有者的普通服务上下文。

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
        if (recovery_.faulted()) {
            recovery_.begin(now);
        }
        if (recovery_.active()) {
            return false;
        }
        if (closeFailed_ && !running_ && !stopProvisioning(now)) {
            return false;
        }
        return !recovery_.active() && (running_ || startRadio(now));
    }
    if (esp_netif_init() != ESP_OK) {
        return false;
    }
    const auto loop = esp_event_loop_create_default();
    if (loop != ESP_OK && loop != ESP_ERR_INVALID_STATE) {
        return false;
    }
    if (esp_event_handler_instance_register(PLANTHUB_WIFI_DRAIN, ESP_EVENT_ANY_ID, receiveEvent, this,
                                            &recoveryEvents_) != ESP_OK || !initializeRadio(true)) {
        release();
        return false;
    }
    initialized_ = true;
    return startRadio(now);
}

bool Esp32Network::initializeRadio(bool loadSaved) {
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
        (loadSaved && esp_wifi_get_config(WIFI_IF_STA, &saved) != ESP_OK)) {
        return false;
    }
    staLwip_ = esp_netif_get_netif_impl(sta_);
    if (!staLwip_) {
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
    if (loadSaved) {
        configured_ = saved.sta.ssid[0] != 0;
    }
    return true;
}

bool Esp32Network::startRadio(core::MonotonicMs now) {
    // 保存凭据和停止射频后重新核对截止时间，避免用旧轮询时刻恢复 AP。
    if (window_.shouldClose(Esp32Clock::monotonicMs(), false)) {
        provisioningClosed();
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
            // SDK 未产生本轮停止事件，须先走受控清理。
            lifecycleLate_ = true;
            running_ = stationEnabled_ = false;
            recovery_.begin(Esp32Clock::monotonicMs());
            return false;
        }
    }
    running_ = false;
    stationEnabled_ = false;
    stationStopRequired_ = false;
    return true;
}

bool Esp32Network::forceRadioStop() {
    portENTER_CRITICAL(&linkLock_);
    link_.isolate();
    portEXIT_CRITICAL(&linkLock_);
    if (driverOwned_) {
        const auto result = esp_wifi_stop();
        if (result != ESP_OK && result != ESP_ERR_WIFI_NOT_STARTED && result != ESP_ERR_WIFI_NOT_INIT) {
            return false;
        }
    }
    running_ = stationEnabled_ = stationStopRequired_ = false;
    return true;
}

bool Esp32Network::stopAndFence(core::MonotonicMs now) {
    const bool closingAp = window_.shouldClose(now, false);
    if (!forceRadioStop()) {
        if (closingAp) {
            closeAttempt_ = now;
            closeFailed_ = true;
            window_.noteCloseFailure();
        }
        return false;
    }
    if (closingAp) {
        provisioningClosed();
    }
    if (sta_) {
        const auto result = esp_netif_dhcpc_stop(sta_);
        if (result != ESP_OK && result != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED) {
            return false;
        }
    }
    if (driverOwned_) {
        const auto result = esp_wifi_deinit();
        if (result != ESP_OK && result != ESP_ERR_WIFI_NOT_INIT) {
            return false;
        }
        driverOwned_ = false;
    }
    // 停止旧事件生产者后，用默认事件队列的 FIFO 边界排空已投递事件。
    recoveryFence_ = ++nextFence;
    return esp_event_post(PLANTHUB_WIFI_DRAIN, recoveryDrainEvent, &recoveryFence_, sizeof(recoveryFence_), 0) == ESP_OK;
}

void Esp32Network::serviceRecovery(core::MonotonicMs now) {
    recovery_.service(now, [&] { return stopAndFence(now); }, [&] {
        portENTER_CRITICAL(&linkLock_);
        const bool passed = passedFence_ == recoveryFence_;
        portEXIT_CRITICAL(&linkLock_);
        return passed;
    }, [&] {
        destroyInterfaces();
        return initializeRadio(false) && startRadio(Esp32Clock::monotonicMs());
    }, [&] { return linkSnapshot().ready(); });
    if (!recovery_.active()) {
        lifecycleLate_ = false;
    }
}

esp_err_t Esp32Network::setStationEnabled(bool enabled, core::MonotonicMs now) {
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
        return ESP_OK;
    }
    portENTER_CRITICAL(&linkLock_);
    if (enabled) {
        link_.startFailed();
    } else {
        link_.commandFailed();
    }
    portEXIT_CRITICAL(&linkLock_);
    return result;
}

void Esp32Network::destroyInterfaces() {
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
    if (ap_) {
        esp_netif_destroy_default_wifi(ap_);
        ap_ = nullptr;
    }
    if (sta_) {
        esp_netif_destroy_default_wifi(sta_);
        sta_ = nullptr;
    }
}

void Esp32Network::release() {
    forceRadioStop();
    if (recoveryEvents_) {
        esp_event_handler_instance_unregister(PLANTHUB_WIFI_DRAIN, ESP_EVENT_ANY_ID, recoveryEvents_);
        recoveryEvents_ = nullptr;
    }
    destroyInterfaces();
    if (driverOwned_) {
        esp_wifi_deinit();
    }
    driverOwned_ = initialized_ = running_ = false;
}

StationConfigResult Esp32Network::configureStationFromProvisioning(std::uint64_t authorization, std::string_view ssid,
                                                                   std::string_view secret) {
    return configureStation(authorization, ssid, secret);
}

StationConfigResult Esp32Network::configureStationFromLan(std::string_view ssid, std::string_view secret) {
    return configureStation(std::nullopt, ssid, secret);
}

StationConfigResult Esp32Network::configureStation(std::optional<std::uint64_t> authorization, std::string_view ssid,
                                                   std::string_view secret) {
    if (!validStationCredentials(ssid, secret)) {
        return StationConfigResult::Invalid;
    }
    const auto now = Esp32Clock::monotonicMs();
    return window_.submitStation(authorization, now, [&] {
        if (authorization) cancelProvisioningScan(now);
        if (!initialized_ || recovery_.active() || (authorization && !running_) || !stopRadio()) {
            return StationConfigResult::Unavailable;
        }
        if (!window_.accepts(authorization, Esp32Clock::monotonicMs())) {
            startRadio(Esp32Clock::monotonicMs());  // 已停射频，只恢复仍有效的服务。
            return StationConfigResult::Unauthorized;
        }
        wifi_config_t candidate{};
        copyBytes(candidate.sta.ssid, ssid);
        copyBytes(candidate.sta.password, secret);
        candidate.sta.threshold.authmode = secret.empty() ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA2_PSK;
        const bool storageReady = esp_wifi_set_mode(provisioning_ ? WIFI_MODE_APSTA : WIFI_MODE_STA) == ESP_OK &&
                                  esp_wifi_set_storage(WIFI_STORAGE_FLASH) == ESP_OK;
        const auto beforeSave = Esp32Clock::monotonicMs();
        if (!window_.accepts(authorization, beforeSave)) {
            startRadio(beforeSave);
            return StationConfigResult::Unauthorized;
        }
        configured_ = storageReady && esp_wifi_set_config(WIFI_IF_STA, &candidate) == ESP_OK;
        if (configured_) {
            window_.savedStation();
        } else {
            window_.stationSaveFailed();
        }
        const bool started = startRadio(Esp32Clock::monotonicMs());
        if (!configured_) {
            return StationConfigResult::SaveFailed;
        }
        return started ? StationConfigResult::Applied : StationConfigResult::SavedOffline;
    });
}

bool Esp32Network::requestProvisioningScan(core::MonotonicMs now) {
    if (!provisioningAuthorization(now)) return false;
    if (scanStatus_ == ProvisioningScan::Scanning) return true;
    scannedNetworks_.clear();
    scanFailure_ = {};
    scanStartError_ = ESP_OK;
    nextScanStart_ = now;
    scanStatus_ = ProvisioningScan::Scanning;
    scanDeadline_ = now + scanRequestTimeout;
    return true;
}

const char* Esp32Network::scanStatusName() const {
    constexpr const char* names[]{"idle", "scanning", "ready", "failed"};
    return names[static_cast<unsigned>(scanStatus_)];
}

void Esp32Network::cancelProvisioningScan(core::MonotonicMs now) {
    scannedNetworks_.clear();
    scanFailure_ = {};
    scanStatus_ = ProvisioningScan::Idle;
    if (scanRunning_) {
        scanRunning_ = false;
        scanCleanupPending_ = true;
        nextScanCleanup_ = now;
        serviceScanCleanup(now);
    }
}

void Esp32Network::serviceScanCleanup(core::MonotonicMs now) {
    if (!scanCleanupPending_) return;
    if (scanFence_) {
        portENTER_CRITICAL(&linkLock_);
        const bool passed = passedScanFence_ == scanFence_;
        if (passed) scanDone_.reset();
        portEXIT_CRITICAL(&linkLock_);
        if (!passed) return;
        const auto error = esp_wifi_clear_ap_list();
        scanCleanupError_ = error == ESP_ERR_WIFI_NOT_INIT || error == ESP_ERR_WIFI_NOT_STARTED ? ESP_OK : error;
        scanFence_ = 0;
        scanCleanupPending_ = false;
        return;
    }
    if (now < nextScanCleanup_) return;
    nextScanCleanup_ = now + scanRetryDelay;
    const auto stopped = esp_wifi_scan_stop();
    if (stopped != ESP_OK && stopped != ESP_ERR_WIFI_NOT_INIT && stopped != ESP_ERR_WIFI_NOT_STARTED) {
        scanCleanupError_ = stopped;
        return;
    }
    // 停止驱动扫描后排空已投递事件，完成事件即使缺失也能开始下一轮。
    const auto fence = ++nextFence;
    scanCleanupError_ = esp_event_post(PLANTHUB_WIFI_DRAIN, scanDrainEvent, &fence, sizeof(fence), 0);
    if (scanCleanupError_ == ESP_OK) scanFence_ = fence;
}

void Esp32Network::failScan(const char* reason, esp_err_t error, std::optional<std::uint32_t> eventStatus) {
    scanStatus_ = ProvisioningScan::Failed;
    scanFailure_ = {reason, error, eventStatus};
}

void Esp32Network::readScanResults() {
    std::uint16_t count = 0;
    auto error = esp_wifi_scan_get_ap_num(&count);
    if (error != ESP_OK) {
        esp_wifi_clear_ap_list();
        failScan("scan_result_count_failed", error);
        return;
    }
    scanStatus_ = ProvisioningScan::Ready;
    if (!count) {
        esp_wifi_clear_ap_list();
        return;
    }
    count = std::min(count, scanRecordLimit);
    std::vector<wifi_ap_record_t> records(count);
    error = esp_wifi_scan_get_ap_records(&count, records.data());
    if (error != ESP_OK) {
        esp_wifi_clear_ap_list();
        failScan("scan_results_failed", error);
        return;
    }
    // SDK 按 RSSI 降序返回，保留同名网络中最强且可用的一项。
    for (std::uint16_t index = 0; index < count; ++index) {
        const auto& record = records[index];
        const auto auth = record.authmode;
        if (auth != WIFI_AUTH_OPEN && auth != WIFI_AUTH_WPA2_PSK && auth != WIFI_AUTH_WPA_WPA2_PSK &&
            auth != WIFI_AUTH_WPA3_PSK && auth != WIFI_AUTH_WPA2_WPA3_PSK) continue;
        const auto* name = reinterpret_cast<const char*>(record.ssid);
        std::string_view ssid{name, strnlen(name, sizeof(record.ssid))};
        if (!validStationCredentials(ssid, {}) || std::any_of(scannedNetworks_.begin(), scannedNetworks_.end(),
            [&](const auto& entry) { return entry.ssid == ssid; })) continue;
        scannedNetworks_.push_back({std::string(ssid), record.rssi, auth != WIFI_AUTH_OPEN});
    }
}

bool Esp32Network::serviceProvisioningScan(core::MonotonicMs now) {
    serviceScanCleanup(now);
    if (scanStatus_ != ProvisioningScan::Idle && !provisioningAuthorization(now)) cancelProvisioningScan(now);
    if (scanStatus_ != ProvisioningScan::Scanning) return false;

    portENTER_CRITICAL(&linkLock_);
    const auto done = std::exchange(scanDone_, std::nullopt);
    const auto link = link_;
    portEXIT_CRITICAL(&linkLock_);
    if (scanRunning_ && done) {
        scanRunning_ = false;
        if (*done != 0) {
            esp_wifi_clear_ap_list();
            failScan("scan_event_failed", ESP_OK, *done);
        } else {
            readScanResults();
        }
        return false;
    }
    if (now >= scanDeadline_) {
        if (scanRunning_) {
            cancelProvisioningScan(now);
            failScan("scan_timeout");
        } else if (scanCleanupPending_) {
            failScan("scan_cleanup_pending", scanCleanupError_);
        } else {
            failScan("station_busy", scanStartError_);
        }
        return false;
    }
    if (scanRunning_) return true;
    if (scanCleanupPending_ || now < nextScanStart_ || stationStopRequired_ || link.waiting()) return false;
    if (!stationEnabled_) {
        const auto error = setStationEnabled(true, now);
        if (error != ESP_OK) failScan("station_enable_failed", error);
        return true;
    }
    if (!link.canScan(retry_.state())) return false;
    const auto error = esp_wifi_scan_start(nullptr, false);
    if (error == ESP_OK) {
        scanRunning_ = true;
        scanDeadline_ = std::min(scanDeadline_, Esp32Clock::monotonicMs() + scanTimeout);
        return true;
    }
    if (error == ESP_ERR_WIFI_STATE) {
        scanStartError_ = error;
        nextScanStart_ = now + scanRetryDelay;
    } else {
        failScan("scan_start_failed", error);
    }
    return false;
}

bool Esp32Network::startProvisioning(std::uint64_t authorization, std::string_view ssid, std::string_view secret,
                                     core::MonotonicMs now) {
    if (!initialized_ || recovery_.active() || !validProvisioningCredentials(ssid, secret)) {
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
    cancelProvisioningScan(now);
    if (recovery_.active() && !recovery_.faulted()) {
        // 正在进行的受控停止负责关闭 AP，避免在同一轮重复下发停机命令。
        if (!driverOwned_) {
            provisioningClosed();
            return true;
        }
        return false;
    }
    if (closeFailed_ && closeAttempt_ && now >= *closeAttempt_ && now - *closeAttempt_ < closeRetry) {
        return false;
    }
    closeAttempt_ = now;
    const bool recovering = recovery_.active() || linkSnapshot().waiting() || (!running_ && closeFailed_);
    const bool keepStationBackoff = !recovering && running_ && !stationEnabled_;
    const auto result = window_.closeRadio(!recovering && running_ && stationEnabled_, [] {
        return esp_wifi_set_mode(WIFI_MODE_STA) == ESP_OK;
    }, [&] {
        if (!recovering) {
            return stopRadio();
        }
        const bool stopped = forceRadioStop();
        if (!recovery_.active()) {
            recovery_.begin(now, !stopped);
        }
        return stopped;
    });
    if (result == ProvisioningClose::Failed) {
        closeFailed_ = true;
        return false;
    }
    provisioningClosed();
    if (keepStationBackoff && esp_wifi_set_mode(WIFI_MODE_STA) == ESP_OK) {
        // AP 已停止。到达原退避期限后再开启 STA。
        running_ = true;
    } else if (result == ProvisioningClose::RadioStopped && !recovering) {
        startRadio(now);
    }
    return true;
}

void Esp32Network::provisioningClosed() {
    provisioning_.reset();
    window_.closed();
    closeFailed_ = false;
}

StationLink Esp32Network::linkSnapshot() const {
    portENTER_CRITICAL(&linkLock_);
    const auto link = link_;
    portEXIT_CRITICAL(&linkLock_);
    return link;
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
    const auto issue = recovery_.faulted() ? StationIssue::LifecycleFault :
        (lifecycleLate_ || recovery_.active() ? StationIssue::Lifecycle : retry_.issue());
    return {running_, station == StationState::Online && !address ? StationState::Waiting : station,
            issue, provisioning, address,
            provisioning ? ipv4(ap_) : std::nullopt, closeFailed_};
}

void Esp32Network::service(core::MonotonicMs now) {
    if (window_.shouldClose(now, retry_.state() == StationState::Online && stationIPv4()) && window_.autoClosePending() &&
        (!closeAttempt_ || now < *closeAttempt_ || now - *closeAttempt_ >= closeRetry)) {
        stopProvisioning(now);
    }
    if (serviceProvisioningScan(now)) return;
    if (recovery_.active()) {
        serviceRecovery(now);
        return;
    }
    portENTER_CRITICAL(&linkLock_);
    const bool serviceStation = recovery_.stationWorkReady(link_, running_, lifecycleAttempt_, now);
    const bool canConnect = link_.ready();
    portEXIT_CRITICAL(&linkLock_);
    if (!serviceStation) {
        return;
    }
    if (stationStopRequired_ || (!stationEnabled_ && retry_.ready(now))) {
        if (!lifecycleAttempt_ || now < *lifecycleAttempt_ || now - *lifecycleAttempt_ >= closeRetry) {
            lifecycleLate_ = setStationEnabled(!stationStopRequired_, now) != ESP_OK;
            if (!lifecycleLate_) {
                stationStopRequired_ = false;
            } else {
                recovery_.begin(now);
            }
        }
        return;
    }
    lifecycleLate_ = false;
    if (retry_.state() == StationState::Waiting && !canConnect) {
        return;
    }
    const bool connecting = retry_.state() == StationState::Connecting;
    const bool liveAddress = retry_.state() == StationState::Online && stationIPv4().has_value();
    portENTER_CRITICAL(&linkLock_);
    const auto observedAt = Esp32Clock::monotonicMs();
    const auto action = link_.poll(retry_, observedAt, liveAddress);
    if (action == StationAction::Connect) {
        link_.connect();
    } else if (action == StationAction::Disconnect) {
        link_.lost();
    }
    portEXIT_CRITICAL(&linkLock_);
    switch (action) {
        case StationAction::Connect:
            if (esp_wifi_connect() != ESP_OK) {
                retry_.connectFailed(observedAt);
                stationStopRequired_ = true;
            }
            break;
        case StationAction::Disconnect:
            stationStopRequired_ = true;
            break;
        case StationAction::None:
            break;
    }
    if (connecting && retry_.state() == StationState::Online && stationIPv4() && window_.shouldClose(now, true) &&
        window_.autoClosePending()) {
        stopProvisioning(now);
    }
}

void Esp32Network::receiveEvent(void* context, esp_event_base_t base, std::int32_t event, void* data) {
    auto& network = *static_cast<Esp32Network*>(context);
    // SDK 默认处理器先运行。STA_STOP 之后 DHCP 已退出，下一次 STA_START 才开放连接。
    portENTER_CRITICAL(&network.linkLock_);
    if (base == PLANTHUB_WIFI_DRAIN && event == recoveryDrainEvent && data) {
        network.passedFence_ = *static_cast<const std::uint64_t*>(data);
    } else if (base == PLANTHUB_WIFI_DRAIN && event == scanDrainEvent && data) {
        network.passedScanFence_ = *static_cast<const std::uint64_t*>(data);
    } else if (base == WIFI_EVENT && event == WIFI_EVENT_SCAN_DONE && data) {
        network.scanDone_ = static_cast<const wifi_event_sta_scan_done_t*>(data)->status;
    } else if (base == WIFI_EVENT && event == WIFI_EVENT_STA_STOP) {
        network.link_.stopped();
    } else if (event == WIFI_EVENT_STA_START) {
        network.link_.started();
    } else if (event == WIFI_EVENT_STA_DISCONNECTED) {
        network.link_.lost();
    }
    portEXIT_CRITICAL(&network.linkLock_);
}

}  // namespace planthub::platform
