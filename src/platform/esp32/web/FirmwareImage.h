#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string_view>

namespace planthub::platform {

struct FirmwareDescriptor {
    char product[16] = "PlantHub.RevB";
    char version[24] = "0.2.0-dev.3";
};

struct FirmwareIdentity {
    std::array<char, sizeof(FirmwareDescriptor::version)> version{};
    std::array<std::uint8_t, 32> elfSha{};
};

inline constexpr std::size_t firmwareAppDescriptorOffset = 32;
inline constexpr std::size_t firmwareElfShaOffset = firmwareAppDescriptorOffset + 144;
inline constexpr std::size_t firmwareProductOffset = firmwareAppDescriptorOffset + 256;
inline constexpr std::size_t firmwarePrefixSize = firmwareProductOffset + sizeof(FirmwareDescriptor);

inline std::optional<FirmwareIdentity> firmwareIdentity(std::string_view bytes, std::size_t length) {
    if (bytes.size() < firmwarePrefixSize || length <= firmwarePrefixSize) return {};
    const auto littleEndian = [bytes](std::size_t offset, std::size_t count) {
        std::uint32_t value = 0;
        for (std::size_t i = 0; i < count; ++i) {
            value |= static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + i])) << (8 * i);
        }
        return value;
    };
    const auto segments = littleEndian(1, 1);
    const auto firstSegmentBytes = littleEndian(28, 4);
    if (littleEndian(0, 1) != 0xe9 || segments == 0 || segments > 16 ||
        littleEndian(12, 2) != 9 || littleEndian(23, 1) != 1 ||
        littleEndian(firmwareAppDescriptorOffset, 4) != 0xabcd5432 ||
        firstSegmentBytes < firmwarePrefixSize - firmwareAppDescriptorOffset ||
        firstSegmentBytes > length - firmwareAppDescriptorOffset) return {};

    FirmwareDescriptor descriptor;
    if (std::memcmp(bytes.data() + firmwareProductOffset, descriptor.product, sizeof(descriptor.product)) != 0) {
        return {};
    }
    FirmwareIdentity identity;
    std::memcpy(identity.version.data(), bytes.data() + firmwareProductOffset + sizeof(descriptor.product),
                identity.version.size());
    const auto end = std::find(identity.version.begin(), identity.version.end(), '\0');
    if (end == identity.version.begin() || end == identity.version.end() ||
        !std::all_of(identity.version.begin(), end, [](char ch) {
            return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z') ||
                   (ch >= 'A' && ch <= 'Z') || ch == '.' || ch == '-' || ch == '+';
        })) return {};
    std::memcpy(identity.elfSha.data(), bytes.data() + firmwareElfShaOffset, identity.elfSha.size());
    if (std::all_of(identity.elfSha.begin(), identity.elfSha.end(), [](auto byte) { return byte == 0; })) return {};
    return identity;
}

enum class FirmwareResult { Ok, Length, Image, Write, Select };

// 仅缓存识别镜像所需的前缀。完成接收并由 SDK 校验后才允许选择启动槽。
class FirmwareStream {
public:
    explicit FirmwareStream(std::size_t length) : length_(length) {}

    std::size_t remaining() const { return length_ - received_; }
    const FirmwareIdentity& identity() const { return *identity_; }

    template <typename Flash>
    FirmwareResult append(std::string_view bytes, Flash& flash) {
        if (bytes.size() > remaining()) return FirmwareResult::Length;
        const auto count = bytes.size();
        if (!identity_) {
            const auto prefixBytes = std::min(bytes.size(), prefix_.size() - received_);
            std::copy_n(bytes.begin(), prefixBytes, prefix_.begin() + received_);
            if (received_ + prefixBytes != prefix_.size()) {
                received_ += prefixBytes;
                return FirmwareResult::Ok;
            }
            const std::string_view prefix(prefix_.data(), prefix_.size());
            identity_ = firmwareIdentity(prefix, length_);
            if (!identity_) return FirmwareResult::Image;
            if (!flash.begin() || !flash.write(prefix)) return FirmwareResult::Write;
            bytes.remove_prefix(prefixBytes);
        }
        if (!bytes.empty() && !flash.write(bytes)) return FirmwareResult::Write;
        received_ += count;
        return FirmwareResult::Ok;
    }

    template <typename Flash>
    FirmwareResult finish(Flash& flash) const {
        if (remaining() != 0 || !identity_) return FirmwareResult::Length;
        if (!flash.verify(length_)) return FirmwareResult::Image;
        return flash.select() ? FirmwareResult::Ok : FirmwareResult::Select;
    }

private:
    std::size_t length_;
    std::size_t received_ = 0;
    std::array<char, firmwarePrefixSize> prefix_;
    std::optional<FirmwareIdentity> identity_;
};

}  // namespace planthub::platform
