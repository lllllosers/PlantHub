#include "platform/storage/HistoryFormat.h"

#include <charconv>
#include <cmath>
#include <cstdio>
#include <type_traits>
#include <utility>

namespace planthub::platform {
namespace {

using namespace core;

class Csv {
public:
    void field(std::string_view value) {
        if (hasField_) {
            row_ += ',';
        }
        row_.append(value);
        hasField_ = true;
    }

    template <typename T>
    bool number(T value) {
        if constexpr (std::is_floating_point_v<T>) {
            if (std::isnan(value)) {
                field("nan");
                return true;
            }
            if (std::isinf(value)) {
                field(value < 0 ? "-inf" : "inf");
                return true;
            }
        }
        char buffer[48];
        const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
        if (result.ec != std::errc{}) {
            return false;
        }
        field({buffer, static_cast<std::size_t>(result.ptr - buffer)});
        return true;
    }

    template <typename T>
    bool optional(std::optional<T> value) {
        if (!value) {
            field("");
            return true;
        }
        return number(*value);
    }

    template <typename Enum, std::size_t Size>
    bool choice(Enum value, const std::string_view (&names)[Size]) {
        const auto index = static_cast<std::size_t>(value);
        if (index >= Size) {
            return false;
        }
        field(names[index]);
        return true;
    }

