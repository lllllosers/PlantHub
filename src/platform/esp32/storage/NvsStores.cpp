#include "platform/esp32/storage/NvsStores.h"

#include "platform/storage/SnapshotTransaction.h"

#include <esp_log.h>
#include <nvs.h>

#include <mutex>

namespace planthub::platform {

extern std::atomic<esp_err_t> nvsInitResult;

namespace {

using namespace application;
constexpr char tag[] = "PlantHubNvs";
constexpr char nameSpace[] = "planthub";
using Kind = SnapshotKind;
using Bank = SnapshotBank;

struct Slot {
    const char* selector;
    const char* bankA;
    const char* bankB;
    std::size_t limit;

    const char* key(Bank bank) const { return bank == Bank::A ? bankA : bankB; }
};

// 保留原键以识别旧提交协议。0/1 是旧格式，不能作为新选择值解释。
constexpr Slot configSlot{"config_busy", "config", "config_next", maxConfigBytes};
constexpr Slot runtimeSlot{"runtime_busy", "runtime", "runtime_next", maxRuntimeBytes};
std::mutex transactions;
SnapshotTransaction snapshots;

const Slot& slotFor(Kind kind) { return kind == Kind::Config ? configSlot : runtimeSlot; }

bool report(esp_err_t error, const char* operation) {
    if (error != ESP_OK) {
        ESP_LOGE(tag, "%s: %s", operation, esp_err_to_name(error));
    }
    return error == ESP_OK;
}

LoadStatus readError(esp_err_t error) {
    if (error == ESP_ERR_NVS_NOT_FOUND) {
        return LoadStatus::Missing;
    }
    report(error, "read");
    switch (error) {
        case ESP_ERR_NVS_NEW_VERSION_FOUND: return LoadStatus::Incompatible;
        case ESP_ERR_NVS_TYPE_MISMATCH:
        case ESP_ERR_NVS_INVALID_LENGTH: return LoadStatus::Corrupt;
        default: return LoadStatus::ReadFailed;
    }
}

class NvsStorage final : public SnapshotStorage {
public:
    explicit NvsStorage(nvs_open_mode_t mode) : error_(nvsInitResult) {
        if (error_ == ESP_OK) {
            error_ = nvs_open_from_partition("nvs", nameSpace, mode, &handle_);
        }
    }

    ~NvsStorage() override {
        if (error_ == ESP_OK) {
            nvs_close(handle_);
        }
    }

    LoadResult<Bank> selection(Kind kind) override {
        std::uint8_t raw = 0;
        const auto result = error_ == ESP_OK ? nvs_get_u8(handle_, slotFor(kind).selector, &raw) : error_;
        if (result != ESP_OK) {
            return {readError(result), {}};
        }
        const auto bank = static_cast<Bank>(raw);
        if (bank == Bank::A || bank == Bank::B || (kind == Kind::Runtime && bank == Bank::InitialSeed)) {
            return {LoadStatus::Loaded, bank};
        }
        return {raw <= 1 ? LoadStatus::Incompatible : LoadStatus::Corrupt, {}};
    }

    LoadResult<SnapshotBytes> read(Kind kind, Bank bank) override {
        if (error_ != ESP_OK) {
            return {readError(error_), {}};
        }
        const auto& slot = slotFor(kind);
        const auto* key = slot.key(bank);
        std::size_t length = 0;
        const auto sizeResult = nvs_get_blob(handle_, key, nullptr, &length);
        if (sizeResult != ESP_OK) {
            return {readError(sizeResult), {}};
        }
        if (!length || length > slot.limit) {
            return {LoadStatus::Corrupt, {}};
        }

        SnapshotBytes bytes(length);
        const auto result = nvs_get_blob(handle_, key, bytes.data(), &length);
        if (result != ESP_OK) {
            return {readError(result), {}};
        }
        if (length != bytes.size()) {
            return {LoadStatus::Corrupt, {}};
        }
        return {LoadStatus::Loaded, std::move(bytes)};
    }

    bool discard(Kind kind, Bank bank) override {
        const auto result = nvs_erase_key(handle_, slotFor(kind).key(bank));
        return result == ESP_ERR_NVS_NOT_FOUND ||
               (report(result, "reclaim inactive snapshot") && report(nvs_commit(handle_), "commit reclaim"));
    }

    bool stage(Kind kind, Bank bank, const SnapshotBytes& bytes) override {
        const auto* key = slotFor(kind).key(bank);
        return report(nvs_set_blob(handle_, key, bytes.data(), bytes.size()), key) &&
               report(nvs_commit(handle_), "commit candidate");
    }

    bool select(Kind kind, Bank bank) override {
        return report(nvs_set_u8(handle_, slotFor(kind).selector, static_cast<std::uint8_t>(bank)), "select snapshot") &&
               report(nvs_commit(handle_), "commit selection");
    }

private:
    esp_err_t error_;
    nvs_handle_t handle_{};
};

}  // namespace

bool provisionNewStorage() {
    std::lock_guard<std::mutex> lock(transactions);
    NvsStorage storage(NVS_READWRITE);
    return snapshots.provision(storage);
}

LoadResult<ConfigSnapshot> NvsConfigStore::load() {
    std::lock_guard<std::mutex> lock(transactions);
    NvsStorage storage(NVS_READONLY);
    auto result = snapshots.loadConfig(storage);
    writable_ = result.status == LoadStatus::Loaded || result.status == LoadStatus::FirstUse;
    return result;
}

bool NvsConfigStore::save(const ConfigSnapshot& snapshot) {
    const auto bytes = encodeConfig(snapshot);
    std::lock_guard<std::mutex> lock(transactions);
    if (!writable_ || !bytes) {
        return false;
    }
    NvsStorage storage(NVS_READWRITE);
    return snapshots.save(storage, Kind::Config, *bytes);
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
    NvsStorage storage(NVS_READONLY);
    auto result = snapshots.loadRuntime(storage);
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
            NvsStorage storage(NVS_READWRITE);
            return snapshots.save(storage, Kind::Runtime, bytes);
        });
        if (stopping_) {
            xSemaphoreGive(stopped_);
            return;
        }
    }
}

}  // namespace planthub::platform
