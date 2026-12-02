#include "HttpInput.h"

#include <algorithm>
#include <cctype>
#include <charconv>

namespace planthub::web {
namespace {

std::string_view trim(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
        text.remove_prefix(1);
    }
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) {
        text.remove_suffix(1);
    }
    return text;
}

std::optional<Headers> parseHeaders(std::string_view raw) {
    Headers headers;
    while (!raw.empty()) {
        const auto lineEnd = raw.find("\r\n");
        const auto line = raw.substr(0, lineEnd);
        const auto colon = line.find(':');
        if (!colon || colon == std::string_view::npos) {
            return {};
        }
        std::string name(line.substr(0, colon));
        for (auto& ch : name) {
            const auto byte = static_cast<unsigned char>(ch);
            if (!std::isalnum(byte) && ch != '-') {
                return {};
            }
            ch = static_cast<char>(std::tolower(byte));
        }
        if (!headers.emplace(name, trim(line.substr(colon + 1))).second) {
            return {};
        }
        if (lineEnd == std::string_view::npos) {
            break;
        }
        raw.remove_prefix(lineEnd + 2);
    }
    return headers;
}

HttpInput failure(int code, const char* reason) {
    return {{}, {}, httpError(code, reason)};
}

}  // namespace

Response httpError(int code, const char* reason) {
    return {code, std::string(R"({"error":{"code":")") + reason + R"("}})"};
}

bool isWrite(std::string_view method) {
    return method == "POST" || method == "PUT" || method == "DELETE";
}

bool validOrigin(const HttpInput& input, std::string_view host, std::string_view origin, bool requireWriteOrigin) {
    const auto requestedHost = input.headers.find("host");
    if (requestedHost == input.headers.end() || requestedHost->second != host) return false;
    const auto requestedOrigin = input.headers.find("origin");
    return requestedOrigin == input.headers.end() ? !requireWriteOrigin || !isWrite(input.request.method) :
           requestedOrigin->second == origin;
}

std::optional<HttpInput> parseHttpHead(std::string_view input, std::size_t maxHeaders) {
    const auto headersEnd = input.find("\r\n\r\n");
    if (headersEnd > maxHeaders) {
        if (input.size() > maxHeaders) {
            return failure(431, "headers_too_large");
        }
        return {};
    }
    const auto firstLineEnd = input.find("\r\n");
    const auto firstLine = input.substr(0, firstLineEnd);
    const auto space = firstLine.find(' ');
    const auto lastSpace = firstLine.rfind(' ');
    if (firstLineEnd == std::string_view::npos || space == lastSpace || firstLine.substr(lastSpace + 1) != "HTTP/1.1") {
        return failure(400, "invalid_request");
    }
    const auto target = firstLine.substr(space + 1, lastSpace - space - 1);
    if (target.empty() || target.front() != '/' || target.size() > 512 ||
        std::any_of(target.begin(), target.end(), [](unsigned char ch) { return ch <= 32 || ch >= 127 || ch == '#'; })) {
        return failure(400, "invalid_request_target");
    }
    const auto method = firstLine.substr(0, space);
    if (method != "GET" && !isWrite(method)) return failure(405, "method_not_allowed");
    auto headers = parseHeaders(firstLineEnd == headersEnd ? std::string_view{} :
                                      input.substr(firstLineEnd + 2, headersEnd - firstLineEnd - 2));
    if (!headers || headers->count("transfer-encoding")) {
        return failure(400, "invalid_headers");
    }
    std::size_t length = 0;
    if (const auto it = headers->find("content-length"); it != headers->end()) {
        const auto end = it->second.data() + it->second.size();
        const auto parsed = std::from_chars(it->second.data(), end, length);
        if (parsed.ec != std::errc{} || parsed.ptr != end) {
            return failure(400, "invalid_content_length");
        }
    }
    return HttpInput{{std::string(method), std::string(target), {}}, std::move(*headers), {}, headersEnd + 4, length};
}

std::optional<HttpInput> completeJsonRequest(std::string_view input, HttpInput head) {
    if (head.error) return head;
    if (head.contentLength > maxBody) {
        return failure(413, "body_too_large");
    }
    if (isWrite(head.request.method)) {
        const auto type = head.headers.find("content-type");
        if (type == head.headers.end() || trim(std::string_view(type->second).substr(0, type->second.find(';'))) !=
                                          "application/json") {
            return failure(415, "json_required");
        }
    }
    const auto body = input.substr(head.bodyOffset);
    if (body.size() < head.contentLength) {
        return {};
    }
    if (body.size() != head.contentLength) {
        return failure(400, "invalid_content_length");
    }
    head.request.body.assign(body);
    return head;
}

std::optional<HttpInput> parseHttp(std::string_view input, std::size_t maxHeaders) {
    auto head = parseHttpHead(input, maxHeaders);
    return head ? completeJsonRequest(input, std::move(*head)) : std::nullopt;
}

}  // namespace planthub::web
