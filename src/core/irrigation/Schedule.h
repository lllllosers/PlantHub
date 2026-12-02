#pragma once

#include "core/model/Models.h"
#include <string_view>

namespace planthub::core {

inline constexpr int secondsPerDay = 86'400;
inline constexpr int minutesPerDay = 1'440;

bool validCalendarDay(LocalDay day);
std::optional<LocalDay> parseCalendarDate(std::string_view date);
std::string calendarDate(LocalDay day);
bool validScheduleRepeat(const ScheduledDose& dose);
std::optional<LocalDay> nextScheduleDay(const ScheduledDose& dose, LocalDay from);

struct PlannedSchedule {
    UtcSeconds utc;
    const ScheduledDose* dose;
};

std::optional<PlannedSchedule> nextPlannedSchedule(const IrrigationRule& rule, UtcSeconds now, std::int16_t offsetMinutes);

}  // namespace planthub::core
