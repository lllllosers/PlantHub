#pragma once

#include "application/ports/Devices.h"
#include "platform/storage/HistoryFormat.h"
#include "platform/storage/SnapshotCodec.h"

#include <windows.h>

#include <array>
#include <chrono>
#include <deque>
#include <filesystem>
#include <future>

namespace planthub::simulator {

namespace fs = std::filesystem;
namespace app = application;

class HostClock final : public app::Clock {
public:
    explicit HostClock(std::optional<core::UtcSeconds> lastUtc = {});
    core::ClockSample now() const override;
    core::UtcSeconds utcAt(core::MonotonicMs ms) const;
    int rate() const { return rate_; }
    void setRate(int rate);

private:
    std::chrono::steady_clock::time_point anchor_;
    core::MonotonicMs anchorMs_ = 0;
    int rate_ = 1;
    const std::chrono::milliseconds utcAtStart_;
};

struct SensorInputs {
    std::array<int, 2> soilPercent{43, 68};
    std::array<app::Acquisition, 2> soilStatus{app::Acquisition::Success, app::Acquisition::Success};
    int temperatureTenths = 246;
    int humidityTenths = 625;
    app::Acquisition airStatus = app::Acquisition::Success;
};

class HostSensors final : public app::SensorSource {
public:
    explicit HostSensors(const HostClock& clock) : clock_(clock) {}
    std::optional<app::SoilSample> readSoil(core::LogicalChannel channel) override;
    std::optional<app::AirSample> readAir() override;
    SensorInputs inputs;

private:
    const HostClock& clock_;
};

class HostPump final : public app::PumpController {
public:
    explicit HostPump(const HostClock& clock) : clock_(clock) {}
    void start(const core::StartPermit& permit) override;
    void priorityStop(core::StopRequest request) override;
    bool allPumpsVerifiedOff() const override { return !active_; }
    std::optional<app::PumpEvent> pollEvent() override;
    std::optional<core::MonotonicMs> remainingMs() const;
    std::optional<double> estimatedVolumeMl() const;

private:
    void observe();
    void finish(core::MonotonicMs at);

    const HostClock& clock_;
    std::optional<core::StartPermit> active_;
    std::optional<core::MonotonicMs> stopAt_;
    std::deque<app::PumpEvent> events_;
    core::ExecutionId consumed_ = 0;
};

class HostStorage {
public:
    explicit HostStorage(const fs::path& directory, bool initialize);
    ~HostStorage();
    HostStorage(const HostStorage&) = delete;
    HostStorage& operator=(const HostStorage&) = delete;
    std::optional<core::UtcSeconds> lastClockUtc() const;
    bool saveClockUtc(core::UtcSeconds utc) const;

    struct Configuration final : app::ConfigStore {
        explicit Configuration(fs::path path) : path(std::move(path)) {}
        app::LoadResult<app::ConfigSnapshot> load() override;
        bool save(const app::ConfigSnapshot& snapshot) override;
        const fs::path path;
    } config;

    struct Runtime final : app::RuntimeStateStore {
        explicit Runtime(fs::path path) : path(std::move(path)) {}
        app::LoadResult<app::RuntimeSnapshot> load() override;
        void startSave(core::SaveId id, const app::RuntimeSnapshot& snapshot) override;
        std::optional<app::SaveCompletion> pollSave() override;
        const core::CriticalState* persisted() const { return confirmed_ ? &*confirmed_ : nullptr; }
        void join();
        const fs::path path;

    private:
        struct WriteResult {
            app::SaveCompletion completion;
            core::CriticalState state;
        };
        std::future<WriteResult> saving_;
        std::optional<core::CriticalState> confirmed_;
    } runtime;

    struct History final : app::HistorySink {
        explicit History(fs::path path) : directory(std::move(path)) {}
        bool writeMonitoring(const app::MonitoringSnapshot& snapshot) override;
        bool writeIrrigation(const core::IrrigationRecord& record) override;
        std::vector<std::string> irrigationRows(std::optional<core::ExecutionId> before, std::size_t limit,
                                                bool latestPerZone = false) const;
        const fs::path directory;

    private:
        bool append(platform::HistoryKind kind, std::optional<core::UtcSeconds> utc,
                    const std::optional<std::string>& row);
    } history;

private:
    // 锁的寿命覆盖后台保存任务。
    HANDLE lock_ = INVALID_HANDLE_VALUE;
    fs::path clockPath_;
};

}  // namespace planthub::simulator
