#pragma once

#include "core/model/Models.h"
#include <array>
#include <string_view>

namespace planthub::platform {

class WebCredentials {
public:
    void load();
#ifdef PLANTHUB_COMMISSION_STORAGE
    bool enroll(std::string_view password);
#endif
    bool ready() const { return state_ == State::Ready; }
    bool matches(std::string_view basicHeader, core::MonotonicMs now);

private:
    enum class State { Missing, Ready, Unavailable };
    using Hash = std::array<unsigned char, 32>;
    using Record = std::array<unsigned char, 49>;
    static bool derive(std::string_view password, const Record& record, Hash& hash);

    State state_ = State::Unavailable;
    Record record_{};
    std::optional<Hash> cachedHeader_;
    std::optional<core::MonotonicMs> failedAt_;
};

}  // namespace planthub::platform
