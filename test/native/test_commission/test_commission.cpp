#include <unity.h>

#include "platform/esp32/commission/CommissionLine.h"
#include "platform/storage/HistoryCommissioning.h"

namespace {

using namespace planthub::platform;
using Result = HistoryCommissionResult;

struct Device {
    HistoryAuthorization durable = HistoryAuthorization::None;
    HistoryProbe filesystem = HistoryProbe::Unmountable;
    BlankPartition raw = BlankPartition::Blank;
    bool failFormat = false;
    bool failJournal = false;
    bool failCompletion = false;
    unsigned formats = 0;
    unsigned commits = 0;

    Result commission() {
        return commissionHistory(durable, [&] { return filesystem; }, [&] { return raw; },
            [&](HistoryAuthorization state) {
                ++commits;
                if (failJournal || (failCompletion && state == HistoryAuthorization::Complete)) {
                    return false;
                }
                durable = state;
                return true;
            }, [&] {
                TEST_ASSERT_TRUE(durable == HistoryAuthorization::Pending);
                ++formats;
                raw = BlankPartition::NonBlank;
                if (failFormat) { return false; }
                filesystem = HistoryProbe::Usable;
                return true;
            });
    }
};

void test_format_requires_readable_blank_target_and_durable_authorization() {
    Device device;
    device.raw = BlankPartition::NonBlank;
    TEST_ASSERT_TRUE(device.commission() == Result::NonBlank);
    device.raw = BlankPartition::ReadError;
    TEST_ASSERT_TRUE(device.commission() == Result::ReadError);
    device.raw = BlankPartition::Blank;
    device.filesystem = HistoryProbe::Error;
    TEST_ASSERT_TRUE(device.commission() == Result::MountError);
    device.filesystem = HistoryProbe::Unmountable;
    device.failJournal = true;
    TEST_ASSERT_TRUE(device.commission() == Result::JournalError);
    TEST_ASSERT_EQUAL_UINT(0, device.formats);
    TEST_ASSERT_TRUE(device.durable == HistoryAuthorization::None);
}

void test_only_explicit_resume_can_continue_a_partial_first_format() {
    Device device;
    device.failFormat = true;
    TEST_ASSERT_TRUE(device.commission() == Result::FormatError);
    TEST_ASSERT_TRUE(device.durable == HistoryAuthorization::Pending);
    TEST_ASSERT_FALSE(historyMountAllowed(device.durable));
    TEST_ASSERT_EQUAL_UINT(1, device.formats);
    device.failFormat = false;
    TEST_ASSERT_TRUE(device.commission() == Result::Ready);
    TEST_ASSERT_TRUE(historyMountAllowed(device.durable));
    TEST_ASSERT_EQUAL_UINT(2, device.formats);
    device.filesystem = HistoryProbe::Unmountable;
    TEST_ASSERT_TRUE(device.commission() == Result::Protected);
    TEST_ASSERT_EQUAL_UINT(2, device.formats);
}

void test_usable_filesystem_is_never_formatted_including_interrupted_completion() {
    Device existing;
    existing.filesystem = HistoryProbe::Usable;
    TEST_ASSERT_TRUE(existing.commission() == Result::Protected);
    TEST_ASSERT_EQUAL_UINT(0, existing.formats);

    Device device;
    device.failCompletion = true;
    TEST_ASSERT_TRUE(device.commission() == Result::JournalError);
    TEST_ASSERT_FALSE(historyMountAllowed(device.durable));
    device.failCompletion = false;
    TEST_ASSERT_TRUE(device.commission() == Result::Ready);
    TEST_ASSERT_EQUAL_UINT(1, device.formats);

    device.durable = HistoryAuthorization::Unavailable;
    TEST_ASSERT_FALSE(historyMountAllowed(device.durable));
    TEST_ASSERT_TRUE(device.commission() == Result::JournalError);
    TEST_ASSERT_EQUAL_UINT(1, device.formats);
}

void test_commission_line_does_not_accept_control_characters_or_truncated_commands() {
    CommissionLine input;
    unsigned accepted = 0, rejected = 0;
    const auto feed = [&](std::string_view bytes) {
        for (const unsigned char byte : bytes) {
            input.consume(byte, [&](std::string_view command) {
                TEST_ASSERT_TRUE(command == "FORMAT NEW LITTLEFS");
                ++accepted;
            }, [&] { ++rejected; });
        }
    };
    feed("FORMAT NEW LITTLEFS\r\n");
    feed("FORMAT NEW LITTLEFS");
    feed(std::string_view("\0\n", 2));
    feed("FORMAT NEW LITTLEFS");
    for (unsigned i = 0; i < 80; ++i) { feed("x"); }
    feed("\n");
    TEST_ASSERT_EQUAL_UINT(1, accepted);
    TEST_ASSERT_EQUAL_UINT(2, rejected);
}

}  // namespace

void setUp() {}
void tearDown() {}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_format_requires_readable_blank_target_and_durable_authorization);
    RUN_TEST(test_only_explicit_resume_can_continue_a_partial_first_format);
    RUN_TEST(test_usable_filesystem_is_never_formatted_including_interrupted_completion);
    RUN_TEST(test_commission_line_does_not_accept_control_characters_or_truncated_commands);
    return UNITY_END();
}
