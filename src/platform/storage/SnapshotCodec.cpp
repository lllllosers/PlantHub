#include "platform/storage/SnapshotCodec.h"
#include "core/irrigation/Schedule.h"

#include <cstring>
#include <limits>
#include <type_traits>
#include <utility>

namespace planthub::platform {
namespace {

using namespace core;
using application::LoadStatus;
constexpr std::uint32_t configMagic = 0x46434850;   // PHCF
constexpr std::uint32_t runtimeMagic = 0x54524850;  // PHRT
constexpr std::uint16_t formatVersion = 1;
constexpr std::uint16_t repeatConfigVersion = 2;
constexpr std::size_t headerBytes = 12;
constexpr std::size_t checksumBytes = 4;
constexpr std::size_t overhead = headerBytes + checksumBytes;
constexpr std::size_t maxNameBytes = 255;
// 全部固定字段、满额度/冷却表及带触发据的未结算计划。
constexpr std::size_t runtimeBaseBytes = overhead + 1 + 1 + 14 + 2 + 10 * CriticalState::maxTrackedZones +
    1 + 62 + 8 + 2 + 4 * CriticalState::maxTrackedZones + 2 + 2 * CriticalState::maxTrackedChannels + 2 + 2 + 2;
static_assert(runtimeBaseBytes + CriticalState::receiptByteBudget <= maxRuntimeBytes);

template <bool Reading>
class Archive {
public:
    using Bytes = std::conditional_t<Reading, const SnapshotBytes, SnapshotBytes>;

    Archive(Bytes& bytes, std::size_t end) : bytes_(bytes), end_(end) {}

    std::size_t remaining() const { return end_ - offset_; }

    template <typename Value>
    bool number(Value& value) {
        using T = std::remove_const_t<Value>;
        if constexpr (std::is_same_v<T, float>) {
            static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559);
            std::uint32_t bits = 0;
            if constexpr (Reading) {
                if (!number(bits)) {
                    return false;
                }
                std::memcpy(&value, &bits, sizeof(bits));
                return true;
            } else {
                std::memcpy(&bits, &value, sizeof(bits));
                return number(bits);
            }
        } else {
            using Unsigned = std::make_unsigned_t<T>;
            if (remaining() < sizeof(T)) {
                return false;
            }
            if constexpr (Reading) {
                Unsigned bits = 0;
                for (std::size_t i = 0; i < sizeof(T); ++i) {
                    bits |= static_cast<Unsigned>(static_cast<std::uint64_t>(bytes_[offset_++]) << (8 * i));
                }
                if constexpr (std::is_signed_v<T>) {
                    const auto max = static_cast<Unsigned>(std::numeric_limits<T>::max());
                    value = bits <= max ? static_cast<T>(bits) :
                        static_cast<T>(-1 - static_cast<T>(std::numeric_limits<Unsigned>::max() - bits));
                } else {
                    value = bits;
                }
            } else {
                const auto bits = static_cast<Unsigned>(value);
                for (std::size_t i = 0; i < sizeof(T); ++i) {
                    bytes_.push_back(static_cast<std::uint8_t>(bits >> (8 * i)));
                }
                offset_ += sizeof(T);
            }
            return true;
        }
    }

    template <typename Value>
    bool flag(Value& value) {
        std::uint8_t encoded = 0;
        if constexpr (Reading) {
            if (!number(encoded) || encoded > 1) {
                return false;
            }
            value = encoded != 0;
            return true;
        } else {
            encoded = value ? 1 : 0;
            return number(encoded);
        }
    }

    template <typename Value, typename Enum>
    bool choice(Value& value, Enum last) {
        std::uint8_t encoded = 0;
        if constexpr (Reading) {
            if (!number(encoded) || encoded > static_cast<int>(last)) {
                return false;
            }
            value = static_cast<Enum>(encoded);
            return true;
        } else {
            const auto raw = static_cast<int>(value);
            if (raw < 0 || raw > static_cast<int>(last)) {
                return false;
            }
            encoded = static_cast<std::uint8_t>(raw);
            return number(encoded);
        }
    }

