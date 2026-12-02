#include <unity.h>

#include <array>
#include <cstdio>
#include <limits>

#include "../test_application/Simulation.h"
#include "platform/storage/HistoryFormat.h"
#include "platform/storage/MonitoringHistory.h"
#include "core/irrigation/Schedule.h"
#include "platform/storage/RuntimeSave.h"
#include "platform/storage/SnapshotTransaction.h"

namespace {

using namespace planthub::application;
using namespace planthub::core;
using namespace planthub::platform;
using Kind = SnapshotKind;
using Bank = SnapshotBank;

// 模拟各持久步骤完成前后的可见数据。交易顺序和重启选择由正式代码决定。
struct StorageImage : SnapshotStorage {
    enum class Cut { None, BeforeCandidate, TornCandidate, CandidateCommitFailed, BeforeSelection, SelectionUnconfirmed };
    struct Slot {
        LoadResult<Bank> selected{LoadStatus::Missing, {}};
        std::array<std::optional<SnapshotBytes>, 2> data;
    };

    Slot& slot(Kind kind) { return slots[kind == Kind::Config ? 0 : 1]; }
    std::optional<SnapshotBytes>& payload(Kind kind, Bank bank) { return slot(kind).data[bank == Bank::A ? 0 : 1]; }

    LoadResult<Bank> selection(Kind kind) override { return slot(kind).selected; }
    LoadResult<SnapshotBytes> read(Kind kind, Bank bank) override {
        const auto& bytes = payload(kind, bank);
        return {bytes ? LoadStatus::Loaded : LoadStatus::Missing, bytes};
    }
    bool discard(Kind kind, Bank bank) override {
        TEST_ASSERT_TRUE(slot(kind).selected.snapshot != bank);
        payload(kind, bank).reset();
        return true;
    }
    bool stage(Kind kind, Bank bank, const SnapshotBytes& bytes) override {
        TEST_ASSERT_TRUE(slot(kind).selected.snapshot != bank);
        if (cut == Cut::BeforeCandidate) {
            return false;
        }
        auto& staged = payload(kind, bank);
        staged = bytes;
        if (cut == Cut::TornCandidate) {
            staged->pop_back();
        }
        return cut != Cut::TornCandidate && cut != Cut::CandidateCommitFailed;
    }
    bool select(Kind kind, Bank bank) override {
        if (cut == Cut::BeforeSelection) {
            return false;
        }
        slot(kind).selected = {LoadStatus::Loaded, bank};
        return cut != Cut::SelectionUnconfirmed;
    }

