#include "Schedule.h"
#include "Irrigation.h"

#include <cstdio>

namespace planthub::core {
namespace {

constexpr int monthDays(int year, int month) {
    constexpr int lengths[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    return lengths[month - 1] + (month == 2 && leap ? 1 : 0);
}

constexpr LocalDay firstDay(int year) {
    const int years = year - 1;
    return 365 * years + years / 4 - years / 100 + years / 400 - 719162;
}

int digits(std::string_view value) {
    int number = 0;
    for (const char ch : value) {
        if (ch < '0' || ch > '9') return -1;
        number = number * 10 + ch - '0';
    }
    return number;
}

}  // namespace

bool validCalendarDay(LocalDay day) {
    return day >= firstDay(1) && day < firstDay(10000);
}

std::optional<LocalDay> parseCalendarDate(std::string_view date) {
    if (date.size() != 10 || date[4] != '-' || date[7] != '-') return {};
    const int year = digits(date.substr(0, 4));
    const int month = digits(date.substr(5, 2));
    const int day = digits(date.substr(8, 2));
    if (year < 1 || month < 1 || month > 12 || day < 1 || day > monthDays(year, month)) return {};
    auto result = firstDay(year) + day - 1;
    for (int past = 1; past < month; ++past) result += monthDays(year, past);
    return result;
}

std::string calendarDate(LocalDay day) {
    if (!validCalendarDay(day)) return {};
    int year = 1, limit = 10000;
    while (limit - year > 1) {
        const auto midpoint = (year + limit) / 2;
        if (day >= firstDay(midpoint)) year = midpoint;
        else limit = midpoint;
    }
    auto remaining = static_cast<int>(day - firstDay(year));
    int month = 1;
    while (remaining >= monthDays(year, month)) {
        remaining -= monthDays(year, month);
        ++month;
    }
    char date[16];
    std::snprintf(date, sizeof(date), "%04d-%02d-%02d", year, month, remaining + 1);
    return date;
}

bool validScheduleRepeat(const ScheduledDose& dose) {
    switch (dose.repeat) {
        case ScheduleRepeat::Daily:
            return dose.startDay == 0 && dose.weekdays == 0 && dose.intervalDays == 0;
        case ScheduleRepeat::Once:
            return validCalendarDay(dose.startDay) && dose.weekdays == 0 && dose.intervalDays == 0;
        case ScheduleRepeat::Weekly:
            return dose.startDay == 0 && dose.weekdays > 0 && dose.weekdays < 128 && dose.intervalDays == 0;
        case ScheduleRepeat::Interval:
            return validCalendarDay(dose.startDay) && dose.weekdays == 0 && dose.intervalDays > 0;
    }
    return false;
}

std::optional<LocalDay> nextScheduleDay(const ScheduledDose& dose, LocalDay from) {
    if (!validCalendarDay(from)) return {};
    switch (dose.repeat) {
        case ScheduleRepeat::Daily:
            return from;
        case ScheduleRepeat::Once:
            return from <= dose.startDay ? std::optional<LocalDay>(dose.startDay) : std::nullopt;
        case ScheduleRepeat::Weekly: {
            const int weekday = ((from + 3) % 7 + 7) % 7;  // 1970-01-01 是周四
            for (int days = 0; days < 7; ++days) {
                if (dose.weekdays & (1u << ((weekday + days) % 7))) {
                    return validCalendarDay(from + days) ? std::optional(from + days) : std::nullopt;
                }
            }
            return {};
        }
        case ScheduleRepeat::Interval: {
            if (!dose.intervalDays) return {};
            if (from <= dose.startDay) return dose.startDay;
            const auto sinceStart = from - dose.startDay;
            const auto day = from + (dose.intervalDays - sinceStart % dose.intervalDays) % dose.intervalDays;
            return validCalendarDay(day) ? std::optional(day) : std::nullopt;
        }
    }
    return {};
}

std::optional<PlannedSchedule> nextPlannedSchedule(const IrrigationRule& rule, UtcSeconds now, std::int16_t offsetMinutes) {
    const auto local = localTime(now, offsetMinutes);
    if (rule.mode != AutoMode::Scheduled || !local) return {};
    std::optional<PlannedSchedule> next;
    for (const auto& dose : rule.schedule) {
        if (!dose.targetVolumeMl) continue;
        const auto day = nextScheduleDay(dose, local->day + (dose.minuteOfDay <= local->minute));
        if (!day) continue;
        const auto utc = *day * secondsPerDay + (static_cast<int>(dose.minuteOfDay) - offsetMinutes) * 60;
        if (!next || utc < next->utc) next = PlannedSchedule{utc, &dose};
    }
    return next;
}

}  // namespace planthub::core
