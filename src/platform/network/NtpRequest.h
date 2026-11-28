#pragma once

#include "platform/network/UtcClock.h"

#include <array>
#include <cstddef>

namespace planthub::platform {

constexpr core::MonotonicMs ntpTimeoutMs = 20'000;
constexpr std::size_t ntpPacketSize = 48;
using NtpPacket = std::array<std::uint8_t, ntpPacketSize>;

enum class NtpReply { Unrelated, Late, Rejected, Accepted };

struct NtpRequest {
    std::uint32_t server;
    std::uint64_t token;
    core::MonotonicMs openedAt;
    core::MonotonicMs sentAt;

    NtpPacket packet() const;
    NtpReply receive(std::uint32_t source, std::uint16_t port, core::MonotonicMs receivedAt,
                     const NtpPacket& bytes, std::size_t size, NtpObservation& observation) const;
};

// 一个请求的结果槽。旧工作只可用原请求号提交，完成的回复不会被覆盖。
struct NtpExchange {
    std::uint32_t id = 0;
    core::MonotonicMs openedAt = 0;
    std::optional<NtpObservation> reply;
    bool rejected = false;
    bool failed = false;

    bool owns(std::uint32_t requestId) const { return id && id == requestId; }
    void sendFailed(std::uint32_t requestId);
    bool record(std::uint32_t requestId, NtpReply result, NtpObservation observation);
    bool finished(core::MonotonicMs now) const;
    SyncOutcome failureOutcome() const;
};

// PCB 与截止时刻只在 lwIP 核心锁下访问。撤销请求不会丢弃 PCB 所有权。
struct NtpSocketLease {
    std::uint32_t owner = 0;
    core::MonotonicMs openedAt = 0;

    bool expired(core::MonotonicMs now) const;

    template <typename Remove>
    void releaseIf(bool close, Remove remove) {
        if (close && owner) {
            owner = 0;
            remove();
        }
    }
};

template <typename Post, typename Report>
void postNtpCleanup(Post post, Report report) {
    if (!post()) {
        report();
    }
}

}  // namespace planthub::platform
