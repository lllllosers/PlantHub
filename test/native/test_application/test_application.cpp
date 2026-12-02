#include "Simulation.h"
#include "platform/esp32/web/FirmwareImage.h"
#include "web/HttpInput.h"
#include "web/WebAccess.h"

using namespace simulation;
namespace web = planthub::web;

namespace {

void expect(Rejection expected, Decision actual) {
    TEST_ASSERT_EQUAL_INT(static_cast<int>(expected), static_cast<int>(actual.error));
}

void expect(ConfigChange expected, ConfigResult actual) {
    TEST_ASSERT_EQUAL_INT(static_cast<int>(expected), static_cast<int>(actual.status));
}

void expect(BootStatus expected, IrrigationService& service) {
    TEST_ASSERT_EQUAL_INT(static_cast<int>(expected), static_cast<int>(service.bootStatus()));
}

const SoilReading& soil(const MonitoringSnapshot& snapshot, std::size_t index = 0) {
    return std::get<SoilReading>(snapshot.soil.at(index).data);
}

void test_two_plants_from_reliable_configuration_to_monitored_manual_delivery() {
    Rig device;
    device.configure();
    const auto readings = device.app.monitoring().latest();
    TEST_ASSERT_EQUAL_UINT32(2, readings.soil.size());
    TEST_ASSERT_FLOAT_WITHIN(0.01, 20.0, *soil(readings).moisturePercent);
    TEST_ASSERT_FLOAT_WITHIN(0.01, 20.0, *soil(readings, 1).moisturePercent);
    TEST_ASSERT_FLOAT_WITHIN(0.001, 1.584, *std::get<AirReading>(readings.air->data).vpdKPa);
    TEST_ASSERT_TRUE(readings.air->sampledAtUtcSeconds.has_value());

    auto& irrigation = device.irrigation();
    expect(Rejection::None, irrigation.requestManual(11, {1, 10}));
    expect(Rejection::Duplicate, irrigation.requestManual(11, {1, 10}));
    expect(Rejection::RequestConflict, irrigation.requestManual(11, {2, 10}));
    expect(Rejection::Busy, irrigation.requestManual(12, {2, 15}));
    TEST_ASSERT_TRUE(device.pump.permits.empty());
    device.tick();
    TEST_ASSERT_TRUE(device.pump.permits.empty());
    device.tick(3);
    TEST_ASSERT_EQUAL_UINT32(1, device.pump.permits.size());
    device.finishPlanned();
    expect(Rejection::None, irrigation.requestManual(12, {2, 15}));
    device.tick(2);
    device.finishPlanned();
    TEST_ASSERT_EQUAL_UINT32(2, device.history.irrigation.size());
    TEST_ASSERT_TRUE(device.history.irrigation[0].result == IrrigationResult::Completed);
    TEST_ASSERT_EQUAL_UINT32(1'000, *device.history.irrigation[0].actualDurationMs);
    TEST_ASSERT_TRUE(device.history.irrigation[1].estimatedVolumeMl == 15.0);
    TEST_ASSERT_TRUE(irrigation.requestManual(12, {2, 15}).previousResult == IrrigationResult::Completed);
    TEST_ASSERT_EQUAL_UINT32(90, *device.engine().remaining(1, 100));
    TEST_ASSERT_EQUAL_UINT32(85, *device.engine().remaining(2, 100));
}

void test_device_web_rejects_delivery_but_allows_preparation_and_priority_stop() {
    Rig device;
    auto config = twoPlants();
    config.sampleIntervalMs = 1000;
    config.zones[0].rule.mode = AutoMode::Scheduled;
    config.zones[0].rule.schedule = {{301, 10}};
    config.zones[1].rule.mode = AutoMode::Smart;
    config.soilSensors[0].calibration.reset();
    device.pump.outputEnabled = false;
    device.configure(config);
    web::RequestTickets tickets{[next = RequestId{122}]() mutable { return ++next; }};
    const web::ApiContext context{device.app, device.clock, device.app.capabilities(),
        {true}, {"device", "unavailable", "online", "192.0.2.1", "none", {}, {}, true},
        [](auto, auto, bool) -> std::optional<web::HistoryPage> { return web::HistoryPage{}; }, &tickets};
    const auto raw = web::handleApi({"GET", "/api/v1/sensors/1/sample", ""}, context);
    TEST_ASSERT_EQUAL(200, raw.status);
    TEST_ASSERT_NOT_EQUAL(std::string::npos, raw.body.find("\"captureEligible\":true"));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, raw.body.find("\"status\":\"uncalibrated\""));
    TEST_ASSERT_TRUE(tickets.issue(device.clock.ms) == 123);
    const auto manual = web::handleApi({"POST", "/api/v1/irrigation/requests",
        R"({"requestId":"123","zoneId":1,"targetVolumeMl":10})"}, context);
    TEST_ASSERT_EQUAL(503, manual.status);
    TEST_ASSERT_NOT_EQUAL(std::string::npos, manual.body.find("output_disabled"));
    expect(Rejection::OutputDisabled, device.irrigation().requestGroup(124, 1, {10, 10}));
    for (int second = 0; second < 65; ++second) device.advance(1000, 3);
    TEST_ASSERT_TRUE(device.pump.permits.empty());
    TEST_ASSERT_TRUE(device.history.irrigation.empty());
    TEST_ASSERT_TRUE(device.engine().state().manualReceipts.empty());
    TEST_ASSERT_FALSE(device.engine().state().pending.has_value());
    TEST_ASSERT_TRUE(device.engine().state().usage.empty());
    TEST_ASSERT_EQUAL(404, web::handleApi({"GET", "/api/v1/simulation/sensors", ""}, context).status);
    TEST_ASSERT_EQUAL(404, web::handleApi({"PUT", "/api/v1/simulation/clock", "{}"}, context).status);
    const auto stopCount = device.pump.stops.size();
    TEST_ASSERT_EQUAL(202, web::handleApi({"POST", "/api/v1/irrigation/stop", "{}"}, context).status);
    TEST_ASSERT_EQUAL(stopCount + 1, device.pump.stops.size());
    device.tick(5);
    TEST_ASSERT_TRUE(device.irrigation().automaticPaused());
    TEST_ASSERT_TRUE(device.runtime.stored.snapshot->critical.autoPaused);
}

void test_device_web_refuses_pump_requests_until_initialized_and_reports_failure() {
    Rig device;
    device.pump.verified = false;
    device.pump.outputEnabled = false;
    device.irrigation().stopAll();
    web::RequestTickets tickets{[next = RequestId{122}]() mutable { return ++next; }};
    const web::ApiContext context{device.app, device.clock, device.app.capabilities(),
        {false}, {"device", "sntp", "online", "192.0.2.1", "none", {}, {}, true}, {}, &tickets};
    const web::Request start{"POST", "/api/v1/irrigation/requests",
        R"({"requestId":"123","zoneId":1,"targetVolumeMl":10})"};
    TEST_ASSERT_TRUE(tickets.issue(device.clock.ms));
    TEST_ASSERT_EQUAL(503, web::handleApi(start, context).status);
    expect(BootStatus::WaitingForPumps, device.irrigation());
    TEST_ASSERT_FALSE(device.irrigation().idleForMaintenance());
    TEST_ASSERT_EQUAL(0, device.runtime.reads);

    device.pump.failedInitialization = true;
    device.tick();
    expect(BootStatus::PumpUnavailable, device.irrigation());
    const auto status = web::handleApi({"GET", "/api/v1/status", ""}, context);
    TEST_ASSERT_EQUAL(200, status.status);
    TEST_ASSERT_NOT_EQUAL(std::string::npos, status.body.find("\"bootStatus\":\"pump_unavailable\""));
    TEST_ASSERT_TRUE(tickets.issue(device.clock.ms) == 124);
    TEST_ASSERT_EQUAL(503, web::handleApi({"POST", "/api/v1/irrigation/requests",
        R"({"requestId":"124","zoneId":1,"targetVolumeMl":10})"}, context).status);
    TEST_ASSERT_EQUAL(0, device.runtime.reads);
    TEST_ASSERT_TRUE(device.pump.permits.empty());
}

void test_device_boot_pause_blocks_saved_automatic_rules_but_allows_web_manual_delivery() {
    Rig device;
    auto config = twoPlants();
    config.zones[0].rule.mode = AutoMode::Scheduled;
    config.zones[0].rule.schedule = {{301, 10}};
    device.configure(config);
    TEST_ASSERT_FALSE(device.runtime.stored.snapshot->critical.autoPaused);

    IrrigationScheduler reboot(channels(), device.clock, device.sensors, device.pump, device.configs,
                               device.runtime, device.history);
    reboot.irrigation().stopAll();  // 统一设备入口在首次 tick 前执行。
    reboot.tick();
    expect(BootStatus::Initializing, reboot.irrigation());
    for (int second = 0; second < 65; ++second) {
        device.clock.ms += 1'000;
        reboot.tick();
    }
    expect(BootStatus::Ready, reboot.irrigation());
    TEST_ASSERT_TRUE(device.runtime.stored.snapshot->critical.autoPaused);
    TEST_ASSERT_TRUE(device.pump.permits.empty());
    TEST_ASSERT_TRUE(reboot.irrigation().idleForMaintenance());

    web::RequestTickets tickets{[next = RequestId{122}]() mutable { return ++next; }};
    const web::ApiContext context{reboot, device.clock, reboot.capabilities(),
        {true}, {"device", "sntp", "online", "192.0.2.1", "none", {}, {}, true}, {}, &tickets};
    TEST_ASSERT_EQUAL(200, web::handleApi({"GET", "/api/v1/zones", ""}, context).status);
    TEST_ASSERT_TRUE(tickets.issue(device.clock.ms) == 123);
    TEST_ASSERT_EQUAL(422, web::handleApi({"POST", "/api/v1/irrigation/requests",
        R"({"requestId":"123","zoneId":1,"targetVolumeMl":51})"}, context).status);
    TEST_ASSERT_TRUE(tickets.issue(device.clock.ms) == 124);
    TEST_ASSERT_EQUAL(202, web::handleApi({"POST", "/api/v1/irrigation/requests",
        R"({"requestId":"124","zoneId":1,"targetVolumeMl":10})"}, context).status);
    TEST_ASSERT_FALSE(reboot.irrigation().idleForMaintenance());
    reboot.tick();
    reboot.tick();
    TEST_ASSERT_EQUAL_UINT32(1, device.pump.permits.size());
    TEST_ASSERT_EQUAL_UINT16(1, device.pump.permits[0].plan.channel);
}

void test_device_web_separates_ap_from_station_and_requires_same_origin_writes() {
    using web::Interface;
    constexpr std::uint32_t sta = 11, ap = 42;
    TEST_ASSERT_TRUE(web::interfaceFor(sta, sta, 0, false) == Interface::Station);
    TEST_ASSERT_TRUE(web::interfaceFor(sta, sta, ap, true) == Interface::Denied);
    TEST_ASSERT_TRUE(web::interfaceFor(ap, sta, ap, true) == Interface::Provisioning);
    TEST_ASSERT_TRUE(web::interfaceFor(ap, ap, ap, true) == Interface::Denied);
    TEST_ASSERT_TRUE(web::interfaceFor(ap, sta, ap, false) == Interface::Denied);
    TEST_ASSERT_FALSE(web::provisioningRoute("POST", "/api/v1/irrigation/stop"));
    TEST_ASSERT_FALSE(web::provisioningRoute("GET", "/api/v1/settings"));
    TEST_ASSERT_TRUE(web::provisioningRoute("POST", "/api/v1/network/provision"));
    TEST_ASSERT_FALSE(web::provisioningRoute("GET", "/api/v1/network/provision"));
    TEST_ASSERT_TRUE(web::provisioningRoute("POST", "/api/v1/network/scan"));
    TEST_ASSERT_TRUE(web::provisioningRoute("GET", "/api/v1/network/scan"));
    TEST_ASSERT_TRUE(web::provisioningRoute("GET", "/api/v1/network/status"));
    TEST_ASSERT_FALSE(web::provisioningRoute("PUT", "/api/v1/network/scan"));
    TEST_ASSERT_FALSE(web::provisioningRoute("PUT", "/api/v1/network/station"));

    const auto request = web::parseHttp("POST /api/v1/irrigation/stop HTTP/1.1\r\nHost: 192.0.2.1\r\n"
        "Origin: http://192.0.2.1\r\nContent-Type: application/json\r\nContent-Length: 2\r\n\r\n{}", 2048);
    TEST_ASSERT_TRUE(request.has_value());
    TEST_ASSERT_FALSE(request->error.has_value());
    TEST_ASSERT_TRUE(web::validOrigin(*request, "192.0.2.1", "http://192.0.2.1", true));
    TEST_ASSERT_FALSE(web::validOrigin(*request, "192.0.2.2", "http://192.0.2.1", true));
    TEST_ASSERT_FALSE(web::validOrigin(*request, "192.0.2.1", "http://192.0.2.2", true));
    const auto absent = web::parseHttp("PUT /api/v1/settings HTTP/1.1\r\nHost: 192.0.2.1\r\n"
        "Content-Type: application/json\r\nContent-Length: 2\r\n\r\n{}", 2048);
    TEST_ASSERT_FALSE(web::validOrigin(*absent, "192.0.2.1", "http://192.0.2.1", true));
    const auto large = web::parseHttp("POST /api/v1/network/provision HTTP/1.1\r\nHost: 192.0.2.1\r\n"
        "Content-Type: application/json\r\nContent-Length: 4097\r\n\r\n", 2048);
    TEST_ASSERT_EQUAL(413, large->error->status);
}

void test_firmware_upload_headers_preserve_regular_body_limit_and_origin_rules() {
    constexpr std::string_view header = "POST /api/v1/firmware HTTP/1.1\r\nHost: 192.0.2.1\r\n"
        "Origin: http://192.0.2.1\r\nContent-Type: application/octet-stream\r\nContent-Length: 4194304\r\n\r\n";
    const auto head = web::parseHttpHead(header, 2048);
    TEST_ASSERT_TRUE(head.has_value());
    TEST_ASSERT_FALSE(head->error.has_value());
    TEST_ASSERT_EQUAL_UINT32(4194304, head->contentLength);
    TEST_ASSERT_EQUAL_UINT32(header.size(), head->bodyOffset);
    TEST_ASSERT_TRUE(head->request.body.empty());
    TEST_ASSERT_TRUE(web::validOrigin(*head, "192.0.2.1", "http://192.0.2.1", true));
    TEST_ASSERT_FALSE(web::validOrigin(*head, "192.0.2.1", "http://192.0.2.2", true));
    TEST_ASSERT_FALSE(web::provisioningRoute("POST", "/api/v1/firmware"));
    TEST_ASSERT_FALSE(web::provisioningRoute("GET", "/api/v1/firmware"));
    TEST_ASSERT_EQUAL_INT(413, web::parseHttp(header, 2048)->error->status);
    TEST_ASSERT_EQUAL_INT(400, web::parseHttpHead("POST /api/v1/firmware HTTP/1.1\r\n"
        "Transfer-Encoding: chunked\r\n\r\n", 2048)->error->status);
    TEST_ASSERT_EQUAL_INT(400, web::parseHttpHead("POST /api/v1/firmware HTTP/1.1\r\n"
        "Content-Length: 390\r\nContent-Length: 400\r\n\r\n", 2048)->error->status);
}

void test_firmware_stream_requires_valid_complete_image_before_selecting_slot() {
    using namespace planthub::platform;
    struct Flash {
        bool started = false;
        bool failWrite = false;
        bool integrity = true;
        bool selection = true;
        bool selected = false;
        std::size_t count = 0;
        bool begin() { started = true; return true; }
        bool write(std::string_view bytes) { count += bytes.size(); return !failWrite; }
        bool verify(std::size_t size) const { return integrity && started && size == count; }
        bool select() { selected = selection; return selection; }
    };
    std::string image(512, '\0');
    image[0] = static_cast<char>(0xe9);
    image[1] = 2;
    image[12] = 9;
    image[23] = 1;
    image[28] = static_cast<char>(0x80);
    image[29] = 1;
    image.replace(firmwareAppDescriptorOffset, 4, "\x32\x54\xcd\xab", 4);
    image[firmwareElfShaOffset] = 'H';
    const FirmwareDescriptor descriptor;
    image.replace(firmwareProductOffset, sizeof(descriptor), reinterpret_cast<const char*>(&descriptor),
                  sizeof(descriptor));

    Flash flash;
    FirmwareStream stream(image.size());
    const std::string_view bytes(image);
    TEST_ASSERT_TRUE(stream.append(bytes.substr(0, 128), flash) == FirmwareResult::Ok);
    TEST_ASSERT_FALSE(flash.started);
    TEST_ASSERT_TRUE(stream.append(bytes.substr(128, 256), flash) == FirmwareResult::Ok);
    TEST_ASSERT_TRUE(flash.started);
    TEST_ASSERT_TRUE(stream.finish(flash) == FirmwareResult::Length);
    TEST_ASSERT_FALSE(flash.selected);
    TEST_ASSERT_TRUE(stream.append(bytes.substr(383), flash) == FirmwareResult::Length);
    TEST_ASSERT_TRUE(stream.append(bytes.substr(384), flash) == FirmwareResult::Ok);
    TEST_ASSERT_EQUAL_STRING(descriptor.version, stream.identity().version.data());
    flash.integrity = false;
    TEST_ASSERT_TRUE(stream.finish(flash) == FirmwareResult::Image);
    TEST_ASSERT_FALSE(flash.selected);
    flash.integrity = true;
    flash.selection = false;
    TEST_ASSERT_TRUE(stream.finish(flash) == FirmwareResult::Select);
    TEST_ASSERT_FALSE(flash.selected);
    flash.selection = true;
    TEST_ASSERT_TRUE(stream.finish(flash) == FirmwareResult::Ok);
    TEST_ASSERT_TRUE(flash.selected);

    Flash failing;
    failing.failWrite = true;
    FirmwareStream rejected(image.size());
    TEST_ASSERT_TRUE(rejected.append(bytes, failing) == FirmwareResult::Write);
    TEST_ASSERT_TRUE(rejected.finish(failing) == FirmwareResult::Length);
    TEST_ASSERT_FALSE(failing.selected);

    for (const auto offset : {std::size_t{0}, std::size_t{12}, firmwareAppDescriptorOffset, firmwareProductOffset}) {
        auto invalid = image;
        invalid[offset] = 0;
        Flash untouched;
        FirmwareStream wrong(invalid.size());
        TEST_ASSERT_TRUE(wrong.append(invalid, untouched) == FirmwareResult::Image);
        TEST_ASSERT_FALSE(untouched.started);
        TEST_ASSERT_FALSE(untouched.selected);
    }
}

void test_firmware_maintenance_requires_durable_pause_and_preserves_priority_stop() {
    Rig device;
    auto config = twoPlants();
    config.zones[0].rule.mode = AutoMode::Scheduled;
    config.zones[0].rule.schedule = {{301, 10}};
    config.zones[1].rule.mode = AutoMode::Smart;
    device.configure(config);
    auto& service = device.irrigation();
    expect(Rejection::None, service.requestManual(11, {1, 10}));
    TEST_ASSERT_FALSE(service.beginFirmwareMaintenance());
    device.tick(3);
    device.finishPlanned();
    device.runtime.automatic = false;
    TEST_ASSERT_TRUE(service.beginFirmwareMaintenance());
    TEST_ASSERT_FALSE(service.beginFirmwareMaintenance());
    TEST_ASSERT_FALSE(service.firmwareMaintenanceReady());
    TEST_ASSERT_FALSE(service.idleForMaintenance());
    expect(Rejection::Busy, service.requestManual(12, {1, 10}));
    expect(Rejection::Busy, service.requestGroup(13, 1, {10, 10}));
    expect(ConfigChange::Busy, device.app.replaceConfiguration(config));
    TEST_ASSERT_FALSE(service.resumeAutomatic());
    const auto stops = device.pump.stops.size();
    service.stopAll();
    TEST_ASSERT_EQUAL_UINT32(stops + 1, device.pump.stops.size());
    device.tick();
    TEST_ASSERT_FALSE(service.firmwareMaintenanceReady());
    device.runtime.automatic = true;
    device.tick(3);
    TEST_ASSERT_TRUE(service.firmwareMaintenanceReady());
    TEST_ASSERT_TRUE(device.runtime.stored.snapshot->critical.autoPaused);
    device.advance(59'000);
    device.advance(1'000, 3);
    TEST_ASSERT_EQUAL_UINT32(1, device.pump.permits.size());
    service.endFirmwareMaintenance();
    TEST_ASSERT_TRUE(service.automaticPaused());
    TEST_ASSERT_TRUE(device.runtime.stored.snapshot->critical.autoPaused);
    TEST_ASSERT_TRUE(service.resumeAutomatic());
    device.tick(3);
    TEST_ASSERT_EQUAL_UINT32(1, device.pump.permits.size());
    TEST_ASSERT_EQUAL_UINT32(90, *device.engine().remaining(1, 100));
}

void test_schedule_is_independent_of_collection_and_resolves_conflicts_by_zone() {
    Rig device;
    auto config = twoPlants();
    std::reverse(config.zones.begin(), config.zones.end());
    for (auto& zone : config.zones) {
        zone.rule.mode = AutoMode::Scheduled;
        zone.rule.schedule = {{301, 10}};
    }
    device.configure(config);
    const auto sampled = device.sensors.soilReads;
    const auto history = device.history.monitoring.size();
    device.advance(59'000);
    device.advance(1'000, 3);
    TEST_ASSERT_EQUAL_INT(sampled, device.sensors.soilReads);
    TEST_ASSERT_EQUAL_UINT32(history, device.history.monitoring.size());
    TEST_ASSERT_EQUAL_UINT32(1, device.pump.permits.size());
    TEST_ASSERT_EQUAL_UINT32(1, device.pump.permits[0].plan.request.dose.zoneId);
    TEST_ASSERT_TRUE(device.pump.permits[0].plan.request.source == IrrigationSource::Scheduled);
    device.finishPlanned();
    TEST_ASSERT_EQUAL_UINT32(2, device.pump.permits.size());
    TEST_ASSERT_EQUAL_UINT32(2, device.pump.permits[1].plan.request.dose.zoneId);
    device.finishPlanned();
    device.advance(30'000, 4);
    TEST_ASSERT_EQUAL_UINT32(2, device.history.irrigation.size());
}

void test_second_scheduled_zone_runs_after_a_sixty_second_delivery() {
    Rig device;
    auto config = twoPlants();
    config.pumps[0].flowMlPerMin = 100.0f;
    config.pumps[0].maxDurationMs = 75'000;
    config.pumps[1].flowMlPerMin = 3'409.0f;
    for (auto& zone : config.zones) {
        zone.rule.mode = AutoMode::Scheduled;
        zone.rule.singleLimitMl = 100;
        zone.rule.schedule = {{301, 100}};
    }
    const auto today = static_cast<std::int32_t>(localTime(*device.clock.now().utc, config.utcOffsetMinutes)->day);
    config.zones[1].rule.schedule[0] = {301, 100, ScheduleRepeat::Once, today};
    device.configure(config);
    const web::ApiContext context{device.app, device.clock, device.app.capabilities(),
        {true}, {"device", "sntp"}, {}};
    const web::Request request{"GET", "/api/v1/zones?view=automation", ""};
    const auto onceState = [&](std::string_view state) {
        const auto response = web::handleApi(request, context);
        TEST_ASSERT_EQUAL(200, response.status);
        TEST_ASSERT_NOT_EQUAL(std::string::npos, response.body.find(std::string("\"onceStates\":{\"301\":\"") +
                                                                     std::string(state) + "\"}"));
    };
    onceState("scheduled");
    device.advance(59'000);
    device.advance(2'000, 3);
    TEST_ASSERT_EQUAL_UINT32(1, device.pump.permits.size());
    TEST_ASSERT_EQUAL_UINT32(1, device.pump.permits.front().plan.request.dose.zoneId);
    TEST_ASSERT_EQUAL_UINT32(60'000, device.pump.permits.front().plan.plannedMs);
    TEST_ASSERT_TRUE(device.pump.activate(device.clock.now()));
    device.advance(59'000, 2);
    const auto queued = device.app.automaticView(config.zones[1], device.clock.now());
    TEST_ASSERT_TRUE(queued.candidate);
    TEST_ASSERT_TRUE(queued.state == AutomaticState::Busy);
    onceState("queued");
    TEST_ASSERT_EQUAL_UINT32(1, device.pump.permits.size());
    const auto deadline = device.pump.permits.front().plannedStopMs;
    device.pump.measured(deadline);
    device.clock.ms = deadline;
    device.runtime.automatic = false;
    device.tick(3);
    TEST_ASSERT_EQUAL_UINT32(1, device.pump.permits.size());
    TEST_ASSERT_TRUE(device.history.irrigation.empty());
    device.runtime.automatic = true;
    device.tick(5);
    TEST_ASSERT_EQUAL_UINT32(1, device.history.irrigation.size());
    TEST_ASSERT_TRUE(device.history.irrigation.front().result == IrrigationResult::Completed);
    TEST_ASSERT_EQUAL_UINT32(2, device.pump.permits.size());
    TEST_ASSERT_EQUAL_UINT32(2, device.pump.permits.back().plan.request.dose.zoneId);
    onceState("active");
    device.finishPlanned();
    device.advance(30'000, 4);
    TEST_ASSERT_EQUAL_UINT32(2, device.pump.permits.size());
    TEST_ASSERT_EQUAL_UINT32(2, device.history.irrigation.size());
    TEST_ASSERT_TRUE(device.history.irrigation.back().result == IrrigationResult::Completed);
    onceState("expired");
    device.clock.trusted = false;
    onceState("time_unknown");
    TEST_ASSERT_EQUAL_UINT32(0, *device.engine().remaining(1, 100));
    TEST_ASSERT_EQUAL_UINT32(0, *device.engine().remaining(2, 100));
}

void test_automation_api_reports_time_from_device_clock_and_previous_collection() {
    Rig device;
    auto config = twoPlants();
    config.sampleIntervalMs = 60'000;
    config.zones[0].rule.mode = AutoMode::Scheduled;
    config.zones[0].rule.schedule = {{301, 10}};
    config.zones[1].rule.mode = AutoMode::Smart;
    device.configure(config);
    const auto collection = device.clock.ms;
    const web::ApiContext context{device.app, device.clock, device.app.capabilities(),
        {true}, {"device", "sntp"}, {}};
    const web::Request request{"GET", "/api/v1/zones?view=automation", ""};
    device.advance(15'000, 3);
    const auto view = web::handleApi(request, context);
    TEST_ASSERT_EQUAL(200, view.status);
    TEST_ASSERT_NOT_EQUAL(std::string::npos, view.body.find("\"nextMinuteOfDay\":301,\"nextScheduleSeconds\":45,\"nextSampleMs\":null"));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, view.body.find("\"nextScheduleSeconds\":null,\"nextSampleMs\":45000"));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, view.body.find("\"repeat\":\"daily\""));
    device.irrigation().stopAll();
    device.tick(4);
    const auto paused = web::handleApi(request, context);
    TEST_ASSERT_NOT_EQUAL(std::string::npos, paused.body.find("\"state\":\"paused\""));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, paused.body.find("\"nextPlan\":{\"utcSeconds\":"));
    TEST_ASSERT_TRUE(device.irrigation().resumeAutomatic());
    device.tick(4);
    device.clock.trusted = false;
    const auto unknown = web::handleApi(request, context);
    TEST_ASSERT_EQUAL(std::string::npos, unknown.body.find("\"nextScheduleSeconds\":45"));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, unknown.body.find("\"state\":\"time_unknown\""));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, unknown.body.find("\"nextSampleMs\":45000"));
    device.clock.ms = collection + config.sampleIntervalMs;
    const auto overdue = web::handleApi(request, context);
    TEST_ASSERT_EQUAL(std::string::npos, overdue.body.find("\"nextSampleMs\":45000"));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, overdue.body.find("\"nextSampleMs\":null"));
}

void test_smart_rejects_cached_and_failed_samples_and_restarts_after_config_change() {
    Rig device;
    auto config = twoPlants();
    config.zones[0].rule.mode = AutoMode::Smart;
    device.configure(config);  // 第一个低湿度样本。
    device.sensors.freeze[0] = true;
    device.advance(300'000, 2);
    TEST_ASSERT_EQUAL_UINT64(11, device.app.monitoring().latest().soil[0].sampledAtMs);
    device.advance(300'000, 2);
    device.sensors.freeze[0] = false;
    device.sensors.soilStatus[0] = Acquisition::Failed;
    device.advance(300'000);
    TEST_ASSERT_TRUE(soil(device.app.monitoring().latest()).status == ReadingStatus::AcquisitionFailed);
    TEST_ASSERT_FALSE(soil(device.app.monitoring().latest()).raw.has_value());
    device.sensors.soilStatus[0] = Acquisition::Success;
    device.advance(300'000);
    device.advance(300'000);
    TEST_ASSERT_TRUE(device.pump.permits.empty());

    config.soilSensors[0].calibration->wetRaw = 1'100;
    expect(ConfigChange::Applied, device.app.replaceConfiguration(config));
    TEST_ASSERT_TRUE(device.app.monitoring().latest().soil.empty());
    device.sensors.freeze[0] = true;
    device.advance(1);
    TEST_ASSERT_EQUAL_UINT32(1, device.app.monitoring().latest().soil.size());
    TEST_ASSERT_EQUAL_UINT32(2, soil(device.app.monitoring().latest()).sensorId);
    device.sensors.freeze[0] = false;
    device.advance(300'000);
    device.advance(325'000);  // R05 允许 30 秒以内的间隔抖动。
    TEST_ASSERT_TRUE(device.pump.permits.empty());
    device.advance(300'000, 3);
    TEST_ASSERT_EQUAL_UINT32(1, device.pump.permits.size());
    TEST_ASSERT_TRUE(device.pump.permits[0].plan.request.source == IrrigationSource::Smart);
    device.finishPlanned();

    config.zones[0].rule.lowMoisturePercent = 40;
    expect(ConfigChange::Applied, device.app.replaceConfiguration(config));
    device.advance(1);
    device.advance(300'000);
    device.advance(300'000);
    TEST_ASSERT_EQUAL_UINT32(1, device.pump.permits.size());
    device.advance(300'000);
    device.advance(300'000);
    device.advance(300'000, 3);
    TEST_ASSERT_EQUAL_UINT32(2, device.pump.permits.size());
}

void test_auto_window_leaves_monitoring_history_and_manual_independent() {
    Rig device;
    device.clock.epoch = referenceDay - 8 * 3'600;
    auto config = twoPlants();
    config.historySampleIntervalMs = 30'000;
    config.zones[0].rule.mode = AutoMode::Scheduled;
    config.zones[0].rule.schedule = {{1, 10}};
    device.configure(config);
    const auto sampleCount = device.sensors.soilReads;
    device.advance(30'000);
    TEST_ASSERT_EQUAL_UINT32(2, device.history.monitoring.size());
    TEST_ASSERT_EQUAL_UINT64(11, device.history.monitoring.back().soil[0].sampledAtMs);
    device.advance(29'000);
    device.advance(1'000, 3);
    TEST_ASSERT_EQUAL_INT(sampleCount, device.sensors.soilReads);
    TEST_ASSERT_TRUE(device.pump.permits.empty());
    TEST_ASSERT_EQUAL_UINT16(1, *device.engine().state().date->consumedThroughMinute);
    expect(Rejection::None, device.irrigation().requestManual(18, {1, 10}));
    device.tick(2);
    device.finishPlanned();
    device.advance(300'000);
    TEST_ASSERT_TRUE(device.sensors.soilReads > sampleCount);
}

void test_config_validation_atomic_save_watermarks_and_accounting_bindings() {
    Rig device;
    auto config = twoPlants();
    device.configure(config);
    auto invalid = config;
    invalid.soilSensors.erase(invalid.soilSensors.begin());
    expect(ConfigChange::Invalid, device.app.replaceConfiguration(invalid));
    auto withUnbound = config;
    withUnbound.plants.push_back({3, "Seedling", true, {}, {}});
    device.configs.fail = true;
    expect(ConfigChange::SaveFailed, device.app.replaceConfiguration(withUnbound));
    TEST_ASSERT_EQUAL_UINT32(2, device.app.configuration().current()->allocated.plants);
    device.configs.fail = false;
    expect(ConfigChange::Applied, device.app.replaceConfiguration(withUnbound));
    expect(ConfigChange::Applied, device.app.replaceConfiguration(config));
    expect(ConfigChange::Identity, device.app.replaceConfiguration(withUnbound));
    withUnbound.plants.back().id = 4;
    expect(ConfigChange::Applied, device.app.replaceConfiguration(withUnbound));

    expect(Rejection::None, device.irrigation().requestManual(101, {1, 20}));
    expect(ConfigChange::Busy, device.app.replaceConfiguration(config));
    device.tick(2);
    expect(ConfigChange::Busy, device.app.replaceConfiguration(config));
    device.finishPlanned();
    TEST_ASSERT_EQUAL_UINT32(20, device.runtime.stored.snapshot->critical.usage[0].usedMl);

    auto swapped = config;
    std::swap(swapped.pumps[0].channel, swapped.pumps[1].channel);
    expect(ConfigChange::AccountingBinding, device.app.replaceConfiguration(swapped));
    auto removed = config;
    removed.groups.clear();
    removed.plants.erase(removed.plants.begin());
    removed.zones.erase(removed.zones.begin());
    expect(ConfigChange::AccountingBinding, device.app.replaceConfiguration(removed));
    removed.plants.push_back({5, "New Mint", true, 1, 3});
    removed.zones.push_back({3, "New Zone", 1, 1, config.zones[0].rule});
    expect(ConfigChange::AccountingBinding, device.app.replaceConfiguration(removed));

    config.zones[0].rule.singleLimitMl = 10;
    config.zones[0].rule.dailyLimitMl = 15;
    expect(ConfigChange::Applied, device.app.replaceConfiguration(config));
    expect(Rejection::DailyLimit, device.irrigation().requestManual(102, {1, 1}));
    config.zones[0].rule.dailyLimitMl = 25;
    expect(ConfigChange::Applied, device.app.replaceConfiguration(config));
    expect(Rejection::DailyLimit, device.irrigation().requestManual(103, {1, 6}));
    TEST_ASSERT_EQUAL_UINT32(5, *device.engine().remaining(1, 25));

    IrrigationScheduler reboot(channels(), device.clock, device.sensors, device.pump, device.configs,
                               device.runtime, device.history);
    reboot.tick();
    TEST_ASSERT_EQUAL_UINT32(4, reboot.configuration().current()->allocated.plants);
    expect(ConfigChange::Identity, reboot.replaceConfiguration(withUnbound));
    expect(Rejection::Duplicate, reboot.irrigation().requestManual(101, {1, 20}));
}

void test_cooling_survives_daily_rollover_channel_swap_and_reuse() {
    Rig device;
    device.clock.epoch = referenceDay + 16 * 3'600 - 30;
    auto config = twoPlants();
    config.autoIrrigationWindow.enabled = false;
    config.sampleIntervalMs = 1'000;
    config.zones[0].rule.cooldownMs.reset();
    device.configure(config);

    expect(Rejection::None, device.irrigation().requestManual(1, {1, 10}));
    device.tick(2);
    device.finishPlanned();
    const auto firstEnd = device.clock.ms;
    const auto firstDay = device.engine().state().date->day;
    for (auto& zone : config.zones) {
        zone.rule.mode = AutoMode::Smart;
        zone.rule.consecutiveLowReadings = 1;
        zone.rule.cooldownMs = 300'000;
    }
    device.sensors.raw[1] = 500;
    expect(ConfigChange::Applied, device.app.replaceConfiguration(config));
    device.advance(1'000, 3);
    TEST_ASSERT_EQUAL_UINT32(1, device.pump.permits.size());

    std::swap(config.pumps[0].channel, config.pumps[1].channel);
    expect(ConfigChange::AccountingBinding, device.app.replaceConfiguration(config));
    device.advance(31'000, 3);
    TEST_ASSERT_EQUAL_INT64(firstDay, device.engine().state().date->day);
    device.advance(60'000, 3);
    TEST_ASSERT_EQUAL_INT64(firstDay + 1, device.engine().state().date->day);
    TEST_ASSERT_TRUE(device.engine().state().usage.empty());
    expect(ConfigChange::Applied, device.app.replaceConfiguration(config));

    device.sensors.raw[1] = 800;
    device.advance(1'000, 3);
    // 分区一受原分区冷却，分区二受新绑定通道的冷却。
    TEST_ASSERT_EQUAL_UINT32(1, device.pump.permits.size());
    expect(Rejection::None, device.irrigation().requestManual(2, {2, 10}));
    device.tick(2);
    TEST_ASSERT_EQUAL_UINT16(1, device.pump.permits.back().plan.channel);
    device.finishPlanned();
    TEST_ASSERT_EQUAL_UINT32(90, *device.engine().remaining(2, 100));
    device.advance(1'000, 3);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(2, device.pump.permits.size(), "Zone 1 must still be cooling after channel 1 is reused");

    config.zones[1].rule.mode = AutoMode::Scheduled;
    config.zones[1].rule.schedule = {{2, 10}};
    expect(ConfigChange::Applied, device.app.replaceConfiguration(config));
    device.advance(55'000, 3);
    TEST_ASSERT_EQUAL_UINT32(3, device.pump.permits.size());
    TEST_ASSERT_EQUAL_UINT32(2, device.pump.permits.back().plan.request.dose.zoneId);
    TEST_ASSERT_TRUE(device.pump.permits.back().plan.request.source == IrrigationSource::Scheduled);
    device.finishPlanned();
    TEST_ASSERT_EQUAL_UINT32(80, *device.engine().remaining(2, 100));

    Rig reboot;
    reboot.clock.epoch = *device.clock.now().utc;
    reboot.runtime.stored = device.runtime.stored;
    reboot.configs.stored = device.configs.stored;
    reboot.tick(4);
    reboot.advance(290'000, 3);
    TEST_ASSERT_TRUE(reboot.pump.permits.empty());
    reboot.advance(11'000, 3);
    TEST_ASSERT_EQUAL_UINT32(1, reboot.pump.permits.size());
    TEST_ASSERT_EQUAL_UINT32(1, reboot.pump.permits.back().plan.request.dose.zoneId);

    device.advance(firstEnd + 300'001 - device.clock.ms, 3);
    TEST_ASSERT_EQUAL_UINT32(4, device.pump.permits.size());
    TEST_ASSERT_EQUAL_UINT32(1, device.pump.permits.back().plan.request.dose.zoneId);
    TEST_ASSERT_EQUAL_UINT16(2, device.pump.permits.back().plan.channel);
    TEST_ASSERT_TRUE(device.pump.permits.back().plan.request.source == IrrigationSource::Smart);
}

void test_stop_cancels_dispatched_permit_and_ignores_repeated_events() {
    Rig device;
    device.configure();
    expect(Rejection::None, device.irrigation().requestManual(1, {1, 10}));
    device.tick(2);
    const auto permit = device.pump.permits.back();
    device.irrigation().stopAll();
    TEST_ASSERT_EQUAL_UINT64(0, device.pump.stops.back().executionId);
    TEST_ASSERT_FALSE(device.pump.activate(device.clock.now()));
    TEST_ASSERT_TRUE(device.irrigation().automaticPaused());
    TEST_ASSERT_TRUE(device.engine().phase() == Phase::Stopping);
    device.tick(3);
    TEST_ASSERT_TRUE(device.history.irrigation.empty());
    TEST_ASSERT_FALSE(device.irrigation().resumeAutomatic());
    device.pump.confirmRevoked(device.clock.ms);
    device.tick(3);
    device.pump.events.push_back(PumpStarted{permit.plan.executionId, device.clock.now()});
    device.pump.events.push_back(PumpStopped{permit.plan.executionId, device.clock.ms, StopEvidence::Unknown, {}});
    device.tick(2);
    TEST_ASSERT_EQUAL_UINT32(1, device.history.irrigation.size());
    TEST_ASSERT_EQUAL_UINT32(0, *device.history.irrigation[0].actualDurationMs);
    TEST_ASSERT_TRUE(device.history.irrigation[0].result == IrrigationResult::Stopped);
    TEST_ASSERT_EQUAL_UINT32(1, device.pump.permits.size());
    TEST_ASSERT_TRUE(device.runtime.stored.snapshot->critical.autoPaused);
}

void test_physically_started_before_revocation_is_accounted_with_actual_stop_time() {
    Rig device;
    auto config = twoPlants();
    config.sampleIntervalMs = 5'000;
    config.zones[0].rule.mode = AutoMode::Smart;
    config.zones[0].rule.consecutiveLowReadings = 1;
    config.zones[0].rule.cooldownMs = 10'000;
    device.sensors.raw[0] = 500;
    device.configure(config);
    expect(Rejection::None, device.irrigation().requestManual(7, {1, 10}));
    device.tick(2);
    TEST_ASSERT_TRUE(device.pump.activate(device.clock.now(), false));
    device.clock.ms += 200;
    device.irrigation().stopAll();
    device.pump.events.push_back(*device.pump.running);
    device.tick();
    TEST_ASSERT_TRUE(device.engine().phase() == Phase::Stopping);
    const auto actualOff = device.clock.ms;
    device.advance(3'000);  // 可靠反馈迟于实际停泵。
    device.pump.measured(actualOff, true);
    device.tick(4);
    TEST_ASSERT_EQUAL_UINT32(200, *device.history.irrigation[0].actualDurationMs);
    TEST_ASSERT_EQUAL_UINT32(2, device.runtime.stored.snapshot->critical.usage[0].usedMl);
    TEST_ASSERT_EQUAL_UINT32(1, device.history.irrigation.size());
    TEST_ASSERT_EQUAL_UINT32(1, device.pump.permits.size());
    TEST_ASSERT_TRUE(device.irrigation().resumeAutomatic());
    device.tick(3);
    device.sensors.raw[0] = 200;
    device.advance(7'001, 3);
    TEST_ASSERT_EQUAL_UINT32(2, device.pump.permits.size());
    TEST_ASSERT_TRUE(device.pump.permits.back().plan.request.source == IrrigationSource::Smart);
}

void test_async_reservation_rechecks_schedule_when_window_closes() {
    Rig device;
    auto config = twoPlants();
    config.autoIrrigationWindow = {true, 300, 302};
    config.zones[0].rule.mode = AutoMode::Scheduled;
    config.zones[0].rule.schedule = {{301, 10}};
    device.configure(config);
    device.advance(59'000);
    device.runtime.automatic = false;
    device.advance(1'000);
    TEST_ASSERT_TRUE(device.runtime.inProgress->second.critical.pending.has_value());
    device.advance(60'000);
    TEST_ASSERT_TRUE(device.pump.permits.empty());
    device.runtime.automatic = true;
    device.tick(6);
    TEST_ASSERT_TRUE(device.pump.permits.empty());
    TEST_ASSERT_EQUAL_UINT32(1, device.history.irrigation.size());
    TEST_ASSERT_EQUAL_UINT32(0, *device.history.irrigation[0].actualDurationMs);
    TEST_ASSERT_EQUAL_UINT16(301, *device.runtime.stored.snapshot->critical.date->consumedThroughMinute);
}

void test_group_waits_for_reliable_members_cancels_on_fault_and_retries_after_removed_config() {
    Rig device;
    auto config = twoPlants();
    device.configure(config);
    expect(Rejection::None, device.irrigation().requestGroup(20, 1, {10, 15}));
    expect(Rejection::Duplicate, device.irrigation().requestGroup(20, 1, {10, 15}));
    expect(Rejection::RequestConflict, device.irrigation().requestGroup(20, 1, {15, 10}));
    device.tick(2);
    TEST_ASSERT_EQUAL_UINT32(2, device.pump.permits[0].plan.request.dose.zoneId);
    TEST_ASSERT_TRUE(device.pump.activate(device.clock.now()));
    device.tick(3);
    device.advance(1'000);
    device.runtime.automatic = false;
    device.pump.measured(device.clock.ms);
    device.tick();
    expect(ConfigChange::Busy, device.app.replaceConfiguration(config));
    device.tick(3);
    TEST_ASSERT_EQUAL_UINT32(1, device.pump.permits.size());
    device.runtime.automatic = true;
    device.tick(5);
    TEST_ASSERT_EQUAL_UINT32(2, device.pump.permits.size());
    TEST_ASSERT_EQUAL_UINT32(1, device.history.irrigation.size());
    TEST_ASSERT_EQUAL_UINT32(1, device.pump.permits[1].plan.request.dose.zoneId);
    const auto second = device.pump.permits[1].plan.executionId;
    device.pump.events.push_back(PumpFault{second});
    device.tick();
    TEST_ASSERT_EQUAL_UINT64(second, device.pump.stops.back().executionId);
    TEST_ASSERT_FALSE(device.irrigation().unlockFault());
    device.pump.confirmRevoked(device.clock.ms);
    device.tick(5);
    TEST_ASSERT_FALSE(device.engine().groupActive());
    TEST_ASSERT_TRUE(device.irrigation().fault() == Fault::Device);
    TEST_ASSERT_EQUAL_UINT32(2, device.history.irrigation.size());
    config.groups.clear();
    expect(ConfigChange::Applied, device.app.replaceConfiguration(config));
    const auto duplicate = device.irrigation().requestGroup(20, 1, {10, 15});
    expect(Rejection::Duplicate, duplicate);
    TEST_ASSERT_TRUE(duplicate.previousResult == IrrigationResult::Failed);
    expect(Rejection::RequestConflict, device.irrigation().requestGroup(20, 1, {11, 15}));
}

void test_reservation_save_failure_and_old_ack_cannot_start_pump() {
    Rig device;
    device.configure();
    device.runtime.automatic = false;
    expect(Rejection::None, device.irrigation().requestManual(1, {1, 10}));
    device.tick();
    const auto reservation = device.runtime.complete(false);
    device.tick();
    TEST_ASSERT_TRUE(device.irrigation().runtimeSaveFailed());
    TEST_ASSERT_TRUE(device.irrigation().automaticPaused());
    TEST_ASSERT_TRUE(device.pump.permits.empty());
    TEST_ASSERT_TRUE(device.history.irrigation.empty());
    const auto writes = device.runtime.writes;
    device.tick(5);
    TEST_ASSERT_EQUAL_INT(writes, device.runtime.writes);
    device.advance(1'000);
    TEST_ASSERT_FALSE(device.runtime.inProgress->second.critical.pending.has_value());
    device.runtime.results.push_back({reservation, true});
    device.tick();
    TEST_ASSERT_TRUE(device.engine().phase() == Phase::Settling);
    device.runtime.automatic = true;
    device.tick(5);
    TEST_ASSERT_TRUE(device.pump.permits.empty());
    TEST_ASSERT_EQUAL_UINT32(1, device.history.irrigation.size());
    TEST_ASSERT_EQUAL_UINT32(0, device.runtime.stored.snapshot->critical.usage[0].usedMl);
    TEST_ASSERT_TRUE(device.runtime.stored.snapshot->critical.autoPaused);
}

void test_stop_during_save_requires_new_durable_pause_and_settlement() {
    Rig device;
    device.configure();
    device.runtime.automatic = false;
    expect(Rejection::None, device.irrigation().requestManual(9, {1, 10}));
    device.tick();
    TEST_ASSERT_TRUE(device.runtime.inProgress->second.critical.pending.has_value());
    const auto stopCount = device.pump.stops.size();
    device.irrigation().stopAll();
    TEST_ASSERT_EQUAL_UINT32(stopCount + 1, device.pump.stops.size());
    const auto old = device.runtime.complete(true);
    device.tick();
    TEST_ASSERT_EQUAL_UINT64(old + 1, device.runtime.inProgress->first);
    TEST_ASSERT_FALSE(device.runtime.stored.snapshot->critical.autoPaused);
    TEST_ASSERT_TRUE(device.runtime.inProgress->second.critical.autoPaused);
    TEST_ASSERT_TRUE(device.pump.permits.empty());
    expect(Rejection::Busy, device.irrigation().requestManual(10, {2, 10}));
    device.runtime.complete(false);
    device.tick();
    TEST_ASSERT_TRUE(device.irrigation().runtimeSaveFailed());
    TEST_ASSERT_TRUE(device.irrigation().automaticPaused());
    TEST_ASSERT_TRUE(device.history.irrigation.empty());
    device.runtime.automatic = true;
    device.advance(1'000, 5);
    TEST_ASSERT_TRUE(device.runtime.stored.snapshot->critical.autoPaused);
    TEST_ASSERT_EQUAL_UINT32(1, device.history.irrigation.size());
    TEST_ASSERT_TRUE(device.pump.permits.empty());
}

void test_pause_resume_and_fault_clear_require_durable_state_and_off_confirmation() {
    Rig device;
    device.configure();
    device.irrigation().stopAll();
    device.tick(3);
    device.runtime.automatic = false;
    TEST_ASSERT_TRUE(device.irrigation().resumeAutomatic());
    TEST_ASSERT_TRUE(device.irrigation().automaticPaused());
    device.tick();
    device.runtime.complete(false);
    device.tick();
    TEST_ASSERT_TRUE(device.irrigation().automaticPaused());
    expect(Rejection::SaveFailed, device.irrigation().requestManual(1, {1, 10}));
    device.advance(1'000);
    device.irrigation().stopAll();
    device.runtime.automatic = true;
    device.tick(5);
    TEST_ASSERT_TRUE(device.irrigation().automaticPaused());
    TEST_ASSERT_TRUE(device.runtime.stored.snapshot->critical.autoPaused);

    expect(Rejection::None, device.irrigation().requestManual(1, {1, 10}));
    device.tick(2);
    device.pump.events.push_back(PumpFault{device.pump.permits.back().plan.executionId});
    device.tick();
    device.pump.confirmRevoked(device.clock.ms);
    device.tick(5);
    device.pump.verified = false;
    TEST_ASSERT_FALSE(device.irrigation().unlockFault());
    device.pump.verified = true;
    device.runtime.automatic = false;
    TEST_ASSERT_TRUE(device.irrigation().unlockFault());
    TEST_ASSERT_TRUE(device.irrigation().fault() == Fault::Device);
    device.tick();
    device.runtime.complete(false);
    device.tick();
    TEST_ASSERT_TRUE(device.irrigation().fault() == Fault::Device);
    device.runtime.automatic = true;
    device.advance(1'000, 5);
    TEST_ASSERT_TRUE(device.irrigation().fault() == Fault::None);
    TEST_ASSERT_TRUE(device.irrigation().automaticPaused());
}

void test_receipt_capacity_age_starts_at_reliable_end_and_purge_must_persist() {
    Rig device;
    device.configure();
    for (RequestId id = 1; id < CriticalState::maxManualReceipts; ++id) {
        expect(Rejection::None, device.irrigation().requestManual(id, {1, 10}));
        device.irrigation().stopAll();
        device.tick(4);
    }
    expect(Rejection::None, device.irrigation().requestManual(64, {1, 10}));
    device.irrigation().stopAll();
    device.runtime.automatic = false;
    device.tick();
    device.advance(60'000);
    device.runtime.automatic = true;
    device.tick(4);
    expect(Rejection::Capacity, device.irrigation().requestManual(65, {1, 10}));
    expect(Rejection::Duplicate, device.irrigation().requestManual(64, {1, 10}));
    device.advance(239'999, 2);
    expect(Rejection::Capacity, device.irrigation().requestManual(65, {1, 10}));

    device.clock.ms -= 2'000;
    device.tick(3);
    TEST_ASSERT_EQUAL_UINT32(64, device.runtime.stored.snapshot->critical.manualReceipts.size());
    device.runtime.automatic = false;
    device.advance(2'001);
    TEST_ASSERT_EQUAL_UINT32(1, device.runtime.inProgress->second.critical.manualReceipts.size());
    expect(Rejection::CriticalState, device.irrigation().requestManual(65, {1, 10}));
    device.runtime.complete(false);
    device.tick();
    expect(Rejection::SaveFailed, device.irrigation().requestManual(65, {1, 10}));
    expect(Rejection::Duplicate, device.irrigation().requestManual(64, {1, 10}));
    expect(Rejection::RequestConflict, device.irrigation().requestManual(64, {1, 20}));
    TEST_ASSERT_EQUAL_UINT32(64, device.runtime.stored.snapshot->critical.manualReceipts.size());
    device.runtime.automatic = true;
    device.advance(1'000, 4);
    expect(Rejection::Duplicate, device.irrigation().requestManual(64, {1, 10}));
    expect(Rejection::None, device.irrigation().requestManual(65, {1, 10}));
}

void test_reboot_preserves_receipts_when_saved_time_is_ahead() {
    Rig device;
    device.configure();
    device.advance(61'000);
    expect(Rejection::None, device.irrigation().requestManual(1, {1, 10}));
    device.irrigation().stopAll();
    device.tick(5);
    const auto savedUtc = device.runtime.stored.snapshot->receiptRetention[0].reliableEndUtc;
    TEST_ASSERT_TRUE(savedUtc.has_value());
    TestClock rollback;
    rollback.epoch = *savedUtc - 3'600;
    TestSensors sensors(rollback);
    IrrigationScheduler reboot(channels(), rollback, sensors, device.pump, device.configs,
                                device.runtime, device.history);
    reboot.tick();
    rollback.ms += 601'000;
    reboot.tick();
    expect(Rejection::Duplicate, reboot.irrigation().requestManual(1, {1, 10}));
    rollback.epoch = *savedUtc + 3'600;
    reboot.tick();
    expect(Rejection::Duplicate, reboot.irrigation().requestManual(1, {1, 10}));
    rollback.ms += 60'000;
    reboot.tick();
    reboot.tick();
    expect(Rejection::None, reboot.irrigation().requestManual(1, {1, 10}));
}

void test_device_ticket_expiry_and_replay_after_durable_purge() {
    Rig device;
    auto config = twoPlants();
    config.pumps[1].flowMlPerMin = 1704;
    config.pumps[1].minDurationMs = 1000;
    config.pumps[1].maxDurationMs = 10000;
    config.zones[1].rule.singleLimitMl = 300;
    config.zones[1].rule.dailyLimitMl = 310;
    device.configure(config);
    web::RequestTickets tickets{[next = RequestId{90}]() mutable { return ++next; }};
    const web::ApiContext context{device.app, device.clock, device.app.capabilities(), {true},
        {"device", "sntp", "online", "192.0.2.1", "none", {}, {}, true}, {}, &tickets};
    auto call = [&](const char* method, const char* path, const char* body = "") {
        return web::handleApi({method, path, body}, context);
    };
    TEST_ASSERT_EQUAL(422, call("POST", "/api/v1/irrigation/preview",
        R"({"zoneId":2,"targetVolumeMl":20})").status);
    const auto preview = call("POST", "/api/v1/irrigation/preview", R"({"zoneId":2,"targetVolumeMl":284})");
    TEST_ASSERT_EQUAL(200, preview.status);
    TEST_ASSERT_NOT_EQUAL(std::string::npos, preview.body.find("\"plannedDurationMs\":10000"));
    TEST_ASSERT_EQUAL(422, call("POST", "/api/v1/irrigation/preview",
        R"({"zoneId":2,"targetVolumeMl":285})").status);
    const auto zone = call("GET", "/api/v1/zones/2");
    TEST_ASSERT_NOT_EQUAL(std::string::npos, zone.body.find("\"quickDosesMl\":[30,50,100]"));
    constexpr auto path = "/api/v1/irrigation/requests";
    constexpr auto first = R"({"requestId":"91","zoneId":2,"targetVolumeMl":284})";
    TEST_ASSERT_EQUAL(409, call("POST", path, first).status);
    TEST_ASSERT_EQUAL(201, call("POST", "/api/v1/irrigation/tickets", "{}").status);
    TEST_ASSERT_EQUAL(409, call("PUT", path, first).status);
    TEST_ASSERT_EQUAL(202, call("POST", path, first).status);
    TEST_ASSERT_EQUAL(200, call("PUT", path, first).status);
    TEST_ASSERT_EQUAL(409, call("PUT", path, R"({"requestId":"91","zoneId":2,"targetVolumeMl":50})").status);
    device.tick(3);
    device.finishPlanned();
    TEST_ASSERT_EQUAL_UINT32(1, device.pump.permits.size());
    TEST_ASSERT_EQUAL_UINT32(1, device.history.irrigation.size());
    const auto noDose = call("GET", "/api/v1/zones/2");
    TEST_ASSERT_NOT_EQUAL(std::string::npos, noDose.body.find("\"quickDosesMl\":[]"));
    device.advance(299'999, 4);
    TEST_ASSERT_EQUAL(200, call("PUT", path, first).status);
    device.runtime.automatic = false;
    device.advance(2, 4);
    constexpr auto query = "/api/v1/irrigation/requests?requestId=91";
    TEST_ASSERT_EQUAL(503, call("GET", query).status);
    TEST_ASSERT_EQUAL(503, call("PUT", path, first).status);
    device.runtime.complete(false);
    device.tick();
    const auto failed = call("PUT", path, first);
    TEST_ASSERT_EQUAL(503, failed.status);
    TEST_ASSERT_NOT_EQUAL(std::string::npos, failed.body.find("save_failed"));
    TEST_ASSERT_EQUAL(std::string::npos, failed.body.find("requestRejected"));
    device.runtime.automatic = true;
    device.advance(1'000, 4);
    TEST_ASSERT_EQUAL(404, call("GET", query).status);
    TEST_ASSERT_EQUAL(409, call("PUT", path, first).status);
    TEST_ASSERT_EQUAL(409, call("POST", path, first).status);
    TEST_ASSERT_EQUAL_UINT32(1, device.pump.permits.size());
    TEST_ASSERT_EQUAL_UINT32(1, device.history.irrigation.size());
    TEST_ASSERT_EQUAL_UINT64(1, device.engine().state().lastExecutionId);
    TEST_ASSERT_EQUAL_UINT32(284, device.engine().state().usage.back().usedMl);
    TEST_ASSERT_TRUE(tickets.issue(device.clock.ms) == 92);
    device.advance(15'000);
    TEST_ASSERT_FALSE(tickets.consume(92, device.clock.ms));
}

void test_request_lookup_waits_for_reliable_boot_recovery() {
    Rig device;
    device.configure();
    constexpr auto path = "/api/v1/irrigation/requests";
    constexpr auto query = "/api/v1/irrigation/requests?requestId=102";
    constexpr auto original = R"({"requestId":"102","zoneId":1,"targetVolumeMl":10})";
    web::RequestTickets tickets{[next = RequestId{100}]() mutable { return ++next; }};
    const web::ApiContext initial{device.app, device.clock, device.app.capabilities(), {true},
        {"device", "sntp", "online", "192.0.2.1", "none", {}, {}, true}, {}, &tickets};
    TEST_ASSERT_TRUE(tickets.issue(device.clock.ms) == 101);
    const auto rejected = web::handleApi({"POST", path, R"({"requestId":"101","zoneId":1,"targetVolumeMl":51})"}, initial);
    TEST_ASSERT_EQUAL(422, rejected.status);
    TEST_ASSERT_NOT_EQUAL(std::string::npos, rejected.body.find("single_limit"));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, rejected.body.find("\"requestRejected\":true"));
    TEST_ASSERT_TRUE(device.engine().state().manualReceipts.empty());
    TEST_ASSERT_TRUE(tickets.issue(device.clock.ms) == 102);
    TEST_ASSERT_EQUAL(202, web::handleApi({"POST", path, original}, initial).status);
    device.tick(2);
    TEST_ASSERT_TRUE(device.runtime.stored.snapshot->critical.pending.has_value());

    TestClock clock;
    TestSensors sensors(clock);
    TestPump off(device.runtime);
    off.verified = false;
    IrrigationScheduler reboot(channels(), clock, sensors, off, device.configs, device.runtime, device.history);
    const web::ApiContext recovered{reboot, clock, reboot.capabilities(), {false},
        {"device", "sntp", "online", "192.0.2.1", "none", {}, {}, true}, {}, nullptr};
    const auto assertUnavailable = [&](const char* code) {
        for (const auto& request : {web::Request{"GET", query, ""}, web::Request{"PUT", path, original}}) {
            const auto response = web::handleApi(request, recovered);
            TEST_ASSERT_EQUAL(503, response.status);
            TEST_ASSERT_NOT_EQUAL(std::string::npos, response.body.find(code));
            TEST_ASSERT_EQUAL(std::string::npos, response.body.find("requestRejected"));
        }
    };
    assertUnavailable("critical_state");
    off.verified = true;
    device.runtime.automatic = false;
    reboot.tick();
    expect(BootStatus::Initializing, reboot.irrigation());
    assertUnavailable("critical_state");
    device.runtime.complete(false);
    reboot.tick();
    assertUnavailable("save_failed");

    device.runtime.automatic = true;
    clock.ms += 1'000;
    for (int tick = 0; tick < 6; ++tick) reboot.tick();
    expect(BootStatus::Ready, reboot.irrigation());
    const auto result = web::handleApi({"GET", query, ""}, recovered);
    TEST_ASSERT_EQUAL(200, result.status);
    TEST_ASSERT_NOT_EQUAL(std::string::npos, result.body.find("\"stage\":\"ended\""));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, result.body.find("\"result\":\"unknown\""));
    const auto retry = web::handleApi({"PUT", path, original}, recovered);
    TEST_ASSERT_EQUAL(200, retry.status);
    TEST_ASSERT_EQUAL_STRING(result.body.c_str(), retry.body.c_str());
    TEST_ASSERT_TRUE(off.permits.empty());
    TEST_ASSERT_EQUAL_UINT64(1, reboot.irrigation().coreStatus()->state().lastExecutionId);
}

void test_save_allocation_failure_denies_output_and_keeps_original_receipt() {
    Rig device;
    device.configure();
    expect(Rejection::None, device.irrigation().requestGroup(88, 1, {10, 20}));
    const web::ApiContext context{device.app, device.clock, device.app.capabilities(), {true},
        {"device", "sntp", "online", "192.0.2.1", "none", {}, {}, true}, {}, nullptr};
    const auto writes = device.runtime.writes;
    for (int i = 0; i < 3; ++i) {
        const auto trace = web::handleApi({"GET", "/api/v1/diagnostics", ""}, context);
        TEST_ASSERT_EQUAL(200, trace.status);
        TEST_ASSERT_NOT_EQUAL(std::string::npos, trace.body.find(
            "\"irrigationTrace\":{\"phase\":\"preparing\",\"requestId\":\"88\",\"groupId\":1,\"executionId\":\"1\""));
    }
    TEST_ASSERT_EQUAL(writes, device.runtime.writes);
    TEST_ASSERT_EQUAL(0, device.pump.permits.size());
    TEST_ASSERT_TRUE(device.history.irrigation.empty());
    device.runtime.failAllocation = true;
    device.tick(3);
    TEST_ASSERT_TRUE(device.irrigation().runtimeSaveFailed());
    TEST_ASSERT_TRUE(device.irrigation().automaticPaused());
    TEST_ASSERT_FALSE(device.irrigation().resumeAutomatic());
    expect(Rejection::Duplicate, device.irrigation().requestGroup(88, 1, {10, 20}));
    expect(Rejection::SaveFailed, device.irrigation().requestManual(89, {2, 10}));
    TEST_ASSERT_TRUE(device.pump.permits.empty());
    TEST_ASSERT_EQUAL(writes, device.runtime.writes);
    device.advance(1'000, 5);
    TEST_ASSERT_FALSE(device.irrigation().runtimeSaveFailed());
    TEST_ASSERT_TRUE(device.pump.permits.empty());
    const auto saved = web::handleApi({"GET", "/api/v1/irrigation/requests?requestId=88", ""}, context);
    TEST_ASSERT_EQUAL(200, saved.status);
    TEST_ASSERT_NOT_EQUAL(std::string::npos, saved.body.find("\"stage\":\"ended\""));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, saved.body.find("\"result\":\"stopped\""));
    TEST_ASSERT_EQUAL(1, device.history.irrigation.size());
    TEST_ASSERT_TRUE(device.history.irrigation.front().actualDurationMs == 0);
}

void test_reboot_uses_confirmed_end_utc_without_aging_recovered_incomplete_request() {
    Rig device;
    device.configure();
    device.advance(61'000);
    expect(Rejection::None, device.irrigation().requestManual(11, {1, 10}));
    device.tick(3);
    device.finishPlanned();
    const auto end = device.runtime.stored.snapshot->receiptRetention.front().reliableEndUtc;
    TEST_ASSERT_TRUE(end.has_value());
    expect(Rejection::None, device.irrigation().requestManual(12, {2, 10}));
    device.tick(2);
    TEST_ASSERT_TRUE(device.runtime.stored.snapshot->critical.pending.has_value());

    TestClock clock;
    clock.epoch = *end + 310;
    TestSensors sensors(clock);
    TestPump off(device.runtime);
    IrrigationScheduler reboot(channels(), clock, sensors, off, device.configs, device.runtime, device.history);
    auto& runtime = reboot.irrigation();
    runtime.confirmReceiptUtc(clock.now());
    for (unsigned tick = 0; tick < 6; ++tick) reboot.tick();
    clock.ms += 59'999;
    reboot.tick();
    TEST_ASSERT_EQUAL_UINT32(2, device.runtime.stored.snapshot->critical.manualReceipts.size());
    clock.ms++;
    for (unsigned tick = 0; tick < 5; ++tick) reboot.tick();
    const auto& persisted = device.runtime.stored.snapshot->critical;
    TEST_ASSERT_EQUAL_UINT32(1, persisted.manualReceipts.size());
    TEST_ASSERT_EQUAL_UINT64(12, persisted.manualReceipts.front().requestId);
    TEST_ASSERT_EQUAL_UINT64(2, persisted.lastExecutionId);
    TEST_ASSERT_EQUAL_UINT32(2, device.history.irrigation.size());
}

void test_full_receipt_capacity_allows_sixty_four_reliably_settled_runs() {
    Rig device;
    auto config = twoPlants();
    config.zones[0].rule.dailyLimitMl = 1000;
    device.configure(config);
    for (RequestId id = 1; id <= CriticalState::maxManualReceipts; ++id) {
        expect(Rejection::None, device.irrigation().requestManual(id, {1, 10}));
        device.tick(3);
        device.finishPlanned();
    }
    const auto& before = device.runtime.stored.snapshot->critical;
    TEST_ASSERT_EQUAL_UINT32(64, before.manualReceipts.size());
    TEST_ASSERT_EQUAL_UINT32(64, device.pump.permits.size());
    TEST_ASSERT_EQUAL_UINT32(64, device.history.irrigation.size());
    TEST_ASSERT_EQUAL_UINT32(640, before.usage.front().usedMl);
    expect(Rejection::Capacity, device.irrigation().requestManual(65, {1, 10}));
    TEST_ASSERT_FALSE(device.engine().state().pending.has_value());
    TEST_ASSERT_EQUAL_UINT64(64, device.engine().state().lastExecutionId);
    TEST_ASSERT_EQUAL_UINT32(64, device.pump.permits.size());
}

void test_restore_defaults_requires_idle_durable_pause_and_keeps_other_saved_data() {
    Rig device;
    // 先在两个时区的同一自然日建立账本，保持测试只验证恢复事务。
    device.clock.epoch = referenceDay + 3 * 3'600;
    auto config = twoPlants();
    config.sampleIntervalMs = 2000;
    config.dashboardRefreshMs = 7000;
    config.historySampleIntervalMs = 8000;
    config.utcOffsetMinutes = 0;
    config.autoIrrigationWindow = {false, 60, 120};
    config.zones[0].rule.consecutiveLowReadings = 7;
    device.configure(config);
    const web::ApiContext context{device.app, device.clock, device.app.capabilities(), {true},
        {"device", "sntp", "online", "192.0.2.1", "none", {}, {}, true}, {}};
    auto restore = [&](const char* body) {
        return web::handleApi({"POST", "/api/v1/settings/restore", body}, context);
    };
    auto current = [&]() -> const SystemConfig& { return device.app.configuration().current()->config; };
    const auto writes = device.configs.writes;
    TEST_ASSERT_EQUAL(200, restore(R"({"target":"monitoring"})").status);
    TEST_ASSERT_EQUAL(writes, device.configs.writes);
    TEST_ASSERT_EQUAL(422, restore(R"({"target":"autoStartMinute","expected":"[60]"})").status);
    TEST_ASSERT_FALSE(device.irrigation().automaticPaused());
    TEST_ASSERT_EQUAL(409, restore(R"({"target":"monitoring","expected":"[9999,7000,8000]"})").status);
    TEST_ASSERT_EQUAL(writes, device.configs.writes);
    expect(Rejection::None, device.irrigation().requestManual(600, {1, 10}));
    TEST_ASSERT_EQUAL(409, restore(R"({"target":"monitoring","expected":"[2000,7000,8000]"})").status);
    TEST_ASSERT_FALSE(device.irrigation().automaticPaused());
    device.tick(3);
    device.finishPlanned();
    device.tick(4);

    constexpr auto monitoring = R"({"target":"monitoring","expected":"[2000,7000,8000]"})";
    TEST_ASSERT_EQUAL(202, restore(monitoring).status);
    TEST_ASSERT_EQUAL(writes, device.configs.writes);
    TEST_ASSERT_FALSE(device.irrigation().resumeAutomatic());
    device.tick(4);
    TEST_ASSERT_TRUE(device.runtime.stored.snapshot->critical.autoPaused);
    TEST_ASSERT_FALSE(device.irrigation().resumeAutomatic());
    device.configs.fail = true;
    TEST_ASSERT_EQUAL(503, restore(monitoring).status);
    TEST_ASSERT_EQUAL_UINT32(2000, current().sampleIntervalMs);
    TEST_ASSERT_TRUE(device.irrigation().automaticPaused());
    device.configs.fail = false;
    TEST_ASSERT_EQUAL(200, restore(monitoring).status);
    TEST_ASSERT_EQUAL_UINT32(SystemConfig{}.sampleIntervalMs, current().sampleIntervalMs);
    TEST_ASSERT_EQUAL_UINT32(SystemConfig{}.dashboardRefreshMs, current().dashboardRefreshMs);
    TEST_ASSERT_EQUAL_UINT32(SystemConfig{}.historySampleIntervalMs, current().historySampleIntervalMs);
    TEST_ASSERT_EQUAL_INT(0, current().utcOffsetMinutes);
    TEST_ASSERT_FALSE(current().autoIrrigationWindow.enabled);
    TEST_ASSERT_EQUAL_UINT32(7, current().zones[0].rule.consecutiveLowReadings);
    const auto afterMonitoring = device.configs.writes;
    TEST_ASSERT_EQUAL(200, restore(R"({"target":"sampleIntervalMs","expected":"[300000]"})").status);
    TEST_ASSERT_EQUAL(afterMonitoring, device.configs.writes);
    TEST_ASSERT_EQUAL(200, restore(R"({"target":"consecutiveLowReadings","zoneId":1,"expected":"[7]"})").status);
    TEST_ASSERT_EQUAL_UINT32(IrrigationRule{}.consecutiveLowReadings, current().zones[0].rule.consecutiveLowReadings);
    TEST_ASSERT_EQUAL(200, restore(R"({"target":"time","expected":"[0]"})").status);
    TEST_ASSERT_EQUAL(SystemConfig{}.utcOffsetMinutes, current().utcOffsetMinutes);
    device.tick(4);
    TEST_ASSERT_EQUAL_UINT32(1, device.pump.permits.size());
    TEST_ASSERT_EQUAL_UINT32(1, device.history.irrigation.size());
    TEST_ASSERT_EQUAL_UINT32(10, device.engine().state().usage.front().usedMl);
    TEST_ASSERT_EQUAL_UINT64(1, device.engine().state().lastExecutionId);
    TEST_ASSERT_EQUAL_UINT64(600, device.engine().state().manualReceipts.front().requestId);
    TEST_ASSERT_TRUE(device.irrigation().automaticPaused());
}

void test_initialization_waits_for_off_and_recovers_partial_first_use() {
    Rig device;
    device.pump.verified = false;
    device.tick(2);
    expect(BootStatus::WaitingForPumps, device.irrigation());
    TEST_ASSERT_EQUAL_UINT32(1, device.pump.stops.size());
    TEST_ASSERT_EQUAL_INT(0, device.configs.reads);
    TEST_ASSERT_EQUAL_INT(0, device.runtime.reads);
    device.pump.verified = true;
    device.configs.fail = true;
    device.tick(4);
    expect(BootStatus::Initializing, device.irrigation());
    TEST_ASSERT_TRUE(device.irrigation().initializationConfigSaveFailed());
    TEST_ASSERT_TRUE(device.runtime.stored.snapshot->initializing);
    TEST_ASSERT_EQUAL_INT(1, device.configs.writes);
    device.configs.fail = false;
    IrrigationScheduler reboot(channels(), device.clock, device.sensors, device.pump, device.configs,
                               device.runtime, device.history);
    for (int i = 0; i < 5; ++i) {
        reboot.tick();
    }
    expect(BootStatus::Ready, reboot.irrigation());
    TEST_ASSERT_FALSE(device.runtime.stored.snapshot->initializing);
    TEST_ASSERT_EQUAL_UINT32(0, reboot.configuration().current()->config.plants.size());
}

void test_bad_storage_locks_irrigation_and_does_not_erase_or_disable_monitoring() {
    for (const auto status : {LoadStatus::Missing, LoadStatus::Corrupt, LoadStatus::Incompatible, LoadStatus::ReadFailed}) {
        Rig device;
        device.runtime.stored.status = status;
        device.configs.stored = {LoadStatus::Loaded, ConfigSnapshot{twoPlants(), {2, 2, 2, 2, 1}}};
        device.clock.trusted = false;
        device.tick(4);
        expect(BootStatus::StorageUnavailable, device.irrigation());
        TEST_ASSERT_TRUE(device.irrigation().runtimeLoadStatus() == status);
        expect(Rejection::CriticalState, device.irrigation().requestManual(1, {1, 10}));
        TEST_ASSERT_EQUAL_INT(0, device.runtime.writes);
        TEST_ASSERT_EQUAL_INT(0, device.configs.writes);
        TEST_ASSERT_EQUAL_UINT32(2, device.app.monitoring().latest().soil.size());
        TEST_ASSERT_FALSE(device.history.monitoring[0].air->sampledAtUtcSeconds.has_value());
    }
    Rig device;
    device.configs.stored = {LoadStatus::Missing, {}};
    device.runtime.stored = {LoadStatus::Loaded, RuntimeSnapshot{}};
    device.tick(4);
    expect(BootStatus::StorageUnavailable, device.irrigation());
    TEST_ASSERT_TRUE(device.app.configuration().loadStatus() == LoadStatus::Missing);
    TEST_ASSERT_TRUE(device.app.monitoring().latest().air.has_value());
    TEST_ASSERT_TRUE(device.pump.permits.empty());
}

void test_boot_rejects_a_config_snapshot_with_old_accounting_bindings() {
    Rig device;
    device.configure();
    expect(Rejection::None, device.irrigation().requestManual(1, {1, 10}));
    device.tick(2);
    device.finishPlanned();
    auto& config = device.configs.stored.snapshot->config;
    std::swap(config.pumps[0].channel, config.pumps[1].channel);
    IrrigationScheduler reboot(channels(), device.clock, device.sensors, device.pump, device.configs,
                               device.runtime, device.history);
    reboot.tick();
    expect(BootStatus::AccountingBindingConflict, reboot.irrigation());
    expect(Rejection::CriticalState, reboot.irrigation().requestManual(2, {1, 10}));
    TEST_ASSERT_EQUAL_UINT32(10, device.runtime.stored.snapshot->critical.usage[0].usedMl);
}

void test_reboot_settles_unknown_once_without_continuing_group() {
    Rig device;
    device.configure();
    device.irrigation().stopAll();
    device.tick(3);
    expect(Rejection::None, device.irrigation().requestGroup(30, 1, {10, 20}));
    device.tick(2);
    const auto pending = device.runtime.stored.snapshot->critical.pending;
    TEST_ASSERT_TRUE(pending.has_value());

    TestPump poweredOff(device.runtime);
    IrrigationScheduler reboot(channels(), device.clock, device.sensors, poweredOff, device.configs,
                               device.runtime, device.history);
    for (int i = 0; i < 7; ++i) {
        reboot.tick();
    }
    expect(BootStatus::Ready, reboot.irrigation());
    TEST_ASSERT_TRUE(reboot.irrigation().automaticPaused());
    TEST_ASSERT_TRUE(reboot.irrigation().fault() == Fault::UnknownDelivery);
    TEST_ASSERT_TRUE(poweredOff.permits.empty());
    TEST_ASSERT_EQUAL_UINT32(10, device.runtime.stored.snapshot->critical.usage[0].usedMl);
    const auto duplicate = reboot.irrigation().requestGroup(30, 1, {10, 20});
    expect(Rejection::Duplicate, duplicate);
    TEST_ASSERT_TRUE(duplicate.previousResult == IrrigationResult::Unknown);
    TEST_ASSERT_EQUAL_UINT32(1, device.history.irrigation.size());
    TEST_ASSERT_EQUAL_UINT64(pending->executionId, device.history.irrigation[0].executionId);
    TEST_ASSERT_FALSE(device.history.irrigation[0].actualDurationMs.has_value());
    TEST_ASSERT_FALSE(device.history.irrigation[0].estimatedVolumeMl.has_value());

    IrrigationScheduler secondBoot(channels(), device.clock, device.sensors, poweredOff, device.configs,
                                   device.runtime, device.history);
    secondBoot.tick();
    TEST_ASSERT_EQUAL_UINT32(10, device.runtime.stored.snapshot->critical.usage[0].usedMl);
    TEST_ASSERT_EQUAL_UINT32(1, device.history.irrigation.size());
}

void test_history_failure_cannot_delay_stop_or_reverse_reliable_quota() {
    Rig device;
    device.configure();
    device.history.failIrrigation = true;
    device.history.failMonitoring = true;
    expect(Rejection::None, device.irrigation().requestManual(21, {1, 10}));
    device.tick(2);
    TEST_ASSERT_TRUE(device.pump.activate(device.clock.now()));
    device.tick(2);
    device.advance(200);
    device.irrigation().stopAll();
    TEST_ASSERT_EQUAL_UINT64(0, device.pump.stops.back().executionId);
    TEST_ASSERT_TRUE(device.history.irrigation.empty());
    device.pump.measured(device.clock.ms, true);
    device.tick(5);
    TEST_ASSERT_TRUE(device.irrigation().historyWriteFailed());
    TEST_ASSERT_EQUAL_UINT32(2, device.runtime.stored.snapshot->critical.usage[0].usedMl);
    device.clock.trusted = false;
    device.advance(300'000, 3);
    TEST_ASSERT_TRUE(device.app.monitoring().historyWriteFailed());
    TEST_ASSERT_FALSE(device.app.monitoring().latest().air->sampledAtUtcSeconds.has_value());
    expect(Rejection::InvalidTime, device.irrigation().requestManual(22, {2, 10}));
    TEST_ASSERT_EQUAL_UINT32(1, device.history.irrigation.size());
}

}  // namespace

void setUp() {}
void tearDown() {}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_two_plants_from_reliable_configuration_to_monitored_manual_delivery);
    RUN_TEST(test_device_web_rejects_delivery_but_allows_preparation_and_priority_stop);
    RUN_TEST(test_device_web_refuses_pump_requests_until_initialized_and_reports_failure);
    RUN_TEST(test_device_boot_pause_blocks_saved_automatic_rules_but_allows_web_manual_delivery);
    RUN_TEST(test_device_web_separates_ap_from_station_and_requires_same_origin_writes);
    RUN_TEST(test_firmware_upload_headers_preserve_regular_body_limit_and_origin_rules);
    RUN_TEST(test_firmware_stream_requires_valid_complete_image_before_selecting_slot);
    RUN_TEST(test_firmware_maintenance_requires_durable_pause_and_preserves_priority_stop);
    RUN_TEST(test_schedule_is_independent_of_collection_and_resolves_conflicts_by_zone);
    RUN_TEST(test_second_scheduled_zone_runs_after_a_sixty_second_delivery);
    RUN_TEST(test_automation_api_reports_time_from_device_clock_and_previous_collection);
    RUN_TEST(test_smart_rejects_cached_and_failed_samples_and_restarts_after_config_change);
    RUN_TEST(test_auto_window_leaves_monitoring_history_and_manual_independent);
    RUN_TEST(test_config_validation_atomic_save_watermarks_and_accounting_bindings);
    RUN_TEST(test_cooling_survives_daily_rollover_channel_swap_and_reuse);
    RUN_TEST(test_stop_cancels_dispatched_permit_and_ignores_repeated_events);
    RUN_TEST(test_physically_started_before_revocation_is_accounted_with_actual_stop_time);
    RUN_TEST(test_async_reservation_rechecks_schedule_when_window_closes);
    RUN_TEST(test_group_waits_for_reliable_members_cancels_on_fault_and_retries_after_removed_config);
    RUN_TEST(test_reservation_save_failure_and_old_ack_cannot_start_pump);
    RUN_TEST(test_stop_during_save_requires_new_durable_pause_and_settlement);
    RUN_TEST(test_pause_resume_and_fault_clear_require_durable_state_and_off_confirmation);
    RUN_TEST(test_receipt_capacity_age_starts_at_reliable_end_and_purge_must_persist);
    RUN_TEST(test_reboot_preserves_receipts_when_saved_time_is_ahead);
    RUN_TEST(test_device_ticket_expiry_and_replay_after_durable_purge);
    RUN_TEST(test_request_lookup_waits_for_reliable_boot_recovery);
    RUN_TEST(test_save_allocation_failure_denies_output_and_keeps_original_receipt);
    RUN_TEST(test_reboot_uses_confirmed_end_utc_without_aging_recovered_incomplete_request);
    RUN_TEST(test_full_receipt_capacity_allows_sixty_four_reliably_settled_runs);
    RUN_TEST(test_restore_defaults_requires_idle_durable_pause_and_keeps_other_saved_data);
    RUN_TEST(test_initialization_waits_for_off_and_recovers_partial_first_use);
    RUN_TEST(test_bad_storage_locks_irrigation_and_does_not_erase_or_disable_monitoring);
    RUN_TEST(test_boot_rejects_a_config_snapshot_with_old_accounting_bindings);
    RUN_TEST(test_reboot_settles_unknown_once_without_continuing_group);
    RUN_TEST(test_history_failure_cannot_delay_stop_or_reverse_reliable_quota);
    return UNITY_END();
}
