#include <unity.h>

#include "../test_application/Simulation.h"
#include "platform/network/NtpRequest.h"
#include "platform/network/StationRetry.h"
#include "platform/network/UtcClock.h"
#include "platform/storage/HistoryFormat.h"

namespace {

using namespace planthub::core;
using namespace planthub::platform;
constexpr std::int64_t epoch = simulation::referenceDay * 1'000;
constexpr std::int64_t dayMs = 86'400'000;

void test_credentials_validate_station_and_require_protected_provisioning() {
    const std::string passphrase(8, 'x');
    TEST_ASSERT_TRUE(validStationCredentials("test-station", {}));
    TEST_ASSERT_TRUE(validStationCredentials(std::string(32, 'x'), passphrase));
    TEST_ASSERT_TRUE(validStationCredentials("test-station", std::string(64, 'a')));
    TEST_ASSERT_FALSE(validStationCredentials("test-station", std::string(64, 'x')));
    TEST_ASSERT_FALSE(validStationCredentials(std::string(33, 'x'), passphrase));
    TEST_ASSERT_FALSE(validStationCredentials(std::string("x\0y", 3), passphrase));
    TEST_ASSERT_FALSE(validProvisioningCredentials("test-ap", {}));
    TEST_ASSERT_FALSE(validProvisioningCredentials("test-ap", std::string(7, 'x')));
    TEST_ASSERT_FALSE(validProvisioningCredentials("test-ap", std::string(64, 'a')));
    TEST_ASSERT_TRUE(validProvisioningCredentials("test-ap", passphrase));
}

void test_station_timeout_link_loss_and_new_configuration_drive_bounded_reconnect() {
    StationRetry station;
    station.reset(false, 0);
    TEST_ASSERT_TRUE(station.state() == StationState::SetupRequired);
    TEST_ASSERT_TRUE(station.poll(200, 200) == StationAction::None);

    station.reset(true, 200);
    TEST_ASSERT_TRUE(station.poll(200, std::nullopt) == StationAction::Connect);
    TEST_ASSERT_TRUE(station.poll(20'199, std::nullopt) == StationAction::None);
    TEST_ASSERT_TRUE(station.poll(20'200, std::nullopt) == StationAction::Disconnect);
    TEST_ASSERT_TRUE(station.issue() == StationIssue::AddressTimeout);
    TEST_ASSERT_TRUE(station.poll(22'199, std::nullopt) == StationAction::None);
    TEST_ASSERT_TRUE(station.poll(22'200, std::nullopt) == StationAction::Connect);
    station.connectFailed(22'200);
    TEST_ASSERT_TRUE(station.issue() == StationIssue::ConnectRejected);
    TEST_ASSERT_TRUE(station.poll(26'199, std::nullopt) == StationAction::None);
    TEST_ASSERT_TRUE(station.poll(26'200, std::nullopt) == StationAction::Connect);
    TEST_ASSERT_TRUE(station.poll(26'300, 26'300) == StationAction::None);
    TEST_ASSERT_TRUE(station.state() == StationState::Online && station.issue() == StationIssue::None);
    TEST_ASSERT_TRUE(station.poll(26'400, std::nullopt) == StationAction::Disconnect);
    TEST_ASSERT_TRUE(station.issue() == StationIssue::LinkLost);
    TEST_ASSERT_TRUE(station.poll(28'399, std::nullopt) == StationAction::None);
    TEST_ASSERT_TRUE(station.poll(28'400, std::nullopt) == StationAction::Connect);
    TEST_ASSERT_TRUE(station.poll(28'401, 28'401) == StationAction::None);
    TEST_ASSERT_TRUE(station.state() == StationState::Online);

    station.reset(true, 28'402);
    TEST_ASSERT_TRUE(station.state() == StationState::Waiting);
    TEST_ASSERT_TRUE(station.poll(28'402, std::nullopt) == StationAction::Connect);
}

void test_retry_wait_saturates_and_ordinary_ticks_do_not_repeat_commands() {
    StationRetry station;
    station.reset(true, 300);
    MonotonicMs now = 300;
    for (const auto wait : {2'000u, 4'000u, 8'000u, 16'000u, 32'000u, 60'000u, 60'000u}) {
        TEST_ASSERT_TRUE(station.poll(now, std::nullopt) == StationAction::Connect);
        station.connectFailed(now);
        TEST_ASSERT_TRUE(station.poll(now, std::nullopt) == StationAction::None);
        TEST_ASSERT_TRUE(station.poll(now - 1, std::nullopt) == StationAction::None);
        TEST_ASSERT_TRUE(station.poll(now + wait - 1, std::nullopt) == StationAction::None);
        now += wait;
    }
    TEST_ASSERT_TRUE(station.poll(now, std::nullopt) == StationAction::Connect);
}

void test_utc_starts_empty_and_preserves_the_confirmed_timeline_during_no_reply() {
    UtcClock clock;
    TEST_ASSERT_FALSE(clock.sample(1).utc.has_value());
    TEST_ASSERT_TRUE(clock.status(1).trust == UtcTrust::Unsynchronized);
    clock.noReply();
    TEST_ASSERT_FALSE(clock.sample(1'000).utc.has_value());
    TEST_ASSERT_FALSE(clock.takeConfirmation(1'000).has_value());

    TEST_ASSERT_TRUE(clock.acceptNtp(1'050, {1'000, epoch + 20}));
    TEST_ASSERT_EQUAL_UINT64(1'050, clock.sample(1'050).monotonicMs);
    TEST_ASSERT_EQUAL_INT64(epoch / 1'000, *clock.sample(1'050).utc);
    TEST_ASSERT_TRUE(clock.takeConfirmation(1'050).has_value());
    TEST_ASSERT_FALSE(clock.takeConfirmation(1'051).has_value());
    TEST_ASSERT_FALSE(clock.status(60'999).continuous);
    TEST_ASSERT_TRUE(clock.status(61'000).continuous);
    TEST_ASSERT_EQUAL_UINT64(1'000, clock.status(61'000).lastSuccess->monotonicMs);

    clock.noReply();
    const auto later = clock.sample(3'601'000);
    TEST_ASSERT_EQUAL_UINT64(3'601'000, later.monotonicMs);
    TEST_ASSERT_EQUAL_INT64(epoch / 1'000 + 3'600, *later.utc);
    TEST_ASSERT_TRUE(clock.status(later.monotonicMs).trust == UtcTrust::Confirmed);
    TEST_ASSERT_TRUE(clock.status(later.monotonicMs).lastAttempt == SyncOutcome::NoReply);
    TEST_ASSERT_FALSE(clock.takeConfirmation(later.monotonicMs).has_value());

    UtcClock reboot;
    TEST_ASSERT_FALSE(reboot.sample(0).utc.has_value());
    TEST_ASSERT_FALSE(reboot.status(0).lastSuccess.has_value());
    TEST_ASSERT_FALSE(reboot.takeConfirmation(0).has_value());
}

void test_stale_replies_and_small_corrections_do_not_rewind_the_clock() {
    UtcClock clock;
    TEST_ASSERT_FALSE(clock.acceptNtp(50'000, {1, epoch}));
    TEST_ASSERT_FALSE(clock.acceptNtp(50'000, {51'000, epoch}));
    TEST_ASSERT_TRUE(clock.acceptNtp(50'000, {50'000, epoch}));
    TEST_ASSERT_TRUE(clock.acceptNtp(52'000, {52'000, epoch + 1'100}));
    TEST_ASSERT_EQUAL_INT64(epoch / 1'000 + 2, *clock.sample(52'000).utc);
    TEST_ASSERT_FALSE(clock.acceptNtp(52'001, {52'000, epoch + 3 * dayMs}));
    TEST_ASSERT_TRUE(clock.status(52'001).trust == UtcTrust::Confirmed);
    TEST_ASSERT_TRUE(clock.status(52'001).lastAttempt == SyncOutcome::Rejected);
    TEST_ASSERT_EQUAL_UINT64(52'000, clock.status(52'001).lastSuccess->monotonicMs);
    TEST_ASSERT_EQUAL_INT64(epoch / 1'000 + 2, *clock.sample(53'000).utc);
    TEST_ASSERT_FALSE(clock.takeConfirmation(72'001).has_value());

    clock.observeMonotonic(75'000);
    clock.observeMonotonic(1);
    TEST_ASSERT_TRUE(clock.status(75'001).trust == UtcTrust::TimerFault);
    TEST_ASSERT_FALSE(clock.sample(75'001).utc.has_value());
    TEST_ASSERT_FALSE(clock.acceptNtp(75'001, {75'001, epoch + 25'001}));
}

void test_forward_jump_needs_a_second_matching_reply_and_history_continuity() {
    UtcClock clock;
    HistoryClock history;
    TEST_ASSERT_TRUE(clock.acceptNtp(100, {100, epoch}));
    TEST_ASSERT_TRUE(history.confirmUtc(*clock.takeConfirmation(100)));
    TEST_ASSERT_TRUE(history.observe(clock.sample(60'100)).has_value());

    constexpr auto jumped = epoch + 91 * dayMs;
    TEST_ASSERT_FALSE(clock.acceptNtp(61'100, {61'100, jumped}));
    TEST_ASSERT_TRUE(clock.status(61'100).trust == UtcTrust::Rechecking);
    TEST_ASSERT_FALSE(history.observe(clock.sample(61'100)).has_value());
    TEST_ASSERT_FALSE(clock.acceptNtp(62'100, {62'100, jumped + 1'000}));
    TEST_ASSERT_FALSE(clock.takeConfirmation(180'100).has_value());
    TEST_ASSERT_FALSE(history.observe(clock.sample(180'100)).has_value());

    TEST_ASSERT_TRUE(clock.acceptNtp(181'100, {181'100, jumped + 120'000}));
    const auto confirmation = clock.takeConfirmation(181'200);
    TEST_ASSERT_TRUE(confirmation && history.confirmUtc(*confirmation));
    TEST_ASSERT_FALSE(history.observe(clock.sample(241'199)).has_value());
    TEST_ASSERT_TRUE(history.observe(clock.sample(241'200)).has_value());
    TEST_ASSERT_FALSE(clock.takeConfirmation(241'200).has_value());
}

void test_invalid_and_backward_utc_revoke_trust_without_changing_elapsed_time() {
    UtcClock clock;
    HistoryClock history;
    TEST_ASSERT_TRUE(clock.acceptNtp(100, {100, epoch}));
    TEST_ASSERT_TRUE(history.confirmUtc(*clock.takeConfirmation(100)));
    TEST_ASSERT_TRUE(history.observe(clock.sample(60'100)).has_value());

    TEST_ASSERT_FALSE(clock.acceptNtp(61'100, {61'100, 0}));
    TEST_ASSERT_FALSE(clock.sample(61'100).utc.has_value());
    TEST_ASSERT_TRUE(clock.status(61'100).lastAttempt == SyncOutcome::Rejected);
    TEST_ASSERT_FALSE(history.observe(clock.sample(61'100)).has_value());
    TEST_ASSERT_FALSE(clock.acceptNtp(92'100, {92'100, epoch - dayMs}));
    TEST_ASSERT_TRUE(clock.acceptNtp(122'100, {122'100, epoch - dayMs + 30'000}));
    const auto rebased = clock.sample(122'100);
    TEST_ASSERT_EQUAL_UINT64(122'000, rebased.monotonicMs - 100);
    TEST_ASSERT_EQUAL_INT64((epoch - dayMs) / 1'000 + 30, *rebased.utc);
    TEST_ASSERT_FALSE(history.confirmUtc(*clock.takeConfirmation(122'100)));
    TEST_ASSERT_FALSE(history.observe(clock.sample(182'100)).has_value());
}

void test_core_keeps_its_date_fence_and_requires_durable_reservation_offline() {
    UtcClock time;
    Irrigation engine(simulation::channels(), Recovery::FirstInitialization, 0);
    const auto config = simulation::twoPlants();
    const IrrigationRequest request{1, IrrigationSource::Manual, {1, 10}, {}};
    const auto init = engine.beginSave();
    TEST_ASSERT_TRUE(init && engine.finishSave(init->id, true));

    engine.observeTime(config, time.sample(100));
    TEST_ASSERT_TRUE(engine.accept(config, request).error == Rejection::InvalidTime);
    TEST_ASSERT_TRUE(time.acceptNtp(100, {100, epoch}));
    engine.observeTime(config, time.sample(100));
    const auto date = engine.beginSave();
    TEST_ASSERT_TRUE(date && engine.finishSave(date->id, true));
    const auto quotaDay = engine.state().date->day;

    time.noReply();
    engine.observeTime(config, time.sample(3'100));
    TEST_ASSERT_TRUE(static_cast<bool>(engine.accept(config, request)));
    TEST_ASSERT_FALSE(engine.issueStart(config).has_value());
    const auto reserve = engine.beginSave();
    TEST_ASSERT_TRUE(reserve && engine.finishSave(reserve->id, true));
    TEST_ASSERT_TRUE(engine.issueStart(config).has_value());

    TEST_ASSERT_FALSE(time.acceptNtp(4'100, {4'100, epoch - dayMs}));
    engine.observeTime(config, time.sample(4'100));
    TEST_ASSERT_EQUAL_INT64(quotaDay, engine.state().date->day);
    TEST_ASSERT_TRUE(engine.state().pending.has_value());
}

void writeTimestamp(NtpPacket& packet, std::size_t offset, std::uint64_t value) {
    for (std::size_t i = 0; i < 8; ++i) {
        packet[offset + i] = static_cast<std::uint8_t>(value >> ((7 - i) * 8));
    }
}

NtpPacket replyFor(const NtpRequest& request, std::int64_t utcMs) {
    auto packet = request.packet();
    packet[0] = 0x24;
    packet[1] = 2;
    for (std::size_t i = 0; i < 8; ++i) {
        packet[24 + i] = packet[40 + i];
    }
    const auto seconds = static_cast<std::uint32_t>(utcMs / 1'000 + 2'208'988'800LL);
    const auto fraction = (static_cast<std::uint64_t>(utcMs % 1'000) << 32) / 1'000;
    const auto stamp = (std::uint64_t{seconds} << 32) | fraction;
    writeTimestamp(packet, 32, stamp);
    writeTimestamp(packet, 40, stamp);
    return packet;
}

void test_ntp_validates_receive_window_and_decodes_both_eras() {
    const NtpRequest request{42, 0x0123456789ABCDEFull, 100, 300};
    constexpr std::int64_t afterEra = 2'208'988'800'500;  // 2040-01-01 00:00:00.500 UTC
    const auto packet = replyFor(request, afterEra);
    NtpObservation observation{};
    TEST_ASSERT_EQUAL_HEX8(0x01, request.packet()[40]);
    TEST_ASSERT_EQUAL_HEX8(0xEF, request.packet()[47]);
    TEST_ASSERT_TRUE(request.receive(42, 123, 299, packet, packet.size(), observation) == NtpReply::Rejected);
    TEST_ASSERT_TRUE(request.receive(42, 123, 20'099, packet, packet.size(), observation) == NtpReply::Accepted);
    TEST_ASSERT_EQUAL_INT64(afterEra, observation.utcMs);
    TEST_ASSERT_EQUAL_UINT64(20'099, observation.monotonicMs);
    TEST_ASSERT_TRUE(request.receive(42, 123, 20'100, packet, packet.size(), observation) == NtpReply::Rejected);
    TEST_ASSERT_TRUE(request.receive(42, 123, 20'101, packet, packet.size(), observation) == NtpReply::Rejected);
    const auto older = replyFor(request, epoch);
    TEST_ASSERT_TRUE(request.receive(42, 123, 300, older, older.size(), observation) == NtpReply::Accepted);
    TEST_ASSERT_EQUAL_INT64(epoch, observation.utcMs);
}

void test_ntp_discards_unrelated_and_invalid_packets_and_finishes_once() {
    const NtpRequest old{42, 1, 100, 101};
    const NtpRequest current{42, 2, 30'100, 30'101};
    const auto packet = replyFor(current, epoch);
    const auto late = replyFor(old, epoch - dayMs);
    NtpExchange exchange{2, 30'100, {}, false, false};
    NtpObservation observation{};
    TEST_ASSERT_TRUE(current.receive(42, 123, 30'200, late, late.size(), observation) == NtpReply::Unrelated);
    TEST_ASSERT_TRUE(current.receive(43, 123, 30'200, packet, packet.size(), observation) == NtpReply::Unrelated);
    TEST_ASSERT_TRUE(current.receive(42, 124, 30'200, packet, packet.size(), observation) == NtpReply::Unrelated);
    for (const auto flags : {0x23, 0x14, 0xE4, 0x2C}) {
        auto bad = packet;
        bad[0] = flags;
        const auto result = current.receive(42, 123, 30'200, bad, bad.size(), observation);
        TEST_ASSERT_TRUE(result == NtpReply::Rejected);
        TEST_ASSERT_FALSE(exchange.record(2, result, observation));
    }
    TEST_ASSERT_TRUE(exchange.rejected);
    TEST_ASSERT_FALSE(exchange.reply.has_value());
    for (const auto length : {32u, 47u, 49u, 1024u}) {
        TEST_ASSERT_TRUE(current.receive(42, 123, 30'200, packet, length, observation) == NtpReply::Rejected);
    }
    auto bad = packet;
    bad[1] = 0;
    TEST_ASSERT_TRUE(current.receive(42, 123, 30'200, bad, bad.size(), observation) == NtpReply::Rejected);
    bad = packet;
    writeTimestamp(bad, 40, 0);
    TEST_ASSERT_TRUE(current.receive(42, 123, 30'200, bad, bad.size(), observation) == NtpReply::Rejected);
    const auto good = current.receive(42, 123, 50'099, packet, packet.size(), observation);
    TEST_ASSERT_FALSE(exchange.record(1, good, observation));
    TEST_ASSERT_TRUE(exchange.record(2, good, observation));
    TEST_ASSERT_FALSE(exchange.record(2, good, {50'098, epoch + dayMs}));
    exchange.sendFailed(1);
    TEST_ASSERT_FALSE(exchange.failed);
    TEST_ASSERT_TRUE(exchange.finished(50'150));
    UtcClock clock;
    TEST_ASSERT_TRUE(clock.acceptNtp(50'150, *exchange.reply));
    TEST_ASSERT_EQUAL_UINT64(50'099, clock.status(50'150).lastSuccess->monotonicMs);
    UtcClock stale;
    TEST_ASSERT_FALSE(stale.acceptNtp(70'100, *exchange.reply));
    TEST_ASSERT_TRUE(stale.status(70'100).lastAttempt == SyncOutcome::Rejected);
    TEST_ASSERT_FALSE(stale.takeConfirmation(70'100).has_value());
    exchange = {};
    TEST_ASSERT_FALSE(exchange.record(2, good, observation));
    TEST_ASSERT_FALSE(exchange.reply.has_value());
}

void test_distinct_ntp_exchanges_are_needed_for_rechecking_and_cleanup() {
    UtcClock clock;
    HistoryClock history;
    const NtpRequest first{42, 1, 100, 100};
    const NtpRequest suspect{42, 2, 3'600'100, 3'600'100};
    const NtpRequest followup{42, 3, 3'630'100, 3'630'100};
    constexpr auto jumped = epoch + 91 * dayMs;
    NtpObservation observation{};
    auto wire = replyFor(first, epoch);
    TEST_ASSERT_TRUE(first.receive(42, 123, 101, wire, wire.size(), observation) == NtpReply::Accepted);
    TEST_ASSERT_TRUE(clock.acceptNtp(101, observation));
    TEST_ASSERT_TRUE(history.confirmUtc(*clock.takeConfirmation(101)));
    wire = replyFor(suspect, jumped);
    TEST_ASSERT_TRUE(suspect.receive(42, 123, 3'600'101, wire, wire.size(), observation) == NtpReply::Accepted);
    TEST_ASSERT_FALSE(clock.acceptNtp(3'600'101, observation));
    TEST_ASSERT_TRUE(followup.receive(42, 123, 3'630'101, wire, wire.size(), observation) == NtpReply::Unrelated);
    TEST_ASSERT_FALSE(clock.takeConfirmation(3'630'101).has_value());
    TEST_ASSERT_FALSE(history.observe(clock.sample(3'630'101)).has_value());
    TEST_ASSERT_EQUAL_UINT64(101, clock.status(3'630'101).lastSuccess->monotonicMs);
    wire = replyFor(followup, jumped + 30'000);
    TEST_ASSERT_TRUE(followup.receive(42, 123, 3'630'101, wire, wire.size(), observation) == NtpReply::Accepted);
    TEST_ASSERT_TRUE(clock.acceptNtp(3'630'101, observation));
    TEST_ASSERT_TRUE(history.confirmUtc(*clock.takeConfirmation(3'630'101)));
    TEST_ASSERT_FALSE(history.observe(clock.sample(3'690'100)).has_value());
    TEST_ASSERT_TRUE(history.observe(clock.sample(3'690'101)).has_value());
}

void test_direct_clock_reads_and_confirmation_advance_the_monotonic_fence() {
    UtcClock clock;
    TEST_ASSERT_TRUE(clock.acceptNtp(100, {100, epoch}));
    TEST_ASSERT_TRUE(clock.sample(180).utc.has_value());
    const auto regressed = clock.sample(160);
    TEST_ASSERT_EQUAL_UINT64(160, regressed.monotonicMs);
    TEST_ASSERT_FALSE(regressed.utc.has_value());
    TEST_ASSERT_FALSE(clock.takeConfirmation(181).has_value());
    TEST_ASSERT_TRUE(clock.status(181).trust == UtcTrust::TimerFault);

    UtcClock nextBoot;
    TEST_ASSERT_FALSE(nextBoot.takeConfirmation(100).has_value());
    TEST_ASSERT_TRUE(nextBoot.acceptNtp(180, {150, epoch}));
    TEST_ASSERT_FALSE(nextBoot.takeConfirmation(160).has_value());
    TEST_ASSERT_TRUE(nextBoot.status(190).trust == UtcTrust::TimerFault);
}

void test_station_events_are_gated_by_stop_start_and_real_address_time() {
    StationLink link;
    StationRetry station;
    link.starting();
    link.started();
    TEST_ASSERT_TRUE(link.ready());
    station.reset(true, 100);
    TEST_ASSERT_TRUE(station.poll(100, std::nullopt) == StationAction::Connect);
    link.connect();
    link.address(101, true);
    link.stopping();
    link.starting();
    link.address(102, true);
    link.started();  // 停止未确认的旧事件。
    link.lost();
    TEST_ASSERT_TRUE(link.awaitingStop());
    TEST_ASSERT_FALSE(link.addressAt().has_value());
    link.stopped();
    link.address(103, true);
    link.lost();
    link.started();
    TEST_ASSERT_TRUE(link.ready());
    TEST_ASSERT_FALSE(link.addressAt().has_value());
    station.reset(true, 300);
    TEST_ASSERT_TRUE(station.poll(300, link.addressAt()) == StationAction::Connect);
    link.connect();
    link.address(20'299, true);
    link.address(20'304, true);  // 延迟服务和续租不能改变初次获址时刻。
    TEST_ASSERT_TRUE(station.poll(20'305, link.addressAt()) == StationAction::None);
    TEST_ASSERT_TRUE(station.state() == StationState::Online);
    link.stopped();  // 不在停机阶段的事件不能撤销当前连接。
    TEST_ASSERT_EQUAL_UINT64(20'299, *link.addressAt());
    link.lost();
    link.address(20'307, true);
    TEST_ASSERT_FALSE(link.addressAt().has_value());

    station.reset(true, 30'000);
    station.poll(30'000, {});
    TEST_ASSERT_TRUE(station.poll(50'000, 50'000) == StationAction::Disconnect);
    station.reset(true, 60'000);
    station.poll(60'000, {});
    TEST_ASSERT_TRUE(station.poll(80'001, 80'001) == StationAction::Disconnect);
}

void test_provisioning_window_rejects_replays_and_latches_required_close() {
    ProvisioningWindow window;
    TEST_ASSERT_FALSE(window.canOpen(0));
    TEST_ASSERT_TRUE(window.canOpen(1));
    window.open(1, 100);
    TEST_ASSERT_TRUE(window.sameAuthorization(1));
    TEST_ASSERT_FALSE(window.canOpen(2));
    TEST_ASSERT_TRUE(window.usable(600'099));
    TEST_ASSERT_TRUE(window.shouldClose(600'100, false));
    TEST_ASSERT_FALSE(window.usable(600'100));
    TEST_ASSERT_TRUE(window.active());  // 关闭失败时窗口仍保留，拒绝续期。
    for (int attempt = 0; attempt < 3; ++attempt) {
        TEST_ASSERT_TRUE(window.autoClosePending());
        window.noteCloseFailure();
    }
    TEST_ASSERT_FALSE(window.autoClosePending());
    TEST_ASSERT_TRUE(window.shouldClose(606'100, false));
    TEST_ASSERT_FALSE(window.canOpen(2));
    window.closed();
    TEST_ASSERT_FALSE(window.canOpen(1));
    TEST_ASSERT_TRUE(window.canOpen(2));
    window.open(2, 606'102);
    window.savedStation();
    TEST_ASSERT_TRUE(window.sameAuthorization(2));
    TEST_ASSERT_FALSE(window.shouldClose(606'103, false));
    TEST_ASSERT_TRUE(window.shouldClose(606'104, true));
    TEST_ASSERT_TRUE(window.shouldClose(606'105, false));
    window.closed();
    window.open(3, 606'106);
    window.requestClose();
    TEST_ASSERT_TRUE(window.shouldClose(606'107, false));
}

}  // namespace

void setUp() {}
void tearDown() {}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_credentials_validate_station_and_require_protected_provisioning);
    RUN_TEST(test_station_timeout_link_loss_and_new_configuration_drive_bounded_reconnect);
    RUN_TEST(test_retry_wait_saturates_and_ordinary_ticks_do_not_repeat_commands);
    RUN_TEST(test_utc_starts_empty_and_preserves_the_confirmed_timeline_during_no_reply);
    RUN_TEST(test_stale_replies_and_small_corrections_do_not_rewind_the_clock);
    RUN_TEST(test_forward_jump_needs_a_second_matching_reply_and_history_continuity);
    RUN_TEST(test_invalid_and_backward_utc_revoke_trust_without_changing_elapsed_time);
    RUN_TEST(test_core_keeps_its_date_fence_and_requires_durable_reservation_offline);
    RUN_TEST(test_ntp_validates_receive_window_and_decodes_both_eras);
    RUN_TEST(test_ntp_discards_unrelated_and_invalid_packets_and_finishes_once);
    RUN_TEST(test_distinct_ntp_exchanges_are_needed_for_rechecking_and_cleanup);
    RUN_TEST(test_direct_clock_reads_and_confirmation_advance_the_monotonic_fence);
    RUN_TEST(test_station_events_are_gated_by_stop_start_and_real_address_time);
    RUN_TEST(test_provisioning_window_rejects_replays_and_latches_required_close);
    return UNITY_END();
}
