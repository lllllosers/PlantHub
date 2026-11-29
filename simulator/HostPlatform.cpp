#include "HostPlatform.h"

#include <charconv>
#include <fstream>
#include <map>
#include <stdexcept>

namespace planthub::simulator {
namespace {

using namespace std::chrono;
using namespace core;
namespace p = platform;

constexpr std::array<SoilCalibration, 2> soilCalibration{{{26000, 11000}, {25000, 10000}}};

bool persist(const fs::path& path, const p::SnapshotBytes& bytes) {
    auto temporary = path;
    temporary += L".tmp";
    const auto file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD written = 0;
    const auto size = static_cast<DWORD>(bytes.size());
    const bool flushed = WriteFile(file, bytes.data(), size, &written, nullptr) && written == size &&
                         FlushFileBuffers(file);
    CloseHandle(file);
    if (!flushed || !MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temporary.c_str());
        return false;
    }
    return true;
}

template <typename Snapshot>
app::LoadResult<Snapshot> loadSnapshot(const fs::path& path, std::size_t maximum,
                                     app::LoadResult<Snapshot> (*decode)(const p::SnapshotBytes&)) {
    std::error_code error;
    if (!fs::exists(path, error)) {
        return {error ? app::LoadStatus::ReadFailed : app::LoadStatus::Missing, {}};
    }
    const auto size = fs::file_size(path, error);
    if (error) {
        return {app::LoadStatus::ReadFailed, {}};
    }
    if (size > maximum || size == 0) {
        return {app::LoadStatus::Corrupt, {}};
    }
    std::ifstream input(path, std::ios::binary);
    p::SnapshotBytes bytes(static_cast<std::size_t>(size));
    if (!input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) {
        return {app::LoadStatus::ReadFailed, {}};
    }
    return decode(bytes);
}

app::ConfigSnapshot example() {
    SystemConfig config;
    config.sampleIntervalMs = 2'000;
    for (EntityId id = 1; id <= 2; ++id) {
        const auto channel = static_cast<LogicalChannel>(id);
        const auto suffix = std::to_string(id);
        config.plants.push_back({id, id == 1 ? "龟背竹" : "绿萝", true, id, id});
        config.soilSensors.push_back({id, "土壤探头 " + suffix, channel, soilCalibration[id - 1]});
        config.pumps.push_back({id, "模拟水泵 " + suffix, channel, 600.0f, 500, 20'000});
        IrrigationRule rule;
        rule.singleLimitMl = 150;
        rule.dailyLimitMl = 450;
        config.zones.push_back({id, "分区 " + suffix, id, id, rule});
    }
    return {config, {2, 2, 2, 2, 0}};
}

}  // namespace

HostClock::HostClock(std::optional<core::UtcSeconds> lastUtc)
    : anchor_(steady_clock::now()), utcAtStart_(std::max(
        duration_cast<milliseconds>(system_clock::now().time_since_epoch()),
        duration_cast<milliseconds>(seconds(lastUtc.value_or(0))))) {}

core::ClockSample HostClock::now() const {
    const auto ms = anchorMs_ + static_cast<MonotonicMs>(
        duration_cast<milliseconds>((steady_clock::now() - anchor_) * rate_).count());
    return {ms, utcAt(ms)};
}

void HostClock::setRate(int rate) {
    const auto real = steady_clock::now();
    anchorMs_ += static_cast<MonotonicMs>(duration_cast<milliseconds>((real - anchor_) * rate_).count());
    anchor_ = real;
    rate_ = rate;
}

core::UtcSeconds HostClock::utcAt(core::MonotonicMs ms) const {
    return duration_cast<seconds>(utcAtStart_ + milliseconds(ms)).count();
}

std::optional<app::SoilSample> HostSensors::readSoil(LogicalChannel channel) {
    const auto now = clock_.now();
    if (channel < 1 || channel > inputs.soilPercent.size()) {
        return app::SoilSample{now, app::Acquisition::Missing, {}};
    }
    const auto index = channel - 1;
    const auto status = inputs.soilStatus[index];
    const auto calibration = soilCalibration[index];
    const auto raw = calibration.dryRaw + (calibration.wetRaw - calibration.dryRaw) * inputs.soilPercent[index] / 100;
    return app::SoilSample{now, status, status == app::Acquisition::Success ? std::optional{raw} : std::nullopt};
}

std::optional<app::AirSample> HostSensors::readAir() {
    const auto now = clock_.now();
    if (inputs.airStatus != app::Acquisition::Success) {
        return app::AirSample{now, inputs.airStatus, {}, {}};
    }
    return app::AirSample{now, inputs.airStatus, inputs.temperatureTenths / 10.f, inputs.humidityTenths / 10.f};
}

void HostPump::start(const StartPermit& permit) {
    observe();
    const auto now = clock_.now().monotonicMs;
    const auto id = permit.plan.executionId;
    if (!id || id <= consumed_) {
        return;
    }
    consumed_ = id;
    if (active_ || permit.plan.channel < 1 || permit.plan.channel > 2 ||
        now >= std::min(permit.plannedStopMs, permit.hardStopMs)) {
        events_.push_back(PumpStopped{id, now, StopEvidence::NeverStarted, 0});
        return;
    }

    // 模拟事件以许可时刻为启动时刻，按同一单调时间轴计算两条截止线。
    active_ = permit;
    stopAt_ = std::min(permit.plannedStopMs, permit.hardStopMs);
    events_.push_back(app::PumpStarted{id, {permit.issuedAtMs, clock_.utcAt(permit.issuedAtMs)}});
}

void HostPump::priorityStop(StopRequest request) {
    observe();
    if (active_ && (!request.executionId || active_->plan.executionId == request.executionId)) {
        const auto stop = std::max(clock_.now().monotonicMs, active_->issuedAtMs + 1);
        stopAt_ = std::min(*stopAt_, stop);
        observe();
    }
}

void HostPump::observe() {
    if (stopAt_ && clock_.now().monotonicMs >= *stopAt_) {
        finish(*stopAt_);
    }
}

void HostPump::finish(MonotonicMs at) {
    const auto duration = static_cast<DurationMs>(at - active_->issuedAtMs);
    events_.push_back(PumpStopped{active_->plan.executionId, at, StopEvidence::Measured, duration});
    active_.reset();
    stopAt_.reset();
}

std::optional<app::PumpEvent> HostPump::pollEvent() {
    observe();
    if (events_.empty()) {
        return {};
    }
    const auto event = events_.front();
    events_.pop_front();
    return event;
}

std::optional<MonotonicMs> HostPump::remainingMs() const {
    if (!stopAt_) {
        return {};
    }
    const auto now = clock_.now().monotonicMs;
    return now < *stopAt_ ? *stopAt_ - now : 0;
}

std::optional<double> HostPump::estimatedVolumeMl() const {
    if (!active_) return {};
    const auto elapsed = std::min(clock_.now().monotonicMs, *stopAt_) - active_->issuedAtMs;
    return core::estimateVolumeMl(active_->plan.flowMlPerMin, static_cast<core::DurationMs>(elapsed));
}

HostStorage::HostStorage(const fs::path& directory, bool initialize)
    : config(directory / "config.bin"), runtime(directory / "runtime.bin"), history(directory / "history"),
      clockPath_(directory / "clock.utc") {
    fs::create_directories(directory);
    const auto lockPath = directory / "run.lock";
    lock_ = CreateFileW(lockPath.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (lock_ == INVALID_HANDLE_VALUE) {
        throw std::runtime_error("Cannot lock simulation data directory (already in use or inaccessible).");
    }
    try {
        if (initialize) {
            const auto currentConfig = config.load();
            const auto currentRuntime = runtime.load();
            if (currentRuntime.status == app::LoadStatus::Missing && currentConfig.status == app::LoadStatus::Missing &&
                !fs::exists(history.directory)) {
                const auto seed = p::encodeRuntime({{}, {}, true});
                if (!seed || !persist(runtime.path, *seed)) {
                    throw std::runtime_error("Cannot write simulation initialization seed.");
                }
            }
            const auto seed = runtime.load();
            if (seed.snapshot && seed.snapshot->initializing && currentConfig.status == app::LoadStatus::Missing &&
                !config.save(example())) {
                throw std::runtime_error("Cannot write simulation example configuration.");
            }
        }
    } catch (...) {
        CloseHandle(lock_);
        throw;
    }
}

std::optional<core::UtcSeconds> HostStorage::lastClockUtc() const {
    if (!fs::exists(clockPath_)) return {};
    std::ifstream file(clockPath_, std::ios::binary);
    char bytes[24];
    file.read(bytes, sizeof(bytes));
    const auto end = bytes + file.gcount();
    UtcSeconds utc = 0;
    const auto parsed = std::from_chars(bytes, end, utc);
    if (!file.eof() || parsed.ec != std::errc{} || parsed.ptr != end ||
        utc <= 0 || utc >= 253402300800LL) {
        throw std::runtime_error("Invalid saved simulation clock.");
    }
    return utc;
}

bool HostStorage::saveClockUtc(core::UtcSeconds utc) const {
    const auto value = std::to_string(utc);
    return persist(clockPath_, {value.begin(), value.end()});
}

HostStorage::~HostStorage() {
    runtime.join();
    CloseHandle(lock_);
}

app::LoadResult<app::ConfigSnapshot> HostStorage::Configuration::load() {
    return loadSnapshot(path, p::maxConfigBytes, p::decodeConfig);
}

bool HostStorage::Configuration::save(const app::ConfigSnapshot& snapshot) {
    const auto bytes = p::encodeConfig(snapshot);
    return bytes && persist(path, *bytes);
}

app::LoadResult<app::RuntimeSnapshot> HostStorage::Runtime::load() {
    auto result = loadSnapshot(path, p::maxRuntimeBytes, p::decodeRuntime);
    if (result.snapshot) {
        confirmed_ = result.snapshot->critical;
    }
    return result;
}

void HostStorage::Runtime::startSave(SaveId id, const app::RuntimeSnapshot& snapshot) {
    saving_ = std::async(std::launch::async, [this, id, candidate = app::RuntimeSnapshot(snapshot)]() mutable {
        const auto bytes = p::encodeRuntime(candidate);
        return WriteResult{{id, bytes && persist(path, *bytes)}, std::move(candidate.critical)};
    });
}

std::optional<app::SaveCompletion> HostStorage::Runtime::pollSave() {
    if (saving_.valid() && saving_.wait_for(milliseconds(0)) == std::future_status::ready) {
        auto written = saving_.get();
        if (written.completion.reliable) {
            confirmed_ = std::move(written.state);
        }
        return written.completion;
    }
    return {};
}

void HostStorage::Runtime::join() {
    if (saving_.valid()) {
        saving_.wait();
    }
}

bool HostStorage::History::append(p::HistoryKind kind, std::optional<UtcSeconds> utc,
                                  const std::optional<std::string>& row) {
    if (!row) {
        return false;
    }
    const auto name = p::historyFilename(utc);
    if (!name) {
        return false;
    }
    const auto folder = directory / (kind == p::HistoryKind::Irrigation ? "irrigation" : "monitoring");
    std::error_code error;
    fs::create_directories(folder, error);
    if (error) {
        return false;
    }
    const auto path = folder / *name;
    std::uintmax_t size = 0;
    if (fs::exists(path, error)) {
        size = fs::file_size(path, error);
        if (size && !error) {
            std::ifstream existing(path, std::ios::binary);
            std::string header;
            std::getline(existing, header);
            existing.seekg(-1, std::ios::end);
            if (header + '\n' != p::historyHeader(kind) || existing.get() != '\n') {
                return false;
            }
        }
    }
    if (error) {
        return false;
    }
    std::ofstream file(path, std::ios::binary | std::ios::app);
    if (!size) {
        file << p::historyHeader(kind);
    }
    file << *row;
    file.close();
    if (!file) {
        if (fs::exists(path, error) && !error) {
            fs::resize_file(path, size, error);
        }
        return false;
    }
    return true;
}

bool HostStorage::History::writeMonitoring(const app::MonitoringSnapshot& snapshot) {
    bool success = true;
    for (const auto& reading : snapshot.soil) {
        success = append(p::HistoryKind::Monitoring, reading.sampledAtUtcSeconds, p::monitoringCsv(reading)) && success;
    }
    if (snapshot.air) {
        success = append(p::HistoryKind::Monitoring, snapshot.air->sampledAtUtcSeconds,
                         p::monitoringCsv(*snapshot.air)) && success;
    }
    return success;
}

bool HostStorage::History::writeIrrigation(const IrrigationRecord& record) {
    return append(p::HistoryKind::Irrigation, record.startedAtUtcSeconds, p::irrigationCsv(record));
}

std::vector<std::string> HostStorage::History::irrigationRows(std::optional<ExecutionId> before, std::size_t limit,
                                                              bool latestPerZone) const {
    const auto folder = directory / "irrigation";
    std::map<ExecutionId, std::string, std::greater<>> rows;
    std::map<EntityId, ExecutionId> zoneLatest;
    if (!fs::exists(folder)) {
        return {};
    }
    for (const auto& item : fs::directory_iterator(folder)) {
        const auto name = item.path().filename().string();
        if (!item.is_regular_file() || (name != p::untimedFile && !p::historyFileDay(name))) {
            continue;
        }
        std::ifstream file(item.path(), std::ios::binary);
        std::string line;
        if (!std::getline(file, line) || line + '\n' != p::historyHeader(p::HistoryKind::Irrigation)) {
            throw std::runtime_error("Cannot read irrigation history header.");
        }
        while (std::getline(file, line)) {
            const auto comma = line.find(',');
            ExecutionId id = 0;
            if (comma == std::string::npos || file.eof()) {
                throw std::runtime_error("Incomplete irrigation history row.");
            }
            const auto end = line.data() + comma;
            const auto parsed = std::from_chars(line.data(), end, id);
            if (parsed.ec != std::errc{} || parsed.ptr != end || !id) {
                throw std::runtime_error("Invalid irrigation execution ID.");
            }
            if (latestPerZone) {
                const auto zoneEnd = line.find(',', comma + 1);
                if (zoneEnd == std::string::npos) throw std::runtime_error("Invalid irrigation zone.");
                EntityId zone = 0;
                const auto endOfZone = line.data() + zoneEnd;
                const auto zoneParsed = std::from_chars(end + 1, endOfZone, zone);
                if (zoneParsed.ec != std::errc{} || zoneParsed.ptr != endOfZone || !zone) {
                    throw std::runtime_error("Invalid irrigation zone.");
                }
                auto& latest = zoneLatest[zone];
                if (id > latest) {
                    rows.erase(latest);
                    latest = id;
                    rows.emplace(id, line);
                }
                continue;
            }
            if ((!before || id < *before) && (rows.size() < limit || id > rows.rbegin()->first)) {
                rows.emplace(id, line);
                if (rows.size() > limit) {
                    rows.erase(std::prev(rows.end()));
                }
            }
        }
        if (file.bad()) {
            throw std::runtime_error("Cannot read irrigation history.");
        }
    }
    std::vector<std::string> result;
    for (auto& entry : rows) {
        result.push_back(std::move(entry.second));
    }
    return result;
}

}  // namespace planthub::simulator
