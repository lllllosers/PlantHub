#include "FirmwareUpdate.h"

#include "platform/esp32/network/Esp32Clock.h"
#include "web/WebAccess.h"

#include <ArduinoJson.h>
#include <esp_app_desc.h>
#include <esp_image_format.h>
#include <esp_system.h>
#include <lwip/sockets.h>

#include <cerrno>
#include <cstdio>
#include <new>

extern "C" bool verifyRollbackLater() {
    return true;
}

namespace planthub::platform {
namespace {

constexpr core::MonotonicMs uploadLimitMs = 180'000;
constexpr core::MonotonicMs uploadIdleMs = 12'000;
constexpr core::MonotonicMs bootCheckMs = 30'000;
constexpr std::size_t appSlotBytes = 4 * 1024 * 1024;

[[gnu::used, gnu::section(".rodata_custom_desc"), gnu::aligned(4)]]
const FirmwareDescriptor buildDescriptor;

static_assert(firmwareAppDescriptorOffset == sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t));
static_assert(firmwareElfShaOffset == firmwareAppDescriptorOffset + offsetof(esp_app_desc_t, app_elf_sha256));
static_assert(firmwareProductOffset == firmwareAppDescriptorOffset + sizeof(esp_app_desc_t));
static_assert(offsetof(esp_image_header_t, chip_id) == 12 && ESP_CHIP_ID_ESP32S3 == 9);

std::array<char, 65> hexSha(const std::uint8_t* sha) {
    constexpr char hex[] = "0123456789abcdef";
    std::array<char, 65> output{};
    for (std::size_t i = 0; i < 32; ++i) {
        output[2 * i] = hex[sha[i] >> 4];
        output[2 * i + 1] = hex[sha[i] & 15];
    }
    return output;
}

bool appSlot(const esp_partition_t* part) {
    return part && part->type == ESP_PARTITION_TYPE_APP && part->size == appSlotBytes &&
           (part->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_0 || part->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_1);
}

web::Response uploadError(FirmwareResult result) {
    switch (result) {
        case FirmwareResult::Length: return web::httpError(400, "invalid_content_length");
        case FirmwareResult::Image: return web::httpError(422, "invalid_firmware_image");
        case FirmwareResult::Select: return web::httpError(500, "firmware_boot_slot_failed");
        default: return web::httpError(500, "firmware_write_failed");
    }
}

}  // namespace

bool FirmwareUpdate::Flash::begin() {
    esp_ota_handle_t next;
    if (esp_ota_begin(target, OTA_WITH_SEQUENTIAL_WRITES, &next) != ESP_OK) return false;
    handle = next;
    return true;
}

bool FirmwareUpdate::Flash::write(std::string_view bytes) const {
    return handle && esp_ota_write(*handle, bytes.data(), bytes.size()) == ESP_OK;
}

bool FirmwareUpdate::Flash::verify(std::size_t length) {
    if (!handle) return false;
    const auto closing = *handle;
    handle.reset();  // esp_ota_end() 在成功和失败时均释放句柄。
    if (esp_ota_end(closing) != ESP_OK) return false;
    esp_partition_pos_t position{target->address, target->size};
    esp_image_metadata_t metadata{};
    return esp_image_get_metadata(&position, &metadata) == ESP_OK && metadata.image_len == length;
}

bool FirmwareUpdate::Flash::select() const {
    const auto* running = esp_ota_get_running_partition();
    const auto* boot = esp_ota_get_boot_partition();
    return running && boot && running->address == boot->address && target->address != running->address &&
           esp_ota_set_boot_partition(target) == ESP_OK;
}

void FirmwareUpdate::Flash::abort() {
    if (handle) esp_ota_abort(*handle);
    handle.reset();
    target = nullptr;
}

void FirmwareUpdate::inspectBoot() {
    esp_ota_img_states_t state{};
    const auto* running = esp_ota_get_running_partition();
    if (running && esp_ota_get_state_partition(running, &state) == ESP_OK && state == ESP_OTA_IMG_PENDING_VERIFY) {
        irrigation_.holdFirmwareBoot();
        verifyBy_ = Esp32Clock::monotonicMs() + bootCheckMs;
        boot_ = BootCheck::Pending;
    }
}

void FirmwareUpdate::checkBoot(core::MonotonicMs now) {
    if (boot_ != BootCheck::Pending) return;
    if (irrigation_.firmwareMaintenanceReady() && history_.mountError() == ESP_OK &&
        esp_ota_mark_app_valid_cancel_rollback() == ESP_OK) {
        boot_ = BootCheck::Confirmed;
        irrigation_.endFirmwareMaintenance();
    } else if (now >= verifyBy_) {
        boot_ = BootCheck::Failed;
        if (esp_ota_check_rollback_is_possible()) esp_ota_mark_app_invalid_rollback_and_reboot();
    }
}

web::Response FirmwareUpdate::status() const {
    JsonDocument status;
    status["version"] = buildDescriptor.version;
    const auto sha = hexSha(esp_app_get_description()->app_elf_sha256);
    status["build"] = sha.data();
    if (const auto* running = esp_ota_get_running_partition()) status["slot"] = running->label;
    status["confirmed"] = boot_ == BootCheck::Confirmed;
    status["state"] = rebootAt_ ? "restarting" : stream_ ? "uploading" :
                      boot_ == BootCheck::Pending ? "checking" : boot_ == BootCheck::Failed ? "boot_failed" : "idle";
    std::string body;
    serializeJson(status, body);
    return {200, std::move(body)};
}

