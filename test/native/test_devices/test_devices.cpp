#include <unity.h>

#include "../test_application/Simulation.h"
#include "platform/devices/PumpExecution.h"
#include "platform/devices/RevBSensors.h"

namespace {

using namespace planthub;
using namespace planthub::core;
using namespace planthub::application;
using namespace planthub::platform;

struct SensorBus {
    simulation::TestClock& clock;
    bool connected = true;
    bool fail = false;
    bool converting = false;
    std::uint8_t address = 0;
    std::vector<std::uint8_t> command;
    std::uint16_t adc = 0;
    std::array<std::uint8_t, 6> air{0x66, 0x66, 0x93, 0x00, 0x00, 0x81};

    bool ready() const { return connected; }
    void waitMs(std::uint32_t ms) { clock.ms += ms; }

    template <std::size_t N>
    bool write(std::uint8_t destination, const std::array<std::uint8_t, N>& bytes) {
        address = destination;
        command.assign(bytes.begin(), bytes.end());
        return !fail;
    }

    bool writeRead(std::uint8_t destination, std::uint8_t reg, std::array<std::uint8_t, 2>& bytes) {
        TEST_ASSERT_EQUAL_UINT8(board::ads1115Address, destination);
        if (reg == 1) {
            bytes = {static_cast<std::uint8_t>(command[1] & (converting ? 0x7f : 0xff)), command[2]};
        } else {
            TEST_ASSERT_EQUAL_UINT8(0, reg);
            bytes = {static_cast<std::uint8_t>(adc >> 8), static_cast<std::uint8_t>(adc)};
        }
        return !fail;
    }

    bool read(std::uint8_t destination, std::array<std::uint8_t, 6>& bytes) {
        TEST_ASSERT_EQUAL_UINT8(board::sht31CandidateAddress, destination);
        bytes = air;
        return !fail;
    }
};

void test_ads1115_uses_board_inputs_and_rejects_failed_or_invalid_conversions() {
    simulation::TestClock clock;
    SensorBus bus{clock};
    RevBSensors<SensorBus> sensors{bus, clock};
    auto soil = sensors.readSoil(1);
    TEST_ASSERT_TRUE(soil && soil->status == Acquisition::Success);
    TEST_ASSERT_EQUAL_INT32(0, *soil->raw);
    TEST_ASSERT_EQUAL_UINT8(board::ads1115Address, bus.address);
    TEST_ASSERT_EQUAL_HEX8(0xc3, bus.command[1]);
    TEST_ASSERT_EQUAL_HEX8(0x83, bus.command[2]);
    TEST_ASSERT_EQUAL_UINT64(10, soil->captured.monotonicMs);
    TEST_ASSERT_EQUAL_UINT64(19, clock.ms);
    TEST_ASSERT_TRUE(soil->captured.utc.has_value());
    bus.adc = 0x6abc;
    soil = sensors.readSoil(2);
    TEST_ASSERT_EQUAL_HEX8(0xd3, bus.command[1]);
    TEST_ASSERT_EQUAL_INT32(0x6abc, *soil->raw);
    TEST_ASSERT_TRUE(sensors.readSoil(0)->status == Acquisition::Missing);
    for (const auto invalid : {0x7fff, 0xffff}) {
        bus.adc = invalid;
        soil = sensors.readSoil(1);
        TEST_ASSERT_TRUE(soil->status == Acquisition::Invalid);
        TEST_ASSERT_FALSE(soil->raw.has_value());
    }
    bus.converting = true;
    const auto before = clock.ms;
    TEST_ASSERT_TRUE(sensors.readSoil(1)->status == Acquisition::Failed);
    TEST_ASSERT_EQUAL_UINT64(before + 15, clock.ms);
    bus.fail = true;
    TEST_ASSERT_TRUE(sensors.readSoil(1)->status == Acquisition::Failed);
}

void test_sht31_checks_both_crcs_and_keeps_real_zero_humidity() {
    simulation::TestClock clock;
    clock.trusted = false;
    SensorBus bus{clock};
    RevBSensors<SensorBus> sensors{bus, clock};
    const auto air = sensors.readAir();
    TEST_ASSERT_EQUAL_HEX8(0x24, bus.command[0]);
    TEST_ASSERT_EQUAL_HEX8(0x00, bus.command[1]);
    TEST_ASSERT_TRUE(air->status == Acquisition::Success);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 25.0f, *air->temperatureC);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, *air->humidityPercent);
    TEST_ASSERT_EQUAL_UINT64(10, air->captured.monotonicMs);
    TEST_ASSERT_EQUAL_UINT64(26, clock.ms);
    TEST_ASSERT_FALSE(air->captured.utc.has_value());
    for (const auto crc : {2, 5}) {
        bus.air[crc] ^= 1;
        const auto invalid = sensors.readAir();
        TEST_ASSERT_TRUE(invalid->status == Acquisition::Invalid);
        TEST_ASSERT_FALSE(invalid->temperatureC.has_value() || invalid->humidityPercent.has_value());
        bus.air[crc] ^= 1;
    }
    bus.fail = true;
    TEST_ASSERT_TRUE(sensors.readAir()->status == Acquisition::Failed);
    bus.connected = false;
    TEST_ASSERT_TRUE(sensors.readAir()->status == Acquisition::Missing);
}

