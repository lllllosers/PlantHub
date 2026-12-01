#pragma once

#include "platform/storage/SnapshotCodec.h"

#include <atomic>
#include <new>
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
            try {
                bytes_ = encodeRuntime(snapshot);
                if (bytes_) lastEncodedSize_ = bytes_->size();
            } catch (const std::bad_alloc&) {
                bytes_.reset();
            }
        }
        state_ = bytes_ ? State::Queued : State::Completed;
        return true;
    }

    // 仅提交者上下文访问，后台写任务不读写此信息。
    std::optional<std::size_t> lastEncodedSize() const { return lastEncodedSize_; }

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
    std::optional<std::size_t> lastEncodedSize_;
    application::SaveCompletion completion_{};
};

}  // namespace planthub::platform
