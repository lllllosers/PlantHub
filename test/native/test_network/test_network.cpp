#include <unity.h>

#include "../test_application/Simulation.h"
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
    TEST_ASSERT_TRUE(station.poll(200, true) == StationAction::None);

    station.reset(true, 200);
    TEST_ASSERT_TRUE(station.poll(200, false) == StationAction::Connect);
    TEST_ASSERT_TRUE(station.poll(20'199, false) == StationAction::None);
    TEST_ASSERT_TRUE(station.poll(20'200, false) == StationAction::Disconnect);
    TEST_ASSERT_TRUE(station.issue() == StationIssue::AddressTimeout);
    TEST_ASSERT_TRUE(station.poll(22'199, false) == StationAction::None);
    TEST_ASSERT_TRUE(station.poll(22'200, false) == StationAction::Connect);
    station.connectFailed(22'200);
    TEST_ASSERT_TRUE(station.issue() == StationIssue::ConnectRejected);
    TEST_ASSERT_TRUE(station.poll(26'199, false) == StationAction::None);
    TEST_ASSERT_TRUE(station.poll(26'200, false) == StationAction::Connect);
    TEST_ASSERT_TRUE(station.poll(26'300, true) == StationAction::None);
    TEST_ASSERT_TRUE(station.state() == StationState::Online && station.issue() == StationIssue::None);
    TEST_ASSERT_TRUE(station.poll(26'400, false) == StationAction::Disconnect);
    TEST_ASSERT_TRUE(station.issue() == StationIssue::LinkLost);
    TEST_ASSERT_TRUE(station.poll(28'399, false) == StationAction::None);
    TEST_ASSERT_TRUE(station.poll(28'400, false) == StationAction::Connect);
    TEST_ASSERT_TRUE(station.poll(28'401, true) == StationAction::None);
    TEST_ASSERT_TRUE(station.state() == StationState::Online);

    station.reset(true, 28'402);
    TEST_ASSERT_TRUE(station.state() == StationState::Waiting);
    TEST_ASSERT_TRUE(station.poll(28'402, false) == StationAction::Connect);
}

void test_retry_wait_saturates_and_ordinary_ticks_do_not_repeat_commands() {
    StationRetry station;
    station.reset(true, 300);
    MonotonicMs now = 300;
    for (const auto wait : {2'000u, 4'000u, 8'000u, 16'000u, 32'000u, 60'000u, 60'000u}) {
        TEST_ASSERT_TRUE(station.poll(now, false) == StationAction::Connect);
        station.connectFailed(now);
        TEST_ASSERT_TRUE(station.poll(now, false) == StationAction::None);
        TEST_ASSERT_TRUE(station.poll(now - 1, false) == StationAction::None);
        TEST_ASSERT_TRUE(station.poll(now + wait - 1, false) == StationAction::None);
        now += wait;
    }
    TEST_ASSERT_TRUE(station.poll(now, false) == StationAction::Connect);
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
    TEST_ASSERT_FALSE(clock.status(60'999).continuous);
    TEST_ASSERT_TRUE(clock.status(61'000).continuous);
    TEST_ASSERT_EQUAL_UINT64(1'000, clock.status(61'000).lastSuccess->monotonicMs);
    TEST_ASSERT_TRUE(clock.takeConfirmation(1'050).has_value());
    TEST_ASSERT_FALSE(clock.takeConfirmation(1'051).has_value());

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
    TEST_ASSERT_EQUAL_INT64(epoch / 1'000 + 2, *clock.sample(53'000).utc);
    TEST_ASSERT_FALSE(clock.acceptNtp(52'001, {52'000, epoch + 3 * dayMs}));
    TEST_ASSERT_TRUE(clock.status(52'001).trust == UtcTrust::Confirmed);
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
    return UNITY_END();
}