struct SimulatedOutputs {
    simulation::TestClock& clock;
    bool enabled = true;
    std::optional<LogicalChannel> channel;
    std::optional<MonotonicMs> cutAt;
    std::int64_t priorityCut = -1;
    unsigned priorityCuts = 0;
    MonotonicMs deadline = 0;
    unsigned starts = 0;

    MonotonicMs monotonicMs() const { return clock.ms; }
    bool alarmFired() const { return cutAt.has_value(); }
    std::optional<MonotonicMs> start(LogicalChannel selected, MonotonicMs stopAt) {
        if (!enabled) {
            return {};
        }
        TEST_ASSERT_FALSE(channel.has_value());
        channel = selected;
        deadline = stopAt;
        ++starts;
        return clock.ms;
    }
    void cutPriorityOutput() {
        channel.reset();
        priorityCut = clock.ms;
        ++priorityCuts;
    }
    MonotonicMs stop() {
        channel.reset();
        const auto alarm = cutAt ? static_cast<std::int64_t>(*cutAt) : -1;
        cutAt.reset();
        const auto first = firstPumpCut(alarm, std::exchange(priorityCut, -1));
        return first < 0 ? clock.ms : static_cast<MonotonicMs>(first);
    }
    void interrupt(MonotonicMs at) {
        TEST_ASSERT_TRUE(channel || priorityCut >= 0);
        channel.reset();
        cutAt = at;
    }
};

StartPermit permit(ExecutionId id, LogicalChannel channel, MonotonicMs issued) {
    IrrigationPlan plan;
    plan.executionId = id;
    plan.channel = channel;
    plan.plannedMs = 1'000;
    plan.maximumMs = 1'500;
    return {plan, issued, issued + plan.plannedMs, issued + plan.maximumMs};
}