    std::string finish() {
        row_ += '\n';
        return std::move(row_);
    }

private:
    std::string row_;
    bool hasField_ = false;
};

constexpr std::string_view readingStatuses[] = {
    "missing", "acquisition_failed", "invalid", "uncalibrated", "out_of_range", "stale", "valid"
};
constexpr std::string_view sources[] = {"manual", "scheduled", "smart"};
constexpr std::string_view results[] = {"unknown", "completed", "stopped", "failed"};
constexpr std::string_view stopReasons[] = {
    "none", "planned", "manual", "maximum_duration", "clock_fault", "device_fault", "interrupted"
};

constexpr bool leap(int year) {
    return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
}

constexpr int monthDays(int year, int month) {
    constexpr int lengths[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    return lengths[month - 1] + (month == 2 && leap(year) ? 1 : 0);
}

constexpr LocalDay firstDay(int year) {
    const auto years = year - 1;
    return 365 * years + years / 4 - years / 100 + years / 400 - 719162;
}

bool representableDay(LocalDay day) {
    return day >= firstDay(1) && day < firstDay(10000);
}

int digits(std::string_view value) {
    int number = 0;
    for (const auto ch : value) {
        if (ch < '0' || ch > '9') {
            return -1;
        }
        number = number * 10 + ch - '0';
    }
    return number;
}

}  // namespace

std::string_view historyHeader(HistoryKind kind) {
    if (kind == HistoryKind::Monitoring) {
        return "sampled_at_ms,sampled_at_utc_seconds,kind,soil_sensor_id,raw_adc_counts,"
               "relative_moisture_percent,status,temperature_c,humidity_percent,vpd_kpa\n";
    }
    return "execution_id,zone_id,pump_id,source,target_volume_ml,flow_ml_per_min,actual_duration_ms,"
           "estimated_volume_ml,started_at_utc_seconds,result,stop_reason\n";
}

std::optional<std::string> monitoringCsv(const SensorReading& reading) {
    Csv row;
    if (!row.number(reading.sampledAtMs) || !row.optional(reading.sampledAtUtcSeconds)) {
        return {};
    }
    if (const auto* soil = std::get_if<SoilReading>(&reading.data)) {
        row.field("soil");
        if (!row.number(soil->sensorId) || !row.optional(soil->raw) || !row.optional(soil->moisturePercent) ||
            !row.choice(soil->status, readingStatuses)) {
            return {};
        }
        row.field("");
        row.field("");
        row.field("");
    } else {
        const auto& air = std::get<AirReading>(reading.data);
        row.field("air");
        row.field("");
        row.field("");
        row.field("");
        if (!row.choice(air.status, readingStatuses) || !row.optional(air.temperatureC) ||
            !row.optional(air.humidityPercent) || !row.optional(air.vpdKPa)) {
            return {};
        }
    }
    return row.finish();
}

std::optional<std::string> irrigationCsv(const IrrigationRecord& record) {
    Csv row;
    if (!row.number(record.executionId) || !row.number(record.zoneId) || !row.number(record.pumpId) ||
        !row.choice(record.source, sources) || !row.number(record.targetVolumeMl) ||
        !row.number(record.flowMlPerMin) || !row.optional(record.actualDurationMs) ||
        !row.optional(record.estimatedVolumeMl) || !row.optional(record.startedAtUtcSeconds) ||
        !row.choice(record.result, results) || !row.choice(record.stopReason, stopReasons)) {
        return {};
    }
    return row.finish();
}

std::optional<std::string> historyFilename(std::optional<UtcSeconds> utc) {
    if (!utc) {
        return std::string(untimedFile);
    }
    const auto day = localTime(*utc, 0)->day;
    if (!representableDay(day)) {
        return {};
    }
    int year = 1, limit = 10000;
    while (limit - year > 1) {
        const auto midpoint = (year + limit) / 2;
        if (day >= firstDay(midpoint)) {
            year = midpoint;
        } else {
            limit = midpoint;
        }
    }
    auto remaining = static_cast<int>(day - firstDay(year));
    int month = 1;
    while (remaining >= monthDays(year, month)) {
        remaining -= monthDays(year, month);
        ++month;
    }
    char name[15];
    std::snprintf(name, sizeof(name), "%04d-%02d-%02d.csv", year, month, remaining + 1);
    return name;
}

std::optional<LocalDay> historyFileDay(std::string_view filename) {
    if (filename.size() != 14 || filename[4] != '-' || filename[7] != '-' || filename.substr(10) != ".csv") {
        return {};
    }
    const auto year = digits(filename.substr(0, 4));
    const auto month = digits(filename.substr(5, 2));
    const auto day = digits(filename.substr(8, 2));
    if (year < 1 || month < 1 || month > 12 || day < 1 || day > monthDays(year, month)) {
        return {};
    }
    auto result = firstDay(year) + day - 1;
    for (int past = 1; past < month; ++past) {
        result += monthDays(year, past);
    }
    return result;
}

bool historyExpired(LocalDay fileDay, LocalDay today, std::uint32_t keepDays) {
    return keepDays != 0 && fileDay < today &&
           static_cast<std::uint64_t>(today) - static_cast<std::uint64_t>(fileDay) >= keepDays;
}

bool historyCleanupAllowed(std::optional<LocalDay> today, std::optional<LocalDay> newest) {
    return today && (!newest || *newest <= *today);
}

bool historyAppendFits(std::size_t capacity, std::size_t used, std::size_t bytes) {
    constexpr std::size_t appendHeadroom = 2 * 4096;
    const auto budget = capacity - capacity / 5;
    return used <= budget && budget - used >= appendHeadroom && bytes <= budget - used - appendHeadroom;
}

bool HistoryClock::confirmUtc(ClockSample confirmed) {
    anchor_.reset();
    const auto time = confirmed.utc ? localTime(*confirmed.utc, 0) : std::nullopt;
    if (!time || !representableDay(time->day) || (highWater_ && *confirmed.utc < *highWater_) ||
        (last_ && confirmed.monotonicMs < last_->monotonicMs)) {
        return false;
    }
    anchor_ = last_ = confirmed;
    return true;
}

std::optional<LocalDay> HistoryClock::observe(ClockSample now) {
    const auto previous = last_;
    if (!previous || now.monotonicMs >= previous->monotonicMs) {
        last_ = now;
    }
    const auto time = now.utc ? localTime(*now.utc, 0) : std::nullopt;
    if (!anchor_ || !previous || !time || !representableDay(time->day) ||
        (highWater_ && *now.utc < *highWater_) ||
        !consistentClockSamples(*previous, now) || !consistentClockSamples(*anchor_, now)) {
        anchor_.reset();
        return {};
    }
    if (now.monotonicMs - anchor_->monotonicMs < clockConfirmationMs) {
        return {};
    }
    highWater_ = now.utc;
    return time->day;
}

}  // namespace planthub::platform
