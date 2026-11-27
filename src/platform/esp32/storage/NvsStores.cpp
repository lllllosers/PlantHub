#include "platform/esp32/storage/NvsStores.h"

#include <esp_log.h>
#include <nvs.h>

#include <mutex>

namespace planthub::platform {

extern std::atomic<esp_err_t> nvsInitResult;

namespace {

using namespace application;
constexpr char tag[] = "PlantHubNvs";
constexpr char nameSpace[] = "planthub";
constexpr std::uint8_t updating = 1;
constexpr std::uint8_t committed = 0;

struct Slot {
    const char* key;
    const char* guard;
    std::size_t limit;
};

constexpr Slot configSlot{"config", "config_busy", maxConfigBytes};
constexpr Slot runtimeSlot{"runtime", "runtime_busy", maxRuntimeBytes};
std::mutex transactions;

class Handle {
public:
    explicit Handle(nvs_open_mode_t mode) {
        error = nvsInitResult;
        if (error == ESP_OK) {
            error = nvs_open_from_partition("nvs", nameSpace, mode, &value);
        }
    }

    ~Handle() {
        if (error == ESP_OK) {
            nvs_close(value);
        }
    }

    esp_err_t error;
    nvs_handle_t value{};
};

struct Blob {
    LoadStatus status;
    bool untouched = false;
    SnapshotBytes bytes{};
};

bool report(esp_err_t error, const char* operation) {
    if (error != ESP_OK) {
        ESP_LOGE(tag, "%s: %s", operation, esp_err_to_name(error));
    }
    return error == ESP_OK;
}

LoadStatus readError(esp_err_t error) {
    report(error, "read");
    switch (error) {
        case ESP_ERR_NVS_NEW_VERSION_FOUND: return LoadStatus::Incompatible;
        case ESP_ERR_NVS_TYPE_MISMATCH:
        case ESP_ERR_NVS_INVALID_LENGTH: return LoadStatus::Corrupt;
        default: return LoadStatus::ReadFailed;
    }
}

Blob readBlob(const Slot& slot) {
    const Handle handle(NVS_READONLY);
    if (handle.error == ESP_ERR_NVS_NOT_FOUND) {
        return {LoadStatus::Missing, true};
    }
    if (handle.error != ESP_OK) {
        return {readError(handle.error)};
    }

    std::uint8_t guard = 0;
    const auto guardResult = nvs_get_u8(handle.value, slot.guard, &guard);
    if (guardResult == ESP_OK && guard == updating) {
        ESP_LOGE(tag, "%s: interrupted update", slot.key);
        return {LoadStatus::ReadFailed};
    }
    if (guardResult != ESP_OK && guardResult != ESP_ERR_NVS_NOT_FOUND) {
        return {readError(guardResult)};
    }
    if (guardResult == ESP_OK && guard != committed) {
        return {LoadStatus::Corrupt};
    }

    std::size_t length = 0;
    const auto sizeResult = nvs_get_blob(handle.value, slot.key, nullptr, &length);
    if (sizeResult == ESP_ERR_NVS_NOT_FOUND) {
        return {LoadStatus::Missing, guardResult == ESP_ERR_NVS_NOT_FOUND};
    }
    if (sizeResult != ESP_OK) {
        return {readError(sizeResult)};
    }
    if (guardResult != ESP_OK || !length || length > slot.limit) {
        return {LoadStatus::Corrupt};
    }

    SnapshotBytes bytes(length);
    const auto result = nvs_get_blob(handle.value, slot.key, bytes.data(), &length);
    if (result != ESP_OK) {
        return {readError(result)};
    }
    if (length != bytes.size()) {
        return {LoadStatus::Corrupt};
    }
    return {LoadStatus::Loaded, false, std::move(bytes)};
}

LoadResult<RuntimeSnapshot> readRuntime() {
    const auto blob = readBlob(runtimeSlot);
    if (blob.status != LoadStatus::Loaded) {
        return {blob.status, {}};
    }
    return decodeRuntime(blob.bytes);
}

bool writeBlob(const Slot& slot, const SnapshotBytes& bytes) {
    // 所有入口持有同一事务锁，读方不会在检查标志后读到写入中的新快照。
    const Handle handle(NVS_READWRITE);
    if (!report(handle.error, "open")) {
        return false;
    }

    // REMOVE_FAILED 可能已写入新值。未知结果留守护标志，启动时禁止使用该槽的任一账本。
    return report(nvs_set_u8(handle.value, slot.guard, updating), "mark updating") &&
           report(nvs_commit(handle.value), "commit updating") &&
           report(nvs_set_blob(handle.value, slot.key, bytes.data(), bytes.size()), slot.key) &&
           report(nvs_commit(handle.value), "commit snapshot") &&
           report(nvs_set_u8(handle.value, slot.guard, committed), "mark committed") &&
           report(nvs_commit(handle.value), "commit confirmation");
}

}  // namespace

bool provisionNewStorage() {
    std::lock_guard<std::mutex> lock(transactions);
    if (!readBlob(configSlot).untouched || !readBlob(runtimeSlot).untouched) {
        return false;
    }
    RuntimeSnapshot seed;
    seed.initializing = true;
    const auto bytes = encodeRuntime(seed);
    return bytes && writeBlob(runtimeSlot, *bytes);
}

LoadResult<ConfigSnapshot> NvsConfigStore::load() {
    std::lock_guard<std::mutex> lock(transactions);
    const auto blob = readBlob(configSlot);
    LoadResult<ConfigSnapshot> result{blob.status, {}};
    if (blob.status == LoadStatus::Loaded) {
        result = decodeConfig(blob.bytes);
    } else if (blob.status == LoadStatus::Missing && mayInitializeConfig(blob.untouched, readRuntime())) {
        result.status = LoadStatus::FirstUse;
    }
    writable_ = result.status == LoadStatus::Loaded || result.status == LoadStatus::FirstUse;
    return result;
}

bool NvsConfigStore::save(const ConfigSnapshot& snapshot) {
    const auto bytes = encodeConfig(snapshot);
    std::lock_guard<std::mutex> lock(transactions);
    return writable_ && bytes && writeBlob(configSlot, *bytes);
}

NvsRuntimeStateStore::NvsRuntimeStateStore() {
    stopped_ = xSemaphoreCreateBinary();
    if (!stopped_ || xTaskCreate(workerEntry, "ph-nvs", 6144, this, tskIDLE_PRIORITY + 1, &worker_) != pdPASS) {
        worker_ = nullptr;
        ESP_LOGE(tag, "could not start NVS worker");
    }
}

NvsRuntimeStateStore::~NvsRuntimeStateStore() {
    if (worker_) {
        stopping_ = true;
        xTaskNotifyGive(worker_);
        xSemaphoreTake(stopped_, portMAX_DELAY);
    }
    if (stopped_) {
        vSemaphoreDelete(stopped_);
    }
}

LoadResult<RuntimeSnapshot> NvsRuntimeStateStore::load() {
    std::lock_guard<std::mutex> lock(transactions);
    auto result = readRuntime();
    writable_ = result.status == LoadStatus::Loaded;
    return result;
}

void NvsRuntimeStateStore::startSave(core::SaveId id, const RuntimeSnapshot& snapshot) {
    if (save_.submit(id, snapshot, worker_ && writable_) && worker_) {
        xTaskNotifyGive(worker_);
    }
}

void NvsRuntimeStateStore::workerEntry(void* context) {
    static_cast<NvsRuntimeStateStore*>(context)->work();
    vTaskDelete(nullptr);
}

void NvsRuntimeStateStore::work() {
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        save_.write([](const SnapshotBytes& bytes) {
            std::lock_guard<std::mutex> lock(transactions);
            return writeBlob(runtimeSlot, bytes);
        });
        if (stopping_) {
            xSemaphoreGive(stopped_);
            return;
        }
    }
}

}  // namespace planthub::platform