void test_permits_are_single_use_and_priority_stop_revokes_pending_or_running_output() {
    simulation::TestClock clock;
    SimulatedOutputs outputs{clock};
    PumpExecution execution{2};
    execution.ready(true);
    TEST_ASSERT_TRUE(execution.submit(permit(1, 1, clock.ms), clock.now()));
    TEST_ASSERT_FALSE(execution.submit(permit(2, 2, clock.ms), clock.now()));
    execution.priorityStop({1, StopReason::Manual}, [&] { outputs.cutPriorityOutput(); });
    TEST_ASSERT_EQUAL_UINT(0, outputs.priorityCuts);
    execution.service(outputs);
    TEST_ASSERT_EQUAL_UINT(0, outputs.starts);
    TEST_ASSERT_TRUE(std::get<PumpStopped>(*execution.pollEvent()).evidence == StopEvidence::NeverStarted);
    TEST_ASSERT_FALSE(execution.submit(permit(1, 1, clock.ms), clock.now()));
    TEST_ASSERT_FALSE(execution.submit(permit(2, 2, clock.ms), clock.now()));

    TEST_ASSERT_TRUE(execution.submit(permit(3, 2, clock.ms), clock.now()));
    execution.service(outputs);
    TEST_ASSERT_EQUAL_UINT16(2, *outputs.channel);
    TEST_ASSERT_FALSE(execution.verifiedOff());
    TEST_ASSERT_TRUE(std::holds_alternative<PumpStarted>(*execution.pollEvent()));
    clock.ms += 20;
    execution.priorityStop({2, StopReason::Manual}, [&] { outputs.cutPriorityOutput(); });
    TEST_ASSERT_TRUE(outputs.channel.has_value());
    execution.priorityStop({0, StopReason::Manual}, [&] { outputs.cutPriorityOutput(); });
    TEST_ASSERT_FALSE(outputs.channel.has_value());  // 泵控任务尚未运行。
    TEST_ASSERT_FALSE(execution.verifiedOff());
    TEST_ASSERT_EQUAL_UINT(1, outputs.priorityCuts);
    clock.ms += 10'000;
    TEST_ASSERT_FALSE(execution.submit(permit(3, 2, clock.ms), clock.now()));
    execution.service(outputs);
    TEST_ASSERT_TRUE(execution.verifiedOff());
    const auto stopped = std::get<PumpStopped>(*execution.pollEvent());
    TEST_ASSERT_EQUAL_UINT64(3, stopped.executionId);
    TEST_ASSERT_EQUAL_UINT32(20, *stopped.durationMs);
}

void test_priority_and_deadline_cuts_keep_first_evidence_and_one_terminal_event() {
    for (const bool deadlineFirst : {false, true}) {
        simulation::TestClock clock;
        SimulatedOutputs outputs{clock};
        PumpExecution execution{2};
        execution.ready(true);
        const auto plan = permit(1, 1, clock.ms);
        TEST_ASSERT_TRUE(execution.submit(plan, clock.now()));
        execution.service(outputs);
        if (deadlineFirst) {
            outputs.interrupt(plan.plannedStopMs);
            clock.ms = plan.plannedStopMs + 2;
        } else {
            clock.ms = plan.plannedStopMs - 2;
        }
        const auto first = deadlineFirst ? plan.plannedStopMs : clock.ms;
        execution.priorityStop({1, StopReason::Manual}, [&] { outputs.cutPriorityOutput(); });
        TEST_ASSERT_FALSE(outputs.channel.has_value());
        if (!deadlineFirst) {
            outputs.interrupt(plan.plannedStopMs);
        }
        clock.ms = plan.hardStopMs + 5'000;
        execution.priorityStop({0, StopReason::Manual}, [&] { outputs.cutPriorityOutput(); });
        TEST_ASSERT_EQUAL_UINT(1, outputs.priorityCuts);
        execution.service(outputs);
        TEST_ASSERT_TRUE(std::holds_alternative<PumpStarted>(*execution.pollEvent()));
        const auto stopped = std::get<PumpStopped>(*execution.pollEvent());
        TEST_ASSERT_TRUE(stopped.evidence == StopEvidence::Measured);
        TEST_ASSERT_EQUAL_UINT64(first, stopped.stoppedAtMs);
        TEST_ASSERT_FALSE(execution.pollEvent().has_value());
        TEST_ASSERT_TRUE(execution.verifiedOff());
    }
}

