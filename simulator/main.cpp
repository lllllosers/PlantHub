#include "Api.h"

#include <atomic>
#include <charconv>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {

using namespace planthub;
using namespace planthub::simulator;
using namespace std::chrono_literals;
std::atomic<bool> interrupted{false};

BOOL WINAPI onConsole(DWORD event) {
    if (event != CTRL_C_EVENT && event != CTRL_BREAK_EVENT) {
        return FALSE;
    }
    interrupted.store(true);
    return TRUE;
}

struct Options {
    fs::path data = L"data/simulation";
    fs::path frontend = L"frontend";
    unsigned short port = 8080;
    bool initialize = false;
};

Options parseArgs(int argc, wchar_t* argv[]) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::wstring_view key(argv[i]);
        if (key == L"--initialize") {
            options.initialize = true;
            continue;
        }
        if (i + 1 == argc) {
            throw std::runtime_error("Missing option value.");
        }
        const std::wstring_view value(argv[++i]);
        if (key == L"--data-dir") {
            options.data = value;
        } else if (key == L"--frontend") {
            options.frontend = value;
        } else if (key == L"--port") {
            const std::string digits(value.begin(), value.end());
            const auto end = digits.data() + digits.size();
            const auto parsed = std::from_chars(digits.data(), end, options.port);
            if (parsed.ec != std::errc{} || parsed.ptr != end || !options.port) {
                throw std::runtime_error("Invalid port (expected 1-65535).");
            }
        } else {
            throw std::runtime_error("Unknown simulator option.");
        }
    }
    return options;
}

}  // namespace

int wmain(int argc, wchar_t* argv[]) {
    try {
        const auto options = parseArgs(argc, argv);
        if (!fs::is_regular_file(options.frontend / "index.html")) {
            throw std::runtime_error("Cannot find frontend/index.html. Start from the PlantHub repository.");
        }
        HttpServer server(options.port);
        HostStorage storage(options.data, options.initialize);
        HostClock clock;
        HostSensors sensors(clock);
        HostPump pump(clock);
        app::IrrigationScheduler scheduler({{1, 2}, {1, 2}}, clock, sensors, pump, storage.config,
                                           storage.runtime, storage.history);
        Api api(scheduler, clock, sensors, pump, storage, options.frontend);
        const auto handle = [&](const Request& request) { return api.handle(request); };
        SetConsoleCtrlHandler(onConsole, TRUE);
        std::cout << "PlantHub simulation listening at http://127.0.0.1:" << options.port
                  << " (virtual pumps only)" << std::endl;

        while (!api.shutdownRequested() && !interrupted.load()) {
            scheduler.tick();
            server.poll(handle);
            std::this_thread::sleep_for(20ms);
        }

        server.stopAccepting();
        auto& irrigation = scheduler.irrigation();
        const auto* engine = irrigation.coreStatus();
        if (engine && (engine->phase() != core::Phase::Idle || engine->groupActive())) {
            irrigation.stopAll();
        }
        const auto deadline = std::chrono::steady_clock::now() + 8s;
        do {
            scheduler.tick();
            server.poll([](const Request&) { return Response{503, R"({"error":{"code":"shutting_down"}})"}; });
            engine = irrigation.coreStatus();
            if (server.drained() && pump.allPumpsVerifiedOff() &&
                (!engine || (engine->phase() == core::Phase::Idle && engine->stateReliable()))) {
                std::cout << "Simulation stopped normally." << std::endl;
                return 0;
            }
            std::this_thread::sleep_for(20ms);
        } while (std::chrono::steady_clock::now() < deadline);
        std::cerr << "Shutdown could not confirm reliable settlement. Recovery rules apply on next start.\n";
        return 1;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
