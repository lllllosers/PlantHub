#include "platform/esp32/network/Esp32Clock.h"
#include "platform/network/NtpRequest.h"

#include <esp_log.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/portmacro.h>
#include <lwip/dns.h>
#include <lwip/tcpip.h>
#include <lwip/udp.h>

#include <atomic>
#include <limits>

namespace planthub::platform {
namespace {

using core::MonotonicMs;
constexpr MonotonicMs shortInterval = 30'000;
constexpr MonotonicMs normalInterval = 3'600'000;
constexpr std::uint64_t cleanupRetryUs = 100'000;
constexpr char timeServer[] = "pool.ntp.org";

// 邮箱仅保存当前请求。DNS 参数按值携带请求号，不引用设备对象。
portMUX_TYPE exchangeLock = portMUX_INITIALIZER_UNLOCKED;
NtpExchange exchange;
std::uint32_t sequence = 0;

// PCB 和租期仅由 TCP/IP 任务操作。定时器和预分配消息独立于 Esp32Clock 对象存活。
udp_pcb* socket = nullptr;
NtpSocketLease lease;
esp_timer_handle_t cleanupTimer = nullptr;
tcpip_callback_msg* cleanupMessage = nullptr;
std::atomic_flag cleanupQueued = ATOMIC_FLAG_INIT;
NtpRequest request{};

void removeSocket() {
    if (socket) {
        udp_remove(socket);
        socket = nullptr;
    }
}

void closeSocket() {
    lease.releaseIf(true, removeSocket);
}

void expireSocketOnTcpip(void*) {
    cleanupQueued.clear();
    const auto now = Esp32Clock::monotonicMs();
    if (lease.expired(now)) {
        closeSocket();
    } else if (lease.owner) {
        // 旧计时事件可能早于新 PCB 的截止时刻。
        esp_timer_start_once(cleanupTimer, (ntpTimeoutMs - (now - lease.openedAt)) * 1'000);
    }
}

void postSocketExpiry(void*) {
    if (!cleanupQueued.test_and_set() && tcpip_callbackmsg_trycallback(cleanupMessage) != ERR_OK) {
        cleanupQueued.clear();
        // 队列满时稍后重试。若 TCP/IP 任务已启动了另一个计时，本次启动会被拒绝。
        esp_timer_start_once(cleanupTimer, cleanupRetryUs);
    }
}

bool armSocketCleanup(MonotonicMs remaining) {
    if (!cleanupMessage) {
        cleanupMessage = tcpip_callbackmsg_new(expireSocketOnTcpip, nullptr);
        if (!cleanupMessage) {
            return false;
        }
    }
    if (!cleanupTimer) {
        esp_timer_create_args_t config{};
        config.callback = postSocketExpiry;
        config.dispatch_method = ESP_TIMER_TASK;
        config.name = "ntp_cleanup";
        if (esp_timer_create(&config, &cleanupTimer) != ESP_OK) {
            return false;
        }
    }
    // 保留已安排的唤醒。若唤醒早于新截止时间，TCP/IP 回调会继续安排清理。
    const auto result = esp_timer_start_once(cleanupTimer, remaining * 1'000);
    return result == ESP_OK || result == ESP_ERR_INVALID_STATE;
}

void closeInactive(void*) {
    portENTER_CRITICAL(&exchangeLock);
    const bool inactive = lease.owner != exchange.id;
    portEXIT_CRITICAL(&exchangeLock);
    if (inactive) {
        closeSocket();
    }
}

void markSendFailure(std::uint32_t id) {
    const auto now = Esp32Clock::monotonicMs();
    portENTER_CRITICAL(&exchangeLock);
    if (now >= exchange.openedAt && now - exchange.openedAt < ntpTimeoutMs) {
        exchange.sendFailed(id);
    }
    portEXIT_CRITICAL(&exchangeLock);
}

void receivePacket(void*, udp_pcb*, pbuf* packet, const ip_addr_t* source, u16_t port) {
    portENTER_CRITICAL(&exchangeLock);
    const auto receivedAt = Esp32Clock::monotonicMs();
    bool complete = false;
    if (exchange.owns(lease.owner) && !exchange.reply && source && IP_IS_V4(source)) {
        NtpPacket bytes{};
        pbuf_copy_partial(packet, bytes.data(), bytes.size(), 0);
        NtpObservation observation{};
        const auto result = request.receive(ip4_addr_get_u32(ip_2_ip4(source)), port, receivedAt,
                                            bytes, packet->tot_len, observation);
        complete = exchange.record(lease.owner, result, observation);
    }
    portEXIT_CRITICAL(&exchangeLock);
    pbuf_free(packet);
    if (complete) {
        closeSocket();
    }
}

void sendQuery(const char*, const ip_addr_t* server, void* argument) {
    const auto id = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(argument));
    portENTER_CRITICAL(&exchangeLock);
    const auto current = exchange.id;
    const auto opened = exchange.openedAt;
    portEXIT_CRITICAL(&exchangeLock);
    if (id != current) {
        return;
    }
    const auto now = Esp32Clock::monotonicMs();
    if (!server || !IP_IS_V4(server) || now < opened || now - opened >= ntpTimeoutMs ||
        !armSocketCleanup(ntpTimeoutMs - (now - opened))) {
        markSendFailure(id);
        return;
    }
    socket = udp_new_ip_type(IPADDR_TYPE_V4);
    lease = {id, opened};
    if (!socket || udp_bind(socket, IP4_ADDR_ANY, 0) != ERR_OK) {
        closeSocket();
        markSendFailure(id);
        return;
    }
    // 低 32 位在本启动周期唯一，高 32 位使用射频运行时的随机值。
    request = {ip4_addr_get_u32(ip_2_ip4(server)), (std::uint64_t{esp_random()} << 32) | id,
               opened, Esp32Clock::monotonicMs()};
    const auto bytes = request.packet();
    auto* packet = pbuf_alloc(PBUF_TRANSPORT, bytes.size(), PBUF_RAM);
    udp_recv(socket, receivePacket, nullptr);
    const bool sent = request.sentAt >= opened && request.sentAt - opened < ntpTimeoutMs &&
                      packet && pbuf_take(packet, bytes.data(), bytes.size()) == ERR_OK &&
                      udp_sendto(socket, packet, server, 123) == ERR_OK;
    if (packet) {
        pbuf_free(packet);
    }
    if (!sent) {
        closeSocket();
        markSendFailure(id);
    }
}

void resolveServer(void* argument) {
    closeInactive(nullptr);
    const auto id = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(argument));
    portENTER_CRITICAL(&exchangeLock);
    const bool current = exchange.owns(id);
    portEXIT_CRITICAL(&exchangeLock);
    if (!current) {
        return;
    }
    ip_addr_t server{};
    const auto result = dns_gethostbyname_addrtype(timeServer, &server, sendQuery, argument, LWIP_DNS_ADDRTYPE_IPV4);
    if (result == ERR_OK) {
        sendQuery(timeServer, &server, argument);
    } else if (result != ERR_INPROGRESS) {
        markSendFailure(id);
    }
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
        portENTER_CRITICAL(&exchangeLock);
        exchange = {};
        portEXIT_CRITICAL(&exchangeLock);
        active_ = 0;
        postNtpCleanup([] { return tcpip_try_callback(closeInactive, nullptr) == ERR_OK; }, [] {
            ESP_LOGE("PlantHubClock", "NTP cleanup deferred to deadline");
        });
    }
}

void Esp32Clock::service(bool stationReady) {
    const auto now = monotonicMs();
    if (!stationReady || utc_.status(now).trust == UtcTrust::TimerFault) {
        utc_.observeMonotonic(now);
        if (active_) {
            stopSntp();
            utc_.recordAttemptFailure(SyncOutcome::Cancelled);
        }
        interval_ = shortInterval;
        return;
    }

    if (active_) {
        portENTER_CRITICAL(&exchangeLock);
        const auto result = exchange;
        const bool finished = result.finished(now);
        if (finished) {
            exchange.id = 0;
        }
        portEXIT_CRITICAL(&exchangeLock);
        if (!finished) {
            return;
        }
        stopSntp();
        interval_ = shortInterval;
        if (result.reply) {
            if (utc_.acceptNtp(monotonicMs(), *result.reply)) {
                interval_ = normalInterval;
            }
        } else {
            utc_.recordAttemptFailure(result.failureOutcome());
        }
        return;
    }

    if ((lastRequest_ && now - *lastRequest_ < interval_) ||
        sequence == std::numeric_limits<std::uint32_t>::max()) {
        return;
    }
    lastRequest_ = now;
    active_ = ++sequence;
    portENTER_CRITICAL(&exchangeLock);
    exchange = {active_, now, {}, false, false};
    portEXIT_CRITICAL(&exchangeLock);
    if (tcpip_try_callback(resolveServer, reinterpret_cast<void*>(static_cast<std::uintptr_t>(active_))) != ERR_OK) {
        stopSntp();
        utc_.recordAttemptFailure(SyncOutcome::Failed);
        interval_ = shortInterval;
    }
}

}  // namespace planthub::platform