void test_cutoff_feedback_uses_interrupt_time_when_tasks_cannot_run() {
    simulation::TestClock clock;
    SimulatedOutputs outputs{clock};
    PumpExecution execution{2};
    execution.ready(true);
    const auto plan = permit(1, 1, clock.ms);
    TEST_ASSERT_TRUE(execution.submit(plan, clock.now()));
    execution.service(outputs);
    TEST_ASSERT_EQUAL_UINT64(plan.plannedStopMs, outputs.deadline);
    outputs.interrupt(plan.plannedStopMs);  // 模拟 Flash 或网络争用期间仅截止中断运行。
    clock.ms = plan.hardStopMs + 5'000;
    execution.service(outputs);
    TEST_ASSERT_TRUE(std::holds_alternative<PumpStarted>(*execution.pollEvent()));
    const auto stopped = std::get<PumpStopped>(*execution.pollEvent());
    TEST_ASSERT_EQUAL_UINT64(plan.plannedStopMs, stopped.stoppedAtMs);
    TEST_ASSERT_EQUAL_UINT32(plan.plan.plannedMs, *stopped.durationMs);
    TEST_ASSERT_FALSE(execution.pollEvent().has_value());

    const auto after = permit(2, 2, clock.ms);
    TEST_ASSERT_TRUE(execution.submit(after, clock.now()));
    execution.service(outputs);
    clock.ms = after.hardStopMs + 1;
    execution.service(outputs);  // 中断未到时，独立任务兜底并如实报告迟停。
    TEST_ASSERT_TRUE(std::holds_alternative<PumpStarted>(*execution.pollEvent()));
    const auto late = std::get<PumpStopped>(*execution.pollEvent());
    TEST_ASSERT_TRUE(late.evidence == StopEvidence::Measured);
    TEST_ASSERT_EQUAL_UINT64(clock.ms, late.stoppedAtMs);
    TEST_ASSERT_EQUAL_UINT32(after.plan.maximumMs + 1, *late.durationMs);
}

void test_disabled_and_expired_outputs_never_start_and_clock_fault_stops_active_output() {
    simulation::TestClock clock;
    SimulatedOutputs outputs{clock};
    PumpExecution execution{2};
    execution.ready(true);
    const auto expectNoStart = [&] {
        execution.service(outputs);
        TEST_ASSERT_TRUE(std::holds_alternative<PumpFault>(*execution.pollEvent()));
        TEST_ASSERT_TRUE(std::get<PumpStopped>(*execution.pollEvent()).evidence == StopEvidence::NeverStarted);
        TEST_ASSERT_FALSE(outputs.channel.has_value());
    };
    outputs.enabled = false;
    TEST_ASSERT_TRUE(execution.submit(permit(1, 1, clock.ms), clock.now()));
    expectNoStart();
    outputs.enabled = true;
    const auto expired = permit(2, 2, clock.ms);
    TEST_ASSERT_TRUE(execution.submit(expired, clock.now()));
    clock.ms = expired.plannedStopMs;
    expectNoStart();
    TEST_ASSERT_TRUE(execution.submit(permit(3, 2, clock.ms), clock.now()));
    execution.service(outputs);
    --clock.ms;
    execution.service(outputs);
    TEST_ASSERT_TRUE(std::holds_alternative<PumpStarted>(*execution.pollEvent()));
    TEST_ASSERT_TRUE(std::holds_alternative<PumpFault>(*execution.pollEvent()));
    TEST_ASSERT_TRUE(std::get<PumpStopped>(*execution.pollEvent()).evidence == StopEvidence::Unknown);
    TEST_ASSERT_FALSE(outputs.channel.has_value());
    clock.ms += 10;
    TEST_ASSERT_TRUE(execution.submit(permit(4, 1, clock.ms), clock.now()));
    expectNoStart();
    TEST_ASSERT_EQUAL_UINT(1, outputs.starts);
}

struct SimulatedController final : PumpController {
    explicit SimulatedController(simulation::TestClock& clock) : outputs{clock} {}
    void start(const StartPermit& plan) override { TEST_ASSERT_TRUE(execution.submit(plan, outputs.clock.now())); }
    void priorityStop(StopRequest request) override {
        execution.priorityStop(request, [&] { outputs.cutPriorityOutput(); });
    }
    bool allPumpsVerifiedOff() const override { return execution.verifiedOff(); }
    std::optional<PumpEvent> pollEvent() override { return execution.pollEvent(); }
    PumpExecution execution{2};
    SimulatedOutputs outputs;
};

