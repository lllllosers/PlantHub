#include "WebApi.h"
#include "JsonInput.h"
#include "core/irrigation/Schedule.h"

#include <array>
#include <limits>
#include <stdexcept>
#include <tuple>

namespace planthub::web {
namespace {

namespace app = application;
using namespace core;
using namespace std::literals;

std::string quote(std::string_view value) {
    std::string json = "\"";
    constexpr char hex[] = "0123456789abcdef";
    for (unsigned char ch : value) {
        if (ch == '"' || ch == '\\') {
            json += '\\';
        } else if (ch < 32) {
            json += "\\u00";
            json += hex[ch >> 4];
            json += hex[ch & 15];
            continue;
        }
        json += static_cast<char>(ch);
    }
    return json + '"';
}

template <typename T>
std::string number(T value) {
    if constexpr (std::is_floating_point_v<T>) {
        if (!std::isfinite(value)) {
            return "null";
        }
        char buffer[64];
        const auto rendered = std::to_chars(buffer, buffer + sizeof(buffer), value);
        return {buffer, rendered.ptr};
    } else {
        return std::to_string(value);
    }
}

template <typename T>
std::string number(std::optional<T> value) {
    return value ? number(*value) : "null";
}

std::string boolean(bool value) { return value ? "true" : "false"; }

void appendMember(std::string& result, std::string_view key, std::string_view value) {
    if (result.size() > 1) result += ',';
    result += quote(key);
    result += ':';
    result += value;
}

std::string object(std::initializer_list<std::pair<std::string_view, std::string>> fields) {
    std::string result = "{";
    for (const auto& [key, value] : fields) {
        appendMember(result, key, value);
    }
    result += '}';
    return result;
}

template <typename Range, typename Render>
std::string array(const Range& values, Render render) {
    std::string result = "[";
    for (const auto& item : values) {
        if (result.size() > 1) {
            result += ',';
        }
        result += render(item);
    }
    return result + ']';
}

template <typename Enum, std::size_t Size>
std::string_view name(Enum value, const std::string_view (&names)[Size]) {
    const auto index = static_cast<std::size_t>(value);
    return index < Size ? names[index] : "unknown";
}

constexpr std::string_view readings[] = {
    "missing", "acquisition_failed", "invalid", "uncalibrated", "out_of_range", "stale", "valid"
};
constexpr std::string_view phases[] = {"idle", "preparing", "awaiting_start", "running", "stopping", "settling"};
constexpr std::string_view stages[] = {"accepted", "in_progress", "ended"};
constexpr std::string_view results[] = {"unknown", "completed", "stopped", "failed"};
constexpr std::string_view faults[] = {
    "none", "unknown_delivery", "device", "excess_delivery", "accounting_overflow", "identity_exhausted"
};
constexpr std::string_view modes[] = {"off", "scheduled", "smart"};
constexpr std::string_view repeatNames[] = {"daily", "once", "weekly", "interval"};
constexpr std::string_view boots[] = {
    "waiting_for_pumps", "initializing", "ready", "storage_unavailable", "accounting_binding_conflict", "pump_unavailable"
};
constexpr std::string_view loads[] = {"loaded", "first_use", "missing", "corrupt", "incompatible", "read_failed"};
constexpr std::string_view rejections[] = {
    "none", "invalid_config", "not_ready", "invalid_request", "mode_mismatch", "invalid_time", "crosses_midnight",
    "critical_state", "save_failed", "fault_locked", "auto_paused", "busy", "stale_trigger", "cooling",
    "single_limit", "daily_limit", "duration", "clock_range", "binding_changed", "capacity", "duplicate",
    "request_conflict", "outside_auto_window", "output_disabled"
};
constexpr std::string_view changes[] = {
    "applied", "configuration_unavailable", "busy", "invalid_config", "identity", "accounting_binding", "save_failed",
    "awaiting_pause"
};

Response error(int status, std::string_view code, bool requestRejected = false) {
    if (requestRejected) {
        return {status, object({{"error", object({{"code", quote(code)}, {"requestRejected", "true"}})}})};
    }
    return {status, object({{"error", object({{"code", quote(code)}})}})};
}

using Kind = Field::Kind;
struct InvalidFields {};

const Field& required(const Fields& fields, std::string_view key) {
    const auto found = fields.find(key);
    if (found == fields.end()) throw InvalidFields{};
    return found->second;
}

template <typename T>
T numeric(const Field& field) {
    const auto parsed = field.kind == Kind::Number ? parseNumber<T>(field.text) : std::nullopt;
    if (!parsed) throw InvalidFields{};
    return *parsed;
}

template <typename T>
std::optional<T> nullable(const Field& field) {
    return field.kind == Kind::Null ? std::nullopt : std::optional{numeric<T>(field)};
}

bool flag(const Field& field) {
    if (field.kind != Kind::Boolean) throw InvalidFields{};
    return field.text == "true";
}

bool validUtf8(std::string_view text) {
    for (std::size_t i = 0; i < text.size();) {
        const auto first = static_cast<unsigned char>(text[i++]);
        if (first < 0x80) continue;
        if (first < 0xc2 || first > 0xf4) return false;
        const auto length = first < 0xe0 ? 1u : first < 0xf0 ? 2u : 3u;
        if (text.size() - i < length) return false;
        const auto second = static_cast<unsigned char>(text[i]);
        if ((first == 0xe0 && second < 0xa0) || (first == 0xed && second >= 0xa0) ||
            (first == 0xf0 && second < 0x90) || (first == 0xf4 && second >= 0x90)) return false;
        for (unsigned trailing = 0; trailing < length; ++trailing) {
            if ((static_cast<unsigned char>(text[i++]) & 0xc0) != 0x80) return false;
        }
    }
    return true;
}

std::string entityName(const Fields& fields) {
    const auto& item = required(fields, "name");
    const auto& text = item.text;
    if (item.kind != Kind::String || text.empty() || text.size() > 255 ||
        std::any_of(text.begin(), text.end(), [](unsigned char ch) { return ch < 32; }) ||
        !validUtf8(text)) {
        throw InvalidFields{};
    }
    const auto first = text.find_first_not_of(' ');
    if (first == std::string::npos) throw InvalidFields{};
    return text.substr(first, text.find_last_not_of(' ') - first + 1);
}

const std::vector<Field>& list(const Field& field, std::size_t max) {
    if (field.kind != Kind::List || field.list.size() > max) throw InvalidFields{};
    return field.list;
}

IrrigationRule readRule(const Fields& fields) {
    IrrigationRule rule;
    const auto& mode = required(fields, "autoMode");
    if (mode.kind != Kind::String) throw InvalidFields{};
    const auto value = std::find(std::begin(modes), std::end(modes), mode.text);
    if (value == std::end(modes)) throw InvalidFields{};
    rule.mode = static_cast<AutoMode>(value - std::begin(modes));
    rule.singleLimitMl = nullable<VolumeMl>(required(fields, "singleLimitMl"));
    rule.dailyLimitMl = nullable<VolumeMl>(required(fields, "dailyLimitMl"));
    rule.lowMoisturePercent = nullable<float>(required(fields, "lowMoisturePercent"));
    rule.consecutiveLowReadings = numeric<std::uint32_t>(required(fields, "consecutiveLowReadings"));
    rule.smartDoseMl = nullable<VolumeMl>(required(fields, "smartDoseMl"));
    rule.cooldownMs = nullable<DurationMs>(required(fields, "cooldownMs"));
    for (const auto& entry : list(required(fields, "schedule"), 1440)) {
        ScheduledDose dose{numeric<std::uint16_t>(entry["minuteOfDay"]),
                           nullable<VolumeMl>(required(entry.fields, "targetVolumeMl"))};
        if (const auto repeat = entry.fields.find("repeat"); repeat != entry.fields.end()) {
            if (repeat->second.kind != Kind::String) throw InvalidFields{};
            const auto mode = std::find(std::begin(repeatNames), std::end(repeatNames), repeat->second.text);
            if (mode == std::end(repeatNames)) throw InvalidFields{};
            dose.repeat = static_cast<ScheduleRepeat>(mode - std::begin(repeatNames));
        }
        if (dose.repeat == ScheduleRepeat::Once || dose.repeat == ScheduleRepeat::Interval) {
            const auto& date = required(entry.fields, "startDate");
            const auto day = date.kind == Kind::String ? parseCalendarDate(date.text) : std::nullopt;
            if (!day) throw InvalidFields{};
            dose.startDay = static_cast<std::int32_t>(*day);
        }
        if (dose.repeat == ScheduleRepeat::Weekly) dose.weekdays = numeric<std::uint8_t>(entry["weekdays"]);
        if (dose.repeat == ScheduleRepeat::Interval) dose.intervalDays = numeric<std::uint16_t>(entry["intervalDays"]);
        rule.schedule.push_back(dose);
    }
    return rule;
}

std::string renderRule(const IrrigationRule& rule) {
    std::string result = "{";
    appendMember(result, "autoMode", quote(name(rule.mode, modes)));
    appendMember(result, "singleLimitMl", number(rule.singleLimitMl));
    appendMember(result, "dailyLimitMl", number(rule.dailyLimitMl));
    appendMember(result, "lowMoisturePercent", number(rule.lowMoisturePercent));
    appendMember(result, "consecutiveLowReadings", number(rule.consecutiveLowReadings));
    appendMember(result, "smartDoseMl", number(rule.smartDoseMl));
    appendMember(result, "cooldownMs", number(rule.cooldownMs));
    appendMember(result, "schedule", array(rule.schedule, [](const auto& item) {
        return object({{"minuteOfDay", number(item.minuteOfDay)}, {"targetVolumeMl", number(item.targetVolumeMl)},
                       {"repeat", quote(name(item.repeat, repeatNames))},
                       {"startDate", item.repeat == ScheduleRepeat::Once || item.repeat == ScheduleRepeat::Interval ?
                           quote(calendarDate(item.startDay)) : "null"},
                       {"weekdays", number(item.weekdays)}, {"intervalDays", number(item.intervalDays)}});
    }));
    result += '}';
    return result;
}

Plant readPlant(EntityId id, const Fields& fields) {
    return {id, entityName(fields), flag(required(fields, "enabled")),
            nullable<EntityId>(required(fields, "soilSensorId")), nullable<EntityId>(required(fields, "zoneId"))};
}

SoilSensor readSensor(EntityId id, const Fields& fields) {
    const auto dry = nullable<AdcCount>(required(fields, "dryRaw"));
    const auto wet = nullable<AdcCount>(required(fields, "wetRaw"));
    if (dry.has_value() != wet.has_value()) throw InvalidFields{};
    return {id, entityName(fields), nullable<LogicalChannel>(required(fields, "channel")),
            dry && wet ? std::optional{SoilCalibration{*dry, *wet}} : std::nullopt};
}

PumpChannel readPump(EntityId id, const Fields& fields) {
    return {id, entityName(fields), nullable<LogicalChannel>(required(fields, "channel")),
            nullable<float>(required(fields, "flowMlPerMin")),
            nullable<DurationMs>(required(fields, "minDurationMs")), nullable<DurationMs>(required(fields, "maxDurationMs"))};
}

IrrigationZone readZone(EntityId id, const Fields& fields) {
    const auto& rule = required(fields, "rule");
    return {id, entityName(fields), numeric<EntityId>(required(fields, "pumpId")),
            nullable<EntityId>(required(fields, "representativeSensorId")), readRule(rule.fields)};
}

IrrigationGroup readGroup(EntityId id, const Fields& fields) {
    IrrigationGroup group{id, entityName(fields), {}};
    for (const auto& entry : list(required(fields, "zoneIds"), CriticalState::maxTrackedZones)) {
        group.zoneIds.push_back(numeric<EntityId>(entry));
    }
    return group;
}

std::string renderSensor(const SoilSensor& sensor) {
    return object({{"id", number(sensor.id)}, {"name", quote(sensor.name)}, {"channel", number(sensor.channel)},
                   {"dryRaw", sensor.calibration ? number(sensor.calibration->dryRaw) : "null"},
                   {"wetRaw", sensor.calibration ? number(sensor.calibration->wetRaw) : "null"}});
}

std::string renderPump(const PumpChannel& pump) {
    return object({{"id", number(pump.id)}, {"name", quote(pump.name)}, {"channel", number(pump.channel)},
                   {"flowMlPerMin", number(pump.flowMlPerMin)}, {"minDurationMs", number(pump.minDurationMs)},
                   {"maxDurationMs", number(pump.maxDurationMs)}});
}

std::string renderGroup(const IrrigationGroup& group) {
    return object({{"id", number(group.id)}, {"name", quote(group.name)},
                   {"zoneIds", array(group.zoneIds, [](auto id) { return number(id); })}});
}

Response configResponse(app::ConfigResult result, int status, std::string body) {
    if (result.status == app::ConfigChange::Applied) return {status, std::move(body)};
    constexpr std::string_view reasons[]{
        "none", "unsupported_schema", "invalid_system_interval", "invalid_retention", "invalid_utc_offset",
        "invalid_auto_window", "invalid_id", "duplicate_id", "empty_name", "unavailable_channel", "duplicate_channel",
        "invalid_soil_calibration", "invalid_pump_flow", "invalid_pump_limits", "unknown_soil_sensor", "unknown_zone",
        "unknown_pump", "sensor_already_bound", "pump_already_bound", "invalid_representative_sensor",
        "too_few_group_members", "duplicate_group_member", "invalid_auto_mode", "invalid_dose_or_limit",
        "invalid_schedule_minute", "duplicate_schedule_minute", "invalid_moisture_threshold",
        "invalid_consecutive_count", "invalid_cooldown", "invalid_schedule_repeat"
    };
    if (result.status == app::ConfigChange::Invalid) {
        return {422, object({{"error", object({{"code", quote(name(result.validation.error, reasons))},
                                              {"entityId", number(result.validation.id)}})}})};
    }
    const auto http = result.status == app::ConfigChange::Busy || result.status == app::ConfigChange::AccountingBinding
        ? 409 : result.status == app::ConfigChange::Identity ? 422 : 503;
    return error(http, name(result.status, changes));
}

template <typename Entity, typename Read>
Response updateEntity(app::IrrigationScheduler& scheduler, SystemConfig& config, std::vector<Entity>& entries,
                      EntityId watermark, const Request& request, std::optional<EntityId> id,
                      const Fields& fields, Read read) {
    EntityId saved = id.value_or(0);
    if (request.method == "POST" && !id) {
        if (watermark == std::numeric_limits<EntityId>::max()) return error(422, "identity");
        saved = watermark + 1;
        entries.push_back(read(saved, fields));
    } else if (id && (request.method == "PUT" || request.method == "DELETE")) {
        const auto found = std::find_if(entries.begin(), entries.end(),
                                        [id](const auto& entry) { return entry.id == *id; });
        if (found == entries.end()) return error(404, "not_found");
        if (request.method == "PUT") *found = read(*id, fields);
        else entries.erase(found);
    } else {
        return error(405, "method_not_allowed");
    }
    return configResponse(scheduler.replaceConfiguration(std::move(config)), request.method == "POST" ? 201 : 200,
                          object({{"id", number(saved)}}));
}

std::string settings(const SystemConfig& config) {
    const auto& window = config.autoIrrigationWindow;
    return object({{"sampleIntervalMs", number(config.sampleIntervalMs)},
                   {"dashboardRefreshMs", number(config.dashboardRefreshMs)},
                   {"historySampleIntervalMs", number(config.historySampleIntervalMs)},
                   {"utcOffsetMinutes", number(config.utcOffsetMinutes)},
                   {"autoWindowEnabled", boolean(window.enabled)}, {"autoStartMinute", number(window.startMinute)},
                   {"autoEndMinute", number(window.endMinute)}});
}

Response restoreSettings(app::IrrigationScheduler& scheduler, SystemConfig candidate, const Fields& fields) {
    const auto& target = required(fields, "target");
    if (target.kind != Field::Kind::String) return error(422, "invalid_fields");
    const auto scope = std::string_view(target.text);
    const auto zoneId = integer<EntityId>(fields, "zoneId");
    const auto expected = fields.find("expected");
    const bool applying = expected != fields.end();
    if (fields.size() != 1u + applying + (scope == "consecutiveLowReadings") ||
        (applying && expected->second.kind != Field::Kind::String)) return error(422, "invalid_fields");
    const SystemConfig defaults;
    std::vector<std::string> values;
    std::vector<std::string> entries;
    bool changed = false;
    bool requiresPause = false;
    const auto field = [&](std::string_view key, auto& actual, auto desired, bool affectsAutomatic) {
        const auto format = [](auto value) {
            if constexpr (std::is_same_v<decltype(value), bool>) return boolean(value);
            else return number(value);
        };
        const auto before = format(actual);
        const auto after = format(desired);
        values.push_back(before);
        entries.push_back(object({{"field", quote(key)}, {"current", before}, {"defaultValue", after}}));
        changed |= actual != desired;
        requiresPause |= affectsAutomatic && actual != desired;
        actual = desired;
    };
    if (scope == "monitoring" || scope == "sampleIntervalMs")
        field("sampleIntervalMs", candidate.sampleIntervalMs, defaults.sampleIntervalMs, true);
    if (scope == "monitoring" || scope == "dashboardRefreshMs")
        field("dashboardRefreshMs", candidate.dashboardRefreshMs, defaults.dashboardRefreshMs, false);
    if (scope == "monitoring" || scope == "historySampleIntervalMs")
        field("historySampleIntervalMs", candidate.historySampleIntervalMs, defaults.historySampleIntervalMs, false);
    if (scope == "time" || scope == "utcOffsetMinutes")
        field("utcOffsetMinutes", candidate.utcOffsetMinutes, defaults.utcOffsetMinutes, true);
    if (scope == "autoWindow" || scope == "autoWindowEnabled")
        field("autoWindowEnabled", candidate.autoIrrigationWindow.enabled, defaults.autoIrrigationWindow.enabled, true);
    if (scope == "autoWindow" || scope == "autoStartMinute")
        field("autoStartMinute", candidate.autoIrrigationWindow.startMinute, defaults.autoIrrigationWindow.startMinute, true);
    if (scope == "autoWindow" || scope == "autoEndMinute")
        field("autoEndMinute", candidate.autoIrrigationWindow.endMinute, defaults.autoIrrigationWindow.endMinute, true);
    if (scope == "consecutiveLowReadings") {
        if (!zoneId) return error(422, "invalid_fields");
        const auto zone = std::find_if(candidate.zones.begin(), candidate.zones.end(),
                                       [&](const auto& item) { return item.id == *zoneId; });
        if (zone == candidate.zones.end()) return error(404, "not_found");
        field("consecutiveLowReadings", zone->rule.consecutiveLowReadings, IrrigationRule{}.consecutiveLowReadings, true);
    }
    if (entries.empty() || (scope != "consecutiveLowReadings" && fields.count("zoneId"))) return error(422, "invalid_fields");
    const auto raw = [](const auto& text) { return text; };
    const auto revision = array(values, raw);
    if (!applying) {
        return {200, object({{"expected", quote(revision)}, {"changes", array(entries, raw)},
                             {"changed", boolean(changed)}, {"requiresPause", boolean(requiresPause)}})};
    }
    if (expected->second.text != revision) return error(409, "restore_changed");
    if (!changed) return {200, R"({"stage":"unchanged"})"};
    const auto result = scheduler.restoreConfiguration(std::move(candidate), requiresPause);
    if (result.status == app::ConfigChange::AwaitingPause) return {202, R"({"stage":"pausing"})"};
    return configResponse(result, 200, R"({"stage":"applied"})");
}

Response updateSettings(app::IrrigationScheduler& scheduler, SystemConfig config, const Fields& fields) {
    const auto sample = integer<DurationMs>(fields, "sampleIntervalMs");
    const auto refresh = integer<DurationMs>(fields, "dashboardRefreshMs");
    if (!sample || *sample < 1000 || *sample > 300000 ||
        !refresh || *refresh < 1000 || *refresh > 60000) {
        return error(422, "invalid_intervals");
    }
    config.sampleIntervalMs = *sample;
    config.dashboardRefreshMs = *refresh;
    if (fields.size() != 2) {
        const auto interval = numeric<DurationMs>(required(fields, "historySampleIntervalMs"));
        if (interval < 1000 || interval > 86'400'000) return error(422, "invalid_intervals");
        config.historySampleIntervalMs = interval;
        config.utcOffsetMinutes = numeric<std::int16_t>(required(fields, "utcOffsetMinutes"));
        config.autoIrrigationWindow = {flag(required(fields, "autoWindowEnabled")),
            numeric<std::uint16_t>(required(fields, "autoStartMinute")),
            numeric<std::uint16_t>(required(fields, "autoEndMinute"))};
    }
    return configResponse(scheduler.replaceConfiguration(config), 200, settings(config));
}

std::string monitor(const app::MonitoringService& monitoring) {
    const auto latest = monitoring.latest();
    const auto soil = array(latest.soil, [](const SensorReading& reading) {
        const auto& data = std::get<SoilReading>(reading.data);
        return object({{"sensorId", number(data.sensorId)}, {"status", quote(name(data.status, readings))},
                       {"relativeMoisturePercent", number(data.moisturePercent)}, {"rawAdcCounts", number(data.raw)},
                       {"sampledAtUtcSeconds", number(reading.sampledAtUtcSeconds)},
                       {"sampledAtMs", number(reading.sampledAtMs)}});
    });
    std::string air = "null";
    if (latest.air) {
        const auto& data = std::get<AirReading>(latest.air->data);
        air = object({{"status", quote(name(data.status, readings))}, {"temperatureC", number(data.temperatureC)},
                      {"humidityPercent", number(data.humidityPercent)}, {"vpdKPa", number(data.vpdKPa)},
                      {"sampledAtUtcSeconds", number(latest.air->sampledAtUtcSeconds)}});
    }
    return object({{"soil", soil}, {"air", air}, {"lastValidAirUtcSeconds", number(monitoring.lastValidAirUtc())}});
}

std::string plants(const SystemConfig& config) {
    return array(config.plants, [&](const Plant& plant) {
        const auto* sensor = plant.soilSensorId ? findById(config.soilSensors, *plant.soilSensorId) : nullptr;
        return object({{"id", number(plant.id)}, {"name", quote(plant.name)}, {"enabled", boolean(plant.enabled)},
                       {"soilSensorId", number(plant.soilSensorId)}, {"zoneId", number(plant.zoneId)},
                       {"sensorChannel", sensor ? number(sensor->channel) : "null"},
                       {"dryRaw", sensor && sensor->calibration ? number(sensor->calibration->dryRaw) : "null"},
                       {"wetRaw", sensor && sensor->calibration ? number(sensor->calibration->wetRaw) : "null"}});
    });
}

std::string_view irrigationCode(const Decision& decision) {
    constexpr std::string_view readiness[]{"ready", "invalid_config", "unknown_zone", "missing_pump_calibration",
        "no_enabled_plants", "missing_pump_limits", "missing_dose_limits", "incomplete_schedule",
        "incomplete_smart_rule", "missing_representative_calibration", "dose_exceeds_limit",
        "invalid_dose_duration", "invalid_source"};
    constexpr std::string_view duration[]{"none", "invalid_target", "uncalibrated", "invalid_flow",
        "invalid_limits", "too_short", "too_long", "overflow"};
    if (decision.error == Rejection::NotReady) return name(decision.readiness, readiness);
    if (decision.error == Rejection::Duration) return name(decision.durationError, duration);
    return name(decision.error, rejections);
}

std::string renderZone(const SystemConfig& config, const IrrigationZone& zone,
                       const Irrigation* engine, const CriticalState* today, const app::IrrigationScheduler& scheduler,
                       std::string_view view, ClockSample now) {
    const auto* pump = findById(config.pumps, zone.pumpId);
    const auto plan = engine ? engine->activePlan() : std::nullopt;
    const auto pending = plan && plan->request.dose.zoneId == zone.id ? plan->request.dose.volumeMl : 0;
    std::optional<VolumeMl> used;
    if (today) {
        const auto entry = std::find_if(today->usage.begin(), today->usage.end(),
                                        [&](const auto& item) { return item.zoneId == zone.id; });
        used = entry == today->usage.end() ? 0 : entry->usedMl;
    }
    std::vector<VolumeMl> quick;
    std::string blocked = "null";
    if (view.empty()) {
        const auto& irrigation = scheduler.irrigation();
        MonotonicMs duration = 0;
        for (const VolumeMl dose : {20u, 30u, 50u, 100u, 10u, 5u, 2u}) {
            if (irrigation.previewManual({zone.id, dose}, duration)) quick.push_back(dose);
            if (quick.size() == 4) break;
        }
        // 只用运行时长规则定位最小整数。最终仍经完整应用预校验。
        if (quick.empty()) {
            VolumeMl minimum = 1;
            VolumeMl upper = zone.rule.singleLimitMl.value_or(0);
            while (pump && minimum < upper) {
                const auto middle = minimum + (upper - minimum) / 2;
                if (calculateTargetDuration(middle, *pump).error == DurationError::TooShort) minimum = middle + 1;
                else upper = middle;
            }
            const auto decision = irrigation.previewManual({zone.id, minimum}, duration);
            if (decision) quick.push_back(minimum);
            else blocked = quote(irrigationCode(decision));
        }
        std::sort(quick.begin(), quick.end());
    }
    std::string automatic = "null";
    if (view == "automation") {
        constexpr std::string_view states[]{"off", "unavailable", "paused", "fault", "time_unknown", "outside_window",
            "incomplete", "busy", "cooling", "waiting_sample", "wet", "counting", "queued", "quota", "schedule",
            "executing", "date_protected"};
        const auto runtime = scheduler.automaticView(zone, now);
        const auto& window = config.autoIrrigationWindow;
        std::optional<std::int32_t> nextScheduleSeconds;
        if (runtime.nextMinuteOfDay && now.utc) {
            const auto local = localTime(*now.utc, config.utcOffsetMinutes);
            if (local) nextScheduleSeconds = *runtime.nextMinuteOfDay * 60 -
                (86'400 - static_cast<std::int32_t>(local->secondsRemaining));
        }
        automatic = "{";
        appendMember(automatic, "state", quote(name(runtime.state, states)));
        appendMember(automatic, "lowReadings", number(runtime.lowReadings));
        appendMember(automatic, "candidate", boolean(runtime.candidate));
        appendMember(automatic, "coolingMs", number(runtime.coolingMs));
        appendMember(automatic, "nextMinuteOfDay", number(runtime.nextMinuteOfDay));
        appendMember(automatic, "nextScheduleSeconds", number(nextScheduleSeconds));
        appendMember(automatic, "nextSampleMs", zone.rule.mode == AutoMode::Smart ?
            number(scheduler.nextSampleIn(now.monotonicMs)) : "null");
        const auto planned = now.utc ? nextPlannedSchedule(zone.rule, *now.utc, config.utcOffsetMinutes) : std::nullopt;
        appendMember(automatic, "nextPlan", planned ? object({
            {"utcSeconds", number(planned->utc)}, {"targetVolumeMl", number(planned->dose->targetVolumeMl)},
            {"minuteOfDay", number(planned->dose->minuteOfDay)},
            {"withinWindow", boolean(window.allows(planned->dose->minuteOfDay))}
        }) : "null");
        std::string onceStates = "{";
        if (zone.rule.mode == AutoMode::Scheduled) {
            const auto local = now.utc ? localTime(*now.utc, config.utcOffsetMinutes) : std::nullopt;
            const auto active = engine ? engine->displayPlan() : std::nullopt;
            for (const auto& entry : zone.rule.schedule) {
                if (entry.repeat != ScheduleRepeat::Once) continue;
                std::string_view state = "time_unknown";
                if (active && active->request.source == IrrigationSource::Scheduled &&
                    active->request.dose.zoneId == zone.id && active->request.trigger &&
                    active->request.trigger->day == entry.startDay && active->request.trigger->minute == entry.minuteOfDay) {
                    state = "active";
                } else if (engine && engine->hasQueuedSchedule(zone.id, entry.startDay, entry.minuteOfDay, now)) {
                    state = "queued";
                } else if (local) {
                    state = std::tie(local->day, local->minute) > std::tie(entry.startDay, entry.minuteOfDay)
                        ? "expired" : "scheduled";
                }
                appendMember(onceStates, number(entry.minuteOfDay), quote(state));
            }
        }
        appendMember(automatic, "onceStates", onceStates + '}');
        appendMember(automatic, "sampleIntervalMs", number(config.sampleIntervalMs));
        appendMember(automatic, "utcOffsetMinutes", number(config.utcOffsetMinutes));
        appendMember(automatic, "windowEnabled", boolean(window.enabled));
        appendMember(automatic, "startMinute", number(window.startMinute));
        appendMember(automatic, "endMinute", number(window.endMinute));
        automatic += '}';
    }
    std::string result = "{";
    appendMember(result, "id", number(zone.id));
    appendMember(result, "name", quote(zone.name));
    appendMember(result, "pumpId", number(zone.pumpId));
    appendMember(result, "pumpChannel", pump ? number(pump->channel) : "null");
    appendMember(result, "flowMlPerMin", pump ? number(pump->flowMlPerMin) : "null");
    appendMember(result, "singleLimitMl", number(zone.rule.singleLimitMl));
    appendMember(result, "dailyLimitMl", number(zone.rule.dailyLimitMl));
    appendMember(result, "autoMode", quote(name(zone.rule.mode, modes)));
    appendMember(result, "rule", renderRule(zone.rule));
    appendMember(result, "representativeSensorId", number(zone.representativeSensorId));
    appendMember(result, "quickDosesMl", array(quick, [](auto dose) { return number(dose); }));
    appendMember(result, "quickDoseBlocked", blocked);
    appendMember(result, "autoRuntime", automatic);
    appendMember(result, "usedMl", number(used));
    appendMember(result, "reservedMl", engine ? number(pending) : "null");
    appendMember(result, "remainingMl", engine && zone.rule.dailyLimitMl
        ? number(engine->remaining(zone.id, *zone.rule.dailyLimitMl)) : "null");
    result += '}';
    return result;
}

std::string receipt(RequestId id, RequestStage stage, IrrigationResult result, const CriticalState* persisted) {
    if (stage == RequestStage::Ended) {
        const bool ended = persisted && std::any_of(persisted->manualReceipts.begin(), persisted->manualReceipts.end(),
            [id](const auto& item) { return item.requestId == id && item.stage == RequestStage::Ended; });
        if (!ended) {
            stage = RequestStage::InProgress;
        }
    }
    return object({{"requestId", quote(number(id))}, {"stage", quote(name(stage, stages))},
                   {"result", stage == RequestStage::Ended ? quote(name(result, results)) : "null"}});
}

Response irrigationError(const Decision& decision, bool requestRejected = false);

std::optional<Response> receiptLookupError(const app::IrrigationService& irrigation) {
    if (irrigation.runtimeSaveFailed()) return error(503, "save_failed");
    if (!irrigation.confirmedState() || !irrigation.coreStatus()->stateReliable()) return error(503, "critical_state");
    return std::nullopt;
}

Response requestManual(const ApiContext& context, const Fields& fields, const CriticalState* persisted, bool retryOnly) {
    const auto id = integer<RequestId>(fields, "requestId", true);
    if (fields.size() != 3 || !id || !*id) return error(422, "invalid_request");
    auto& irrigation = context.scheduler.irrigation();
    const auto* engine = irrigation.coreStatus();
    const bool known = engine && std::any_of(engine->state().manualReceipts.begin(), engine->state().manualReceipts.end(),
                                            [id](const auto& item) { return item.requestId == *id; });
    if (!known) {
        if (retryOnly) {
            // 清理或恢复未可靠完成时，内存中找不到记录还不足以确认过期。
            if (auto unavailable = receiptLookupError(irrigation)) return *unavailable;
            return error(409, "request_expired");
        }
        if (!context.requestTickets || !context.requestTickets->consume(*id, context.clock.now().monotonicMs)) {
            return error(409, "request_expired");
        }
    }
    const bool firstSubmission = !known && !retryOnly;
    Decision decision;
    if (const auto groupId = integer<EntityId>(fields, "groupId")) {
        std::vector<VolumeMl> doses;
        for (const auto& item : list(required(fields, "orderedDosesMl"), CriticalState::maxTrackedZones)) {
            doses.push_back(numeric<VolumeMl>(item));
        }
        decision = irrigation.requestGroup(*id, *groupId, doses);
    } else {
        const auto zone = integer<EntityId>(fields, "zoneId");
        const auto volume = integer<VolumeMl>(fields, "targetVolumeMl");
        if (!zone || !*zone || !volume || !*volume) return error(422, "invalid_request", firstSubmission);
        decision = irrigation.requestManual(*id, {*zone, *volume});
    }
    if (decision) {
        return {202, receipt(*id, RequestStage::Accepted, IrrigationResult::Unknown, persisted)};
    }
    if (decision.error == Rejection::Duplicate) {
        return {200, receipt(*id, *decision.previousStage,
                             decision.previousResult.value_or(IrrigationResult::Unknown), persisted)};
    }
    return irrigationError(decision, firstSubmission && decision.error != Rejection::RequestConflict);
}

Response irrigationError(const Decision& decision, bool requestRejected) {
    switch (decision.error) {
        case Rejection::Busy:
        case Rejection::RequestConflict:
        case Rejection::FaultLocked:
            return error(409, name(decision.error, rejections), requestRejected);
        case Rejection::CriticalState:
        case Rejection::SaveFailed:
        case Rejection::OutputDisabled:
        case Rejection::InvalidTime:
            return error(503, name(decision.error, rejections), requestRejected);
        default:
            return error(422, irrigationCode(decision), requestRejected);
    }
}

std::string irrigationStatus(const app::IrrigationService& service, const PumpView& pump,
                             const SystemConfig* config, ClockSample now) {
    constexpr std::string_view sources[]{"manual", "scheduled", "smart"};
    const auto* engine = service.coreStatus();
    const auto plan = engine ? engine->displayPlan() : std::nullopt;
    const bool awaitingStopEvent = engine && engine->phase() == Phase::Running && pump.verifiedOff;
    const auto timing = engine && !awaitingStopEvent ? engine->executionTiming(now.monotonicMs) : ExecutionTiming{};
    const auto progress = engine ? engine->groupProgress() : std::nullopt;
    std::string group = "null";
    if (progress) {
        const auto& receipts = engine->state().manualReceipts;
        const auto item = std::find_if(receipts.begin(), receipts.end(),
                                       [&](const auto& entry) { return entry.requestId == progress->first; });
        if (item != receipts.end()) {
            const auto* configured = config ? findById(config->groups, item->groupId) : nullptr;
            group = object({{"requestId", quote(number(item->requestId))}, {"groupId", number(item->groupId)},
                            {"name", configured ? quote(configured->name) : "null"},
                            {"memberIndex", number(progress->second)}, {"memberCount", number(item->doses.size())},
                            {"completedCount", number(progress->second)},
                            {"ending", item->stage == RequestStage::Ended ?
                                quote(name(item->result, results)) : "null"},
                            {"orderedDosesMl", array(item->doses, [](const auto& dose) { return number(dose.volumeMl); })},
                            {"zoneIds", array(item->doses, [](const auto& dose) { return number(dose.zoneId); })}});
        }
    }
    const auto* zone = config && plan ? findById(config->zones, plan->request.dose.zoneId) : nullptr;
    const auto* configuredPump = config && plan ? findById(config->pumps, plan->pumpId) : nullptr;
    const auto active = plan ? object({{"executionId", quote(number(plan->executionId))},
                                      {"requestId", plan->request.requestId ? quote(number(plan->request.requestId)) : "null"},
                                      {"zoneId", number(plan->request.dose.zoneId)},
                                      {"zoneName", zone ? quote(zone->name) : "null"},
                                      {"pumpId", number(plan->pumpId)},
                                      {"pumpName", configuredPump ? quote(configuredPump->name) : "null"},
                                      {"channel", number(plan->channel)},
                                      {"targetVolumeMl", number(plan->request.dose.volumeMl)},
                                      {"source", quote(progress ? "group" : name(plan->request.source, sources))},
                                      {"plannedDurationMs", number(plan->plannedMs)},
                                      {"elapsedMs", number(timing.elapsedMs)},
                                      {"plannedProgressMs", number(timing.plannedProgressMs)},
                                      {"estimatedVolumeMl", number(timing.estimatedVolumeMl)},
                                      {"remainingMs", number(timing.remainingMs)}}) : "null";
    return object({{"phase", engine ? quote(name(engine->phase(), phases)) : "null"}, {"active", active},
                   {"automaticPaused", boolean(service.automaticPaused())}, {"fault", quote(name(service.fault(), faults))},
                   {"stateReliable", boolean(engine && engine->stateReliable())},
                   {"pumpsVerifiedOff", boolean(pump.verifiedOff)},
                   {"runtimeSaveFailed", boolean(service.runtimeSaveFailed())}, {"outputAvailable", boolean(service.outputAvailable())}, {"group", group}});
}

std::string irrigationTrace(const Irrigation* engine) {
    if (!engine) return "null";
    const auto plan = engine->displayPlan();
    const auto group = engine->groupProgress();
    const auto id = group ? group->first : plan ? plan->request.requestId : 0;
    const auto& receipts = engine->state().manualReceipts;
    const auto receipt = std::find_if(receipts.begin(), receipts.end(),
        [id](const auto& item) { return item.requestId == id; });
    return object({{"phase", quote(name(engine->phase(), phases))},
                   {"requestId", id ? quote(number(id)) : "null"},
                   {"groupId", receipt != receipts.end() && receipt->groupId ? number(receipt->groupId) : "null"},
                   {"executionId", plan ? quote(number(plan->executionId)) : "null"},
                   {"lastExecutionId", quote(number(engine->state().lastExecutionId))}});
}

template <typename T>
std::string csvNumber(std::string_view field, bool optional = false) {
    const auto value = parseNumber<T>(field);
    if (!value && !(optional && field.empty())) {
        throw std::runtime_error("Invalid numerical history field.");
    }
    return number(value);
}

std::string historyRow(std::string_view row) {
    std::array<std::string_view, 11> fields;
    for (auto& field : fields) {
        const auto comma = row.find(',');
        if ((comma == std::string_view::npos) != (&field == &fields.back())) {
            throw std::runtime_error("Unexpected irrigation history field count.");
        }
        field = row.substr(0, comma);
        if (comma != std::string_view::npos) {
            row.remove_prefix(comma + 1);
        }
    }
    return object({{"executionId", quote(fields[0])}, {"zoneId", csvNumber<EntityId>(fields[1])},
                   {"pumpId", csvNumber<EntityId>(fields[2])}, {"source", quote(fields[3])},
                   {"targetVolumeMl", csvNumber<VolumeMl>(fields[4])}, {"flowMlPerMin", csvNumber<float>(fields[5])},
                   {"actualDurationMs", csvNumber<DurationMs>(fields[6], true)},
                   {"estimatedVolumeMl", csvNumber<double>(fields[7], true)},
                   {"startedAtUtcSeconds", csvNumber<UtcSeconds>(fields[8], true)},
                   {"result", quote(fields[9])}, {"stopReason", quote(fields[10])}});
}


Response estimate(app::IrrigationService& irrigation, const Fields& fields) {
    if (fields.size() != 2) return error(422, "invalid_request");
    MonotonicMs time = 0;
    std::uint64_t volume = 0;
    Decision decision;
    if (const auto group = integer<EntityId>(fields, "groupId")) {
        std::vector<VolumeMl> doses;
        for (const auto& entry : list(required(fields, "orderedDosesMl"), CriticalState::maxTrackedZones)) {
            doses.push_back(numeric<VolumeMl>(entry));
            volume += doses.back();
        }
        decision = irrigation.previewGroup(*group, doses, time);
    } else {
        const auto id = numeric<EntityId>(required(fields, "zoneId"));
        volume = numeric<VolumeMl>(required(fields, "targetVolumeMl"));
        decision = irrigation.previewManual({id, static_cast<VolumeMl>(volume)}, time);
    }
    return decision ? Response{200, object({{"targetVolumeMl", number(volume)}, {"plannedDurationMs", number(time)}})} :
                      irrigationError(decision);
}

Response calibration(const Fields& fields, std::string_view kind) {
    if (kind == "/pumps/calibration") {
        const auto flow = calibratePumpFlow(numeric<double>(required(fields, "collectedVolumeMl")),
                                            numeric<double>(required(fields, "durationMs")));
        return flow ? Response{200, object({{"flowMlPerMin", number(flow)}})} : error(422, "invalid_pump_flow");
    }
    SoilSensor probe;
    const SoilCalibration points{numeric<AdcCount>(required(fields, "dryRaw")),
                                numeric<AdcCount>(required(fields, "wetRaw"))};
    if (!points.isValid()) return error(422, "invalid_soil_calibration");
    probe.calibration = points;
    const auto reading = calculateSoilReading(probe, numeric<AdcCount>(required(fields, "rawAdcCounts")));
    return {200, object({{"status", quote(name(reading.status, readings))},
                         {"relativeMoisturePercent", number(reading.moisturePercent)}})};
}

Response sensorSample(const app::MonitoringService& monitoring, EntityId id) {
    const auto latest = monitoring.latest();
    for (const auto& sample : latest.soil) {
        const auto& soil = std::get<SoilReading>(sample.data);
        if (soil.sensorId != id) continue;
        const bool eligible = soil.raw && (soil.status == ReadingStatus::Valid ||
            soil.status == ReadingStatus::Uncalibrated || soil.status == ReadingStatus::OutOfRange);
        return {200, object({{"sampledAtMs", number(sample.sampledAtMs)}, {"status", quote(name(soil.status, readings))},
                             {"sampledAtUtcSeconds", number(sample.sampledAtUtcSeconds)},
                             {"rawAdcCounts", number(soil.raw)}, {"captureEligible", boolean(eligible)}})};
    }
    return {200, object({{"sampledAtMs", "null"}, {"status", quote("missing")},
                         {"sampledAtUtcSeconds", "null"},
                         {"rawAdcCounts", "null"}, {"captureEligible", "false"}})};
}

std::optional<Response> configRoute(std::string_view path, const Request& request, app::IrrigationScheduler& scheduler,
                                    const Irrigation* engine, const CriticalState* today, std::string_view view, ClockSample now) {
    const auto slash = path.find('/', 1);
    const auto base = path.substr(0, slash);
    if (base != "/plants" && base != "/zones" && base != "/sensors" && base != "/pumps" && base != "/groups") return {};
    if (path == "/pumps/calibration" || path == "/sensors/calibration") return {};
    const auto rest = slash == std::string_view::npos ? ""sv : path.substr(slash + 1);
    const auto suffixStart = rest.find('/');
    const auto id = parseNumber<EntityId>(rest.substr(0, suffixStart));
    const auto suffix = suffixStart == std::string_view::npos ? ""sv : rest.substr(suffixStart);
    if ((slash != std::string_view::npos && (!id || !*id)) ||
        (!suffix.empty() && !(base == "/zones" && suffix == "/rule") &&
         !(base == "/sensors" && suffix == "/sample"))) return error(404, "not_found");
    const auto* snapshot = scheduler.configuration().current();
    if (!snapshot) return error(503, "configuration_unavailable");
    const auto& config = snapshot->config;
    const auto render = [&](const auto& entries, const auto& format) -> Response {
        if (!id) return {200, array(entries, format)};
        const auto* item = findById(entries, *id);
        return item ? Response{200, format(*item)} : error(404, "not_found");
    };
    if (request.method == "GET") {
        if (base == "/plants") {
            if (!id) return Response{200, plants(config)};
            return render(config.plants, [](const Plant& plant) {
                return object({{"id", number(plant.id)}, {"name", quote(plant.name)}, {"enabled", boolean(plant.enabled)},
                               {"soilSensorId", number(plant.soilSensorId)}, {"zoneId", number(plant.zoneId)}});
            });
        }
        if (base == "/sensors") {
            if (suffix == "/sample") return findById(config.soilSensors, *id) ?
                sensorSample(scheduler.monitoring(), *id) : error(404, "not_found");
            return render(config.soilSensors, renderSensor);
        }
        if (base == "/pumps") return render(config.pumps, renderPump);
        if (base == "/groups") return render(config.groups, renderGroup);
        return render(config.zones, [&](const auto& zone) {
            return suffix == "/rule" ? renderRule(zone.rule) : renderZone(config, zone, engine, today, scheduler, view, now);
        });
    }
    if (request.method != "POST" && request.method != "PUT" && request.method != "DELETE") {
        return error(405, "method_not_allowed");
    }
    auto fields = parseBody(request.body);
    if (!fields && request.method == "DELETE" && request.body.empty()) fields.emplace();
    if (!fields) return error(400, "invalid_json");
    auto next = config;
    const auto marks = snapshot->allocated;
    if (suffix == "/rule" && request.method == "PUT") {
        const auto zone = std::find_if(next.zones.begin(), next.zones.end(), [&](const auto& item) { return item.id == *id; });
        if (zone == next.zones.end()) return error(404, "not_found");
        zone->rule = readRule(*fields);
        const auto result = renderRule(zone->rule);
        return configResponse(scheduler.replaceConfiguration(std::move(next)), 200, result);
    }
    if (!suffix.empty()) return error(405, "method_not_allowed");
    if (base == "/plants") return updateEntity(scheduler, next, next.plants, marks.plants, request, id, *fields, readPlant);
    if (base == "/sensors") return updateEntity(scheduler, next, next.soilSensors, marks.soilSensors, request, id, *fields, readSensor);
    if (base == "/pumps") return updateEntity(scheduler, next, next.pumps, marks.pumps, request, id, *fields, readPump);
    if (base == "/groups") return updateEntity(scheduler, next, next.groups, marks.groups, request, id, *fields, readGroup);
    return updateEntity(scheduler, next, next.zones, marks.zones, request, id, *fields, readZone);
}


}  // namespace

void RequestTickets::expire(core::MonotonicMs now) {
    for (auto& ticket : tickets_) {
        if (now < lastNow_ || now < ticket.issued || now - ticket.issued >= 15'000) ticket = {};
    }
    lastNow_ = now;
}

std::optional<core::RequestId> RequestTickets::issue(core::MonotonicMs now) {
    expire(now);
    const auto slot = std::find_if(tickets_.begin(), tickets_.end(), [](const auto& ticket) { return !ticket.id; });
    if (slot == tickets_.end()) return {};
    const auto id = seed_();
    if (!id || std::any_of(tickets_.begin(), tickets_.end(), [id](const auto& ticket) { return ticket.id == id; })) return {};
    *slot = {id, now};
    return id;
}

bool RequestTickets::consume(core::RequestId id, core::MonotonicMs now) {
    expire(now);
    for (auto& ticket : tickets_) {
        if (ticket.id && ticket.id == id) {
            ticket = {};
            return true;
        }
    }
    return false;
}

Response handleApi(const Request& request, const ApiContext& context) try {
    if (request.target.compare(0, 8, "/api/v1/") != 0) return error(404, "not_found");
    auto& scheduler_ = context.scheduler;
    auto& irrigation = scheduler_.irrigation();
    const auto* engine = irrigation.coreStatus();
    const auto* config = scheduler_.configuration().current();
    const auto* persisted = irrigation.confirmedState();
    const auto target = std::string_view(request.target).substr(7);
    const auto question = target.find('?');
    const auto path = target.substr(0, question);
    const auto query = question == std::string_view::npos ? ""sv : target.substr(question + 1);
    const auto now = context.clock.now();
    const auto local = config && now.utc ? localTime(*now.utc, config->config.utcOffsetMinutes) : std::nullopt;
    const auto* today = persisted && local && persisted->date && persisted->date->day == local->day ? persisted : nullptr;
    if (query.empty() || (request.method == "GET" && path == "/zones" &&
                          (query == "view=summary" || query == "view=automation"))) {
        if (const auto response = configRoute(path, request, scheduler_, engine, today,
                                              query.empty() ? ""sv : query.substr(5), now)) return *response;
    }

    if (request.method == "GET") {
        if (path == "/status" && query.empty()) {
            std::uint64_t used = 0;
            if (today) {
                for (const auto& zone : today->usage) used += zone.usedMl;
            }
            const bool anyAuto = config && std::any_of(config->config.zones.begin(), config->config.zones.end(),
                [](const auto& zone) { return zone.rule.mode != AutoMode::Off; });
            return {200, object({{"mode", quote(context.status.mode)}, {"bootStatus", quote(name(irrigation.bootStatus(), boots))},
                                 {"monotonicMs", number(now.monotonicMs)},
                                 {"simulatorPid", number(context.status.pid)},
                                 {"networkState", quote(context.status.networkState)},
                                 {"stationIp", context.status.stationIp.empty() ? "null" : quote(context.status.stationIp)},
                                 {"networkIssue", quote(context.status.networkIssue)},
                                 {"utcSeconds", number(now.utc)}, {"todayUsedMl", today ? number(used) : "null"},
                                 {"timeSource", quote(context.status.timeSource)}, {"clockRate", number(context.status.clockRate)},
                                 {"utcOffsetMinutes", config ? number(config->config.utcOffsetMinutes) : "null"},
                                 {"secondsToMidnight", local ? number(local->secondsRemaining) : "null"},
                                 {"automaticConfigured", boolean(anyAuto)},
                                 {"dashboardRefreshMs", config ? number(config->config.dashboardRefreshMs) : number(5000)}})};
        }
        if (path == "/monitoring/latest" && query.empty()) return {200, monitor(scheduler_.monitoring())};
        if (path == "/history/monitoring") {
            constexpr std::string_view metrics[] = {"soil", "temperature", "humidity", "vpd"};
            if (query.substr(0, 6) != "hours="sv) return error(422, "invalid_history_query");
            const auto metricStart = query.find("&metric=");
            if (metricStart == std::string_view::npos) return error(422, "invalid_history_query");
            const auto hours = parseNumber<unsigned>(query.substr(6, metricStart - 6));
            auto metricName = query.substr(metricStart + 8);
            const auto sensorStart = metricName.find("&sensorId=");
            const auto sensor = sensorStart == std::string_view::npos ? std::optional<EntityId>(0) :
                parseNumber<EntityId>(metricName.substr(sensorStart + 10));
            metricName = metricName.substr(0, sensorStart);
            const auto metric = std::find(std::begin(metrics), std::end(metrics), metricName);
            if (!hours || (*hours != 24 && *hours != 168 && *hours != 336) || !sensor ||
                metric == std::end(metrics) || (metric == std::begin(metrics) ? !*sensor : sensorStart != std::string_view::npos)) {
                return error(422, "invalid_history_query");
            }
            if (!now.utc || !validCalendarDay(localTime(*now.utc, 0)->day) ||
                !validCalendarDay(localTime(*now.utc - *hours * 3600, 0)->day)) {
                return error(503, "history_time_unknown");
            }
            if (!context.monitoringHistory) return error(503, "history_read_failed");
            static const SystemConfig defaults;
            const auto& monitoring = config ? config->config : defaults;
            const auto interval = std::max(monitoring.sampleIntervalMs, monitoring.historySampleIntervalMs);
            return context.monitoringHistory({*hours, static_cast<app::HistoryMetric>(metric - std::begin(metrics)),
                                              *sensor}, *now.utc, interval);
        }
        if (path == "/settings" && query.empty()) {
            return config ? Response{200, settings(config->config)} : error(503, "configuration_unavailable");
        }
        if (path == "/settings/defaults" && query.empty()) return {200, object({
            {"settings", settings(SystemConfig{})}, {"consecutiveLowReadings", number(IrrigationRule{}.consecutiveLowReadings)}})};
        if (path == "/capabilities" && query.empty()) {
            const auto& board = context.hardware;
            const auto numbers = [](const auto& items) { return array(items, [](auto id) { return number(id); }); };
            const auto adc = board.soilAdcInputs ? object({{"voltsPerCount", number(board.soilVoltsPerCount)},
                {"minRaw", number(board.soilMinRaw)}, {"maxRaw", number(board.soilMaxRaw)},
                {"inputs", numbers(*board.soilAdcInputs)}}) : "null";
            return {200, object({{"mode", quote(context.status.mode)}, {"soilChannels", numbers(context.channels.soilChannels)},
                {"pumpChannels", numbers(context.channels.pumpChannels)}, {"soilAdc", adc},
                {"pumpGpios", board.pumpGpios ? numbers(*board.pumpGpios) : "null"}})};
        }
        if (path == "/irrigation/status" && query.empty())
            return {200, irrigationStatus(irrigation, context.pump, config ? &config->config : nullptr, now)};
        if (path == "/irrigation/requests" && query.substr(0, 10) == "requestId=") {
            const auto id = parseNumber<RequestId>(query.substr(10));
            if (!id || !*id) return error(422, "invalid_request");
            if (persisted) {
                const auto& receipts = engine->state().manualReceipts;
                const auto found = std::find_if(receipts.begin(), receipts.end(),
                    [&](const auto& item) { return item.requestId == *id; });
                if (found != receipts.end()) {
                    return {200, receipt(*id, found->stage, found->result, persisted)};
                }
            }
            if (auto unavailable = receiptLookupError(irrigation)) return *unavailable;
            return error(404, "request_not_found");
        }
        if (path == "/diagnostics" && query.empty()) {
            return {200, object({{"configurationStorage", quote(name(scheduler_.configuration().loadStatus(), loads))},
                                 {"runtimeStorage", quote(name(irrigation.runtimeLoadStatus(), loads))},
                                 {"runtimeSaveFailed", boolean(irrigation.runtimeSaveFailed())},
                                 {"irrigationHistoryWriteFailed", boolean(irrigation.historyWriteFailed())},
                                 {"monitoringHistoryWriteFailed", boolean(scheduler_.monitoring().historyWriteFailed())},
                                 {"historyMounted", context.status.historyMounted ? boolean(*context.status.historyMounted) : "null"},
                                 {"irrigationTrace", irrigationTrace(engine)}})};
        }
        if (path == "/history/irrigation") {
            std::optional<ExecutionId> before;
            const bool latestPerZone = query == "latestPerZone=1";
            if (!query.empty() && !latestPerZone) {
                if (query.substr(0, 18) != "beforeExecutionId=" ||
                    !(before = parseNumber<ExecutionId>(query.substr(18))) || !*before) {
                    return error(422, "invalid_cursor");
                }
            }
            try {
                auto page = context.history(before, 51, latestPerZone);
                if (!page) return error(503, "history_read_failed");
                auto& rows = page->rows;
                std::string next = "null";
                if (!latestPerZone && rows.size() > 50) {
                    rows.pop_back();
                    next = quote(std::string_view(rows.back()).substr(0, rows.back().find(',')));
                }
                return {200, object({{"records", array(rows, historyRow)}, {"nextBeforeExecutionId", next},
                                     {"limited", boolean(page->limited)}})};
            } catch (const std::exception&) {
                return error(503, "history_read_failed");
            }
        }
    }

    const bool post = request.method == "POST" &&
        (path == "/irrigation/requests" || path == "/irrigation/stop" || path == "/irrigation/resume" ||
         path == "/irrigation/unlock" || path == "/irrigation/preview" || path == "/irrigation/tickets" ||
         path == "/sensors/calibration" || path == "/pumps/calibration" || path == "/settings/restore");
    const bool put = request.method == "PUT" && (path == "/settings" || path == "/irrigation/requests");
    if ((!post && !put) || !query.empty()) return error(404, "not_found");
    const auto fields = parseBody(request.body);
    if (!fields) return error(400, "invalid_json");
    if (path == "/irrigation/preview") {
        return config ? estimate(irrigation, *fields) : error(503, "configuration_unavailable");
    }
    if (path == "/sensors/calibration" || path == "/pumps/calibration") return calibration(*fields, path);
    if (path == "/irrigation/requests") return requestManual(context, *fields, persisted, put);
    if (path == "/irrigation/tickets") {
        if (!fields->empty()) return error(422, "unexpected_fields");
        const auto id = context.requestTickets ? context.requestTickets->issue(context.clock.now().monotonicMs) : std::nullopt;
        return id ? Response{201, object({{"requestId", quote(number(*id))}})} : error(409, "ticket_unavailable");
    }
    if (path == "/settings") {
        return config ? updateSettings(scheduler_, config->config, *fields) : error(503, "configuration_unavailable");
    }
    if (path == "/settings/restore") {
        return config ? restoreSettings(scheduler_, config->config, *fields) : error(503, "configuration_unavailable");
    }
    if (!fields->empty()) return error(422, "unexpected_fields");

    if (path == "/irrigation/stop") {
        irrigation.stopAll();
        return {202, object({{"stage", quote("stopping")}})};
    }
    if (path == "/irrigation/resume" || path == "/irrigation/unlock") {
        const bool accepted = path == "/irrigation/resume" ? irrigation.resumeAutomatic() : irrigation.unlockFault();
        return accepted ? Response{202, object({{"stage", quote("accepted")}})} : error(409, "action_unavailable");
    }
    return error(404, "not_found");
} catch (const InvalidFields&) {
    return error(422, "invalid_fields");
}


Response renderMonitoringHistory(UtcSeconds start, UtcSeconds end, bool limited,
                                 const std::vector<app::MonitoringPoint>& points) {
    return {200, object({{"startUtc", number(start)}, {"endUtc", number(end)},
                         {"limited", boolean(limited)},
                         {"points", array(points, [](const auto& point) {
                             return "[" + number(point.utc) + "," + number(point.value) + "," + boolean(point.gap) + "]";
                         })}})};
}

}  // namespace planthub::web
