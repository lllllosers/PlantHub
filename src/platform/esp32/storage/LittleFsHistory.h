#pragma once

#include "platform/storage/HistoryFormat.h"

#include <functional>

namespace planthub::platform {

enum class HistoryStatus { Ok, Unavailable, UntrustedTime, Capacity, InvalidRecord, IoFailed };

// 挂载、写入、维护及读取均在同一个普通服务上下文中顺序调用。回调不得重入。
class LittleFsHistory final : public application::HistorySink {
public:
    using FileVisitor = std::function<bool(std::string_view name, std::size_t bytes)>;
    using ChunkVisitor = std::function<bool(std::string_view data)>;

    bool mount();
    bool writeMonitoring(const application::MonitoringSnapshot& snapshot) override;
    bool writeIrrigation(const core::IrrigationRecord& record) override;
    HistoryStatus lastWriteStatus() const { return lastWriteStatus_; }

    bool confirmCleanupUtc(core::ClockSample confirmed) { return clock_.confirmUtc(confirmed); }
    HistoryStatus maintain(const core::SystemConfig& config, core::ClockSample now);
    bool list(HistoryKind kind, const FileVisitor& visit) const;
    bool stream(HistoryKind kind, std::string_view filename, const ChunkVisitor& visit) const;

private:
    HistoryStatus append(HistoryKind kind, std::optional<core::UtcSeconds> utc,
                         const std::optional<std::string>& row);

    struct RetentionRun {
        core::LocalDay day;
        std::uint32_t monitoringDays;
        std::uint32_t irrigationDays;
    };

    bool mounted_ = false;
    HistoryStatus lastWriteStatus_ = HistoryStatus::Ok;
    HistoryClock clock_;
    std::optional<RetentionRun> lastCleanup_;
};

}  // namespace planthub::platform
