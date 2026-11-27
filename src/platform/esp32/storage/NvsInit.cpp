#include <nvs_flash.h>

#include <atomic>

// Arduino initArduino 遇到这两种状态会擦除默认 NVS 分区。保留原始错误供存储适配器诊断。
namespace planthub::platform {
std::atomic<esp_err_t> nvsInitResult{ESP_ERR_NVS_NOT_INITIALIZED};
}

extern "C" esp_err_t __real_nvs_flash_init();

extern "C" esp_err_t __wrap_nvs_flash_init() {
    const auto result = __real_nvs_flash_init();
    planthub::platform::nvsInitResult = result;
    if (result == ESP_ERR_NVS_NO_FREE_PAGES || result == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        return ESP_FAIL;
    }
    return result;
}
