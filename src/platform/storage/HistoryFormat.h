#pragma once

#include "application/ports/Storage.h"

#include <string_view>

namespace planthub::platform {

enum class HistoryKind { Monitoring, Irrigation };
inline constexpr std::string_view untimedFile = "untimed.csv";

std::string_view historyHeader(HistoryKind kind);
std::optional<std::string> monitoringCsv(const core::SensorReading& reading);
std::optional<std::string> irrigationCsv(const core::IrrigationRecord& record);
std::optional<std::string> historyFilename(std::optional<core::UtcSeconds> utc);
std::optional<core::LocalDay> historyFileDay(std::string_view filename);
bool historyExpired(core::LocalDay fileDay, core::LocalDay today, std::uint32_t keepDays);

class HistoryClock {
public:
    std::optional<core::LocalDay> observe(core::ClockSample now);

private:
    std::optional<core::ClockSample> last_;
    std::optional<core::ClockSample> anchor_;
    std::optional<core::UtcSeconds> highWater_;
};

}  // namespace planthub::platform
