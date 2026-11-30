#pragma once

#include <cstdint>
#include <string_view>

namespace planthub::web {

enum class Interface { Denied, Station, Provisioning };

// APSTA 配网期间只开放临时 AP。地址重复时也不开放正常业务入口。
constexpr Interface interfaceFor(std::uint32_t local, std::uint32_t station, std::uint32_t ap,
                                 bool provisioning) {
    if (!local) return Interface::Denied;
    if (provisioning) return local == ap && local != station ? Interface::Provisioning : Interface::Denied;
    return local == station ? Interface::Station : Interface::Denied;
}

constexpr bool provisioningRoute(std::string_view method, std::string_view path) {
    if (method == "POST") return path == "/api/v1/network/provision" || path == "/api/v1/network/scan";
    return method == "GET" && (path == "/" || path == "/styles.css" || path == "/api.js" ||
        path == "/provision.js" || path == "/api/v1/network/scan" || path == "/api/v1/network/status");
}

}  // namespace planthub::web
