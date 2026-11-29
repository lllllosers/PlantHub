#include "JsonInput.h"

#include <cctype>
#include <cstdint>

namespace planthub::simulator {
namespace {

using Kind = Field::Kind;
using namespace std::literals;

class Parser {
public:
    explicit Parser(std::string_view text) : text_(text) {}

    std::optional<Fields> object() {
        Field root;
        if (!parse(root, 0) || root.kind != Kind::Object || peek()) return {};
        return std::move(root.fields);
    }

private:
    char peek() {
        while (!text_.empty() && " \r\n\t"sv.find(text_.front()) != std::string_view::npos) text_.remove_prefix(1);
        return text_.empty() ? '\0' : text_.front();
    }

    bool take(char expected) {
        if (peek() != expected) return false;
        text_.remove_prefix(1);
        return true;
    }

    std::optional<unsigned> hex4() {
        if (text_.size() < 4) return {};
        unsigned code = 0;
        const auto end = text_.data() + 4;
        const auto parsed = std::from_chars(text_.data(), end, code, 16);
        if (parsed.ec != std::errc{} || parsed.ptr != end) return {};
        text_.remove_prefix(4);
        return code;
    }

    bool unicodeEscape(std::string& output) {
        auto code = hex4();
        if (!code) return false;
        if (*code >= 0xd800 && *code <= 0xdbff) {
            if (text_.substr(0, 2) != "\\u") return false;
            text_.remove_prefix(2);
            const auto low = hex4();
            if (!low || *low < 0xdc00 || *low > 0xdfff) return false;
            code = 0x10000 + ((*code - 0xd800) << 10) + (*low - 0xdc00);
        } else if (*code >= 0xdc00 && *code <= 0xdfff) {
            return false;
        }
        const auto push = [&](unsigned byte) { output += static_cast<char>(byte); };
        if (*code < 0x80) { push(*code); return true; }
        const auto tail = [&](unsigned shift) { push(0x80 | ((*code >> shift) & 63)); };
        if (*code < 0x800) {
            push(0xc0 | (*code >> 6));
        } else if (*code < 0x10000) {
            push(0xe0 | (*code >> 12));
            tail(6);
        } else {
            push(0xf0 | (*code >> 18));
            tail(12);
            tail(6);
        }
        tail(0);
        return true;
    }

    bool string(std::string& output) {
        if (!take('"')) return false;
        while (!text_.empty()) {
            const auto byte = static_cast<unsigned char>(text_.front());
            text_.remove_prefix(1);
            if (byte == '"') return true;
            if (byte < 32) return false;
            if (byte != '\\') {
                output += static_cast<char>(byte);
                continue;
            }
            if (text_.empty()) return false;
            const char escaped = text_.front();
            text_.remove_prefix(1);
            if (escaped == 'u') {
                if (!unicodeEscape(output)) return false;
                continue;
            }
            const auto index = "\"\\/bfnrt"sv.find(escaped);
            if (index == std::string_view::npos) return false;
            output += "\"\\/\b\f\n\r\t"[index];
        }
        return false;
    }

    bool digits() {
        const auto count = text_.find_first_not_of("0123456789");
        const auto prefix = text_.substr(0, count);
        text_.remove_prefix(prefix.size());
        return !prefix.empty();
    }

    bool number(Field& value) {
        const auto start = text_;
        if (text_.front() == '-') text_.remove_prefix(1);
        if (!text_.empty() && text_.front() == '0') text_.remove_prefix(1);
        else if (!digits()) return false;
        if (!text_.empty() && text_.front() == '.') {
            text_.remove_prefix(1);
            if (!digits()) return false;
        }
        if (!text_.empty() && "eE"sv.find(text_.front()) != std::string_view::npos) {
            text_.remove_prefix(1);
            if (!text_.empty() && "+-"sv.find(text_.front()) != std::string_view::npos) text_.remove_prefix(1);
            if (!digits()) return false;
        }
        value.kind = Kind::Number;
        value.text = start.substr(0, start.size() - text_.size());
        return true;
    }

    bool parse(Field& value, unsigned depth) {
        const auto ch = peek();
        if (!ch || depth > 5) return false;
        if (ch == '{') {
            text_.remove_prefix(1);
            value.kind = Kind::Object;
            if (take('}')) return true;
            do {
                std::string key;
                Field child;
                if (!string(key) || !take(':') || !parse(child, depth + 1) ||
                    !value.fields.emplace(std::move(key), std::move(child)).second) return false;
            } while (take(','));
            return take('}');
        }
        if (ch == '[') {
            text_.remove_prefix(1);
            value.kind = Kind::List;
            if (take(']')) return true;
            do {
                value.list.emplace_back();
                if (!parse(value.list.back(), depth + 1)) return false;
            } while (take(','));
            return take(']');
        }
        if (ch == '"') {
            value.kind = Kind::String;
            return string(value.text);
        }
        for (const auto token : {"null"sv, "true"sv, "false"sv}) {
            if (text_.substr(0, token.size()) != token) continue;
            text_.remove_prefix(token.size());
            value.kind = token == "null" ? Kind::Null : Kind::Boolean;
            value.text = token;
            return true;
        }
        return number(value);
    }

    std::string_view text_;
};

}  // namespace

const Field& Field::operator[](std::string_view key) const {
    static const Field missing;
    const auto found = fields.find(key);
    return found == fields.end() ? missing : found->second;
}

std::optional<Fields> parseBody(std::string_view body) {
    if (body.find('\0') != std::string_view::npos) return {};
    return Parser(body).object();
}

}  // namespace planthub::simulator
