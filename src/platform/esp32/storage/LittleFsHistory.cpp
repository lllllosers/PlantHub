#include "platform/esp32/storage/LittleFsHistory.h"

#include "platform/esp32/storage/NvsStores.h"

#include <esp_littlefs.h>
#include <esp_partition.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <esp_log.h>

#include <array>
#include <cerrno>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace planthub::platform {
namespace {

constexpr char tag[] = "PlantHubHistory";
constexpr char partition[] = "spiffs";
constexpr char mountPath[] = "/littlefs";
constexpr char historyRoot[] = "/littlefs/history";
constexpr char monitoringDirectory[] = "/littlefs/history/monitoring";
constexpr char irrigationDirectory[] = "/littlefs/history/irrigation";
constexpr std::size_t monitoringUntimedLimit = 256 * 1024;
constexpr std::size_t irrigationUntimedLimit = 128 * 1024;

esp_vfs_littlefs_conf_t mountOptions() {
    esp_vfs_littlefs_conf_t options{};
    options.base_path = mountPath;
    options.partition_label = partition;
    return options;
}

const esp_partition_t* historyPartition() {
    return esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, partition);
}

HistoryProbe probeFileSystem() {
    auto options = mountOptions();
    options.read_only = true;
    const auto status = esp_vfs_littlefs_register(&options);
    if (status == ESP_OK) {
        return esp_vfs_littlefs_unregister(partition) == ESP_OK ? HistoryProbe::Usable : HistoryProbe::Error;
    }
    return status == ESP_FAIL ? HistoryProbe::Unmountable : HistoryProbe::Error;
}

BlankPartition checkBlankPartition() {
    const auto* target = historyPartition();
    if (!target || target->encrypted) {
        return BlankPartition::ReadError;
    }
    std::array<std::uint8_t, 512> bytes{};
    for (std::size_t offset = 0; offset < target->size; offset += bytes.size()) {
        const auto count = std::min<std::size_t>(bytes.size(), target->size - offset);
        if (esp_partition_read(target, offset, bytes.data(), count) != ESP_OK) {
            return BlankPartition::ReadError;
        }
        if (std::any_of(bytes.begin(), bytes.begin() + count, [](std::uint8_t b) { return b != 0xff; })) {
            return BlankPartition::NonBlank;
        }
        if (offset % (64 * 1024) == 0) {
            vTaskDelay(1);
        }
    }
    return BlankPartition::Blank;
}

const char* directory(HistoryKind kind) {
    return kind == HistoryKind::Monitoring ? monitoringDirectory : irrigationDirectory;
}

std::string pathTo(HistoryKind kind, std::string_view filename) {
    std::string path(directory(kind));
    path += '/';
    path.append(filename);
    return path;
}

bool managed(std::string_view filename) {
    return filename == untimedFile || historyFileDay(filename).has_value();
}

bool makeDirectory(const char* path) {
    if (::mkdir(path, 0755) == 0) {
        return true;
    }
    struct stat entry{};
    return errno == EEXIST && ::stat(path, &entry) == 0 && S_ISDIR(entry.st_mode);
}

bool csvIntact(int fd, off_t size, std::string_view header) {
    if (size == 0) {
        return true;
    }
    char buffer[160];
    char last = 0;
    return header.size() <= sizeof(buffer) && size >= static_cast<off_t>(header.size()) &&
           ::read(fd, buffer, header.size()) == static_cast<ssize_t>(header.size()) &&
           std::string_view(buffer, header.size()) == header &&
           ::lseek(fd, -1, SEEK_END) >= 0 && ::read(fd, &last, 1) == 1 && last == '\n';
}

bool appendFile(int fd, off_t previousSize, std::string_view payload) {
    if (::lseek(fd, previousSize, SEEK_SET) < 0) {
        return false;
    }
    if (::write(fd, payload.data(), payload.size()) == static_cast<ssize_t>(payload.size()) && ::fsync(fd) == 0) {
        return true;
    }
    // 只尝试恢复原文件长度。恢复失败时，下次写入仍须检查表头及行尾。
    if (::ftruncate(fd, previousSize) != 0 || ::fsync(fd) != 0) {
        ESP_LOGE(tag, "could not restore CSV after partial append");
    }
    return false;
}

}  // namespace

