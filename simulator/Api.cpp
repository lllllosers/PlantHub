#include "Api.h"

#include <charconv>
#include <cmath>
#include <fstream>
#include <iterator>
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

template <typename T>
std::optional<T> parseNumber(std::string_view token) {
    T value{};
    if (token.empty()) {
        return {};
    }
    const auto end = token.data() + token.size();
    const auto result = std::from_chars(token.data(), end, value);
    if (result.ec != std::errc{} || result.ptr != end) {
        return {};
    }
    if constexpr (std::is_floating_point_v<T>) {
        if (!std::isfinite(value)) {
            return {};
        }
    }
    return value;
}

// 写接口只使用平面的整数和 ASCII 标识符。按端点检查完整字段集合。
struct Field {
    std::string_view text;
    bool quoted;
};
using Fields = std::map<std::string_view, Field>;

std::optional<Fields> parseBody(std::string_view body) {
    auto whitespace = [&] {
        while (!body.empty() && " \t\r\n"sv.find(body.front()) != std::string_view::npos) {
            body.remove_prefix(1);
        }
    };
    auto consume = [&](char token) {
        whitespace();
        if (body.empty() || body.front() != token) {
            return false;
        }
        body.remove_prefix(1);
        return true;
    };
    auto string = [&]() -> std::optional<std::string_view> {
        if (!consume('"')) {
            return {};
        }
        const auto end = body.find('"');
        const auto value = body.substr(0, end);
        if (end == std::string_view::npos ||
            value.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") !=
                std::string_view::npos) {
            return {};
        }
        body.remove_prefix(end + 1);
        return value;
    };

    if (!consume('{')) {
        return {};
    }
    Fields fields;
    if (!consume('}')) {
        do {
            const auto key = string();
            if (!key || !consume(':') || body.empty()) {
                return {};
            }
            whitespace();
            if (body.empty()) {
                return {};
            }
            const bool quoted = body.front() == '"';
            std::string_view token;
            if (quoted) {
                const auto value = string();
                if (!value) {
                    return {};
                }
                token = *value;
            } else {
                token = body.substr(0, body.find_first_of(" \t\r\n,}"));
                const auto digits = token.substr(!token.empty() && token.front() == '-' ? 1 : 0);
                if (digits.empty() || (digits.size() > 1 && digits.front() == '0') ||
                    digits.find_first_not_of("0123456789") != std::string_view::npos) {
                    return {};
                }
                body.remove_prefix(token.size());
            }
            if (!fields.emplace(*key, Field{token, quoted}).second) {
                return {};
            }
        } while (consume(','));
        if (!consume('}')) {
            return {};
        }
    }
    whitespace();
    return body.empty() ? std::optional{fields} : std::nullopt;
}

template <typename T>
std::optional<T> integer(const Fields& fields, std::string_view key, bool quoted = false) {
    const auto field = fields.find(key);
    if (field == fields.end() || field->second.quoted != quoted) {
        return {};
    }
    return parseNumber<T>(field->second.text);
}

std::optional<app::Acquisition> acquisition(const Fields& fields, std::string_view key) {
    const auto field = fields.find(key);
    if (field == fields.end() || !field->second.quoted) {
        return {};
    }
    if (field->second.text == "success") return app::Acquisition::Success;
    if (field->second.text == "missing") return app::Acquisition::Missing;
    if (field->second.text == "failed") return app::Acquisition::Failed;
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
    if (fields.size() != 2 || !sample || *sample < 1000 || *sample > 300000 ||
        !refresh || *refresh < 1000 || *refresh > 60000) {
        return error(422, "invalid_intervals");
    }
    config.sampleIntervalMs = *sample;
    config.dashboardRefreshMs = *refresh;
    const auto result = scheduler.replaceConfiguration(config);
    if (result.status != app::ConfigChange::Applied) {
        const auto status = result.status == app::ConfigChange::Busy ? 409 :
            result.status == app::ConfigChange::SaveFailed || result.status == app::ConfigChange::Unavailable ? 503 : 422;
        return error(status, name(result.status, changes));
    }
    return {200, settings(config)};
}

