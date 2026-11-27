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
bool historyCleanupAllowed(std::optional<core::LocalDay> today, std::optional<core::LocalDay> newest);
bool historyAppendFits(std::size_t capacity, std::size_t used, std::size_t bytes);

class HistoryClock {
public:
    // 只接受时间来源独立核实绝对 UTC 的当次样本。普通观察无法恢复删除权限。
    bool confirmUtc(core::ClockSample confirmed);
    std::optional<core::LocalDay> observe(core::ClockSample now);

private:
    std::optional<core::ClockSample> last_;
    std::optional<core::ClockSample> anchor_;
    std::optional<core::UtcSeconds> highWater_;
};

}  // namespace planthub::platform
