#pragma once

#include "platform/storage/SnapshotCodec.h"

#include <atomic>
#include <utility>

namespace planthub::platform {

// 单个槽位从提交保留至轮询取走确认。只有后台执行者可提交 Flash。
class RuntimeSave {
public:
    bool submit(core::SaveId id, const application::RuntimeSnapshot& snapshot, bool available) {
        auto expected = State::Idle;
        if (!state_.compare_exchange_strong(expected, State::Copying)) {
            return false;
        }
        completion_ = {id, false};
        if (available) {
            bytes_ = encodeRuntime(snapshot);
        }
        state_ = bytes_ ? State::Queued : State::Completed;
        return true;
    }

    template <typename Write>
    void write(Write persist) {
        auto expected = State::Queued;
        if (!state_.compare_exchange_strong(expected, State::Writing)) {
            return;
        }
        completion_.reliable = persist(*bytes_);
        bytes_.reset();
        state_ = State::Completed;
    }

    std::optional<application::SaveCompletion> poll() {
        auto expected = State::Completed;
        if (!state_.compare_exchange_strong(expected, State::Taking)) {
            return {};
        }
        const auto result = completion_;
        state_ = State::Idle;
        return result;
    }

private:
    enum class State : std::uint32_t { Idle, Copying, Queued, Writing, Completed, Taking };
    std::atomic<State> state_{State::Idle};
    std::optional<SnapshotBytes> bytes_;
    application::SaveCompletion completion_{};
};

// 仅显式初始化入口才能创建 initializing 快照。配置槽从未写入时可继续初始化。
inline bool mayInitializeConfig(bool untouched, const application::LoadResult<application::RuntimeSnapshot>& runtime) {
    return untouched && runtime.status == application::LoadStatus::Loaded &&
           runtime.snapshot && runtime.snapshot->initializing;
}

}  // namespace planthub::platform