std::string monitor(const app::MonitoringSnapshot& latest) {
    const auto soil = array(latest.soil, [](const SensorReading& reading) {
        const auto& data = std::get<SoilReading>(reading.data);
        return object({{"sensorId", number(data.sensorId)}, {"status", quote(name(data.status, readings))},
                       {"relativeMoisturePercent", number(data.moisturePercent)}, {"rawAdcCounts", number(data.raw)},
                       {"sampledAtUtcSeconds", number(reading.sampledAtUtcSeconds)}});
    });
    std::string air = "null";
    if (latest.air) {
        const auto& data = std::get<AirReading>(latest.air->data);
        air = object({{"status", quote(name(data.status, readings))}, {"temperatureC", number(data.temperatureC)},
                      {"humidityPercent", number(data.humidityPercent)}, {"vpdKPa", number(data.vpdKPa)},
                      {"sampledAtUtcSeconds", number(latest.air->sampledAtUtcSeconds)}});
    }
    return object({{"soil", soil}, {"air", air}});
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

std::string zones(const SystemConfig& config) {
    return array(config.zones, [&](const IrrigationZone& zone) {
        const auto* pump = findById(config.pumps, zone.pumpId);
        return object({{"id", number(zone.id)}, {"name", quote(zone.name)}, {"pumpId", number(zone.pumpId)},
                       {"pumpChannel", pump ? number(pump->channel) : "null"},
                       {"flowMlPerMin", pump ? number(pump->flowMlPerMin) : "null"},
                       {"singleLimitMl", number(zone.rule.singleLimitMl)}, {"dailyLimitMl", number(zone.rule.dailyLimitMl)},
                       {"autoMode", quote(name(zone.rule.mode, modes))}});
    });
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
    const auto zone = integer<EntityId>(fields, "zoneId");
    const auto volume = integer<VolumeMl>(fields, "targetVolumeMl");
    if (fields.size() != 3 || !id || !*id || !zone || !*zone || !volume || !*volume) {
        return error(422, "invalid_request");
    }
    const auto decision = irrigation.requestManual(*id, {*zone, *volume});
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
        default:
            return error(422, name(decision.error, rejections));
    }
}

std::string irrigationStatus(const app::IrrigationService& service, const HostPump& pump) {
    const auto* engine = service.coreStatus();
    const auto plan = engine ? engine->activePlan() : std::nullopt;
    const auto active = plan ? object({{"executionId", quote(number(plan->executionId))},
                                      {"zoneId", number(plan->request.dose.zoneId)},
                                      {"targetVolumeMl", number(plan->request.dose.volumeMl)},
                                      {"remainingMs", number(pump.remainingMs())}}) : "null";
    return object({{"phase", engine ? quote(name(engine->phase(), phases)) : "null"}, {"active", active},
                   {"automaticPaused", boolean(service.automaticPaused())}, {"fault", quote(name(service.fault(), faults))},
                   {"stateReliable", boolean(engine && engine->stateReliable())},
                   {"pumpsVerifiedOff", boolean(pump.allPumpsVerifiedOff())},
                   {"runtimeSaveFailed", boolean(service.runtimeSaveFailed())}});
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

Response staticFile(const Request& request, const fs::path& frontend) {
    if (request.method != "GET") return error(405, "method_not_allowed");
    static const std::map<std::string_view, std::pair<const char*, const char*>> files{
        {"/", {"index.html", "text/html; charset=utf-8"}},
        {"/styles.css", {"styles.css", "text/css; charset=utf-8"}},
        {"/app.js", {"app.js", "text/javascript; charset=utf-8"}},
        {"/api.js", {"api.js", "text/javascript; charset=utf-8"}},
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

Response Api::handle(const Request& request) {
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

    if (request.method == "GET") {
        if (path == "/status" && query.empty()) {
            const auto now = clock_.now();
            const auto local = config && now.utc ? localTime(*now.utc, config->config.utcOffsetMinutes) : std::nullopt;
            const bool quotaCurrent = persisted && local && persisted->date && persisted->date->day == local->day;
            std::uint64_t used = 0;
            if (quotaCurrent) {
                for (const auto& zone : persisted->usage) used += zone.usedMl;
            }
            const bool anyAuto = config && std::any_of(config->config.zones.begin(), config->config.zones.end(),
                [](const auto& zone) { return zone.rule.mode != AutoMode::Off; });
            return {200, object({{"mode", quote("simulation")}, {"bootStatus", quote(name(irrigation.bootStatus(), boots))},
                                 {"simulatorPid", number(GetCurrentProcessId())},
                                 {"utcSeconds", number(now.utc)}, {"todayUsedMl", quotaCurrent ? number(used) : "null"},
                                 {"automaticConfigured", boolean(anyAuto)},
                                 {"dashboardRefreshMs", config ? number(config->config.dashboardRefreshMs) : number(5000)}})};
        }
        if (path == "/monitoring/latest" && query.empty()) return {200, monitor(scheduler_.monitoring().latest())};
        if ((path == "/plants" || path == "/zones" || path == "/settings") && query.empty()) {
            if (!config) return error(503, "configuration_unavailable");
            if (path == "/plants") return {200, plants(config->config)};
            if (path == "/zones") return {200, zones(config->config)};
            return {200, settings(config->config)};
        }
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
            if (!query.empty()) {
                if (query.substr(0, 18) != "beforeExecutionId=" ||
                    !(before = parseNumber<ExecutionId>(query.substr(18))) || !*before) {
                    return error(422, "invalid_cursor");
                }
            }
            try {
                auto rows = storage_.history.irrigationRows(before, 51);
                std::string next = "null";
                if (rows.size() > 50) {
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
         path == "/irrigation/unlock" || path == "/simulation/shutdown");
    const bool put = request.method == "PUT" && (path == "/settings" || path == "/simulation/sensors");
    if ((!post && !put) || !query.empty()) return error(404, "not_found");
    const auto fields = parseBody(request.body);
    if (!fields) return error(400, "invalid_json");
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
}

}  // namespace planthub::simulator
