#pragma once

#include "platform/storage/RuntimeSave.h"

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

namespace planthub::platform {

// 仅供已获授权的新设备初始化调用。调用方须先确认泵已关闭且服务未启动。
bool provisionNewStorage();

class NvsConfigStore final : public application::ConfigStore {
public:
    application::LoadResult<application::ConfigSnapshot> load() override;
    bool save(const application::ConfigSnapshot& snapshot) override;

private:
    bool writable_ = false;
};

class NvsRuntimeStateStore final : public application::RuntimeStateStore {
public:
    NvsRuntimeStateStore();
    ~NvsRuntimeStateStore() override;
    NvsRuntimeStateStore(const NvsRuntimeStateStore&) = delete;
    NvsRuntimeStateStore& operator=(const NvsRuntimeStateStore&) = delete;

    application::LoadResult<application::RuntimeSnapshot> load() override;
    void startSave(core::SaveId id, const application::RuntimeSnapshot& snapshot) override;
    std::optional<application::SaveCompletion> pollSave() override { return save_.poll(); }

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