    std::array<Slot, 2> slots;
    Cut cut = Cut::None;
};

using Cut = StorageImage::Cut;
constexpr auto unselectedCandidateCuts = {Cut::BeforeCandidate, Cut::TornCandidate,
                                          Cut::CandidateCommitFailed, Cut::BeforeSelection};

void test_monitoring_query_reads_only_requested_days_and_breaks_gaps() {
    const auto day = *parseCalendarDate("2024-02-29") * secondsPerDay;
    const auto end = day + 1800;
    std::string csv(historyHeader(HistoryKind::Monitoring));
    const auto add = [&](UtcSeconds utc, EntityId sensor, std::optional<float> value, ReadingStatus status) {
        csv += *monitoringCsv({1, utc, SoilReading{sensor, 100, value, status}});
    };
    add(day + 60, 1, 0, ReadingStatus::Valid);
    add(day + 360, 2, 71, ReadingStatus::Valid);
    add(day + 360, 1, 42, ReadingStatus::Invalid);
    add(day + 660, 1, 55, ReadingStatus::Valid);
    add(day + 1260, 1, 65, ReadingStatus::Valid);
    add(day + 1860, 1, 99, ReadingStatus::Valid);
    csv += *monitoringCsv({1, day + 60, AirReading{27.5, 68.0, 1.15, ReadingStatus::Valid}});
    std::vector<std::string> files;
    const auto read = [&](std::string_view file, std::size_t offset, char* bytes, std::size_t count)
        -> std::optional<std::size_t> {
        files.emplace_back(file);
        if (file != "2024-02-29.csv" || offset >= csv.size()) return 0;
        const auto size = std::min(count, csv.size() - offset);
        csv.copy(bytes, size, offset);
        return size;
    };
    MonitoringHistory soil({24, HistoryMetric::Soil, 1}, end, 240'000);
    while (!soil.complete()) TEST_ASSERT_TRUE(soil.step(read));
    TEST_ASSERT_EQUAL_UINT32(2, files.size());
    TEST_ASSERT_EQUAL_STRING("2024-02-28.csv", files.front().c_str());
    const auto points = soil.points();
    TEST_ASSERT_EQUAL_UINT32(4, points.size());
    TEST_ASSERT_FLOAT_WITHIN(.001, 0, *points[0].value);
    TEST_ASSERT_FALSE(points[1].value);
    TEST_ASSERT_TRUE(points[2].gap);
    TEST_ASSERT_TRUE(points[3].gap);
    MonitoringHistory condensed({336, HistoryMetric::Soil, 1}, end, 240'000);
    while (!condensed.complete()) TEST_ASSERT_TRUE(condensed.step(read));
    const auto condensedPoints = condensed.points();
    TEST_ASSERT_EQUAL_UINT32(1, condensedPoints.size());
    TEST_ASSERT_FLOAT_WITHIN(.001, 65, *condensedPoints[0].value);
    TEST_ASSERT_TRUE(condensedPoints[0].gap);
    for (const auto& [metric, value] : std::array<std::pair<HistoryMetric, float>, 3>{{
        {HistoryMetric::Temperature, 27.5f}, {HistoryMetric::Humidity, 68.f}, {HistoryMetric::Vpd, 1.15f}}}) {
        files.clear();
        MonitoringHistory air({336, metric, 0}, end, 240'000);
        while (!air.complete()) TEST_ASSERT_TRUE(air.step(read));
        TEST_ASSERT_EQUAL_UINT32(15, files.size());
        const auto samples = air.points();
        TEST_ASSERT_EQUAL_UINT32(1, samples.size());
        TEST_ASSERT_FLOAT_WITHIN(.001, value, *samples.front().value);
    }
    MonitoringHistory empty({168, HistoryMetric::Soil, 999}, end, 240'000);
    while (!empty.complete()) TEST_ASSERT_TRUE(empty.step(read));
    TEST_ASSERT_TRUE(empty.points().empty());
}

void test_monitoring_query_bounds_chunk_and_daily_work() {
    const auto start = *parseCalendarDate("2026-12-02") * secondsPerDay;
    std::string csv(historyHeader(HistoryKind::Monitoring));
    for (int second = 1; second <= 4'500; ++second) {
        csv += *monitoringCsv({1, start + second, SoilReading{1, 100, 35, ReadingStatus::Valid}});
    }
    std::size_t largestOffset = 0;
    unsigned calls = 0;
    MonitoringHistory query({24, HistoryMetric::Soil, 1}, start + 7200, 1000);
    while (!query.complete()) {
        const auto before = calls;
        TEST_ASSERT_TRUE(query.step([&](std::string_view file, std::size_t offset, char* bytes, std::size_t count)
            -> std::optional<std::size_t> {
            ++calls;
            largestOffset = std::max(largestOffset, offset);
            TEST_ASSERT_TRUE(count <= 4096);
            if (file != "2026-12-02.csv") return 0;
            const auto size = std::min(count, csv.size() - offset);
            csv.copy(bytes, size, offset);
            return size;
        }));
        TEST_ASSERT_EQUAL_UINT32(before + 1, calls);
    }
    TEST_ASSERT_TRUE(query.limited());
    TEST_ASSERT_EQUAL_UINT32(128 * 1024, largestOffset);
    TEST_ASSERT_TRUE(query.points().size() <= 288);
}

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

void test_repeat_snapshot_upgrade_and_failed_candidate_preserve_selected_data() {
    auto config = completeConfig(2);
    const auto legacy = *encodeConfig(config);
    TEST_ASSERT_EQUAL_UINT8(1, legacy[4]);
    const auto opened = decodeConfig(legacy);
    TEST_ASSERT_TRUE(opened.status == LoadStatus::Loaded);
    TEST_ASSERT_TRUE(opened.snapshot->config.zones.back().rule.schedule.front().repeat == ScheduleRepeat::Daily);
    TEST_ASSERT_TRUE(*encodeConfig(*opened.snapshot) == legacy);

    const auto start = static_cast<std::int32_t>(*parseCalendarDate("2024-02-29"));
    auto& schedule = config.config.zones.back().rule.schedule;
    schedule = {{0, 5, ScheduleRepeat::Once, start}, {420, 12, ScheduleRepeat::Weekly, 0, 21},
                {1250, 14, ScheduleRepeat::Interval, start, 0, 3}};
    const auto updated = *encodeConfig(config);
    TEST_ASSERT_EQUAL_UINT8(2, updated[4]);
    for (const auto cut : unselectedCandidateCuts) {
        StorageImage storage;
        storage.slot(Kind::Config).selected = {LoadStatus::Loaded, Bank::A};
        storage.payload(Kind::Config, Bank::A) = legacy;
        storage.cut = cut;
        SnapshotTransaction writer;
        TEST_ASSERT_FALSE(writer.save(storage, Kind::Config, updated));
        SnapshotTransaction reboot;
        const auto retained = reboot.loadConfig(storage);
        TEST_ASSERT_TRUE(retained.snapshot && *encodeConfig(*retained.snapshot) == legacy);
        storage.cut = Cut::None;
        TEST_ASSERT_TRUE(reboot.save(storage, Kind::Config, updated));
        const auto saved = reboot.loadConfig(storage);
        TEST_ASSERT_TRUE(saved.snapshot && *encodeConfig(*saved.snapshot) == updated);
        TEST_ASSERT_EQUAL_INT32(start, saved.snapshot->config.zones.back().rule.schedule.back().startDay);
        TEST_ASSERT_TRUE(saved.snapshot->config.zones.back().rule.schedule[1].repeat == ScheduleRepeat::Weekly);
        TEST_ASSERT_TRUE(reboot.save(storage, Kind::Config, legacy));
        TEST_ASSERT_TRUE(*encodeConfig(*reboot.loadConfig(storage).snapshot) == legacy);
    }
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

RuntimeSnapshot groupRuntime(std::size_t members, std::size_t receipts = 8) {
    auto snapshot = typicalRuntime();
    auto& state = snapshot.critical;
    state.pending = IrrigationPlan{highExecution, {0, IrrigationSource::Smart, {2, 10}, Trigger{20001, 421, 99}},
                                   2, 2, 601.5f, 997, 5000, 20001};
    state.manualReceipts.clear();
    snapshot.receiptRetention.clear();
    for (RequestId i = 0; i < receipts; ++i) {
        ManualReceipt receipt{highRequest + i, members == 1 ? 0u : 91u, {}, RequestStage::Ended, IrrigationResult::Stopped};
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
    TEST_ASSERT_EQUAL_UINT64(0, state.pending->request.trigger->observedAtMs);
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
    bytes[4] = 3;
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
    while (runtime.critical.manualReceipts.size() < 24) {
        runtime.critical.manualReceipts.push_back(runtime.critical.manualReceipts.back());
    }
    TEST_ASSERT_FALSE(encodeRuntime(runtime).has_value());
    runtime = groupRuntime(12);
    runtime.critical.manualReceipts.front().doses.resize(17);
    TEST_ASSERT_FALSE(encodeRuntime(runtime).has_value());
}

void test_first_use_requires_explicit_authorization_and_a_readable_seed() {
    StorageImage flash;
    SnapshotTransaction tx;
    TEST_ASSERT_TRUE(tx.loadConfig(flash).status == LoadStatus::Missing);
    TEST_ASSERT_TRUE(tx.loadRuntime(flash).status == LoadStatus::Missing);
    TEST_ASSERT_FALSE(tx.save(flash, Kind::Config, *encodeConfig({})));
    TEST_ASSERT_FALSE(tx.save(flash, Kind::Runtime, *encodeRuntime({})));

    flash.cut = Cut::BeforeSelection;
    TEST_ASSERT_FALSE(tx.provision(flash));
    SnapshotTransaction retry;
    TEST_ASSERT_TRUE(retry.loadRuntime(flash).status == LoadStatus::Missing);
    flash.cut = Cut::SelectionUnconfirmed;
    TEST_ASSERT_FALSE(retry.provision(flash));
    TEST_ASSERT_TRUE(retry.loadRuntime(flash).status == LoadStatus::ReadFailed);
    SnapshotTransaction restart;
    TEST_ASSERT_TRUE(restart.loadConfig(flash).status == LoadStatus::FirstUse);
    const auto durableSeed = restart.loadRuntime(flash);
    TEST_ASSERT_TRUE(durableSeed.status == LoadStatus::Loaded && durableSeed.snapshot->initializing);
    TEST_ASSERT_FALSE(restart.provision(flash));

    for (const auto status : {LoadStatus::Missing, LoadStatus::Incompatible, LoadStatus::Corrupt,
                              LoadStatus::ReadFailed}) {
        flash.slot(Kind::Runtime).selected = {status, {}};
        TEST_ASSERT_TRUE(restart.loadConfig(flash).status == LoadStatus::Missing);
    }
    flash.slot(Kind::Runtime).selected = {LoadStatus::Loaded, Bank::A};
    flash.payload(Kind::Runtime, Bank::A) = SnapshotBytes{1, 2, 3};
    TEST_ASSERT_TRUE(restart.loadConfig(flash).status == LoadStatus::Missing);
}

void test_authorized_seed_enters_application_initialization_but_operational_loss_does_not() {
    StorageImage flash;
    SnapshotTransaction tx;
    TEST_ASSERT_TRUE(tx.provision(flash));
    simulation::Rig fresh;
    fresh.runtime.stored = tx.loadRuntime(flash);
    fresh.configs.stored = tx.loadConfig(flash);
    fresh.tick(6);
    TEST_ASSERT_TRUE(fresh.irrigation().bootStatus() == BootStatus::Ready);
    TEST_ASSERT_EQUAL(1, fresh.configs.writes);
    TEST_ASSERT_FALSE(fresh.runtime.stored.snapshot->initializing);

    TEST_ASSERT_TRUE(tx.save(flash, Kind::Config, *encodeConfig(*fresh.configs.stored.snapshot)));
    TEST_ASSERT_TRUE(tx.save(flash, Kind::Runtime, *encodeRuntime(*fresh.runtime.stored.snapshot)));
    for (const auto missing : {Kind::Config, Kind::Runtime}) {
        auto damaged = flash;
        damaged.slot(missing).selected = {LoadStatus::Missing, {}};
        SnapshotTransaction boot;
        TEST_ASSERT_FALSE(boot.provision(damaged));
        simulation::Rig unavailable;
        unavailable.runtime.stored = boot.loadRuntime(damaged);
        unavailable.configs.stored = boot.loadConfig(damaged);
        unavailable.tick(6);
        TEST_ASSERT_TRUE(unavailable.irrigation().bootStatus() == BootStatus::StorageUnavailable);
        TEST_ASSERT_EQUAL(0, unavailable.configs.writes);
        TEST_ASSERT_EQUAL(0, unavailable.runtime.writes);
        TEST_ASSERT_TRUE(unavailable.pump.permits.empty());
    }
}

void test_authorized_initialization_retries_each_interrupted_phase() {
    const auto defaults = *encodeConfig({});
    StorageImage flash;
    SnapshotTransaction initial;
    TEST_ASSERT_TRUE(initial.provision(flash));

    for (const auto cut : unselectedCandidateCuts) {
        SnapshotTransaction attempt;
        flash.cut = cut;
        TEST_ASSERT_TRUE(attempt.loadConfig(flash).status == LoadStatus::FirstUse);
        TEST_ASSERT_FALSE(attempt.save(flash, Kind::Config, defaults));
    }
    SnapshotTransaction selectDefaults;
    TEST_ASSERT_TRUE(selectDefaults.loadConfig(flash).status == LoadStatus::FirstUse);
    flash.cut = Cut::SelectionUnconfirmed;
    TEST_ASSERT_FALSE(selectDefaults.save(flash, Kind::Config, defaults));
    TEST_ASSERT_TRUE(selectDefaults.loadConfig(flash).status == LoadStatus::ReadFailed);
    TEST_ASSERT_FALSE(selectDefaults.save(flash, Kind::Runtime, *encodeRuntime({})));

    auto preparing = RuntimeSnapshot{};
    preparing.initializing = true;
    preparing.critical.autoPaused = true;
    flash.cut = Cut::None;
    SnapshotTransaction pauseDuringInit;
    TEST_ASSERT_TRUE(pauseDuringInit.loadConfig(flash).status == LoadStatus::Loaded);
    TEST_ASSERT_TRUE(pauseDuringInit.loadRuntime(flash).snapshot->initializing);
    TEST_ASSERT_TRUE(pauseDuringInit.save(flash, Kind::Runtime, *encodeRuntime(preparing)));

    RuntimeSnapshot ready = preparing;
    ready.initializing = false;
    for (const auto cut : unselectedCandidateCuts) {
        SnapshotTransaction attempt;
        flash.cut = cut;
        const auto recovered = attempt.loadRuntime(flash);
        TEST_ASSERT_TRUE(recovered.snapshot->initializing && recovered.snapshot->critical.autoPaused);
        TEST_ASSERT_TRUE(attempt.loadConfig(flash).status == LoadStatus::Loaded);
        TEST_ASSERT_FALSE(attempt.save(flash, Kind::Runtime, *encodeRuntime(ready)));
    }
    flash.cut = Cut::SelectionUnconfirmed;
    SnapshotTransaction finalize;
    TEST_ASSERT_FALSE(finalize.save(flash, Kind::Runtime, *encodeRuntime(ready)));
    TEST_ASSERT_TRUE(finalize.loadRuntime(flash).status == LoadStatus::ReadFailed);

    SnapshotTransaction start;
    const auto finished = start.loadRuntime(flash);
    TEST_ASSERT_TRUE(finished.snapshot && !finished.snapshot->initializing && finished.snapshot->critical.autoPaused);
    const auto currentBank = *flash.slot(Kind::Config).selected.snapshot;
    flash.payload(Kind::Config, currentBank).reset();
    TEST_ASSERT_TRUE(start.loadConfig(flash).status == LoadStatus::Missing);
    TEST_ASSERT_FALSE(start.provision(flash));
}

void test_interrupted_runtime_settlement_restarts_from_the_same_confirmed_reservation() {
    StorageImage flash;
    SnapshotTransaction initial;
    TEST_ASSERT_TRUE(initial.provision(flash));
    TEST_ASSERT_TRUE(initial.save(flash, Kind::Config, *encodeConfig({})));
    TEST_ASSERT_TRUE(initial.save(flash, Kind::Config, *encodeConfig(completeConfig(2))));
    const auto reserved = *encodeRuntime(typicalRuntime());
    TEST_ASSERT_TRUE(initial.save(flash, Kind::Runtime, reserved));

    std::optional<SnapshotBytes> settlement;
    for (const auto cut : unselectedCandidateCuts) {
        SnapshotTransaction boot;
        const auto loaded = boot.loadRuntime(flash);
        TEST_ASSERT_TRUE(loaded.snapshot && loaded.snapshot->critical.pending.has_value());
        verifyBytes(reserved, *encodeRuntime(*loaded.snapshot));
        simulation::Rig application;
        application.configs.stored = boot.loadConfig(flash);
        application.runtime.stored = loaded;
        application.tick(7);
        TEST_ASSERT_TRUE(application.pump.permits.empty());
        const auto& recovered = application.runtime.stored.snapshot->critical;
        TEST_ASSERT_FALSE(recovered.pending.has_value());
        TEST_ASSERT_EQUAL_UINT(52, recovered.usage[1].usedMl);
        TEST_ASSERT_EQUAL_UINT64(highExecution, recovered.lastExecutionId);
        TEST_ASSERT_TRUE(recovered.fault == Fault::UnknownDelivery && recovered.autoPaused);
        settlement = encodeRuntime(*application.runtime.stored.snapshot);
        TEST_ASSERT_TRUE(settlement.has_value());

        RuntimeSave handoff;
        TEST_ASSERT_TRUE(handoff.submit(highExecution, *application.runtime.stored.snapshot, true));
        flash.cut = cut;
        handoff.write([&](const auto& bytes) { return boot.save(flash, Kind::Runtime, bytes); });
        const auto completed = handoff.poll();
        TEST_ASSERT_TRUE(completed && !completed->reliable);
        TEST_ASSERT_EQUAL_UINT64(highExecution, completed->id);
    }

    SnapshotTransaction complete;
    flash.cut = Cut::None;
    TEST_ASSERT_TRUE(complete.save(flash, Kind::Runtime, *settlement));
    SnapshotTransaction restart;
    simulation::Rig application;
    application.configs.stored = restart.loadConfig(flash);
    application.runtime.stored = restart.loadRuntime(flash);
    application.tick(7);
    TEST_ASSERT_EQUAL(0, application.runtime.writes);
    TEST_ASSERT_TRUE(application.history.irrigation.empty());
    TEST_ASSERT_TRUE(application.pump.permits.empty());
    TEST_ASSERT_EQUAL_UINT(52, application.runtime.stored.snapshot->critical.usage[1].usedMl);
}

void test_unconfirmed_selection_blocks_same_boot_writes_and_never_falls_back_on_loss() {
    StorageImage flash;
    SnapshotTransaction tx;
    TEST_ASSERT_TRUE(tx.provision(flash));
    TEST_ASSERT_TRUE(tx.save(flash, Kind::Config, *encodeConfig({})));
    RuntimeSnapshot locked;
    locked.critical.fault = Fault::Device;
    TEST_ASSERT_TRUE(tx.save(flash, Kind::Runtime, *encodeRuntime(locked)));

    RuntimeSnapshot candidate;
    flash.cut = Cut::BeforeSelection;
    TEST_ASSERT_FALSE(tx.save(flash, Kind::Runtime, *encodeRuntime(candidate)));
    SnapshotTransaction stillLocked;
    TEST_ASSERT_TRUE(stillLocked.loadRuntime(flash).snapshot->critical.fault == Fault::Device);
    flash.cut = Cut::SelectionUnconfirmed;
    TEST_ASSERT_FALSE(stillLocked.save(flash, Kind::Runtime, *encodeRuntime(candidate)));
    TEST_ASSERT_TRUE(stillLocked.loadRuntime(flash).status == LoadStatus::ReadFailed);
    TEST_ASSERT_FALSE(stillLocked.save(flash, Kind::Config, *encodeConfig(completeConfig(2))));
    TEST_ASSERT_FALSE(stillLocked.save(flash, Kind::Runtime, *encodeRuntime(locked)));

    SnapshotTransaction restart;
    TEST_ASSERT_TRUE(restart.loadRuntime(flash).snapshot->critical.fault == Fault::None);
    const auto selected = *flash.slot(Kind::Runtime).selected.snapshot;
    const auto inactive = selected == Bank::A ? Bank::B : Bank::A;
    TEST_ASSERT_TRUE(flash.payload(Kind::Runtime, inactive).has_value());
    flash.payload(Kind::Runtime, selected)->back() ^= 1;
    TEST_ASSERT_TRUE(restart.loadRuntime(flash).status == LoadStatus::Corrupt);
    flash.payload(Kind::Runtime, selected).reset();
    TEST_ASSERT_TRUE(restart.loadRuntime(flash).status == LoadStatus::Missing);
    flash.slot(Kind::Runtime).selected = {LoadStatus::Incompatible, {}};
    TEST_ASSERT_TRUE(restart.loadRuntime(flash).status == LoadStatus::Incompatible);
    TEST_ASSERT_FALSE(restart.provision(flash));
}

void test_one_save_owns_bytes_until_its_original_completion_is_taken() {
    RuntimeSave saves;
    auto snapshot = typicalRuntime();
    TEST_ASSERT_TRUE(saves.submit(highExecution, snapshot, true));
    TEST_ASSERT_TRUE(saves.lastEncodedSize() == encodeRuntime(snapshot)->size());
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
    const auto oversized = groupRuntime(16, 17);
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
    TEST_ASSERT_FALSE(clock.observe({60'010, base + 60}).has_value());
    TEST_ASSERT_TRUE(clock.confirmUtc({60'010, base + 60}));
    TEST_ASSERT_FALSE(clock.observe({120'009, base + 119}).has_value());
    TEST_ASSERT_EQUAL_INT64(1, *clock.observe({120'010, base + 120}));

    constexpr auto wrongDate = base + 91 * 86400;
    TEST_ASSERT_FALSE(clock.observe({121'010, wrongDate}).has_value());
    TEST_ASSERT_FALSE(clock.observe({182'010, wrongDate + 61}).has_value());
    TEST_ASSERT_FALSE(clock.observe({243'010, wrongDate + 122}).has_value());
    TEST_ASSERT_FALSE(clock.observe({244'010, base + 244}).has_value());
    TEST_ASSERT_FALSE(clock.confirmUtc({243'010, base + 243}));
    TEST_ASSERT_TRUE(clock.confirmUtc({244'010, base + 244}));
    TEST_ASSERT_FALSE(clock.observe({304'009, base + 303}).has_value());
    TEST_ASSERT_EQUAL_INT64(1, *clock.observe({304'010, base + 304}));

    TEST_ASSERT_FALSE(clock.observe({305'010, base - 1}).has_value());
    TEST_ASSERT_FALSE(clock.confirmUtc({305'010, base - 1}));
    TEST_ASSERT_FALSE(clock.observe({366'010, base + 366}).has_value());
    TEST_ASSERT_TRUE(clock.confirmUtc({366'010, base + 366}));
    TEST_ASSERT_FALSE(clock.observe({365'010, base + 365}).has_value());
    TEST_ASSERT_FALSE(clock.observe({367'010, {}}).has_value());
}

void test_capacity_pressure_cannot_bypass_clock_and_future_file_protection() {
    constexpr UtcSeconds base = 86400;
    HistoryClock clock;
    TEST_ASSERT_TRUE(clock.confirmUtc({0, base}));
    const auto today = clock.observe({60'000, base + 60});
    TEST_ASSERT_TRUE(historyCleanupAllowed(today, 1));
    TEST_ASSERT_FALSE(historyCleanupAllowed(today, 2));

    TEST_ASSERT_TRUE(historyAppendFits(100'000, 70'000, 100));
    TEST_ASSERT_FALSE(historyAppendFits(100'000, 75'000, 100));
    const auto suspect = clock.observe({61'000, base + 91 * 86400});
    TEST_ASSERT_FALSE(historyCleanupAllowed(suspect, 1));
    TEST_ASSERT_FALSE(historyCleanupAllowed(suspect, {}));
    TEST_ASSERT_FALSE(historyAppendFits(100'000, 75'000, 100));

    TEST_ASSERT_TRUE(clock.confirmUtc({62'000, base + 62}));
    const auto reconfirmed = clock.observe({122'000, base + 122});
    TEST_ASSERT_TRUE(historyCleanupAllowed(reconfirmed, 1));
    TEST_ASSERT_FALSE(historyCleanupAllowed(reconfirmed, 2));
}

void test_capacity_fixtures_measure_formal_encoding() {
    auto runtime = typicalRuntime();
    auto noCooling = runtime;
    noCooling.critical.recentlyWateredZones.clear();
    noCooling.critical.recentlyUsedChannels.clear();
    auto maxState = groupRuntime(16, 16);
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
    TEST_ASSERT_FALSE(maxState.critical.fitsReceipts(16));
    auto single = maxState;
    const auto ordinary = groupRuntime(1, 64);
    single.critical.manualReceipts = ordinary.critical.manualReceipts;
    single.receiptRetention = ordinary.receiptRetention;
    for (auto& stamp : single.receiptRetention) stamp.reliableEndUtc = highUtc;
    const auto singleBytes = encodeRuntime(single);
    TEST_ASSERT_TRUE(singleBytes.has_value());
    TEST_ASSERT_EQUAL_UINT(64, decodeRuntime(*singleBytes).snapshot->critical.manualReceipts.size());
    TEST_ASSERT_FALSE(single.critical.fitsReceipts(1));
    TEST_ASSERT_TRUE(maxBytes->size() <= maxRuntimeBytes);
    TEST_ASSERT_TRUE(singleBytes->size() <= maxRuntimeBytes);
    const auto grouped = groupRuntime(12);
    auto withoutReceipts = grouped;
    withoutReceipts.critical.manualReceipts.clear();
    withoutReceipts.receiptRetention.clear();
    char report[224];
    std::snprintf(report, sizeof(report),
        "Snapshot bytes: defaults=%zu plants2=%zu plants7=%zu plants12=%zu runtime=%zu "
        "r08=%zu group12x8=%zu receipt_delta=%zu group16x16=%zu single64=%zu",
        encodeConfig({})->size(), encodeConfig(completeConfig(2))->size(), encodeConfig(completeConfig(7))->size(),
        encodeConfig(completeConfig(12))->size(), encodeRuntime(runtime)->size(),
        encodeRuntime(runtime)->size() - encodeRuntime(noCooling)->size(), encodeRuntime(grouped)->size(),
        encodeRuntime(grouped)->size() - encodeRuntime(withoutReceipts)->size(), maxBytes->size(), singleBytes->size());
    TEST_MESSAGE(report);
    TEST_ASSERT_TRUE(maxBytes->size() < maxRuntimeBytes);

    auto mixed = maxState;
    mixed.critical.manualReceipts.resize(14);
    mixed.receiptRetention.resize(14);
    for (RequestId index = 14; index < 24; ++index) {
        auto next = maxState.critical.manualReceipts.front();
        next.requestId = highRequest + index;
        if (index == 14) next.doses.resize(4);
        else {
            next.groupId = 0;
            next.doses.resize(1);
        }
        mixed.receiptRetention.push_back({next.requestId, highUtc});
        mixed.critical.manualReceipts.push_back(std::move(next));
    }
    TEST_ASSERT_EQUAL_UINT(CriticalState::receiptByteBudget, mixed.critical.receiptBudgetUsed());
    TEST_ASSERT_TRUE(mixed.critical.fitsReceipts());
    TEST_ASSERT_FALSE(mixed.critical.fitsReceipts(1));
    const auto mixedBytes = encodeRuntime(mixed);
    TEST_ASSERT_TRUE(mixedBytes.has_value());
    TEST_ASSERT_TRUE(decodeRuntime(*mixedBytes).snapshot->critical.fitsReceipts());

    ConfigSnapshot largest{simulation::twoPlants(), {2, 2, 2, 2, 1}};
    auto remaining = maxConfigBytes - encodeConfig(largest)->size();
    while (remaining >= 9) {
        const auto size = std::min<std::size_t>(255, remaining - 8);
        largest.config.plants.push_back({++largest.allocated.plants, std::string(size, 'a'), false, {}, {}});
        remaining -= size + 8;
    }
    largest.config.plants.front().name.append(remaining, 'a');
    TEST_ASSERT_TRUE(validateConfig(largest.config, simulation::channels()).error == ConfigError::None);
    const auto expanded = *encodeConfig(largest);
    TEST_ASSERT_EQUAL_UINT(maxConfigBytes, expanded.size());
    StorageImage flash;
    SnapshotTransaction tx;
    TEST_ASSERT_TRUE(tx.provision(flash));
    TEST_ASSERT_TRUE(tx.save(flash, Kind::Config, *encodeConfig({})));
    TEST_ASSERT_TRUE(tx.save(flash, Kind::Runtime, *maxBytes));
    TEST_ASSERT_TRUE(tx.save(flash, Kind::Config, expanded));
    const auto payloadBytes = [&] {
        std::size_t bytes = 0;
        for (const auto& slot : flash.slots) {
            for (const auto& data : slot.data) {
                bytes += data ? data->size() : 0;
            }
        }
        return bytes;
    };
    TEST_ASSERT_TRUE(tx.save(flash, Kind::Config, expanded));
    TEST_ASSERT_EQUAL_UINT(2 * expanded.size() + maxBytes->size(), payloadBytes());
    TEST_ASSERT_TRUE(tx.save(flash, Kind::Runtime, *mixedBytes));
    TEST_ASSERT_EQUAL_UINT(expanded.size() + maxBytes->size() + mixedBytes->size(), payloadBytes());
    for (int cycle = 0; cycle < 4; ++cycle) {
        TEST_ASSERT_TRUE(tx.save(flash, Kind::Runtime, *encodeRuntime(withoutReceipts)));
        TEST_ASSERT_TRUE(tx.loadRuntime(flash).snapshot->critical.manualReceipts.empty());
        TEST_ASSERT_TRUE(tx.save(flash, Kind::Runtime, *mixedBytes));
        TEST_ASSERT_EQUAL_UINT(24, tx.loadRuntime(flash).snapshot->critical.manualReceipts.size());
    }
    char limits[128];
    std::snprintf(limits, sizeof(limits), "Mixed maximum: requests=24 budget=%zu runtime=%zu config=%zu",
        mixed.critical.receiptBudgetUsed(), mixedBytes->size(), expanded.size());
    TEST_MESSAGE(limits);
}

}  // namespace

void setUp() {}
void tearDown() {}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_complete_config_and_expanded_config_round_trip);
    RUN_TEST(test_repeat_snapshot_upgrade_and_failed_candidate_preserve_selected_data);
    RUN_TEST(test_runtime_round_trip_preserves_pending_accounting_and_independent_cooling);
    RUN_TEST(test_eight_group_receipts_and_retention_preserve_order_and_time_precision);
    RUN_TEST(test_bad_snapshot_envelopes_and_invalid_format);
    RUN_TEST(test_write_rejects_names_payload_and_receipts_beyond_capacity);
    RUN_TEST(test_first_use_requires_explicit_authorization_and_a_readable_seed);
    RUN_TEST(test_authorized_seed_enters_application_initialization_but_operational_loss_does_not);
    RUN_TEST(test_authorized_initialization_retries_each_interrupted_phase);
    RUN_TEST(test_interrupted_runtime_settlement_restarts_from_the_same_confirmed_reservation);
    RUN_TEST(test_unconfirmed_selection_blocks_same_boot_writes_and_never_falls_back_on_loss);
    RUN_TEST(test_one_save_owns_bytes_until_its_original_completion_is_taken);
    RUN_TEST(test_write_failure_and_unavailable_worker_complete_with_failure);
    RUN_TEST(test_history_uses_original_sample_time_and_distinguishes_zero_from_missing);
    RUN_TEST(test_history_filename_and_full_day_retention_boundaries);
    RUN_TEST(test_monitoring_query_reads_only_requested_days_and_breaks_gaps);
    RUN_TEST(test_monitoring_query_bounds_chunk_and_daily_work);
    RUN_TEST(test_cleanup_clock_rejects_absent_time_rollback_and_discontinuous_jumps);
    RUN_TEST(test_capacity_pressure_cannot_bypass_clock_and_future_file_protection);
    RUN_TEST(test_capacity_fixtures_measure_formal_encoding);
    return UNITY_END();
}
