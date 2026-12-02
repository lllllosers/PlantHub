#include "MonitoringHistory.h"
#include "core/irrigation/Schedule.h"

#include <charconv>
#include <cmath>

namespace planthub::platform {
using application::HistoryMetric;
using application::MonitoringPoint;
using application::MonitoringQuery;

namespace {

template <typename Value>
std::optional<Value> parse(std::string_view field) {
    if (field.empty()) return {};
    Value value{};
    const auto result = std::from_chars(field.data(), field.data() + field.size(), value);
    if (result.ec != std::errc{} || result.ptr != field.data() + field.size()) return {};
    if constexpr (std::is_floating_point_v<Value>) {
        if (!std::isfinite(value)) return {};
    }
    return value;
}

}  // namespace

MonitoringHistory::MonitoringHistory(MonitoringQuery query, core::UtcSeconds end, core::DurationMs intervalMs)
    : query_(query), start_(end - query.hours * 3600), end_(end),
      fileDay_(core::localTime(start_, 0)->day), lastDay_(core::localTime(end_, 0)->day),
      gapSeconds_(std::max<core::UtcSeconds>(2, (2ULL * intervalMs + 999) / 1000)) {}

bool MonitoringHistory::step(const Read& read) {
    if (complete()) return true;
    const auto name = historyFilename(fileDay_ * core::secondsPerDay);
    if (!name) return false;
    // 在预算边界再探测一字节，区分刚好读完和截断。
    const auto requested = offset_ == fileByteLimit ? 1 : buffer_.size();
    const auto size = read(*name, offset_, buffer_.data(), requested);
    if (!size || *size > requested) return false;
    if (offset_ == fileByteLimit && *size != 0) {
        limited_ = true;
        gapPending_ = true;
    } else {
        for (std::size_t i = 0; i < *size; ++i) {
            const char ch = buffer_[i];
            if (ch == '\n') {
                if (header_) {
                    const auto expected = historyHeader(HistoryKind::Monitoring);
                    if (skipLine_ || line_ != expected.substr(0, expected.size() - 1)) return false;
                    header_ = false;
                } else if (!skipLine_) {
                    collect(line_);
                }
                skipLine_ = false;
                line_.clear();
            } else if (!skipLine_) {
                if (line_.size() < 256) line_ += ch;
                else skipLine_ = gapPending_ = true;
            }
        }
        offset_ += *size;
        if (*size == requested && requested != 1) return true;
    }
    if (header_ && !line_.empty()) return false;
    if (offset_ == 0 || !line_.empty() || skipLine_) gapPending_ = true;
    ++fileDay_;
    offset_ = 0;
    header_ = true;
    skipLine_ = false;
    line_.clear();
    return true;
}

void MonitoringHistory::collect(std::string_view row) {
    std::array<std::string_view, 10> fields;
    for (std::size_t i = 0; i < fields.size(); ++i) {
        const auto comma = row.find(',');
        if ((comma == std::string_view::npos) != (i == fields.size() - 1)) {
            gapPending_ = true;
            return;
        }
        fields[i] = row.substr(0, comma);
        if (comma != std::string_view::npos) row.remove_prefix(comma + 1);
    }
    if (query_.metric == HistoryMetric::Soil) {
        if (fields[2] != "soil" || parse<core::EntityId>(fields[3]) != query_.sensorId) return;
    } else if (fields[2] != "air") {
        return;
    }
    const auto utc = parse<core::UtcSeconds>(fields[1]);
    if (!utc || *utc < start_ || *utc > end_ || core::localTime(*utc, 0)->day != fileDay_) return;
    constexpr std::array<std::size_t, 4> columns{5, 7, 8, 9};
    auto value = fields[6] == "valid" ? parse<float>(fields[columns[static_cast<unsigned>(query_.metric)]]) : std::nullopt;
    const bool percent = query_.metric == HistoryMetric::Soil || query_.metric == HistoryMetric::Humidity;
    if (value && ((percent && (*value < 0 || *value > 100)) || (query_.metric == HistoryMetric::Vpd && *value < 0))) {
        value.reset();
    }
    const auto index = std::min(bucketCount - 1, static_cast<std::size_t>((*utc - start_) * bucketCount / (end_ - start_)));
    auto& slot = buckets_[index];
    const bool gap = gapPending_ || (previous_ && (*utc < *previous_ || *utc - *previous_ > gapSeconds_));
    if (!slot) {
        slot = MonitoringPoint{*utc, value, gap};
    } else {
        // 桶内出现断点时仍保留实际采样，并阻止该代表点跨断点接到上一桶。
        slot->gap |= gap || !slot->value;
        if ((!slot->value || value) && *utc >= slot->utc) {
            slot->utc = *utc;
            slot->value = value;
        }
    }
    previous_ = utc;
    gapPending_ = !value;
}

std::vector<MonitoringPoint> MonitoringHistory::points() const {
    std::vector<MonitoringPoint> result;
    result.reserve(bucketCount);
    for (const auto& slot : buckets_) if (slot) result.push_back(*slot);
    return result;
}

}  // namespace planthub::platform