    template <typename String>
    bool name(String& name) {
        std::uint8_t length = 0;
        if constexpr (!Reading) {
            if (name.size() > maxNameBytes) {
                return false;
            }
            length = static_cast<std::uint8_t>(name.size());
        }
        if (!number(length) || length > remaining()) {
            return false;
        }
        if constexpr (Reading) {
            name.assign(bytes_.begin() + offset_, bytes_.begin() + offset_ + length);
        } else {
            bytes_.insert(bytes_.end(), name.begin(), name.end());
        }
        offset_ += length;
        return true;
    }

    template <typename Optional, typename Fields>
    bool optional(Optional& item, Fields fields) {
        bool present = item.has_value();
        if (!flag(present)) {
            return false;
        }
        if constexpr (Reading) {
            if (present) {
                item.emplace();
            }
        }
        return !present || fields(*this, *item);
    }

    template <typename Optional>
    bool optional(Optional& item) {
        return optional(item, [](auto& io, auto& value) { return io.number(value); });
    }

    template <typename Vector, typename Fields>
    bool list(Vector& items, std::size_t limit, std::size_t minItemBytes, Fields fields) {
        std::uint16_t length = 0;
        if constexpr (!Reading) {
            if (items.size() > limit || items.size() > std::numeric_limits<std::uint16_t>::max()) {
                return false;
            }
            length = static_cast<std::uint16_t>(items.size());
        }
        if (!number(length) || length > limit || length > remaining() / minItemBytes) {
            return false;
        }
        if constexpr (Reading) {
            items.resize(length);
        }
        for (auto& item : items) {
            if (!fields(*this, item)) {
                return false;
            }
        }
        return true;
    }

private:
    Bytes& bytes_;
    std::size_t end_;
    std::size_t offset_ = 0;
};

constexpr auto scalar = [](auto& io, auto& v) { return io.number(v); };

constexpr auto plant = [](auto& io, auto& v) {
    return io.number(v.id) && io.name(v.name) && io.flag(v.enabled) &&
           io.optional(v.soilSensorId) && io.optional(v.zoneId);
};

constexpr auto soilSensor = [](auto& io, auto& v) {
    return io.number(v.id) && io.name(v.name) && io.optional(v.channel) &&
           io.optional(v.calibration, [](auto& archive, auto& calibration) {
               return archive.number(calibration.dryRaw) && archive.number(calibration.wetRaw);
           });
};

constexpr auto pump = [](auto& io, auto& v) {
    return io.number(v.id) && io.name(v.name) && io.optional(v.channel) && io.optional(v.flowMlPerMin) &&
           io.optional(v.minDurationMs) && io.optional(v.maxDurationMs);
};

constexpr auto dose = [](auto& io, auto& v) {
    return io.number(v.zoneId) && io.number(v.volumeMl);
};

constexpr auto zone = [](auto& io, auto& v, bool hasRepeat) {
    auto& rule = v.rule;
    return io.number(v.id) && io.name(v.name) && io.number(v.pumpId) && io.optional(v.representativeSensorId) &&
           io.choice(rule.mode, AutoMode::Smart) && io.optional(rule.singleLimitMl) && io.optional(rule.dailyLimitMl) &&
           io.list(rule.schedule, 1440, 3, [hasRepeat](auto& archive, auto& scheduled) {
               if (!archive.number(scheduled.minuteOfDay) || !archive.optional(scheduled.targetVolumeMl)) return false;
               if (!hasRepeat) return validScheduleRepeat(scheduled);
               if (!archive.choice(scheduled.repeat, ScheduleRepeat::Interval)) return false;
               if (scheduled.repeat == ScheduleRepeat::Once || scheduled.repeat == ScheduleRepeat::Interval) {
                   if (!archive.number(scheduled.startDay)) return false;
               }
               if (scheduled.repeat == ScheduleRepeat::Weekly && !archive.number(scheduled.weekdays)) return false;
               if (scheduled.repeat == ScheduleRepeat::Interval && !archive.number(scheduled.intervalDays)) return false;
               return validScheduleRepeat(scheduled);
           }) && io.optional(rule.lowMoisturePercent) && io.number(rule.consecutiveLowReadings) &&
           io.optional(rule.smartDoseMl) && io.optional(rule.cooldownMs);
};

constexpr auto group = [](auto& io, auto& v) {
    return io.number(v.id) && io.name(v.name) && io.list(v.zoneIds, maxConfigBytes, 4, scalar);
};

constexpr auto configFields = [](auto& io, auto& snapshot, std::uint16_t version) {
    auto& v = snapshot.config;
    auto& w = snapshot.allocated;
    return io.number(v.schemaVersion) && io.number(v.sampleIntervalMs) && io.number(v.dashboardRefreshMs) &&
           io.number(v.historySampleIntervalMs) && io.number(v.monitoringRetentionDays) &&
           io.number(v.irrigationRetentionDays) && io.number(v.utcOffsetMinutes) &&
           io.flag(v.autoIrrigationWindow.enabled) && io.number(v.autoIrrigationWindow.startMinute) &&
           io.number(v.autoIrrigationWindow.endMinute) &&
           io.number(w.plants) && io.number(w.soilSensors) && io.number(w.pumps) &&
           io.number(w.zones) && io.number(w.groups) &&
           io.list(v.plants, maxConfigBytes, 8, plant) && io.list(v.soilSensors, maxConfigBytes, 7, soilSensor) &&
           io.list(v.pumps, maxConfigBytes, 9, pump) &&
           io.list(v.zones, maxConfigBytes, 22, [version](auto& archive, auto& item) {
               return zone(archive, item, version == repeatConfigVersion);
           }) &&
           io.list(v.groups, maxConfigBytes, 7, group);
};

constexpr auto quotaDate = [](auto& io, auto& v) {
    return io.number(v.day) && io.number(v.offsetMinutes) && io.optional(v.consumedThroughMinute) &&
           io.flag(v.schedulesSuspended);
};

constexpr auto usage = [](auto& io, auto& v) {
    return io.number(v.zoneId) && io.number(v.channel) && io.number(v.usedMl);
};

constexpr auto plan = [](auto& io, auto& v) {
    auto& request = v.request;
    return io.number(v.executionId) && io.number(request.requestId) &&
           io.choice(request.source, IrrigationSource::Smart) && dose(io, request.dose) &&
           io.optional(request.trigger, [](auto& archive, auto& trigger) {
               // 触发的单调时刻只用于本次启动内的时效判断。重启时待结算计划只用于保守结算。
               return archive.number(trigger.day) && archive.number(trigger.minute);
           }) && io.number(v.pumpId) && io.number(v.channel) && io.number(v.flowMlPerMin) &&
           io.number(v.plannedMs) && io.number(v.maximumMs) && io.number(v.quotaDay);
};

constexpr auto receipt = [](auto& io, auto& v) {
    return io.number(v.requestId) && io.number(v.groupId) &&
           io.list(v.doses, CriticalState::maxTrackedZones, 8, dose) &&
           io.choice(v.stage, RequestStage::Ended) && io.choice(v.result, IrrigationResult::Failed);
};

constexpr auto retention = [](auto& io, auto& v) {
    return io.number(v.requestId) && io.optional(v.reliableEndUtc);
};

constexpr auto runtimeFields = [](auto& io, auto& snapshot, std::uint16_t) {
    auto& v = snapshot.critical;
    return io.flag(snapshot.initializing) && io.optional(v.date, quotaDate) &&
           io.list(v.usage, CriticalState::maxTrackedZones, 10, usage) && io.optional(v.pending, plan) &&
           io.number(v.lastExecutionId) &&
           io.list(v.recentlyWateredZones, CriticalState::maxTrackedZones, 4, scalar) &&
           io.list(v.recentlyUsedChannels, CriticalState::maxTrackedChannels, 2, scalar) &&
           io.list(v.manualReceipts, CriticalState::maxManualReceipts, 16, receipt) &&
           io.list(snapshot.receiptRetention, CriticalState::maxManualReceipts, 9, retention) &&
           io.flag(v.autoPaused) && io.choice(v.fault, Fault::IdentityExhausted);
};

std::uint32_t checksum(const SnapshotBytes& bytes, std::size_t length) {
    std::uint32_t crc = 0xffffffff;
    for (std::size_t i = 0; i < length; ++i) {
        crc ^= bytes[i];
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

template <typename Snapshot, typename Fields>
std::optional<SnapshotBytes> encode(const Snapshot& snapshot, std::uint32_t magic, std::size_t limit, Fields fields,
                                    std::uint16_t version = formatVersion) {
    SnapshotBytes bytes;
    bytes.reserve(limit);
    Archive<false> io(bytes, limit - checksumBytes);
    const std::uint16_t reserved = 0;
    const std::uint32_t placeholder = 0;
    if (!io.number(magic) || !io.number(version) || !io.number(reserved) ||
        !io.number(placeholder) || !fields(io, snapshot, version)) {
        return {};
    }
    const auto length = static_cast<std::uint32_t>(bytes.size() - headerBytes);
    for (std::size_t i = 0; i < sizeof(length); ++i) {
        bytes[8 + i] = static_cast<std::uint8_t>(length >> (8 * i));
    }
    const auto crc = checksum(bytes, bytes.size());
    for (std::size_t i = 0; i < checksumBytes; ++i) {
        bytes.push_back(static_cast<std::uint8_t>(crc >> (8 * i)));
    }
    return bytes;
}

template <typename Snapshot, typename Fields>
application::LoadResult<Snapshot> decode(const SnapshotBytes& bytes, std::uint32_t expectedMagic,
                                        std::size_t limit, Fields fields) {
    if (bytes.size() < overhead || bytes.size() > limit) {
        return {LoadStatus::Corrupt, {}};
    }
    const auto end = bytes.size() - checksumBytes;
    const auto crc = checksum(bytes, end);
    for (std::size_t i = 0; i < checksumBytes; ++i) {
        if (bytes[end + i] != static_cast<std::uint8_t>(crc >> (8 * i))) {
            return {LoadStatus::Corrupt, {}};
        }
    }
    Archive<true> io(bytes, end);
    std::uint32_t magic = 0, length = 0;
    std::uint16_t version = 0, reserved = 0;
    if (!io.number(magic) || !io.number(version) || !io.number(reserved) || !io.number(length) ||
        magic != expectedMagic || length != io.remaining()) {
        return {LoadStatus::Corrupt, {}};
    }
    if (version != formatVersion && !(expectedMagic == configMagic && version == repeatConfigVersion)) {
        return {LoadStatus::Incompatible, {}};
    }
    Snapshot snapshot;
    if (reserved || !fields(io, snapshot, version) || io.remaining() != 0) {
        return {LoadStatus::Corrupt, {}};
    }
    return {LoadStatus::Loaded, std::move(snapshot)};
}

}  // namespace

std::optional<SnapshotBytes> encodeConfig(const application::ConfigSnapshot& snapshot) {
    // 全部为每日规则时继续写旧格式，允许在保留其余配置的前提下退回旧版。
    const bool hasRepeat = std::any_of(snapshot.config.zones.begin(), snapshot.config.zones.end(), [](const auto& zone) {
        return std::any_of(zone.rule.schedule.begin(), zone.rule.schedule.end(), [](const auto& dose) {
            return dose.repeat != ScheduleRepeat::Daily;
        });
    });
    return encode(snapshot, configMagic, maxConfigBytes, configFields, hasRepeat ? repeatConfigVersion : formatVersion);
}

std::optional<SnapshotBytes> encodeRuntime(const application::RuntimeSnapshot& snapshot) {
    if (!snapshot.critical.fitsReceipts()) return {};
    return encode(snapshot, runtimeMagic, maxRuntimeBytes, runtimeFields);
}

application::LoadResult<application::ConfigSnapshot> decodeConfig(const SnapshotBytes& bytes) {
    auto result = decode<application::ConfigSnapshot>(bytes, configMagic, maxConfigBytes, configFields);
    if (result.snapshot && result.snapshot->config.schemaVersion != core::SystemConfig::currentSchemaVersion) {
        return {LoadStatus::Incompatible, {}};
    }
    return result;
}

application::LoadResult<application::RuntimeSnapshot> decodeRuntime(const SnapshotBytes& bytes) {
    return decode<application::RuntimeSnapshot>(bytes, runtimeMagic, maxRuntimeBytes, runtimeFields);
}

}  // namespace planthub::platform