void test_scheduler_waits_for_pump_then_recovers_authorized_seed_and_waters_both_channels() {
    simulation::TestClock clock;
    SensorBus bus{clock};
    bus.adc = 200;
    RevBSensors<SensorBus> sensors{bus, clock};
    simulation::TestConfigStore configs;
    simulation::TestRuntimeStore runtime;
    simulation::TestHistory history;
    SimulatedController pump{clock};
    runtime.automatic = true;
    runtime.stored = {LoadStatus::Loaded, RuntimeSnapshot{{}, {}, true}};
    IrrigationScheduler app{simulation::channels(), clock, sensors, pump, configs, runtime, history};
    app.tick();
    TEST_ASSERT_TRUE(app.irrigation().bootStatus() == BootStatus::WaitingForPumps);
    TEST_ASSERT_EQUAL_INT(0, runtime.reads);

    pump.execution.ready(true);
    const auto tick = [&] {
        pump.execution.service(pump.outputs);
        app.tick();
    };
    for (unsigned i = 0; i < 12; ++i) {
        tick();
    }
    TEST_ASSERT_TRUE(app.irrigation().bootStatus() == BootStatus::Ready);
    TEST_ASSERT_TRUE(runtime.stored.snapshot.has_value());
    TEST_ASSERT_FALSE(runtime.stored.snapshot->initializing);
    TEST_ASSERT_TRUE(app.replaceConfiguration(simulation::twoPlants()).status == ConfigChange::Applied);
    ++clock.ms;
    for (const LogicalChannel channel : {1, 2}) {
        for (unsigned i = 0; i < 4; ++i) {
            tick();
        }
        TEST_ASSERT_TRUE(static_cast<bool>(app.irrigation().requestManual(100 + channel, {channel, 10})));
        for (unsigned i = 0; !pump.outputs.channel && i < 6; ++i) {
            tick();
        }
        TEST_ASSERT_TRUE(pump.outputs.channel.has_value());
        TEST_ASSERT_EQUAL_UINT16(channel, *pump.outputs.channel);
        TEST_ASSERT_TRUE(runtime.stored.snapshot->critical.pending.has_value());
        pump.outputs.interrupt(pump.outputs.deadline);
        clock.ms = pump.outputs.deadline;
        for (unsigned i = 0; i < 8; ++i) {
            tick();
        }
        TEST_ASSERT_FALSE(runtime.stored.snapshot->critical.pending.has_value());
        TEST_ASSERT_TRUE(app.irrigation().fault() == Fault::None);
        TEST_ASSERT_EQUAL_UINT(channel, history.irrigation.size());
    }
    TEST_ASSERT_EQUAL_UINT(2, pump.outputs.starts);
    TEST_ASSERT_EQUAL_UINT(2, app.monitoring().latest().soil.size());
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 10.0f, *history.irrigation[0].estimatedVolumeMl);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 10.0f, *history.irrigation[1].estimatedVolumeMl);
}

}  // namespace

void setUp() {}
void tearDown() {}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_ads1115_uses_board_inputs_and_rejects_failed_or_invalid_conversions);
    RUN_TEST(test_sht31_checks_both_crcs_and_keeps_real_zero_humidity);
    RUN_TEST(test_permits_are_single_use_and_priority_stop_revokes_pending_or_running_output);
    RUN_TEST(test_priority_and_deadline_cuts_keep_first_evidence_and_one_terminal_event);
    RUN_TEST(test_cutoff_feedback_uses_interrupt_time_when_tasks_cannot_run);
    RUN_TEST(test_disabled_and_expired_outputs_never_start_and_clock_fault_stops_active_output);
    RUN_TEST(test_scheduler_waits_for_pump_then_recovers_authorized_seed_and_waters_both_channels);
    return UNITY_END();
}
