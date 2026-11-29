#pragma once

#include "WebApi.h"
#include <map>

namespace planthub::web {

inline constexpr std::size_t maxBody = 4096;
using Headers = std::map<std::string, std::string, std::less<>>;

struct HttpInput {
    Request request;
    Headers headers;
    std::optional<Response> error;
};

std::optional<HttpInput> parseHttp(std::string_view input, std::size_t maxHeaders);
bool isWrite(std::string_view method);
bool validOrigin(const HttpInput& input, std::string_view host, std::string_view origin, bool requireWriteOrigin);
Response httpError(int code, const char* reason);

}  // namespace planthub::web