bool LittleFsHistory::mount() {
    if (!mounted_) {
        if (!historyMountAllowed(historyAuthorization())) {
            mountError_ = ESP_ERR_INVALID_STATE;
            return false;
        }
        const auto options = mountOptions();
        mountError_ = esp_vfs_littlefs_register(&options);
        if (mountError_ != ESP_OK) {
            ESP_LOGE(tag, "mount: %s", esp_err_to_name(mountError_));
            return false;
        }
        mounted_ = makeDirectory(historyRoot) && makeDirectory(monitoringDirectory) && makeDirectory(irrigationDirectory);
        if (!mounted_) {
            mountError_ = ESP_FAIL;
            esp_vfs_littlefs_unregister(partition);
        }
    }
    return mounted_;
}

std::optional<std::size_t> LittleFsHistory::availableBytes() const {
    std::size_t total = 0, used = 0;
    if (!mounted_ || esp_littlefs_info(partition, &total, &used) != ESP_OK || used > total) {
        return {};
    }
    return total - used;
}

HistoryCommissionResult LittleFsHistory::initializeNewFileSystem() {
    if (mounted_) {
        return HistoryCommissionResult::Protected;
    }
    const auto result = commissionHistory(historyAuthorization(), probeFileSystem, checkBlankPartition,
        saveHistoryAuthorization, [] {
            const auto* target = historyPartition();
            return target && !target->encrypted && esp_littlefs_format_partition(target) == ESP_OK;
        });
    if (result == HistoryCommissionResult::Ready && !mount()) {
        return HistoryCommissionResult::MountError;
    }
    return result;
}

HistoryStatus LittleFsHistory::append(HistoryKind kind, std::optional<core::UtcSeconds> utc,
                                      const std::optional<std::string>& row) {
    if (!mounted_) {
        return HistoryStatus::Unavailable;
    }
    const auto filename = historyFilename(utc);
    if (!filename || !row) {
        return HistoryStatus::InvalidRecord;
    }
    const auto header = historyHeader(kind);
    std::size_t capacity = 0, used = 0;
    if (esp_littlefs_info(partition, &capacity, &used) != ESP_OK) {
        return HistoryStatus::IoFailed;
    }
    if (!historyAppendFits(capacity, used, header.size() + row->size())) {
        // 下次具备可信时间时重新检查过期文件。
        lastCleanup_.reset();
        return HistoryStatus::Capacity;
    }

    const auto path = pathTo(kind, *filename);
    const auto fd = ::open(path.c_str(), O_RDWR | O_CREAT, 0644);
    if (fd < 0) {
        return errno == ENOSPC ? HistoryStatus::Capacity : HistoryStatus::IoFailed;
    }

    auto status = HistoryStatus::IoFailed;
    struct stat entry{};
    if (::fstat(fd, &entry) == 0 && S_ISREG(entry.st_mode) && entry.st_size >= 0 &&
        csvIntact(fd, entry.st_size, header)) {
        std::string payload;
        if (entry.st_size == 0) {
            payload = header;
        }
        payload += *row;
        const auto limit = kind == HistoryKind::Monitoring ? monitoringUntimedLimit : irrigationUntimedLimit;
        if (!utc && (static_cast<std::size_t>(entry.st_size) > limit ||
                     payload.size() > limit - static_cast<std::size_t>(entry.st_size))) {
            status = HistoryStatus::Capacity;
        } else if (appendFile(fd, entry.st_size, payload)) {
            status = HistoryStatus::Ok;
        }
    }
    if (::close(fd) != 0) {
        return HistoryStatus::IoFailed;
    }
    return status;
}

bool LittleFsHistory::writeMonitoring(const application::MonitoringSnapshot& snapshot) {
    lastWriteStatus_ = mounted_ ? HistoryStatus::Ok : HistoryStatus::Unavailable;
    const auto write = [this](const core::SensorReading& reading) {
        const auto status = append(HistoryKind::Monitoring, reading.sampledAtUtcSeconds, monitoringCsv(reading));
        if (status != HistoryStatus::Ok) {
            lastWriteStatus_ = status;
        }
    };
    for (const auto& reading : snapshot.soil) {
        write(reading);
    }
    if (snapshot.air) {
        write(*snapshot.air);
    }
    return lastWriteStatus_ == HistoryStatus::Ok;
}

bool LittleFsHistory::writeIrrigation(const core::IrrigationRecord& record) {
    lastWriteStatus_ = append(HistoryKind::Irrigation, record.startedAtUtcSeconds, irrigationCsv(record));
    return lastWriteStatus_ == HistoryStatus::Ok;
}

