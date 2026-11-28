#pragma once

#include <winsock2.h>

#include <chrono>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace planthub::simulator {

struct Request {
    std::string method;
    std::string target;
    std::string body;
};

struct Response {
    int status;
    std::string body;
    const char* contentType = "application/json; charset=utf-8";
};

class HttpServer {
public:
    explicit HttpServer(unsigned short port);
    ~HttpServer();
    HttpServer(const HttpServer&) = delete;
    HttpServer& operator=(const HttpServer&) = delete;

    void poll(const std::function<Response(const Request&)>& handle);
    void stopAccepting();
    bool drained() const { return clients_.empty(); }

private:
    struct Client {
        SOCKET socket;
        std::chrono::steady_clock::time_point expires;
        std::string input;
        std::string output;
        std::size_t sent = 0;
    };

    bool advance(Client& client, const std::function<Response(const Request&)>& handle);
    std::string origin_;
    std::string host_;
    SOCKET listener_ = INVALID_SOCKET;
    std::vector<Client> clients_;
};

}  // namespace planthub::simulator
