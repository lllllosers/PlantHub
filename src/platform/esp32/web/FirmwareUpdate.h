#pragma once

#include "FirmwareImage.h"
#include "application/services/IrrigationService.h"
#include "platform/esp32/network/Esp32Network.h"
#include "platform/esp32/storage/LittleFsHistory.h"
#include "web/HttpInput.h"

#include <NetworkClient.h>
#include <esp_ota_ops.h>

namespace planthub::platform {

class FirmwareUpdate {
public:
    FirmwareUpdate(application::IrrigationService& irrigation, const Esp32Network& network,
                   const LittleFsHistory& history)
        : irrigation_(irrigation), network_(network), history_(history) {}

    void inspectBoot();
    void service();
    std::optional<web::Response> start(NetworkClient& client, std::size_t length, std::string_view initial);
    web::Response status() const;

private:
    struct Flash {
        const esp_partition_t* target = nullptr;
        std::optional<esp_ota_handle_t> handle;

        bool begin();
        bool write(std::string_view bytes) const;
        bool verify(std::size_t length);
        bool select() const;
        void abort();
    };

    enum class BootCheck { Confirmed, Pending, Failed };

    void checkBoot(core::MonotonicMs now);
    void respond(web::Response result);
    void close();
    void receive(core::MonotonicMs now);
    bool stationConnection();

    application::IrrigationService& irrigation_;
    const Esp32Network& network_;
    const LittleFsHistory& history_;
    NetworkClient client_;
    Flash flash_;
    std::optional<FirmwareStream> stream_;
    std::array<char, 1024> buffer_;
    std::size_t initial_ = 0;
    std::string response_;
    std::size_t sent_ = 0;
    core::MonotonicMs deadline_ = 0;
    core::MonotonicMs idleDeadline_ = 0;
    core::MonotonicMs verifyBy_ = 0;
    std::optional<core::MonotonicMs> rebootAt_;
    BootCheck boot_ = BootCheck::Confirmed;
};

}  // namespace planthub::platform
