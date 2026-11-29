#include "Api.h"
#include "JsonInput.h"

#include <charconv>
#include <cmath>
#include <fstream>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <type_traits>

namespace planthub::simulator {
namespace {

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

std::string object(std::initializer_list<std::pair<std::string_view, std::string>> fields) {
    std::string result = "{";
    for (const auto& [key, value] : fields) {
        if (result.size() > 1) {
            result += ',';
        }
        result += quote(key) + ':' + value;
    }
    return result + '}';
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
constexpr std::string_view boots[] = {
    "waiting_for_pumps", "initializing", "ready", "storage_unavailable", "accounting_binding_conflict"
};
constexpr std::string_view loads[] = {"loaded", "first_use", "missing", "corrupt", "incompatible", "read_failed"};
constexpr std::string_view rejections[] = {
    "none", "invalid_config", "not_ready", "invalid_request", "mode_mismatch", "invalid_time", "crosses_midnight",
    "critical_state", "save_failed", "fault_locked", "auto_paused", "busy", "stale_trigger", "cooling",
    "single_limit", "daily_limit", "duration", "clock_range", "binding_changed", "capacity", "duplicate",
    "request_conflict", "outside_auto_window"
};
constexpr std::string_view changes[] = {
    "applied", "configuration_unavailable", "busy", "invalid_config", "identity", "accounting_binding", "save_failed"
};

Response error(int status, std::string_view code) {
    return {status, object({{"error", object({{"code", quote(code)}})}})};
}

std::optional<app::Acquisition> acquisition(const Fields& fields, std::string_view key) {
    const auto field = fields.find(key);
    if (field == fields.end() || field->second.kind != Field::Kind::String) {
        return {};
    }
    if (field->second.text == "success") return app::Acquisition::Success;
    if (field->second.text == "missing") return app::Acquisition::Missing;
    if (field->second.text == "failed") return app::Acquisition::Failed;
    if (field->second.text == "invalid") return app::Acquisition::Invalid;
    return {};
}

std::string acquisition(app::Acquisition status) {
    constexpr std::string_view names[]{"success", "missing", "failed", "invalid"};
    return quote(name(status, names));
}

std::string sensorInputs(const SensorInputs& input) {
    return object({{"soil1Percent", number(input.soilPercent[0])}, {"soil2Percent", number(input.soilPercent[1])},
                   {"soil1Status", acquisition(input.soilStatus[0])}, {"soil2Status", acquisition(input.soilStatus[1])},
                   {"temperatureTenths", number(input.temperatureTenths)}, {"humidityTenths", number(input.humidityTenths)},
                   {"airStatus", acquisition(input.airStatus)}});
}

Response setSensorInputs(HostSensors& sensors, const Fields& fields) {
    const auto soil1 = integer<int>(fields, "soil1Percent");
    const auto soil2 = integer<int>(fields, "soil2Percent");
    const auto temp = integer<int>(fields, "temperatureTenths");
    const auto humidity = integer<int>(fields, "humidityTenths");
    const auto soil1Status = acquisition(fields, "soil1Status");
    const auto soil2Status = acquisition(fields, "soil2Status");
    const auto airStatus = acquisition(fields, "airStatus");
    if (fields.size() != 7 || !soil1 || *soil1 < 0 || *soil1 > 100 || !soil2 || *soil2 < 0 || *soil2 > 100 ||
        !temp || *temp < -400 || *temp > 600 || !humidity || *humidity < 0 || *humidity > 1000 ||
        !soil1Status || !soil2Status || !airStatus) {
        return error(422, "invalid_sensor_inputs");
    }
    sensors.inputs = {{*soil1, *soil2}, {*soil1Status, *soil2Status}, *temp, *humidity, *airStatus};
    return {200, sensorInputs(sensors.inputs)};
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

std::string entityName(const Fields& fields) {
    const auto& item = required(fields, "name");
    const auto& text = item.text;
    if (item.kind != Kind::String || text.empty() || text.size() > 255 ||
        std::any_of(text.begin(), text.end(), [](unsigned char ch) { return ch < 32; }) ||
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0) == 0) {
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
        rule.schedule.push_back({numeric<std::uint16_t>(entry["minuteOfDay"]),
                                 nullable<VolumeMl>(required(entry.fields, "targetVolumeMl"))});
    }
    return rule;
}

std::string renderRule(const IrrigationRule& rule) {
    return object({
        {"autoMode", quote(name(rule.mode, modes))}, {"singleLimitMl", number(rule.singleLimitMl)},
        {"dailyLimitMl", number(rule.dailyLimitMl)}, {"lowMoisturePercent", number(rule.lowMoisturePercent)},
        {"consecutiveLowReadings", number(rule.consecutiveLowReadings)}, {"smartDoseMl", number(rule.smartDoseMl)},
        {"cooldownMs", number(rule.cooldownMs)}, {"schedule", array(rule.schedule, [](const auto& item) {
            return object({{"minuteOfDay", number(item.minuteOfDay)}, {"targetVolumeMl", number(item.targetVolumeMl)}});
        })}
    });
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
        "invalid_consecutive_count", "invalid_cooldown"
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

std::string renderZone(const SystemConfig& config, const IrrigationZone& zone,
                       const Irrigation* engine, const CriticalState* today) {
    const auto* pump = findById(config.pumps, zone.pumpId);
    const auto plan = engine ? engine->activePlan() : std::nullopt;
    const auto pending = plan && plan->request.dose.zoneId == zone.id ? plan->request.dose.volumeMl : 0;
    std::optional<VolumeMl> used;
    if (today) {
        const auto entry = std::find_if(today->usage.begin(), today->usage.end(),
                                        [&](const auto& item) { return item.zoneId == zone.id; });
        used = entry == today->usage.end() ? 0 : entry->usedMl;
    }
    return object({{"id", number(zone.id)}, {"name", quote(zone.name)}, {"pumpId", number(zone.pumpId)},
                       {"pumpChannel", pump ? number(pump->channel) : "null"},
                       {"flowMlPerMin", pump ? number(pump->flowMlPerMin) : "null"},
                       {"singleLimitMl", number(zone.rule.singleLimitMl)}, {"dailyLimitMl", number(zone.rule.dailyLimitMl)},
                       {"autoMode", quote(name(zone.rule.mode, modes))}, {"rule", renderRule(zone.rule)},
                       {"representativeSensorId", number(zone.representativeSensorId)},
                       {"usedMl", number(used)}, {"reservedMl", engine ? number(pending) : "null"},
                       {"remainingMl", engine && zone.rule.dailyLimitMl ? number(engine->remaining(zone.id, *zone.rule.dailyLimitMl)) : "null"}});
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

Response requestManual(app::IrrigationService& irrigation, const Fields& fields, const CriticalState* persisted) {
    const auto id = integer<RequestId>(fields, "requestId", true);
    if (fields.size() != 3 || !id || !*id) return error(422, "invalid_request");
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
        if (!zone || !*zone || !volume || !*volume) return error(422, "invalid_request");
        decision = irrigation.requestManual(*id, {*zone, *volume});
    }
    if (decision) {
        return {202, receipt(*id, RequestStage::Accepted, IrrigationResult::Unknown, persisted)};
    }
    if (decision.error == Rejection::Duplicate) {
        return {200, receipt(*id, *decision.previousStage,
                             decision.previousResult.value_or(IrrigationResult::Unknown), persisted)};
    }
    switch (decision.error) {
        case Rejection::Busy:
        case Rejection::RequestConflict:
        case Rejection::FaultLocked:
            return error(409, name(decision.error, rejections));
        case Rejection::CriticalState:
        case Rejection::SaveFailed:
        case Rejection::InvalidTime:
            return error(503, name(decision.error, rejections));
        case Rejection::NotReady:
        case Rejection::Duration: {
            constexpr std::string_view readiness[]{"ready", "invalid_config", "unknown_zone", "missing_pump_calibration",
                "no_enabled_plants", "missing_pump_limits", "missing_dose_limits", "incomplete_schedule",
                "incomplete_smart_rule", "missing_representative_calibration", "dose_exceeds_limit",
                "invalid_dose_duration", "invalid_source"};
            constexpr std::string_view duration[]{"none", "invalid_target", "uncalibrated", "invalid_flow",
                "invalid_limits", "too_short", "too_long", "overflow"};
            return error(422, decision.error == Rejection::NotReady ? name(decision.readiness, readiness) :
                         name(decision.durationError, duration));
        }
        default:
            return error(422, name(decision.error, rejections));
    }
}

std::string irrigationStatus(const app::IrrigationService& service, const HostPump& pump) {
    constexpr std::string_view sources[]{"manual", "scheduled", "smart"};
    const auto* engine = service.coreStatus();
    const auto plan = engine ? engine->activePlan() : std::nullopt;
    const auto progress = engine ? engine->groupProgress() : std::nullopt;
    std::string group = "null";
    if (progress) {
        const auto& receipts = engine->state().manualReceipts;
        const auto item = std::find_if(receipts.begin(), receipts.end(),
                                       [&](const auto& entry) { return entry.requestId == progress->first; });
        if (item != receipts.end()) {
            group = object({{"requestId", quote(number(item->requestId))}, {"groupId", number(item->groupId)},
                            {"memberIndex", number(progress->second)}, {"memberCount", number(item->doses.size())},
                            {"zoneIds", array(item->doses, [](const auto& dose) { return number(dose.zoneId); })}});
        }
    }
    const auto active = plan ? object({{"executionId", quote(number(plan->executionId))},
                                      {"zoneId", number(plan->request.dose.zoneId)},
                                      {"targetVolumeMl", number(plan->request.dose.volumeMl)},
                                      {"source", quote(name(plan->request.source, sources))},
                                      {"estimatedVolumeMl", number(pump.estimatedVolumeMl())},
                                      {"remainingMs", number(pump.remainingMs())}}) : "null";
    return object({{"phase", engine ? quote(name(engine->phase(), phases)) : "null"}, {"active", active},
                   {"automaticPaused", boolean(service.automaticPaused())}, {"fault", quote(name(service.fault(), faults))},
                   {"stateReliable", boolean(engine && engine->stateReliable())},
                   {"pumpsVerifiedOff", boolean(pump.allPumpsVerifiedOff())},
                   {"runtimeSaveFailed", boolean(service.runtimeSaveFailed())}, {"group", group}});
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


Response estimate(const SystemConfig& config, const Fields& fields) {
    std::vector<ZoneDose> doses;
    if (const auto groupId = integer<EntityId>(fields, "groupId")) {
        const auto* group = findById(config.groups, *groupId);
        const auto& amounts = list(required(fields, "orderedDosesMl"), CriticalState::maxTrackedZones);
        if (!group || group->zoneIds.size() != amounts.size()) return error(422, "invalid_request");
        for (std::size_t i = 0; i < amounts.size(); ++i) {
            doses.push_back({group->zoneIds[i], numeric<VolumeMl>(amounts[i])});
        }
    } else {
        doses.push_back({numeric<EntityId>(required(fields, "zoneId")), numeric<VolumeMl>(required(fields, "targetVolumeMl"))});
    }
    std::uint64_t volume = 0;
    MonotonicMs time = 0;
    for (const auto& dose : doses) {
        const auto* zone = findById(config.zones, dose.zoneId);
        const auto* pump = zone ? findById(config.pumps, zone->pumpId) : nullptr;
        if (!pump || !zone->rule.singleLimitMl) return error(422, "not_ready");
        if (dose.volumeMl > *zone->rule.singleLimitMl) return error(422, "single_limit");
        const auto duration = calculateTargetDuration(dose.volumeMl, *pump);
        if (!duration.durationMs) {
            return error(422, duration.error == DurationError::TooShort ? "too_short" :
                              duration.error == DurationError::TooLong ? "too_long" : "duration");
        }
        time += *duration.durationMs;
        volume += dose.volumeMl;
    }
    return {200, object({{"targetVolumeMl", number(volume)}, {"plannedDurationMs", number(time)}})};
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
                             {"rawAdcCounts", number(soil.raw)}, {"captureEligible", boolean(eligible)}})};
    }
    return {200, object({{"sampledAtMs", "null"}, {"status", quote("missing")},
                         {"rawAdcCounts", "null"}, {"captureEligible", "false"}})};
}

std::optional<Response> configRoute(std::string_view path, const Request& request, app::IrrigationScheduler& scheduler,
                                    const Irrigation* engine, const CriticalState* today) {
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
            return suffix == "/rule" ? renderRule(zone.rule) : renderZone(config, zone, engine, today);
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

Response staticFile(const Request& request, const fs::path& frontend) {
    if (request.method != "GET") return error(405, "method_not_allowed");
    static const std::map<std::string_view, std::pair<const char*, const char*>> files{
        {"/", {"index.html", "text/html; charset=utf-8"}},
        {"/styles.css", {"styles.css", "text/css; charset=utf-8"}},
        {"/app.js", {"app.js", "text/javascript; charset=utf-8"}},
        {"/api.js", {"api.js", "text/javascript; charset=utf-8"}},
        {"/management.js", {"management.js", "text/javascript; charset=utf-8"}},
        {"/plant.svg", {"plant.svg", "image/svg+xml"}}
    };
    const auto found = files.find(request.target);
    if (found == files.end()) return error(404, "not_found");
    const auto [filename, mime] = found->second;
    std::ifstream file(frontend / filename, std::ios::binary);
    if (!file) return error(503, "frontend_unavailable");
    return {200, {std::istreambuf_iterator<char>(file), {}}, mime};
}

}  // namespace

Response Api::handle(const Request& request) try {
    if (request.target.compare(0, 8, "/api/v1/") != 0) {
        return staticFile(request, frontend_);
    }
    if (shutdown_) return error(503, "shutting_down");
    auto& irrigation = scheduler_.irrigation();
    const auto* engine = irrigation.coreStatus();
    const auto* config = scheduler_.configuration().current();
    const auto* persisted = irrigation.bootStatus() == app::BootStatus::Ready ? storage_.runtime.persisted() : nullptr;
    const auto target = std::string_view(request.target).substr(7);
    const auto question = target.find('?');
    const auto path = target.substr(0, question);
    const auto query = question == std::string_view::npos ? ""sv : target.substr(question + 1);
    const auto now = clock_.now();
    const auto local = config && now.utc ? localTime(*now.utc, config->config.utcOffsetMinutes) : std::nullopt;
    const auto* today = persisted && local && persisted->date && persisted->date->day == local->day ? persisted : nullptr;
    if (query.empty()) {
        if (const auto response = configRoute(path, request, scheduler_, engine, today)) return *response;
    }

    if (request.method == "GET") {
        if (path == "/status" && query.empty()) {
            std::uint64_t used = 0;
            if (today) {
                for (const auto& zone : today->usage) used += zone.usedMl;
            }
            const bool anyAuto = config && std::any_of(config->config.zones.begin(), config->config.zones.end(),
                [](const auto& zone) { return zone.rule.mode != AutoMode::Off; });
            return {200, object({{"mode", quote("simulation")}, {"bootStatus", quote(name(irrigation.bootStatus(), boots))},
                                 {"simulatorPid", number(GetCurrentProcessId())},
                                 {"utcSeconds", number(now.utc)}, {"todayUsedMl", today ? number(used) : "null"},
                                 {"timeSource", quote("windows")}, {"clockRate", number(clock_.rate())},
                                 {"utcOffsetMinutes", config ? number(config->config.utcOffsetMinutes) : "null"},
                                 {"secondsToMidnight", local ? number(local->secondsRemaining) : "null"},
                                 {"automaticConfigured", boolean(anyAuto)},
                                 {"dashboardRefreshMs", config ? number(config->config.dashboardRefreshMs) : number(5000)}})};
        }
        if (path == "/monitoring/latest" && query.empty()) return {200, monitor(scheduler_.monitoring())};
        if (path == "/settings" && query.empty()) {
            return config ? Response{200, settings(config->config)} : error(503, "configuration_unavailable");
        }
        if (path == "/capabilities" && query.empty()) return {200, R"({"soilChannels":[1,2],"pumpChannels":[1,2]})"};
        if (path == "/irrigation/status" && query.empty()) return {200, irrigationStatus(irrigation, pump_)};
        if (path == "/irrigation/requests" && query.substr(0, 10) == "requestId=") {
            const auto id = parseNumber<RequestId>(query.substr(10));
            if (!id || !*id) return error(422, "invalid_request");
            if (engine) {
                const auto& receipts = engine->state().manualReceipts;
                const auto found = std::find_if(receipts.begin(), receipts.end(),
                    [&](const auto& item) { return item.requestId == *id; });
                if (found != receipts.end()) {
                    return {200, receipt(*id, found->stage, found->result, persisted)};
                }
            }
            return error(404, "request_not_found");
        }
        if (path == "/diagnostics" && query.empty()) {
            return {200, object({{"configurationStorage", quote(name(scheduler_.configuration().loadStatus(), loads))},
                                 {"runtimeStorage", quote(name(irrigation.runtimeLoadStatus(), loads))},
                                 {"runtimeSaveFailed", boolean(irrigation.runtimeSaveFailed())},
                                 {"irrigationHistoryWriteFailed", boolean(irrigation.historyWriteFailed())},
                                 {"monitoringHistoryWriteFailed", boolean(scheduler_.monitoring().historyWriteFailed())}})};
        }
        if (path == "/simulation/sensors" && query.empty()) return {200, sensorInputs(sensors_.inputs)};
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
                auto rows = storage_.history.irrigationRows(before, 51, latestPerZone);
                std::string next = "null";
                if (!latestPerZone && rows.size() > 50) {
                    rows.pop_back();
                    next = quote(std::string_view(rows.back()).substr(0, rows.back().find(',')));
                }
                return {200, object({{"records", array(rows, historyRow)}, {"nextBeforeExecutionId", next}})};
            } catch (const std::exception&) {
                return error(503, "history_read_failed");
            }
        }
    }

    const bool post = request.method == "POST" &&
        (path == "/irrigation/requests" || path == "/irrigation/stop" || path == "/irrigation/resume" ||
         path == "/irrigation/unlock" || path == "/simulation/shutdown" || path == "/irrigation/preview" ||
         path == "/sensors/calibration" || path == "/pumps/calibration");
    const bool put = request.method == "PUT" &&
        (path == "/settings" || path == "/simulation/sensors" || path == "/simulation/clock");
    if ((!post && !put) || !query.empty()) return error(404, "not_found");
    const auto fields = parseBody(request.body);
    if (!fields) return error(400, "invalid_json");
    if (path == "/irrigation/preview") {
        return config ? estimate(config->config, *fields) : error(503, "configuration_unavailable");
    }
    if (path == "/sensors/calibration" || path == "/pumps/calibration") return calibration(*fields, path);
    if (path == "/simulation/clock") {
        const auto rate = integer<int>(*fields, "rate");
        if (!rate || (*rate != 1 && *rate != 4 && *rate != 10) || fields->size() != 1) {
            return error(422, "invalid_clock_rate");
        }
        clock_.setRate(*rate);
        return {200, object({{"rate", number(clock_.rate())}, {"utcSeconds", number(clock_.now().utc)}})};
    }
    if (path == "/irrigation/requests") return requestManual(irrigation, *fields, persisted);
    if (path == "/simulation/sensors") return setSensorInputs(sensors_, *fields);
    if (path == "/settings") {
        return config ? updateSettings(scheduler_, config->config, *fields) : error(503, "configuration_unavailable");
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
    shutdown_ = true;
    return {202, object({{"stage", quote("shutting_down")}})};
} catch (const InvalidFields&) {
    return error(422, "invalid_fields");
}

}  // namespace planthub::simulator
