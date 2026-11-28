#include "platform/network/NtpRequest.h"

namespace planthub::platform {
namespace {

std::uint64_t timestamp(const NtpPacket& bytes, std::size_t offset) {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < 8; ++i) {
        value = (value << 8) | bytes[offset + i];
    }
    return value;
}

std::optional<std::int64_t> utcMillis(std::uint64_t value) {
    constexpr std::uint64_t epochDelta = 2'208'988'800;
    constexpr std::uint64_t earliest = 1'704'067'200;  // 2024-01-01
    constexpr std::uint64_t end = 4'102'444'800;       // 2100-01-01
    std::uint64_t seconds = value >> 32;
    if (seconds < epochDelta + earliest) {
        seconds += std::uint64_t{1} << 32;
    }
    if (!value || seconds >= epochDelta + end) {
        return {};
    }
    const auto fractionalMs = ((value & 0xFFFFFFFFu) * 1'000) >> 32;
    return static_cast<std::int64_t>((seconds - epochDelta) * 1'000 + fractionalMs);
}

}  // namespace

NtpPacket NtpRequest::packet() const {
    NtpPacket bytes{};
    bytes[0] = 0x23;  // NTPv4 客户端
    for (std::size_t i = 0; i < 8; ++i) {
        bytes[40 + i] = static_cast<std::uint8_t>(token >> ((7 - i) * 8));
    }
    return bytes;
}

NtpReply NtpRequest::receive(std::uint32_t source, std::uint16_t port, core::MonotonicMs receivedAt,
                             const NtpPacket& bytes, std::size_t size, NtpObservation& observation) const {
    if (source != server || port != 123 || size < 32 || timestamp(bytes, 24) != token) {
        return NtpReply::Unrelated;
    }
    if (receivedAt >= openedAt && receivedAt - openedAt >= ntpTimeoutMs) {
        return NtpReply::Late;
    }
    const auto version = (bytes[0] >> 3) & 7;
    if (receivedAt < sentAt || receivedAt < openedAt ||
        size != ntpPacketSize || (bytes[0] & 7) != 4 || (version != 3 && version != 4) ||
        (bytes[0] >> 6) == 3 || bytes[1] < 1 || bytes[1] > 15) {
        return NtpReply::Rejected;
    }
    const auto receive = utcMillis(timestamp(bytes, 32));
    const auto transmit = utcMillis(timestamp(bytes, 40));
    if (!receive || !transmit || *transmit < *receive ||
        *transmit - *receive > static_cast<std::int64_t>(ntpTimeoutMs)) {
        return NtpReply::Rejected;
    }
    observation = {receivedAt, *transmit};
    return NtpReply::Accepted;
}

void NtpExchange::sendFailed(std::uint32_t requestId) {
    if (owns(requestId) && !reply) {
        failed = true;
    }
}

bool NtpExchange::record(std::uint32_t requestId, NtpReply result, NtpObservation observation) {
    if (!owns(requestId) || reply || failed) {
        return false;
    }
    if (result == NtpReply::Accepted) {
        reply = observation;
        return true;
    }
    if (result == NtpReply::Rejected) {
        rejected = true;
    }
    return false;
}

bool NtpExchange::finished(core::MonotonicMs now) const {
    return reply || failed || (now >= openedAt && now - openedAt >= ntpTimeoutMs);
}

SyncOutcome NtpExchange::failureOutcome() const {
    if (failed) {
        return SyncOutcome::Failed;
    }
    return rejected ? SyncOutcome::Rejected : SyncOutcome::TimedOut;
}

bool NtpSocketLease::expired(core::MonotonicMs now) const {
    return owner && (now < openedAt || now - openedAt >= ntpTimeoutMs);
}

}  // namespace planthub::platform
