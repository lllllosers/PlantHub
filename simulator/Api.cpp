#include "Api.h"
#include "platform/storage/MonitoringHistory.h"
#include "platform/devices/RevBSensors.h"
#include "web/JsonInput.h"

#include <array>
#include <fstream>
#include <iterator>

namespace planthub::simulator {
namespace {

using namespace web;
using namespace core;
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
    return quote(names[static_cast<unsigned>(status)]);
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



Response staticFile(const Request& request, const fs::path& frontend) {
    if (request.method != "GET") return error(405, "method_not_allowed");
    static const std::map<std::string_view, std::pair<const char*, const char*>> files{
        {"/", {"index.html", "text/html; charset=utf-8"}},
        {"/styles.css", {"styles.css", "text/css; charset=utf-8"}},
        {"/app.js", {"app.js", "text/javascript; charset=utf-8"}},
        {"/api.js", {"api.js", "text/javascript; charset=utf-8"}},
        {"/presentation.js", {"presentation.js", "text/javascript; charset=utf-8"}},
        {"/management.js", {"management.js", "text/javascript; charset=utf-8"}},
        {"/history.js", {"history.js", "text/javascript; charset=utf-8"}},
        {"/simulation.js", {"simulation.js", "text/javascript; charset=utf-8"}},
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
    if (request.target.compare(0, 8, "/api/v1/") != 0) return staticFile(request, frontend_);
    if (shutdown_) return error(503, "shutting_down");
    const auto path = std::string_view(request.target).substr(7);
    if (path == "/simulation/sensors" && request.method == "GET") return {200, sensorInputs(sensors_.inputs)};
    if (path == "/simulation/sensors" || path == "/simulation/clock" || path == "/simulation/shutdown") {
        if (request.method != (path == "/simulation/shutdown" ? "POST" : "PUT")) return error(404, "not_found");
        const auto fields = web::parseBody(request.body);
        if (!fields) return error(400, "invalid_json");
        if (path == "/simulation/sensors") return setSensorInputs(sensors_, *fields);
        if (path == "/simulation/clock") {
            const auto rate = web::integer<int>(*fields, "rate");
            if (!rate || (*rate != 1 && *rate != 4 && *rate != 10) || fields->size() != 1) {
                return error(422, "invalid_clock_rate");
            }
            clock_.setRate(*rate);
            return {200, object({{"rate", number(clock_.rate())}, {"utcSeconds", number(clock_.now().utc)}})};
        }
        if (!fields->empty()) return error(422, "unexpected_fields");
        shutdown_ = true;
        return {202, R"({"stage":"shutting_down"})"};
    }
    return web::handleApi(request, {scheduler_, clock_, scheduler_.capabilities(),
        {pump_.allPumpsVerifiedOff()},
        {"simulation", "windows", {}, {}, {}, GetCurrentProcessId(), clock_.rate(), {}},
        [this](auto before, auto limit, bool latest) -> std::optional<web::HistoryPage> {
            return web::HistoryPage{storage_.history.irrigationRows(before, limit, latest)};
        }, &requestTickets_, {platform::ads1115VoltsPerCount, platform::ads1115MinRaw, platform::ads1115MaxRaw,
                              &board::soilAdcChannels, nullptr},
        [this](auto query, auto end, auto interval) -> Response {
            platform::MonitoringHistory history(query, end, interval);
            const auto read = [&](std::string_view name, std::size_t offset, char* buffer, std::size_t length)
                -> std::optional<std::size_t> {
                const auto path = storage_.history.directory / "monitoring" / std::string(name);
                std::error_code ec;
                if (!fs::exists(path, ec)) return ec ? std::nullopt : std::optional<std::size_t>(0);
                std::ifstream file(path, std::ios::binary);
                if (!file.seekg(offset)) return {};
                file.read(buffer, length);
                return file.bad() ? std::nullopt : std::optional<std::size_t>(file.gcount());
            };
            while (!history.complete()) {
                if (!history.step(read)) return error(503, "history_read_failed");
            }
            return web::renderMonitoringHistory(history.start(), history.end(), history.limited(), history.points());
        }});
}

}  // namespace planthub::simulator
