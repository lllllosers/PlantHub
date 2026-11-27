#include <unity.h>

#include <cstdio>
#include <limits>

#include "../test_application/Simulation.h"
#include "platform/storage/HistoryFormat.h"
#include "platform/storage/RuntimeSave.h"

namespace {

using namespace planthub::application;
using namespace planthub::core;
using namespace planthub::platform;

ConfigSnapshot completeConfig(EntityId count) {
    const auto base = simulation::twoPlants();
    ConfigSnapshot snapshot;
    auto& config = snapshot.config;
    config.sampleIntervalMs = 301'001;
    config.dashboardRefreshMs = 4'321;
    config.historySampleIntervalMs = 456'789;
    config.monitoringRetentionDays = 15;
    config.irrigationRetentionDays = 91;
    config.utcOffsetMinutes = -465;
    config.autoIrrigationWindow = {false, 0, 1440};
    IrrigationGroup group{7, "Balcony", {}};
    for (EntityId id = 1; id <= count; ++id) {
        const auto name = "阳台 " + std::to_string(id);
        const auto channel = static_cast<LogicalChannel>(id);
        config.plants.push_back({id, name, id == 1 || id % 2 == 0, id, id});
        config.soilSensors.push_back({id, name, channel, SoilCalibration{-123, 899}});
        config.pumps.push_back({id, name, channel, 600.25f, 120, 12'000});
        auto rule = base.zones.front().rule;
        rule.mode = id % 2 == 0 ? AutoMode::Scheduled : AutoMode::Smart;
        rule.lowMoisturePercent = 0;
        rule.schedule = {{0, 5}, {420, {}}, {1250, 14}};
        config.zones.push_back({id, name, id, id == 1 || id % 2 == 0 ? std::optional{id} : std::nullopt, rule});
        group.zoneIds.insert(group.zoneIds.begin(), id);
    }
    config.groups.push_back(group);
    snapshot.allocated = {count + 10, count + 11, count + 12, count + 13, 8};
    return snapshot;
}

ChannelCapabilities channelsFor(EntityId count) {
    ChannelCapabilities channels;
    for (LogicalChannel channel = 1; channel <= count; ++channel) {
        channels.soilChannels.push_back(channel);
        channels.pumpChannels.push_back(channel);
    }
    return channels;
}

constexpr RequestId highRequest = 0xf123456789abcdefULL;
constexpr ExecutionId highExecution = 0xfedcba9876543210ULL;
constexpr UtcSeconds highUtc = 8'700'000'000'000'001'001;

RuntimeSnapshot typicalRuntime() {
    RuntimeSnapshot snapshot;
    auto& state = snapshot.critical;
    state.date = QuotaDate{20001, -465, 0, true};
    state.usage = {{1, 1, 0}, {2, 2, 42}};
    state.pending = IrrigationPlan{highExecution, {highRequest, IrrigationSource::Manual, {2, 10}, {}},
                                   2, 2, 601.5f, 997, 5000, 20001};
    state.lastExecutionId = highExecution;
    state.recentlyWateredZones = {42, 1};
    state.recentlyUsedChannels = {1};
    state.manualReceipts = {
        {highRequest - 1, 0, {{1, 10}}, RequestStage::Ended, IrrigationResult::Completed},
        {highRequest, 0, {{2, 10}}, RequestStage::Accepted, IrrigationResult::Unknown},
    };
    snapshot.receiptRetention = {{highRequest - 1, -highUtc}};
    state.autoPaused = true;
    state.fault = Fault::Device;
    return snapshot;
}

RuntimeSnapshot groupRuntime(std::size_t members) {
    auto snapshot = typicalRuntime();
    auto& state = snapshot.critical;
    state.pending = IrrigationPlan{highExecution, {0, IrrigationSource::Smart, {2, 10}, Trigger{20001, 421, 99}},
                                   2, 2, 601.5f, 997, 5000, 20001};
    state.manualReceipts.clear();
    snapshot.receiptRetention.clear();
    for (RequestId i = 0; i < CriticalState::maxManualReceipts; ++i) {
        ManualReceipt receipt{highRequest + i, 91, {}, RequestStage::Ended, IrrigationResult::Stopped};
        for (auto zone = static_cast<EntityId>(members); zone > 0; --zone) {
            receipt.doses.push_back({zone, 10 + zone});
        }
        state.manualReceipts.push_back(std::move(receipt));
        snapshot.receiptRetention.push_back({highRequest + i, i % 2 ? std::optional{highUtc} : std::nullopt});
    }
    return snapshot;
}

void verifyBytes(const SnapshotBytes& before, const SnapshotBytes& after) {
    TEST_ASSERT_EQUAL_UINT(before.size(), after.size());
    TEST_ASSERT_EQUAL_UINT8_ARRAY(before.data(), after.data(), before.size());
}

void test_complete_config_and_expanded_config_round_trip() {
    for (const auto count : {2u, 7u, 12u}) {
        const auto original = completeConfig(count);
        const auto encoded = encodeConfig(original);
        TEST_ASSERT_TRUE(encoded.has_value());
        const auto result = decodeConfig(*encoded);
        TEST_ASSERT_TRUE(result.status == LoadStatus::Loaded && result.snapshot);
        const auto& snapshot = *result.snapshot;
        TEST_ASSERT_EQUAL_UINT(count, snapshot.config.plants.size());
        TEST_ASSERT_EQUAL_STRING(original.config.plants.front().name.c_str(), snapshot.config.plants.front().name.c_str());
        TEST_ASSERT_EQUAL_INT(-123, snapshot.config.soilSensors.front().calibration->dryRaw);
        TEST_ASSERT_EQUAL_FLOAT(600.25f, *snapshot.config.pumps.front().flowMlPerMin);
        TEST_ASSERT_EQUAL_FLOAT(0.0f, *snapshot.config.zones.front().rule.lowMoisturePercent);
        TEST_ASSERT_FALSE(snapshot.config.zones.front().rule.schedule[1].targetVolumeMl.has_value());
        TEST_ASSERT_EQUAL_UINT(count, snapshot.config.groups.front().zoneIds.front());
        TEST_ASSERT_EQUAL_UINT(count + 12, snapshot.allocated.pumps);
        TEST_ASSERT_TRUE(validateConfig(snapshot.config, channelsFor(count)).error == ConfigError::None);
        verifyBytes(*encoded, *encodeConfig(snapshot));
    }
}

void test_runtime_round_trip_preserves_pending_accounting_and_independent_cooling() {
    const auto original = typicalRuntime();
    const auto bytes = encodeRuntime(original);
    TEST_ASSERT_TRUE(bytes.has_value());
    const auto result = decodeRuntime(*bytes);
    TEST_ASSERT_TRUE(result.status == LoadStatus::Loaded && result.snapshot);
    const auto& snapshot = *result.snapshot;
    const auto& state = snapshot.critical;
    TEST_ASSERT_EQUAL_UINT64(highExecution, state.lastExecutionId);
    TEST_ASSERT_EQUAL_UINT64(highExecution, state.pending->executionId);
    TEST_ASSERT_EQUAL_UINT64(highRequest, state.pending->request.requestId);
    TEST_ASSERT_EQUAL_INT64(-highUtc, *snapshot.receiptRetention.front().reliableEndUtc);
    TEST_ASSERT_EQUAL_UINT(0, *state.date->consumedThroughMinute);
    TEST_ASSERT_TRUE(state.date->schedulesSuspended);
    TEST_ASSERT_TRUE(state.autoPaused && state.fault == Fault::Device);
    TEST_ASSERT_EQUAL_UINT32_ARRAY(original.critical.recentlyWateredZones.data(), state.recentlyWateredZones.data(), 2);
    TEST_ASSERT_EQUAL_UINT(1, state.recentlyUsedChannels.size());
    TEST_ASSERT_EQUAL_UINT(1, state.recentlyUsedChannels.front());
    verifyBytes(*bytes, *encodeRuntime(snapshot));
    const Irrigation recovered(channelsFor(2), Recovery::Loaded, 10, state);
    TEST_ASSERT_TRUE(recovered.recoveryStatus() == Recovery::Loaded);
    TEST_ASSERT_TRUE(recovered.state().fault == Fault::UnknownDelivery);
    TEST_ASSERT_FALSE(recovered.state().pending.has_value());
}

void test_eight_group_receipts_and_retention_preserve_order_and_time_precision() {
    const auto original = groupRuntime(12);
    const auto bytes = encodeRuntime(original);
    const auto result = decodeRuntime(*bytes);
    TEST_ASSERT_TRUE(result.status == LoadStatus::Loaded && result.snapshot);
    const auto& snapshot = *result.snapshot;
    const auto& state = snapshot.critical;
    TEST_ASSERT_EQUAL_UINT(8, state.manualReceipts.size());
    TEST_ASSERT_EQUAL_UINT(8, snapshot.receiptRetention.size());
    TEST_ASSERT_EQUAL_UINT64(0, state.pending->request.trigger->sampleMs);
    TEST_ASSERT_EQUAL_INT64(20001, state.pending->request.trigger->day);
    TEST_ASSERT_EQUAL_UINT(421, state.pending->request.trigger->minute);
    for (std::size_t i = 0; i < state.manualReceipts.size(); ++i) {
        TEST_ASSERT_EQUAL_UINT64(highRequest + i, state.manualReceipts[i].requestId);
        TEST_ASSERT_EQUAL_UINT(12, state.manualReceipts[i].doses.size());
        TEST_ASSERT_EQUAL_UINT(12, state.manualReceipts[i].doses.front().zoneId);
        TEST_ASSERT_EQUAL_UINT(1, state.manualReceipts[i].doses.back().zoneId);
        TEST_ASSERT_EQUAL_UINT64(highRequest + i, snapshot.receiptRetention[i].requestId);
        TEST_ASSERT_EQUAL(i % 2 != 0, snapshot.receiptRetention[i].reliableEndUtc.has_value());
        if (i % 2) {
            TEST_ASSERT_EQUAL_INT64(highUtc, *snapshot.receiptRetention[i].reliableEndUtc);
        }
    }
    verifyBytes(*bytes, *encodeRuntime(snapshot));
    TEST_ASSERT_TRUE(Irrigation(channelsFor(12), Recovery::Loaded, 10, state).recoveryStatus() == Recovery::Loaded);
}

void reseal(SnapshotBytes& bytes) {
    // 反射 CRC-32 的逐位参考计算，测试可隔离内部字段错误与外层校验错误。
    std::uint32_t crc = 0xffffffff;
    for (std::size_t i = 0; i + 4 < bytes.size(); ++i) {
        for (int bit = 0; bit < 8; ++bit) {
            const bool flip = ((crc ^ (bytes[i] >> bit)) & 1) != 0;
            crc >>= 1;
            if (flip) {
                crc ^= 0xedb88320;
            }
        }
    }
    for (std::size_t i = 0; i < 4; ++i) {
        bytes[bytes.size() - 4 + i] = static_cast<std::uint8_t>(~crc >> (8 * i));
    }
}

void test_bad_snapshot_envelopes_and_invalid_format() {
    const auto valid = *encodeConfig({});
    auto bytes = valid;
    bytes.pop_back();
    TEST_ASSERT_TRUE(decodeConfig(bytes).status == LoadStatus::Corrupt);
    bytes = valid;
    bytes.back() ^= 1;
    TEST_ASSERT_TRUE(decodeConfig(bytes).status == LoadStatus::Corrupt);
    bytes = valid;
    bytes[8] ^= 1;
    reseal(bytes);
    TEST_ASSERT_TRUE(decodeConfig(bytes).status == LoadStatus::Corrupt);
    bytes = valid;
    bytes[4] = 2;
    reseal(bytes);
    TEST_ASSERT_TRUE(decodeConfig(bytes).status == LoadStatus::Incompatible);
    bytes = valid;
    bytes[38] = 2;  // 自动灌溉时段开关。
    reseal(bytes);
    TEST_ASSERT_TRUE(decodeConfig(bytes).status == LoadStatus::Corrupt);
    bytes = valid;
    bytes[63] = 255;  // 配置植物数与剩余负载不符。
    reseal(bytes);
    TEST_ASSERT_TRUE(decodeConfig(bytes).status == LoadStatus::Corrupt);
    ConfigSnapshot unknownConfig;
    unknownConfig.config.schemaVersion = 2;
    TEST_ASSERT_TRUE(decodeConfig(*encodeConfig(unknownConfig)).status == LoadStatus::Incompatible);
    TEST_ASSERT_TRUE(decodeRuntime(valid).status == LoadStatus::Corrupt);
    auto runtime = *encodeRuntime({});
    runtime[13] = 2;  // 额度日期 optional 的存在标志。
    reseal(runtime);
    TEST_ASSERT_TRUE(decodeRuntime(runtime).status == LoadStatus::Corrupt);
    runtime = *encodeRuntime({});
    runtime[runtime.size() - 5] = 0xff;
    reseal(runtime);
    TEST_ASSERT_TRUE(decodeRuntime(runtime).status == LoadStatus::Corrupt);
}

void test_write_rejects_names_payload_and_receipts_beyond_capacity() {
    auto config = completeConfig(2);
    config.config.plants.front().name = std::string(256, 'a');
    TEST_ASSERT_FALSE(encodeConfig(config).has_value());
    config = completeConfig(12);
    config.config.zones.front().rule.schedule.clear();
    for (std::uint16_t minute = 0; minute < 1440; ++minute) {
        config.config.zones.front().rule.schedule.push_back({minute, 5});
    }
    TEST_ASSERT_TRUE(validateConfig(config.config, channelsFor(12)).error == ConfigError::None);
    TEST_ASSERT_FALSE(encodeConfig(config).has_value());
    auto runtime = groupRuntime(12);
    runtime.critical.manualReceipts.push_back(runtime.critical.manualReceipts.back());
    TEST_ASSERT_FALSE(encodeRuntime(runtime).has_value());
    runtime.critical.manualReceipts.pop_back();
    runtime.critical.manualReceipts.front().doses.resize(17);
    TEST_ASSERT_FALSE(encodeRuntime(runtime).has_value());
}

void test_first_use_requires_an_intact_initializing_seed_and_untouched_config() {
    RuntimeSnapshot seed;
    seed.initializing = true;
    seed.critical.autoPaused = true;
    const auto recovered = decodeRuntime(*encodeRuntime(seed));
    TEST_ASSERT_TRUE(mayInitializeConfig(true, recovered));
    TEST_ASSERT_FALSE(mayInitializeConfig(false, recovered));
    seed.initializing = false;
    TEST_ASSERT_FALSE(mayInitializeConfig(true, decodeRuntime(*encodeRuntime(seed))));
    for (const auto status : {LoadStatus::FirstUse, LoadStatus::Missing, LoadStatus::Corrupt,
                              LoadStatus::Incompatible, LoadStatus::ReadFailed}) {
        TEST_ASSERT_FALSE(mayInitializeConfig(true, {status, {}}));
    }
}

void test_authorized_seed_enters_application_initialization_but_operational_loss_does_not() {
    simulation::Rig fresh;
    RuntimeSnapshot seed;
    seed.initializing = true;
    fresh.runtime.stored = decodeRuntime(*encodeRuntime(seed));
    TEST_ASSERT_TRUE(mayInitializeConfig(true, fresh.runtime.stored));
    fresh.configs.stored = {LoadStatus::FirstUse, {}};
    fresh.tick(6);
    TEST_ASSERT_TRUE(fresh.irrigation().bootStatus() == BootStatus::Ready);
    TEST_ASSERT_EQUAL(1, fresh.configs.writes);
    TEST_ASSERT_FALSE(fresh.runtime.stored.snapshot->initializing);

    simulation::Rig lostConfig;
    lostConfig.runtime.stored = fresh.runtime.stored;
    TEST_ASSERT_FALSE(mayInitializeConfig(true, lostConfig.runtime.stored));
    lostConfig.configs.stored = {LoadStatus::Missing, {}};
    lostConfig.tick(6);
    TEST_ASSERT_TRUE(lostConfig.irrigation().bootStatus() == BootStatus::StorageUnavailable);
    TEST_ASSERT_EQUAL(0, lostConfig.configs.writes);
    TEST_ASSERT_EQUAL(0, lostConfig.runtime.writes);
    TEST_ASSERT_TRUE(lostConfig.pump.permits.empty());
}

void test_one_save_owns_bytes_until_its_original_completion_is_taken() {
    RuntimeSave saves;
    auto snapshot = typicalRuntime();
    TEST_ASSERT_TRUE(saves.submit(highExecution, snapshot, true));
    snapshot.critical.lastExecutionId = 42;
    TEST_ASSERT_FALSE(saves.submit(2, snapshot, true));
    TEST_ASSERT_FALSE(saves.poll().has_value());
    int calls = 0;
    saves.write([&](const SnapshotBytes& bytes) {
        ++calls;
        TEST_ASSERT_EQUAL_UINT64(highExecution, decodeRuntime(bytes).snapshot->critical.lastExecutionId);
        TEST_ASSERT_FALSE(saves.poll().has_value());
        TEST_ASSERT_FALSE(saves.submit(2, snapshot, true));
        return true;
    });
    saves.write([&](const auto&) { ++calls; return false; });
    TEST_ASSERT_EQUAL(1, calls);
    TEST_ASSERT_FALSE(saves.submit(2, snapshot, true));
    const auto result = saves.poll();
    TEST_ASSERT_TRUE(result.has_value() && result->reliable);
    TEST_ASSERT_EQUAL_UINT64(highExecution, result->id);
    TEST_ASSERT_FALSE(saves.poll().has_value());
    TEST_ASSERT_TRUE(saves.submit(2, snapshot, true));
}

void test_write_failure_and_unavailable_worker_complete_with_failure() {
    RuntimeSave saves;
    TEST_ASSERT_TRUE(saves.submit(3, typicalRuntime(), true));
    saves.write([](const auto&) { return false; });
    const auto failed = saves.poll();
    TEST_ASSERT_TRUE(failed.has_value() && !failed->reliable);
    TEST_ASSERT_EQUAL_UINT64(3, failed->id);
    TEST_ASSERT_TRUE(saves.submit(4, {}, false));
    saves.write([](const auto&) { TEST_FAIL_MESSAGE("unavailable writer invoked"); return true; });
    const auto unavailable = saves.poll();
    TEST_ASSERT_TRUE(unavailable.has_value() && !unavailable->reliable);
    TEST_ASSERT_EQUAL_UINT64(4, unavailable->id);
    auto oversized = groupRuntime(16);
    oversized.critical.manualReceipts.push_back({});
    TEST_ASSERT_TRUE(saves.submit(5, oversized, true));
    const auto rejected = saves.poll();
    TEST_ASSERT_TRUE(rejected.has_value() && !rejected->reliable);
    TEST_ASSERT_EQUAL_UINT64(5, rejected->id);
}

void test_history_uses_original_sample_time_and_distinguishes_zero_from_missing() {
    const auto soil = monitoringCsv({9876543212345678ULL, {}, SoilReading{42, 0, {}, ReadingStatus::Stale}});
    TEST_ASSERT_EQUAL_STRING("9876543212345678,,soil,42,0,,stale,,,\n", soil->c_str());
    const auto air = monitoringCsv({98, highUtc, AirReading{0.0f, {}, 1.25f, ReadingStatus::Valid}});
    TEST_ASSERT_EQUAL_STRING("98,8700000000000001001,air,,,,valid,0,,1.25\n", air->c_str());
    const auto invalid = monitoringCsv({99, {}, AirReading{std::numeric_limits<float>::quiet_NaN(),
                                        -std::numeric_limits<float>::infinity(), {}, ReadingStatus::Invalid}});
    TEST_ASSERT_EQUAL_STRING("99,,air,,,,invalid,nan,-inf,\n", invalid->c_str());
    const auto irrigation = irrigationCsv({11, 20, IrrigationSource::Smart, 100, 1.25f, 0, {}, {},
                                            IrrigationResult::Stopped, highExecution, StopReason::Manual});
    const auto expected = std::to_string(highExecution) + ",11,20,smart,100,1.25,0,,,stopped,manual\n";
    TEST_ASSERT_EQUAL_STRING(expected.c_str(), irrigation->c_str());
    TEST_ASSERT_TRUE(historyHeader(HistoryKind::Monitoring).find("raw_adc_counts") != std::string_view::npos);
    TEST_ASSERT_TRUE(historyHeader(HistoryKind::Irrigation).find("actual_duration_ms") != std::string_view::npos);
}

void test_history_filename_and_full_day_retention_boundaries() {
    TEST_ASSERT_EQUAL_STRING("untimed.csv", historyFilename({})->c_str());
    TEST_ASSERT_EQUAL_STRING("1969-12-31.csv", historyFilename(-1)->c_str());
    TEST_ASSERT_EQUAL_STRING("1970-01-01.csv", historyFilename(0)->c_str());
    TEST_ASSERT_EQUAL_STRING("2000-02-29.csv", historyFilename(951782400)->c_str());
    TEST_ASSERT_FALSE(historyFilename(std::numeric_limits<UtcSeconds>::max()).has_value());
    TEST_ASSERT_FALSE(historyFileDay("1900-02-29.csv").has_value());
    TEST_ASSERT_FALSE(historyFileDay("../2025-01-01.csv").has_value());
    TEST_ASSERT_FALSE(historyFileDay("2025-01-01.csv.tmp").has_value());
    TEST_ASSERT_FALSE(historyFileDay(untimedFile).has_value());
    const auto today = *historyFileDay("2000-02-29.csv");
    TEST_ASSERT_EQUAL_INT64(today, localTime(951782400, 0)->day);
    TEST_ASSERT_FALSE(historyExpired(today + 1, today, 14));
    TEST_ASSERT_FALSE(historyExpired(today - 13, today, 14));
    TEST_ASSERT_TRUE(historyExpired(today - 14, today, 14));
    TEST_ASSERT_FALSE(historyExpired(today - 89, today, 90));
    TEST_ASSERT_TRUE(historyExpired(today - 90, today, 90));
}

void test_cleanup_clock_rejects_absent_time_rollback_and_discontinuous_jumps() {
    HistoryClock clock;
    constexpr UtcSeconds base = 86400;
    TEST_ASSERT_FALSE(clock.observe({1, {}}).has_value());
    TEST_ASSERT_FALSE(clock.observe({10, base}).has_value());
    TEST_ASSERT_FALSE(clock.observe({60'009, base + 59}).has_value());
    TEST_ASSERT_EQUAL_INT64(1, *clock.observe({60'010, base + 60}));
    TEST_ASSERT_FALSE(clock.observe({61'010, base - 1}).has_value());
    TEST_ASSERT_FALSE(clock.observe({62'010, base + 62}).has_value());
    TEST_ASSERT_FALSE(clock.observe({63'010, base + 3 * 86400}).has_value());
    TEST_ASSERT_EQUAL_INT64(4, *clock.observe({123'010, base + 3 * 86400 + 60}));
    TEST_ASSERT_FALSE(clock.observe({120'000, base + 3 * 86400 + 60}).has_value());
    TEST_ASSERT_FALSE(clock.observe({124'010, {}}).has_value());
}

void test_capacity_fixtures_measure_formal_encoding() {
    auto runtime = typicalRuntime();
    auto noCooling = runtime;
    noCooling.critical.recentlyWateredZones.clear();
    noCooling.critical.recentlyUsedChannels.clear();
    auto maxState = groupRuntime(16);
    maxState.critical.usage.clear();
    maxState.critical.recentlyWateredZones.clear();
    maxState.critical.recentlyUsedChannels.clear();
    for (LogicalChannel id = 1; id <= 16; ++id) {
        maxState.critical.usage.push_back({id, id, 650});
        maxState.critical.recentlyWateredZones.push_back(id);
        maxState.critical.recentlyUsedChannels.push_back(id);
    }
    for (auto& stamp : maxState.receiptRetention) {
        stamp.reliableEndUtc = highUtc;
    }
    const auto maxBytes = encodeRuntime(maxState);
    TEST_ASSERT_TRUE(maxBytes.has_value());
    TEST_ASSERT_TRUE(Irrigation(channelsFor(16), Recovery::Loaded, 10, maxState.critical)
                         .recoveryStatus() == Recovery::Loaded);
    const auto grouped = groupRuntime(12);
    auto withoutReceipts = grouped;
    withoutReceipts.critical.manualReceipts.clear();
    withoutReceipts.receiptRetention.clear();
    char report[224];
    std::snprintf(report, sizeof(report),
        "Snapshot bytes: defaults=%zu plants2=%zu plants7=%zu plants12=%zu runtime=%zu "
        "r08=%zu group12x8=%zu receipt_delta=%zu runtime16=%zu",
        encodeConfig({})->size(), encodeConfig(completeConfig(2))->size(), encodeConfig(completeConfig(7))->size(),
        encodeConfig(completeConfig(12))->size(), encodeRuntime(runtime)->size(),
        encodeRuntime(runtime)->size() - encodeRuntime(noCooling)->size(), encodeRuntime(grouped)->size(),
        encodeRuntime(grouped)->size() - encodeRuntime(withoutReceipts)->size(), maxBytes->size());
    TEST_MESSAGE(report);
    TEST_ASSERT_TRUE(maxBytes->size() < maxRuntimeBytes);
}

}  // namespace

void setUp() {}
void tearDown() {}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_complete_config_and_expanded_config_round_trip);
    RUN_TEST(test_runtime_round_trip_preserves_pending_accounting_and_independent_cooling);
    RUN_TEST(test_eight_group_receipts_and_retention_preserve_order_and_time_precision);
    RUN_TEST(test_bad_snapshot_envelopes_and_invalid_format);
    RUN_TEST(test_write_rejects_names_payload_and_receipts_beyond_capacity);
    RUN_TEST(test_first_use_requires_an_intact_initializing_seed_and_untouched_config);
    RUN_TEST(test_authorized_seed_enters_application_initialization_but_operational_loss_does_not);
    RUN_TEST(test_one_save_owns_bytes_until_its_original_completion_is_taken);
    RUN_TEST(test_write_failure_and_unavailable_worker_complete_with_failure);
    RUN_TEST(test_history_uses_original_sample_time_and_distinguishes_zero_from_missing);
    RUN_TEST(test_history_filename_and_full_day_retention_boundaries);
    RUN_TEST(test_cleanup_clock_rejects_absent_time_rollback_and_discontinuous_jumps);
    RUN_TEST(test_capacity_fixtures_measure_formal_encoding);
    return UNITY_END();
}