std::optional<web::Response> FirmwareUpdate::start(NetworkClient& client, std::size_t length, std::string_view initial) {
    if (stream_ || !response_.empty() || rebootAt_ || boot_ != BootCheck::Confirmed) {
        return web::httpError(409, "firmware_busy");
    }
    const auto* running = esp_ota_get_running_partition();
    const auto* target = esp_ota_get_next_update_partition(nullptr);
    const auto* boot = esp_ota_get_boot_partition();
    if (!appSlot(running) || !appSlot(target) || !boot || boot->address != running->address ||
        target->address == running->address || history_.mountError() != ESP_OK) {
        return web::httpError(503, "firmware_unavailable");
    }
    if (length > target->size) return web::httpError(413, "firmware_too_large");
    if (length <= firmwarePrefixSize || initial.size() > length || initial.size() > buffer_.size()) {
        return web::httpError(400, "invalid_content_length");
    }
    if (!irrigation_.beginFirmwareMaintenance()) return web::httpError(409, "firmware_irrigation_busy");
    const auto now = Esp32Clock::monotonicMs();
    deadline_ = now + uploadLimitMs;
    idleDeadline_ = now + uploadIdleMs;
    flash_.target = target;
    stream_.emplace(length);
    std::copy(initial.begin(), initial.end(), buffer_.begin());
    initial_ = initial.size();
    // 上传连接独立推进，普通 Web 路由仍可接受全局停止及状态查询。
    client_ = client;
    client = NetworkClient{};
    return std::nullopt;
}

bool FirmwareUpdate::stationConnection() {
    const auto state = network_.status();
    const auto station = state.stationIPv4 ? state.stationIPv4->ip.addr : 0;
    const auto ap = state.provisioningIPv4 ? state.provisioningIPv4->ip.addr : 0;
    return web::interfaceFor(static_cast<std::uint32_t>(client_.localIP()), station, ap,
                             state.provisioning) == web::Interface::Station;
}

void FirmwareUpdate::respond(web::Response result) {
    flash_.abort();
    stream_.reset();
    response_ = "HTTP/1.1 " + std::to_string(result.status) + (result.status == 202 ? " Accepted" : " Error") +
        "\r\nConnection: close\r\nContent-Type: application/json; charset=utf-8\r\nCache-Control: no-store"
        "\r\nX-Content-Type-Options: nosniff\r\nContent-Length: " + std::to_string(result.body.size()) +
        "\r\n\r\n" + result.body;
    sent_ = 0;
    deadline_ = Esp32Clock::monotonicMs() + 2'000;
}

void FirmwareUpdate::close() {
    client_.stop();
    flash_.abort();
    stream_.reset();
    response_.clear();
    initial_ = 0;
    if (!rebootAt_) irrigation_.endFirmwareMaintenance();
}

void FirmwareUpdate::receive(core::MonotonicMs now) {
    if (now >= deadline_ || now >= idleDeadline_) {
        respond(web::httpError(408, "firmware_timeout"));
        return;
    }
    if (irrigation_.runtimeSaveFailed()) {
        respond(web::httpError(503, "firmware_pause_failed"));
        return;
    }
    if (!irrigation_.firmwareMaintenanceReady()) return;
    if (stream_->remaining() != 0) {
        auto size = std::exchange(initial_, 0);
        if (!size) {
            const auto count = ::recv(client_.fd(), buffer_.data(), buffer_.size(), MSG_DONTWAIT);
            if (count <= 0) {
                if (count == 0 || (errno != EWOULDBLOCK && errno != EAGAIN)) close();
                return;
            }
            size = static_cast<std::size_t>(count);
        }
        idleDeadline_ = now + uploadIdleMs;
        const auto result = stream_->append({buffer_.data(), size}, flash_);
        if (result != FirmwareResult::Ok) {
            respond(uploadError(result));
            return;
        }
        if (stream_->remaining() != 0) return;
    }

    // 在选择启动槽前分配回应所需内存，避免成功选择后丢失重启动作。
    const auto& identity = stream_->identity();
    const auto sha = hexSha(identity.elfSha.data());
    JsonDocument result;
    result["version"] = identity.version.data();
    result["build"] = sha.data();
    result["slot"] = flash_.target->label;
    std::string body;
    serializeJson(result, body);
    const auto finished = stream_->finish(flash_);
    if (finished != FirmwareResult::Ok) {
        respond(uploadError(finished));
        return;
    }
    rebootAt_ = Esp32Clock::monotonicMs() + 2'500;
    respond({202, std::move(body)});
}

void FirmwareUpdate::service() try {
    const auto now = Esp32Clock::monotonicMs();
    checkBoot(now);
    if (rebootAt_ && now >= *rebootAt_) esp_restart();
    if (!stream_ && response_.empty()) return;
    if (!stationConnection()) {
        close();
        return;
    }
    if (stream_) {
        receive(now);
        return;
    }
    const auto count = ::send(client_.fd(), response_.data() + sent_, response_.size() - sent_, MSG_DONTWAIT);
    if (count > 0) sent_ += static_cast<std::size_t>(count);
    if (sent_ == response_.size() || now >= deadline_ || count == 0 ||
        (count < 0 && errno != EWOULDBLOCK && errno != EAGAIN)) close();
} catch (const std::bad_alloc&) {
    close();
}

}  // namespace planthub::platform
