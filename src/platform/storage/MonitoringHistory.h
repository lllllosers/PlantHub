#pragma once

#include "platform/storage/HistoryFormat.h"
#include <array>
#include <functional>

namespace planthub::platform {

class MonitoringHistory {
public:
    using Read = std::function<std::optional<std::size_t>(std::string_view, std::size_t, char*, std::size_t)>;

    MonitoringHistory(application::MonitoringQuery query, core::UtcSeconds end, core::DurationMs intervalMs);
    // 每次最多读取一个块。返回 false 表示 I/O 或文件头出错。
    bool step(const Read& read);
    bool complete() const { return fileDay_ > lastDay_; }
    bool limited() const { return limited_; }
    std::vector<application::MonitoringPoint> points() const;
    core::UtcSeconds start() const { return start_; }
    core::UtcSeconds end() const { return end_; }

private:
    void collect(std::string_view row);

    static constexpr std::size_t bucketCount = 288;
    static constexpr std::size_t fileByteLimit = 128 * 1024;
    application::MonitoringQuery query_;
    core::UtcSeconds start_, end_;
    core::LocalDay fileDay_, lastDay_;
    const core::UtcSeconds gapSeconds_;
    std::size_t offset_ = 0;
    std::string line_;
    bool header_ = true, limited_ = false, skipLine_ = false, gapPending_ = true;
    std::optional<core::UtcSeconds> previous_;
    std::array<std::optional<application::MonitoringPoint>, bucketCount> buckets_{};
    std::array<char, 4096> buffer_{};
};

}  // namespace planthub::platform
