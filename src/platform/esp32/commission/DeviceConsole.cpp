#include "platform/esp32/commission/DeviceConsole.h"
#include "platform/esp32/web/DeviceWeb.h"

#include "platform/devices/RevBSensors.h"
#include "platform/esp32/storage/NvsStores.h"

#include <HWCDC.h>
#include <esp_app_desc.h>
#include <esp_flash.h>
#include <esp_heap_caps.h>
#include <esp_psram.h>
#include <esp_system.h>

namespace planthub::platform {
namespace {

using application::Acquisition;
using application::BootStatus;

HWCDC& usbConsole() {
#if defined(HWCDC_SERIAL_IS_DEFINED)
    return HWCDCSerial;
#else
    static HWCDC usb;
    return usb;
#endif
}

void address(Print& out, const char* name, const std::optional<esp_netif_ip_info_t>& info) {
    char buffer[16];
    out.printf(" %s=%s", name, info && esp_ip4addr_ntoa(&info->ip, buffer, sizeof(buffer)) ? buffer : "-");
}

const char* acquisition(Acquisition state) {
    constexpr const char* names[]{"ok", "missing", "communication-error", "invalid"};
    return names[static_cast<unsigned>(state)];
}

void testPsram(Print& out) {
    constexpr std::size_t count = 64 * 1024;
    auto* memory = static_cast<std::uint8_t*>(heap_caps_malloc(count, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!memory) {
        out.println("ERR PSRAM ALLOCATION");
        return;
    }
    volatile std::uint8_t* data = memory;
    bool valid = true;
    for (const unsigned mask : {0u, 255u}) {
        const auto pattern = [=](std::size_t i) { return static_cast<std::uint8_t>(i ^ (i >> 8) ^ mask); };
        for (std::size_t i = 0; i < count; ++i) {
            data[i] = pattern(i);
        }
        for (std::size_t i = 0; i < count; ++i) {
            if (data[i] != pattern(i)) {
                out.printf("ERR PSRAM VERIFY offset=%u\n", static_cast<unsigned>(i));
                valid = false;
                break;
            }
        }
        if (!valid) {
            break;
        }
    }
    heap_caps_free(memory);
    if (valid) {
        out.println("OK PSRAM TEST bytes=65536 patterns=2");
    }
}

constexpr char commands[] =
    "COMMANDS: STATUS | RESOURCE STATUS | PSRAM TEST | I2C SCAN | SENSORS READ | AP START <password> | AP STOP | "
    "PROVISION NEW STORAGE | FORMAT NEW LITTLEFS";

void stackStatus(Print& out, const char* name, std::size_t capacity, std::optional<std::size_t> minimum) {
    out.printf("STACK task=%s capacity_bytes=%u min_free_bytes=", name, static_cast<unsigned>(capacity));
    if (minimum && *minimum <= capacity) out.printf("%u\n", static_cast<unsigned>(*minimum));
    else out.println("-");
}

void heapStatus(Print& out, const char* name, std::uint32_t caps) {
    out.printf("HEAP type=%s free_bytes=%u min_free_bytes=%u largest_bytes=%u\n", name,
        static_cast<unsigned>(heap_caps_get_free_size(caps)),
        static_cast<unsigned>(heap_caps_get_minimum_free_size(caps)),
        static_cast<unsigned>(heap_caps_get_largest_free_block(caps)));
}

}  // namespace

void DeviceConsole::begin() {
    Serial0.begin(115200);
    usbConsole().setTxBufferSize(1024);
    usbConsole().begin(115200);
    usbConsole().setTxTimeoutMs(10);
}

void DeviceConsole::status(Print& out) {
    std::uint32_t flash = 0;
    const auto flashStatus = esp_flash_get_physical_size(nullptr, &flash);
    const bool psram = esp_psram_is_initialized();
    out.printf("BOOT flash=%lu flash_status=%s psram=%lu psram_init=%s psram_free=%lu pump_output=%s pump_control=%s\n",
               static_cast<unsigned long>(flash), esp_err_to_name(flashStatus),
               static_cast<unsigned long>(psram ? esp_psram_get_size() : 0), psram ? "yes" : "no",
               static_cast<unsigned long>(ESP.getFreePsram()), pumps_.outputAvailable() ? "READY" : "UNAVAILABLE",
               pumps_.allPumpsVerifiedOff() ? "idle" : "not-idle");

    constexpr const char* bootNames[]{"waiting-pumps", "initializing", "ready", "storage-unavailable", "binding-conflict", "pump-unavailable"};
    constexpr const char* loadNames[]{"loaded", "first-use", "missing", "corrupt", "incompatible", "read-failed"};
    constexpr const char* authNames[]{"none", "initializing", "initialized", "unavailable"};
    constexpr const char* fsAuthNames[]{"none", "pending", "complete", "unavailable"};
    const auto free = history_.availableBytes();
    const auto& irrigation = app_.irrigation();
    const auto auth = irrigation.bootStatus() == BootStatus::Ready
        ? (irrigation.runtimeSaveFailed() ? StorageAuthorization::Unavailable : StorageAuthorization::Initialized)
        : storageAuthorization();
    out.printf("STORAGE boot=%s config=%s ledger=%s nvs_auth=%s littlefs=%s fs_auth=%s free_bytes=",
               bootNames[static_cast<unsigned>(irrigation.bootStatus())],
               loadNames[static_cast<unsigned>(app_.configuration().loadStatus())],
               loadNames[static_cast<unsigned>(irrigation.runtimeLoadStatus())],
               authNames[static_cast<unsigned>(auth)], esp_err_to_name(history_.mountError()),
               fsAuthNames[static_cast<unsigned>(historyAuthorization())]);
    if (free) { out.printf("%u\n", static_cast<unsigned>(*free)); } else { out.println("-"); }

    constexpr const char* stationNames[]{"setup-required", "waiting", "connecting", "online"};
    constexpr const char* issueNames[]{"none", "connect-rejected", "address-timeout", "link-lost", "lifecycle", "lifecycle-fault"};
    const auto net = network_.status();
    out.printf("NETWORK available=%s sta_configured=%s sta=%s issue=%s ap=%s ap_close_failed=%s",
               net.available ? "yes" : "no", network_.stationConfigured() ? "yes" : "no",
               stationNames[static_cast<unsigned>(net.station)], issueNames[static_cast<unsigned>(net.issue)],
               net.provisioning ? "on" : "off", net.provisioningCloseFailed ? "yes" : "no");
    address(out, "sta_ip", net.stationIPv4);
    address(out, "ap_ip", net.provisioningIPv4);
    out.println();

    const auto& scan = network_.scanFailure();
    const auto cleanup = network_.scanCleanupError();
    out.printf("WIFI SCAN state=%s results=%u reason=%s sdk=%s cleanup=%s event=",
               network_.scanStatusName(), static_cast<unsigned>(network_.scannedNetworks().size()),
               scan.reason ? scan.reason : "-", esp_err_to_name(scan.sdkError), esp_err_to_name(cleanup));
    if (scan.eventStatus) out.printf("%lu\n", static_cast<unsigned long>(*scan.eventStatus));
    else out.println("-");

    constexpr const char* timeNames[]{"unsynchronized", "confirmed", "rechecking", "timer-fault"};
    constexpr const char* syncNames[]{"none", "confirmed", "failed", "timed-out", "rejected", "cancelled"};
    const auto now = clock_.now();
    const auto time = clock_.status();
    out.printf("TIME monotonic_ms=%llu trust=%s continuous=%s sync=%s utc=",
               static_cast<unsigned long long>(now.monotonicMs), timeNames[static_cast<unsigned>(time.trust)],
               time.continuous ? "yes" : "no", syncNames[static_cast<unsigned>(time.lastAttempt)]);
    if (now.utc) { out.printf("%lld\n", static_cast<long long>(*now.utc)); } else { out.println("-"); }

    out.printf("I2C initialized=%s ADS1115_0x%02X_ack=%s SHT31_0x%02X_ack=%s\n", bus_.ready() ? "yes" : "no",
               board::ads1115Address, bus_.probe(board::ads1115Address) == 0 ? "yes" : "no",
               board::sht31CandidateAddress, bus_.probe(board::sht31CandidateAddress) == 0 ? "yes" : "no");
}

void DeviceConsole::resources(Print& out) {
    char elf[17]{};
    esp_app_get_elf_sha256(elf, sizeof(elf));
    const auto now = clock_.now();
    out.printf("RESOURCE elf=%s reset_reason=%u uptime_ms=%llu\n", elf, static_cast<unsigned>(esp_reset_reason()),
        static_cast<unsigned long long>(now.monotonicMs));
    stackStatus(out, "loopTask", getArduinoLoopTaskStackSize(), uxTaskGetStackHighWaterMark(nullptr));
    stackStatus(out, "ph-nvs", NvsRuntimeStateStore::stackBytes, runtime_.minimumStackBytes());
    stackStatus(out, "ph-pump", Esp32PumpController::stackBytes, pumps_.minimumStackBytes());
    heapStatus(out, "internal8", MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (esp_psram_is_initialized()) heapStatus(out, "psram8", MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    else out.println("HEAP type=psram8 unavailable");
    if (const auto space = nvsSpace()) {
        out.printf("NVS used_entries=%u available_entries=%u total_entries=%u\n", static_cast<unsigned>(space->used),
            static_cast<unsigned>(space->available), static_cast<unsigned>(space->total));
    } else out.println("NVS unavailable");
    const auto& irrigation = app_.irrigation();
    const auto* engine = irrigation.coreStatus();
    const auto* confirmed = irrigation.confirmedState();
    out.printf("LEDGER reliable=%s save_failed=%s last_encoded_bytes=",
        confirmed && engine && engine->stateReliable() && !irrigation.runtimeSaveFailed() ? "yes" : "no",
        irrigation.runtimeSaveFailed() ? "yes" : "no");
    if (const auto encoded = runtime_.lastEncodedSize()) out.printf("%u\n", static_cast<unsigned>(*encoded));
    else out.println("-");
    if (!engine) {
        out.println("RECEIPTS unavailable");
        return;
    }
    out.printf("RECEIPTS count=%u max_count=%u budget_bytes=%u max_budget_bytes=%u\n",
        static_cast<unsigned>(engine->state().manualReceipts.size()),
        static_cast<unsigned>(core::CriticalState::maxManualReceipts),
        static_cast<unsigned>(engine->state().receiptBudgetUsed()),
        static_cast<unsigned>(core::CriticalState::receiptByteBudget));
}

void DeviceConsole::service() {
    const auto station = network_.status().stationIPv4;
    const auto address = station ? station->ip.addr : 0;
    if (address != printedStation_) {
        printedStation_ = address;
        if (address) {
            const auto text = IPAddress(address).toString();
            Serial0.printf("WEB http://%s/\n", text.c_str());
            usbConsole().printf("WEB http://%s/\n", text.c_str());
        }
    }
    const auto result = web_.lastStationResult();
    if (result != printedStationResult_) {
        printedStationResult_ = result;
        if (result) {
            constexpr const char* outcomes[]{"invalid", "unauthorized", "unavailable", "save_failed", "saved_offline", "applied"};
            Serial0.printf("WEB STA %s\n", outcomes[static_cast<unsigned>(*result)]);
            usbConsole().printf("WEB STA %s\n", outcomes[static_cast<unsigned>(*result)]);
        }
    }
    if (!bootReported_ && (app_.irrigation().bootStatus() != BootStatus::WaitingForPumps ||
                          Esp32Clock::monotonicMs() >= 3'000)) {
        bootReported_ = true;
        status(Serial0);
        status(usbConsole());
    }
    read(Serial0, uartLine_);
    read(usbConsole(), usbLine_);
}

void DeviceConsole::read(Stream& port, CommissionLine& parser) {
    for (unsigned count = 0; count < 32 && port.available(); ++count) {
        const auto byte = port.read();
        if (byte >= 0) {
            parser.consume(byte, [&](std::string_view line) { command(port, line); },
                           [&] { port.println("ERR INVALID LINE"); });
        }
    }
}

void DeviceConsole::scan(Print& out) {
    if (!bus_.ready()) {
        out.println("ERR I2C NOT INITIALIZED");
        return;
    }
    unsigned found = 0, errors = 0;
    for (std::uint8_t addr = 0x08; addr <= 0x77; ++addr) {
        const auto result = bus_.probe(addr);
        if (result == 0) {
            ++found;
            out.printf("I2C ACK 0x%02X\n", addr);
        } else if (result != 2) {
            ++errors;
        }
        if ((addr % 8) == 0) {
            delay(1);
        }
    }
    out.printf("I2C SCAN found=%u bus_errors=%u\n", found, errors);
}

void DeviceConsole::sample(Print& out) {
    for (core::LogicalChannel channel = 1; channel <= board::soilAdcChannels.size(); ++channel) {
        const auto soil = sensors_.readSoil(channel);
        out.printf("ADS1115 channel=%u status=%s", channel, soil ? acquisition(soil->status) : "missing");
        if (soil && soil->raw) {
            out.printf(" raw=%ld volts=%.6f", static_cast<long>(*soil->raw), *soil->raw * ads1115VoltsPerCount);
        }
        out.println();
    }
    const auto air = sensors_.readAir();
    out.printf("SHT31 status=%s", air ? acquisition(air->status) : "missing");
    if (air && air->temperatureC && air->humidityPercent) {
        out.printf(" temperature_c=%.2f humidity_pct=%.2f crc=ok", *air->temperatureC, *air->humidityPercent);
    }
    out.println();
}

void DeviceConsole::command(Stream& out, std::string_view line) {
    if (line == "HELP") { out.println(commands); return; }
    if (line == "STATUS") { status(out); return; }
    if (line == "RESOURCE STATUS") { resources(out); return; }
    if (line == "AP STOP") {
        out.println(network_.stopProvisioning(Esp32Clock::monotonicMs()) ? "OK AP STOPPED" : "ERR AP STOP FAILED");
        return;
    }
    auto& irrigation = app_.irrigation();
    if (!irrigation.idleForMaintenance()) {
        out.println("ERR PUMP CONTROL NOT IDLE");
        return;
    }
    if (line == "PSRAM TEST") { testPsram(out); return; }
    if (line == "I2C SCAN") { scan(out); return; }
    if (line == "SENSORS READ") { sample(out); return; }
    if (line == "PROVISION NEW STORAGE") {
        if (irrigation.automaticPaused() && irrigation.bootStatus() == BootStatus::StorageUnavailable &&
            provisionNewStorage()) {
            out.println("OK NVS AUTHORIZED; REBOOT TO INITIALIZE");
        } else {
            out.println("ERR NVS AUTHORIZATION REJECTED; CHECK STATUS");
        }
        return;
    }
    if (line == "FORMAT NEW LITTLEFS") {
        if (!irrigation.automaticPaused()) {
            out.println("ERR LITTLEFS REQUIRES AUTOMATIC PAUSE");
            return;
        }
        constexpr const char* results[]{"OK LITTLEFS READY", "ERR LITTLEFS PROTECTED", "ERR LITTLEFS NOT BLANK",
            "ERR LITTLEFS READ FAILED", "ERR LITTLEFS AUTHORIZATION WRITE OR READ FAILED",
            "ERR LITTLEFS FORMAT FAILED", "ERR LITTLEFS MOUNT FAILED"};
        out.println(results[static_cast<unsigned>(history_.initializeNewFileSystem())]);
        return;
    }
    constexpr std::string_view apStart = "AP START ";
    if (line.substr(0, apStart.size()) == apStart) {
        char ssid[24];
        std::snprintf(ssid, sizeof(ssid), "PlantHub-H1-%06lX", static_cast<unsigned long>(ESP.getEfuseMac() >> 24));
        const auto secret = line.substr(apStart.size());
        if (network_.startProvisioning(++authorization_, ssid, secret, Esp32Clock::monotonicMs())) {
            irrigation.stopAll();
            out.printf("OK AP STARTED ssid=%s; EXPIRES IN 10 MINUTES\n", ssid);
            if (const auto* code = web_.authorizeProvisioning(authorization_)) {
                out.printf("WEB PROVISION CODE %s\n", code);
            }
        } else {
            out.println("ERR AP START REJECTED; CHECK STATUS OR STOP EXISTING AP");
        }
        return;
    }
    out.println("ERR UNKNOWN COMMAND");
}

}  // namespace planthub::platform