bool LittleFsHistory::list(HistoryKind kind, const FileVisitor& visit, std::optional<std::size_t> entryLimit) const {
    if (!mounted_ || !visit) {
        return false;
    }
    auto* dir = ::opendir(directory(kind));
    if (!dir) {
        return false;
    }
    bool ok = true;
    for (;;) {
        if (entryLimit && *entryLimit == 0) break;
        errno = 0;
        const auto* item = ::readdir(dir);
        if (!item) {
            ok = errno == 0;
            break;
        }
        if (entryLimit) --*entryLimit;
        if (!managed(item->d_name)) {
            continue;
        }
        struct stat entry{};
        if (::stat(pathTo(kind, item->d_name).c_str(), &entry) != 0) {
            ok = false;
            break;
        }
        if (S_ISREG(entry.st_mode) && !visit(item->d_name, static_cast<std::size_t>(entry.st_size))) {
            ok = false;
            break;
        }
    }
    return ::closedir(dir) == 0 && ok;
}

bool LittleFsHistory::stream(HistoryKind kind, std::string_view filename, const ChunkVisitor& visit,
                             std::optional<std::size_t> tailBytes) const {
    if (!mounted_ || !visit || !managed(filename)) {
        return false;
    }
    const auto fd = ::open(pathTo(kind, filename).c_str(), O_RDONLY);
    if (fd < 0) {
        return false;
    }
    struct stat entry{};
    bool ok = ::fstat(fd, &entry) == 0 && S_ISREG(entry.st_mode);
    if (ok && tailBytes && static_cast<std::size_t>(entry.st_size) > *tailBytes) {
        ok = ::lseek(fd, entry.st_size - static_cast<off_t>(*tailBytes), SEEK_SET) >= 0;
    }
    char buffer[512];
    while (ok) {
        const auto size = ::read(fd, buffer, sizeof(buffer));
        if (size <= 0) {
            ok = size == 0;
            break;
        }
        ok = visit({buffer, static_cast<std::size_t>(size)});
    }
    return ::close(fd) == 0 && ok;
}

std::optional<std::size_t> LittleFsHistory::readMonitoring(std::string_view filename, std::size_t offset,
                                                         char* buffer, std::size_t length) const {
    if (!mounted_ || !historyFileDay(filename)) return {};
    const auto fd = ::open(pathTo(HistoryKind::Monitoring, filename).c_str(), O_RDONLY);
    if (fd < 0) return errno == ENOENT ? std::optional<std::size_t>(0) : std::nullopt;
    const auto bytes = ::lseek(fd, static_cast<off_t>(offset), SEEK_SET) < 0 ? -1 : ::read(fd, buffer, length);
    if (::close(fd) != 0 || bytes < 0) return {};
    return static_cast<std::size_t>(bytes);
}

HistoryStatus LittleFsHistory::maintain(const core::SystemConfig& config, core::ClockSample now) {
    const auto today = clock_.observe(now);
    if (!mounted_) {
        return HistoryStatus::Unavailable;
    }
    if (!historyCleanupAllowed(today, {})) {
        return HistoryStatus::UntrustedTime;
    }
    if (lastCleanup_ && lastCleanup_->day == *today &&
        lastCleanup_->monitoringDays == config.monitoringRetentionDays &&
        lastCleanup_->irrigationDays == config.irrigationRetentionDays) {
        return HistoryStatus::Ok;
    }

    // 先检查两个目录。若现存日期比当前日期更新，保留两类历史，避免校时回拨误删。
    std::optional<core::LocalDay> newest;
    const auto checkDate = [&](std::string_view name, std::size_t) {
        const auto day = historyFileDay(name);
        if (day && (!newest || *day > *newest)) {
            newest = day;
        }
        return true;
    };
    if (!list(HistoryKind::Monitoring, checkDate) || !list(HistoryKind::Irrigation, checkDate)) {
        return HistoryStatus::IoFailed;
    }
    if (!historyCleanupAllowed(today, newest)) {
        return HistoryStatus::UntrustedTime;
    }

    const auto clean = [&](HistoryKind kind, std::uint32_t keepDays) {
        return list(kind, [&](std::string_view name, std::size_t) {
            const auto day = historyFileDay(name);
            return !day || !historyExpired(*day, *today, keepDays) || ::unlink(pathTo(kind, name).c_str()) == 0;
        });
    };
    if (!clean(HistoryKind::Monitoring, config.monitoringRetentionDays) ||
        !clean(HistoryKind::Irrigation, config.irrigationRetentionDays)) {
        return HistoryStatus::IoFailed;
    }
    lastCleanup_ = RetentionRun{*today, config.monitoringRetentionDays, config.irrigationRetentionDays};
    return HistoryStatus::Ok;
}

}  // namespace planthub::platform
