#include "DeviceWeb.h"

#include "FrontendAssets.generated.h"
#include "web/JsonInput.h"
#include "platform/devices/RevBSensors.h"

#include <ArduinoJson.h>
#include <esp_random.h>
#include <lwip/sockets.h>
#include <mbedtls/platform_util.h>
#include <algorithm>
#include <cerrno>
#include <iterator>
#include <map>
#include <new>

namespace planthub::platform {
namespace {

constexpr std::size_t headerLimit = 2048;
constexpr std::size_t responseLimit = 32 * 1024;
constexpr core::MonotonicMs receiveLimitMs = 1500;
constexpr core::MonotonicMs sendLimitMs = 2000;
constexpr HistoryKind irrigation = HistoryKind::Irrigation;
constexpr const char* stationNames[]{"setup_required", "waiting", "connecting", "online"};
constexpr const char* issueNames[]{"none", "connect_rejected", "address_timeout", "link_lost", "lifecycle", "lifecycle_fault"};
constexpr const char* stationResults[]{"invalid", "unauthorized", "unavailable", "save_failed", "saved_offline", "applied"};
constexpr std::string_view scanPath = "/api/v1/network/scan";
constexpr std::string_view networkStatusPath = "/api/v1/network/status";
constexpr std::string_view firmwarePath = "/api/v1/firmware";

std::string_view requestHeader(const web::Headers& headers, std::string_view key) {
    const auto found = headers.find(key);
    return found == headers.end() ? std::string_view{} : found->second;
}

std::uint32_t ip(const std::optional<esp_netif_ip_info_t>& address) {
    return address ? address->ip.addr : 0;
}

bool matchesCode(std::string_view code, std::string_view expected) {
    if (code.size() != expected.size() || expected.empty()) return false;
    unsigned difference = 0;
    for (std::size_t i = 0; i < code.size(); ++i) difference |= code[i] ^ expected[i];
    return difference == 0;
}

void clearSecret(std::string& text) {
    mbedtls_platform_zeroize(text.data(), text.size());
    text.clear();
}

}  // namespace

DeviceWeb::DeviceWeb(application::IrrigationScheduler& scheduler, const Esp32Clock& clock, Esp32Network& network,
                     const Esp32PumpController& pump, const LittleFsHistory& history)
    : WebServer(80), scheduler_(scheduler), clock_(clock), network_(network), pump_(pump), history_(history),
      firmware_(scheduler.irrigation(), network, history),
      requestTickets_([] {
          core::RequestId id;
          esp_fill_random(&id, sizeof(id));
          return id;
      }) {}

void DeviceWeb::start() {
    input_.reserve(headerLimit + web::maxBody + 4);
    firmware_.inspectBoot();
    begin();
}

const char* DeviceWeb::authorizeProvisioning(std::uint64_t authorization) {
    if (network_.provisioningAuthorization(Esp32Clock::monotonicMs()) != authorization) return nullptr;
    constexpr char hex[] = "0123456789abcdef";
    std::array<unsigned char, 16> random{};
    esp_fill_random(random.data(), random.size());
    for (std::size_t i = 0; i < random.size(); ++i) {
        setupCode_[2 * i] = hex[random[i] >> 4];
        setupCode_[2 * i + 1] = hex[random[i] & 15];
    }
    setupAuthorization_ = authorization;
    lastStationResult_.reset();
    return setupCode_.data();
}

web::Interface DeviceWeb::currentInterface() const {
    const auto state = network_.status();
    // 以监听连接的实际本地地址分流。即使 AP 窗口失效但射频仍在，业务接口也保持关闭。
    return web::interfaceFor(static_cast<std::uint32_t>(_currentClient.localIP()), ip(state.stationIPv4),
                             ip(state.provisioningIPv4), state.provisioning);
}

void DeviceWeb::closeClient() {
    _currentClient.stop();
    sessionInterface_ = web::Interface::Denied;
    clearSecret(input_);
    responseHeader_.clear();
    responseBody_.clear();
    if (responseBody_.capacity() > 4096) std::string{}.swap(responseBody_);
    flashBody_ = {};
    sent_ = 0;
    if (pending_ && applyAt_ == 0) {
        clearSecret(pending_->password);
        pending_.reset();
    }
}

// 接收缓冲区须在解析及业务路由开始前退出栈帧。
[[gnu::noinline]] DeviceWeb::Read DeviceWeb::receive() {
    char buffer[1024];
    const auto count = ::recv(_currentClient.fd(), buffer, sizeof(buffer), MSG_DONTWAIT);
    if (count <= 0) {
        if (count == 0 || (errno != EWOULDBLOCK && errno != EAGAIN)) closeClient();
        return Read::Waiting;
    }
    const auto size = static_cast<std::size_t>(count);
    const bool fits = input_.size() + size <= headerLimit + web::maxBody + 4;
    if (fits) input_.append(buffer, size);
    mbedtls_platform_zeroize(buffer, size);
    return fits ? Read::Received : Read::TooLarge;
}

void DeviceWeb::service() try {
    firmware_.service();
    const auto now = Esp32Clock::monotonicMs();
    if (setupAuthorization_ && network_.provisioningAuthorization(now) != setupAuthorization_) {
        setupAuthorization_.reset();
        setupCode_.fill(0);
    }
    if (pending_ && applyAt_ && _currentClient.fd() < 0) {
        if (now >= applyAt_) applyStation();
        return;
    }

    if (_currentClient.fd() < 0) {
        _currentClient = _server.accept();
        if (_currentClient.fd() < 0) return;
        sessionInterface_ = currentInterface();
        deadline_ = now + receiveLimitMs;
    }
    if (now >= deadline_ || sessionInterface_ == web::Interface::Denied ||
        sessionInterface_ != currentInterface()) {
        closeClient();
        return;
    }

    if (!responseHeader_.length()) {
        const auto received = receive();
        if (received == Read::Waiting) return;
        if (received == Read::TooLarge) {
            reply(web::httpError(413, "request_too_large"));
        } else {
            auto head = web::parseHttpHead(input_, headerLimit);
            if (!head) return;
            if (!head->error && head->request.method == "POST" && head->request.target == firmwarePath) {
                acceptFirmware(*head);
                if (_currentClient.fd() < 0) {
                    sessionInterface_ = web::Interface::Denied;
                    clearSecret(input_);
                    return;
                }
            } else {
                auto request = web::completeJsonRequest(input_, std::move(*head));
                if (!request) return;
                if (request->error) reply(std::move(*request->error));
                else dispatch(*request);
                clearSecret(request->request.body);
            }
        }
        clearSecret(input_);
        if (!responseHeader_.length()) {
            closeClient();
            return;
        }
        deadline_ = Esp32Clock::monotonicMs() + sendLimitMs;
    }

    const std::string_view payload = flashBody_.empty() ? std::string_view(responseBody_) : flashBody_;
    const auto headerSize = responseHeader_.length();
    const auto chunk = sent_ < headerSize ? std::string_view(responseHeader_.c_str(), headerSize).substr(sent_) :
                                          payload.substr(sent_ - headerSize);
    if (!chunk.empty()) {
        const auto count = ::send(_currentClient.fd(), chunk.data(), std::min<std::size_t>(chunk.size(), 2048), MSG_DONTWAIT);
        if (count <= 0) {
            if (count == 0 || (errno != EWOULDBLOCK && errno != EAGAIN)) closeClient();
            return;
        }
        sent_ += static_cast<std::size_t>(count);
    }
    if (sent_ == headerSize + payload.size()) {
        if (pending_) applyAt_ = Esp32Clock::monotonicMs() + 250;
        closeClient();
    }
} catch (const std::bad_alloc&) {
    // 连接断开保留原请求语义，继续由常规调度处理已受理的操作。
    closeClient();
}

void DeviceWeb::prepare(int code, const char* type, std::size_t size) {
    _currentVersion = 1;
    _chunked = false;
    _contentLength = CONTENT_LENGTH_NOT_SET;
    sendHeader("Cache-Control", "no-store");
    sendHeader("X-Content-Type-Options", "nosniff");
    sendHeader("Content-Security-Policy", "default-src 'self'; frame-ancestors 'none'; base-uri 'none'; form-action 'self'");
    _prepareHeader(responseHeader_, code, type, size);
    _clearResponseHeaders();
}

void DeviceWeb::reply(web::Response response) {
    if (response.body.size() > responseLimit) response = web::httpError(503, "response_too_large");
    responseBody_ = std::move(response.body);
    prepare(response.status, response.contentType, responseBody_.size());
}

bool DeviceWeb::asset(std::string_view path, bool provisioning, const web::Headers& headers) {
    if (path == "/") path = provisioning ? "/provision.html" : "/index.html";
    if (!provisioning && (path == "/provision.html" || path == "/provision.js")) return false;
    for (const auto& item : embedded::assets) {
        if (path != item.path) continue;
        const auto encoding = requestHeader(headers, "accept-encoding");
        if (!encoding.empty() && encoding.find("gzip") == std::string_view::npos &&
            encoding.find('*') == std::string_view::npos) {
            reply(web::httpError(406, "gzip_required"));
            return true;
        }
        sendHeader("Content-Encoding", "gzip");
        flashBody_ = {reinterpret_cast<const char*>(item.data), item.size};
        prepare(200, item.mime, item.size);
        return true;
    }
    return false;
}

bool DeviceWeb::validOrigin(const web::HttpInput& input) const {
    const auto local = _currentClient.localIP().toString();
    const std::string host(local.c_str(), local.length());
    return web::validOrigin(input, host, "http://" + host, true);
}

void DeviceWeb::acceptFirmware(const web::HttpInput& head) {
    if (!validOrigin(head)) {
        reply(web::httpError(403, "invalid_origin"));
    } else if (sessionInterface_ != web::Interface::Station) {
        reply(web::httpError(403, "provisioning_only"));
    } else if (pending_) {
        reply(web::httpError(409, "action_unavailable"));
    } else if (requestHeader(head.headers, "content-type") != "application/octet-stream" ||
               head.headers.count("content-encoding") || head.headers.count("expect")) {
        reply(web::httpError(415, "firmware_binary_required"));
    } else if (auto error = firmware_.start(_currentClient, head.contentLength,
                                             std::string_view(input_).substr(head.bodyOffset))) {
        reply(std::move(*error));
    }
}

void DeviceWeb::dispatch(const web::HttpInput& input) {
    const auto& request = input.request;
    if (!validOrigin(input)) {
        reply(web::httpError(403, "invalid_origin"));
        return;
    }
    if (sessionInterface_ == web::Interface::Provisioning) {
        if (!setupAuthorization_ || !web::provisioningRoute(request.method, request.target)) {
            reply(web::httpError(403, "provisioning_only"));
        } else if (request.target == scanPath) {
            reply(scanNetworks(request.method == "POST"));
        } else if (request.target == networkStatusPath) {
            reply(networkStatus());
        } else if (request.method == "POST") {
            reply(queueStation(request, true));
        } else if (!asset(request.target, true, input.headers)) {
            reply(web::httpError(404, "not_found"));
        }
        return;
    }

    if (request.target == "/api/v1/network/station" && request.method == "PUT") {
        reply(queueStation(request, false));
        return;
    }
    if (request.target == networkStatusPath && request.method == "GET") {
        reply(networkStatus());
        return;
    }
    if (request.target == firmwarePath && request.method == "GET") {
        reply(firmware_.status());
        return;
    }
    if (request.target.compare(0, 8, "/api/v1/") == 0) {
        const auto state = network_.status();
        const auto address = state.stationIPv4 ? IPAddress(state.stationIPv4->ip.addr).toString() : String();
        const bool hasUtc = clock_.now().utc.has_value();
        reply(web::handleApi(request, {scheduler_, clock_, scheduler_.capabilities(),
            {pump_.allPumpsVerifiedOff()},
            {"device", hasUtc ? "sntp" : "unavailable", stationNames[static_cast<unsigned>(state.station)],
             {address.c_str(), address.length()}, issueNames[static_cast<unsigned>(state.issue)], {}, {},
             history_.mountError() == ESP_OK},
            [this](auto before, auto limit, bool latest) { return readHistory(before, limit, latest); }, &requestTickets_,
            {ads1115VoltsPerCount, ads1115MinRaw, ads1115MaxRaw, &board::soilAdcChannels, &board::pumpGpios},
            [this](auto query, auto end, auto interval) { return readMonitoring(query, end, interval); }}));
        return;
    }
    if (request.method != "GET" || !asset(request.target, false, input.headers)) {
        reply(web::httpError(404, "not_found"));
    }
}

web::Response DeviceWeb::networkStatus() const {
    const auto state = network_.status();
    JsonDocument status;
    status["stationState"] = stationNames[static_cast<unsigned>(state.station)];
    if (state.stationIPv4) status["stationIp"] = IPAddress(state.stationIPv4->ip.addr).toString();
    else status["stationIp"] = nullptr;
    status["stationIssue"] = issueNames[static_cast<unsigned>(state.issue)];
    status["stationConfigured"] = network_.stationConfigured();
    if (lastStationResult_) status["lastSaveResult"] = stationResults[static_cast<unsigned>(*lastStationResult_)];
    std::string body;
    serializeJson(status, body);
    return {200, std::move(body)};
}

web::Response DeviceWeb::scanNetworks(bool start) {
    if (start) {
        if (!network_.requestProvisioningScan(Esp32Clock::monotonicMs())) {
            return web::httpError(409, "scan_unavailable");
        }
        return {202, R"({"state":"scanning"})"};
    }
    JsonDocument status;
    status["state"] = network_.scanStatusName();
    if (const auto reason = network_.scanFailure().reason) status["reason"] = reason;
    auto networks = status["networks"].to<JsonArray>();
    for (const auto& network : network_.scannedNetworks()) {
        auto item = networks.add<JsonObject>();
        item["ssid"] = network.ssid;
        item["rssi"] = network.rssi;
        item["encrypted"] = network.encrypted;
    }
    std::string body;
    serializeJson(status, body);
    return {200, std::move(body)};
}

web::Response DeviceWeb::queueStation(const web::Request& request, bool provisioning) {
    if (pending_ || !scheduler_.irrigation().idleForMaintenance()) return web::httpError(409, "action_unavailable");
    if (request.body.size() > 512) return web::httpError(413, "body_too_large");
    JsonDocument data;
    if (deserializeJson(data, request.body.data(), request.body.size(), DeserializationOption::NestingLimit(2)) ||
        !data.is<JsonObject>() || data.size() != (provisioning ? 3u : 2u) ||
        !data["ssid"].is<const char*>() || !data["password"].is<const char*>()) {
        return web::httpError(422, "invalid_credentials");
    }
    const auto now = Esp32Clock::monotonicMs();
    std::optional<std::uint64_t> authorization;
    if (provisioning) {
        authorization = network_.provisioningAuthorization(now);
        const auto code = data["code"].as<JsonString>();
        if (!authorization || authorization != setupAuthorization_ || !code.c_str() ||
            !matchesCode({code.c_str(), code.size()}, setupCode_.data())) {
            return web::httpError(403, "invalid_setup_code");
        }
    }
    const auto ssidValue = data["ssid"].as<JsonString>();
    const auto passwordValue = data["password"].as<JsonString>();
    std::string ssid(ssidValue.c_str(), ssidValue.size());
    std::string password(passwordValue.c_str(), passwordValue.size());
    if (!validStationCredentials(ssid, password)) {
        clearSecret(password);
        return web::httpError(422, "invalid_credentials");
    }
    applyAt_ = 0;
    lastStationResult_.reset();
    pending_ = StationChange{authorization, std::move(ssid), std::move(password)};
    return {202, R"({"stage":"accepted"})"};
}

void DeviceWeb::applyStation() {
    if (!scheduler_.irrigation().idleForMaintenance()) {
        lastStationResult_ = StationConfigResult::Unavailable;
    } else if (pending_->authorization) {
        lastStationResult_ = network_.configureStationFromProvisioning(*pending_->authorization,
                                                                       pending_->ssid, pending_->password);
    } else {
        const auto state = network_.status();
        lastStationResult_ = state.provisioning || !state.stationIPv4 ? StationConfigResult::Unauthorized :
            network_.configureStationFromLan(pending_->ssid, pending_->password);
    }
    clearSecret(pending_->password);
    pending_.reset();
    applyAt_ = 0;
}


std::optional<web::HistoryPage> DeviceWeb::readHistory(std::optional<core::ExecutionId> before,
                                                       std::size_t limit, bool latestPerZone) const {
    constexpr std::size_t directoryBudget = 128;
    constexpr std::size_t fileBudget = 8;
    constexpr std::size_t bytesPerFile = 8192;
    std::map<std::string, std::size_t, std::greater<>> files;
    web::HistoryPage page;
    std::size_t inspected = 0;
    if (!history_.list(irrigation, [&](std::string_view filename, std::size_t bytes) {
            ++inspected;
            files.emplace(filename, bytes);
            if (files.size() > fileBudget) {
                files.erase(std::prev(files.end()));
                page.limited = true;
            }
            return true;
        }, directoryBudget)) return {};
    page.limited = page.limited || inspected >= directoryBudget - 2;
    std::map<core::ExecutionId, std::string, std::greater<>> rows;
    std::map<core::EntityId, core::ExecutionId> newest;
    for (const auto& [file, size] : files) {
        const bool clipped = size > bytesPerFile;
        page.limited |= clipped;
        bool first = true;
        std::string line;
        const auto collect = [&](std::string_view chunk) {
            for (char ch : chunk) {
                if (ch != '\n') {
                    if (line.size() == 256) return false;
                    line += ch;
                    continue;
                }
                if (first) {
                    first = false;
                    if (!clipped && line + '\n' != historyHeader(irrigation)) return false;
                    line.clear();
                    continue;
                }
                const auto comma = line.find(',');
                const auto id = web::parseNumber<core::ExecutionId>(std::string_view(line).substr(0, comma));
                if (!id || !*id || comma == std::string::npos) return false;
                if (!before || *id < *before) {
                    if (latestPerZone) {
                        const auto remaining = std::string_view(line).substr(comma + 1);
                        const auto zone = web::parseNumber<core::EntityId>(remaining.substr(0, remaining.find(',')));
                        if (!zone || !*zone) return false;
                        const auto recent = newest.find(*zone);
                        if (recent == newest.end() || *id > recent->second) {
                            if (recent != newest.end()) rows.erase(recent->second);
                            newest[*zone] = *id;
                            rows.emplace(*id, line);
                            if (rows.size() > limit) {
                                const auto dropped = std::prev(rows.end());
                                const auto key = std::find_if(newest.begin(), newest.end(), [&](const auto& entry) {
                                    return entry.second == dropped->first;
                                });
                                if (key != newest.end()) newest.erase(key);
                                rows.erase(dropped);
                                page.limited = true;
                            }
                        }
                    } else if (rows.size() < limit || *id > rows.rbegin()->first) {
                        rows.emplace(*id, line);
                        if (rows.size() > limit) rows.erase(std::prev(rows.end()));
                    }
                }
                line.clear();
            }
            return true;
        };
        if (!history_.stream(irrigation, file, collect, bytesPerFile) || first || !line.empty()) return {};
    }
    for (auto& row : rows) {
        if (page.rows.size() >= limit) {
            page.limited = true;
            break;
        }
        page.rows.push_back(std::move(row.second));
    }
    return page;
}

web::Response DeviceWeb::readMonitoring(application::MonitoringQuery query, core::UtcSeconds end, core::DurationMs interval) {
    if (history_.mountError() != ESP_OK || scheduler_.irrigation().firmwareMaintenance()) {
        return web::httpError(503, "history_read_failed");
    }
    constexpr auto pending = R"({"state":"reading"})";
    const auto now = Esp32Clock::monotonicMs();
    if (monitoringJob_ && (monitoringJob_->query == query)) {
        monitoringJob_->lastPoll = now;
        if (monitoringJob_->failed) {
            monitoringJob_.reset();
            return web::httpError(503, "history_read_failed");
        }
        if (monitoringJob_->data->complete()) {
            const auto& data = *monitoringJob_->data;
            auto response = web::renderMonitoringHistory(data.start(), data.end(), data.limited(), data.points());
            monitoringJob_.reset();
            return response;
        }
    } else if (!monitoringJob_) {
        monitoringJob_ = MonitoringJob{query, now, std::make_unique<MonitoringHistory>(query, end, interval)};
    }
    return {202, pending};
}

void DeviceWeb::serviceMonitoringHistory() {
    if (!monitoringJob_) return;
    if (Esp32Clock::monotonicMs() - monitoringJob_->lastPoll >= 3'000 ||
        scheduler_.irrigation().firmwareMaintenance()) {
        monitoringJob_.reset();
        return;
    }
    if (!monitoringJob_->failed && !monitoringJob_->data->complete()) {
        try {
            monitoringJob_->failed = !monitoringJob_->data->step([this](auto name, auto offset, auto buffer, auto size) {
                return history_.readMonitoring(name, offset, buffer, size);
            });
        } catch (const std::bad_alloc&) {
            monitoringJob_->failed = true;
        }
    }
}

}  // namespace planthub::platform
