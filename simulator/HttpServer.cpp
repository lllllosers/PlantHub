#include "HttpServer.h"
#include "web/HttpInput.h"

#include <algorithm>
#include <optional>
#include <stdexcept>
#include <string_view>

namespace planthub::simulator {
namespace {

constexpr auto maxHeaders = 8192u;
constexpr auto maxClients = 16u;

bool nonBlocking(SOCKET socket) {
    u_long enabled = 1;
    return ioctlsocket(socket, FIONBIO, &enabled) == 0;
}

const char* reason(int status) {
    switch (status) {
        case 200: return "OK";
        case 201: return "Created";
        case 202: return "Accepted";
        case 400: return "Bad Request";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 409: return "Conflict";
        case 413: return "Payload Too Large";
        case 415: return "Unsupported Media Type";
        case 422: return "Unprocessable Content";
        case 431: return "Request Header Fields Too Large";
        case 503: return "Service Unavailable";
        default: return "Internal Server Error";
    }
}

std::string wire(const Response& response) {
    return "HTTP/1.1 " + std::to_string(response.status) + ' ' + reason(response.status) +
           "\r\nContent-Type: " + response.contentType +
           "\r\nCache-Control: no-store\r\nConnection: close\r\nX-Content-Type-Options: nosniff"
           "\r\nContent-Security-Policy: default-src 'self'; frame-ancestors 'none'; base-uri 'none'"
           "\r\nContent-Length: " + std::to_string(response.body.size()) + "\r\n\r\n" + response.body;
}

std::optional<Response> dispatch(std::string_view input, const std::string& host, const std::string& origin,
                                 const std::function<Response(const Request&)>& handle) {
    const auto parsed = web::parseHttp(input, maxHeaders);
    if (!parsed) return {};
    if (parsed->error) return *parsed->error;
    if (!web::validOrigin(*parsed, host, origin, false)) return web::httpError(403, "invalid_origin");
    return handle(parsed->request);
}

}  // namespace

HttpServer::HttpServer(unsigned short port)
    : origin_(port == 80 ? "http://127.0.0.1" : "http://127.0.0.1:" + std::to_string(port)),
      host_(origin_.substr(7)) {
    WSADATA winsock{};
    if (WSAStartup(MAKEWORD(2, 2), &winsock) != 0) {
        throw std::runtime_error("Cannot initialize Winsock.");
    }
    listener_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    const BOOL exclusive = TRUE;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (listener_ == INVALID_SOCKET ||
        setsockopt(listener_, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive),
                   sizeof(exclusive)) != 0 ||
        bind(listener_, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0 ||
        listen(listener_, static_cast<int>(maxClients)) != 0 || !nonBlocking(listener_)) {
        const auto error = WSAGetLastError();
        stopAccepting();
        WSACleanup();
        throw std::runtime_error("Cannot listen at " + origin_ + " (port in use or unavailable, Winsock " +
                                 std::to_string(error) + ").");
    }
}

HttpServer::~HttpServer() {
    for (const auto& client : clients_) {
        closesocket(client.socket);
    }
    stopAccepting();
    WSACleanup();
}

void HttpServer::stopAccepting() {
    if (listener_ != INVALID_SOCKET) {
        closesocket(listener_);
        listener_ = INVALID_SOCKET;
    }
}

bool HttpServer::advance(Client& client, const std::function<Response(const Request&)>& handle) {
    if (std::chrono::steady_clock::now() >= client.expires) {
        return false;
    }
    if (client.output.empty()) {
        char buffer[4096];
        const auto received = recv(client.socket, buffer, sizeof(buffer), 0);
        if (received == SOCKET_ERROR) {
            return WSAGetLastError() == WSAEWOULDBLOCK;
        }
        if (received == 0) {
            return false;
        }
        client.input.append(buffer, received);
        if (auto response = dispatch(client.input, host_, origin_, handle)) {
            client.output = wire(*response);
            client.expires = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        } else {
            return true;
        }
    }
    const auto sent = send(client.socket, client.output.data() + client.sent,
                           static_cast<int>(client.output.size() - client.sent), 0);
    if (sent == SOCKET_ERROR) {
        return WSAGetLastError() == WSAEWOULDBLOCK;
    }
    client.sent += sent;
    return sent > 0 && client.sent < client.output.size();
}

void HttpServer::poll(const std::function<Response(const Request&)>& handle) {
    if (listener_ != INVALID_SOCKET && clients_.size() < maxClients) {
        const auto socket = accept(listener_, nullptr, nullptr);
        if (socket != INVALID_SOCKET) {
            if (nonBlocking(socket)) {
                clients_.push_back({socket, std::chrono::steady_clock::now() + std::chrono::seconds(2), {}, {}});
            } else {
                closesocket(socket);
            }
        }
    }
    clients_.erase(std::remove_if(clients_.begin(), clients_.end(), [&](Client& client) {
        if (advance(client, handle)) {
            return false;
        }
        closesocket(client.socket);
        return true;
    }), clients_.end());
}

}  // namespace planthub::simulator
