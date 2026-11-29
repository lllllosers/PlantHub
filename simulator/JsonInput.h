#pragma once

#include <charconv>
#include <cmath>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace planthub::simulator {

struct Field {
    enum class Kind { Null, Boolean, Number, String, List, Object };
    Kind kind = Kind::Null;
    std::string text;
    std::vector<Field> list;
    std::map<std::string, Field, std::less<>> fields;

    const Field& operator[](std::string_view key) const;
};
using Fields = decltype(Field::fields);

std::optional<Fields> parseBody(std::string_view body);

template <typename T>
std::optional<T> parseNumber(std::string_view token) {
    T value{};
    if (token.empty()) return {};
    const auto end = token.data() + token.size();
    const auto result = std::from_chars(token.data(), end, value);
    if (result.ec != std::errc{} || result.ptr != end) return {};
    if constexpr (std::is_floating_point_v<T>) {
        if (!std::isfinite(value)) return {};
    }
    return value;
}

template <typename T>
std::optional<T> integer(const Fields& fields, std::string_view key, bool quoted = false) {
    const auto field = fields.find(key);
    if (field == fields.end() || field->second.kind != (quoted ? Field::Kind::String : Field::Kind::Number)) return {};
    return parseNumber<T>(field->second.text);
}

}  // namespace planthub::simulator
