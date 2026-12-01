#pragma once

#include "platform/storage/RuntimeSave.h"
#include "platform/storage/HistoryCommissioning.h"

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

namespace planthub::platform {

struct NvsSpace {
    std::size_t used, available, total;
};

std::optional<NvsSpace> nvsSpace();

// 首次授权只在配置和账本尚未启用、且确认泵输出关闭时调用。授权后重启恢复。
bool provisionNewStorage();
enum class StorageAuthorization { None, Initializing, Initialized, Unavailable };
StorageAuthorization storageAuthorization();
HistoryAuthorization historyAuthorization();
bool saveHistoryAuthorization(HistoryAuthorization state);

class NvsConfigStore final : public application::ConfigStore {
public:
    application::LoadResult<application::ConfigSnapshot> load() override;
    bool save(const application::ConfigSnapshot& snapshot) override;

private:
    bool writable_ = false;
};

class NvsRuntimeStateStore final : public application::RuntimeStateStore {
public:
    static constexpr std::uint32_t stackBytes = 6144;
    NvsRuntimeStateStore();
    ~NvsRuntimeStateStore() override;
    NvsRuntimeStateStore(const NvsRuntimeStateStore&) = delete;
    NvsRuntimeStateStore& operator=(const NvsRuntimeStateStore&) = delete;

    application::LoadResult<application::RuntimeSnapshot> load() override;
    void startSave(core::SaveId id, const application::RuntimeSnapshot& snapshot) override;
    std::optional<application::SaveCompletion> pollSave() override { return save_.poll(); }
    std::optional<std::size_t> lastEncodedSize() const { return save_.lastEncodedSize(); }
    std::optional<std::size_t> minimumStackBytes() const {
        return worker_ ? std::optional<std::size_t>{uxTaskGetStackHighWaterMark(worker_)} : std::nullopt;
    }

private:
    static void workerEntry(void* context);
    void work();

    RuntimeSave save_;
    std::atomic<bool> writable_{false};
    std::atomic<bool> stopping_{false};
    SemaphoreHandle_t stopped_ = nullptr;
    TaskHandle_t worker_ = nullptr;
};

}  // namespace planthub::platform
