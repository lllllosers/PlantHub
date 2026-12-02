
#include "core/irrigation/Irrigation.h"
#include "core/irrigation/Schedule.h"

#include <cmath>
#include <iterator>
#include <tuple>

namespace planthub::core {
namespace {

constexpr MonotonicMs scheduledWaitMs = 5 * 60'000;

}  // namespace

bool consistentClockSamples(const ClockSample& before, const ClockSample& after) {
    if (!before.utc || !after.utc || *after.utc < *before.utc || after.monotonicMs < before.monotonicMs) {
        return false;
    }
    const auto wall = static_cast<std::uint64_t>(*after.utc) - static_cast<std::uint64_t>(*before.utc);
    const auto elapsed = (after.monotonicMs - before.monotonicMs) / 1'000;
    return wall >= elapsed ? wall - elapsed <= 1 : elapsed - wall <= 1;
}

std::optional<LocalTime> localTime(UtcSeconds utc, std::int16_t offsetMinutes) {
    if (offsetMinutes <= -minutesPerDay || offsetMinutes >= minutesPerDay) {
        return std::nullopt;
    }
    auto day = utc / secondsPerDay;
    auto seconds = static_cast<int>(utc % secondsPerDay) + offsetMinutes * 60;
    while (seconds < 0) {
        --day;
        seconds += secondsPerDay;
    }
    while (seconds >= secondsPerDay) {
        ++day;
        seconds -= secondsPerDay;
    }
    return LocalTime{day, static_cast<std::uint16_t>(seconds / 60), static_cast<std::uint32_t>(secondsPerDay - seconds)};
}

bool Irrigation::dateReady() const {
    return timeAccepted_ && monotonicValid_ && local_ && state_.date && local_->day == state_.date->day;
}

void Irrigation::observeTime(const SystemConfig& config, ClockSample sample) {
    if (sample.monotonicMs < now_) {
        monotonicValid_ = false;
        timeAccepted_ = false;
        previousClock_.reset();
        continuityAnchor_.reset();
        clearAutomatic();
        requestStop(StopReason::ClockFault);
        return;
    }
    now_ = sample.monotonicMs;
    monotonicValid_ = true;
    enforceDeadline(now_);

    const auto previousLocal = local_;
    const bool offsetChanged = offsetMinutes_ != config.utcOffsetMinutes;
    offsetMinutes_ = config.utcOffsetMinutes;
    local_ = sample.utc ? localTime(*sample.utc, offsetMinutes_) : std::nullopt;
    timeAccepted_ = false;
    if (!available() || !local_) {
        previousClock_.reset();
        continuityAnchor_.reset();
        resetAutomatic();
        return;
    }
    const auto& window = config.autoIrrigationWindow;
    const bool autoAllowed = window.allows(local_->minute);
    if (previousLocal && (autoAllowed != window.allows(previousLocal->minute) ||
                          (window.enabled && previousLocal->day != local_->day))) {
        clearAutomatic();
    }
    if (!autoAllowed) {
        cancelUnstartedAutomatic();
    }
    const bool followsPrevious = !offsetChanged && previousClock_ && consistentClockSamples(*previousClock_, sample);
    const bool continuous = followsPrevious && continuityAnchor_ && consistentClockSamples(*continuityAnchor_, sample);
    if (!continuous) {
        continuityAnchor_ = sample;
        resetAutomatic();
    }

    const bool enteredNextMinute = continuous && now_ > previousClock_->monotonicMs &&
        now_ - previousClock_->monotonicMs < clockConfirmationMs && previousLocal &&
        ((previousLocal->day == local_->day && local_->minute == previousLocal->minute + 1) ||
         (local_->day == previousLocal->day + 1 && previousLocal->minute == minutesPerDay - 1 && local_->minute == 0));
    previousClock_ = sample;

    if (!state_.date) {
        state_.date = QuotaDate{local_->day, offsetMinutes_, {}, false};
        dirty_ = true;
    } else {
        auto& date = *state_.date;
        if (date.offsetMinutes != offsetMinutes_ && !date.schedulesSuspended) {
            date.schedulesSuspended = true;
            dirty_ = true;
        }
        const auto pinned = *localTime(*sample.utc, date.offsetMinutes);
        if (local_->day < date.day || pinned.day < date.day) {
            resetAutomatic();
            // 可信时间须重新建立，回拨期间的观察不能用于批准日期推进。
            continuityAnchor_ = sample;
            return;
        }
        if (local_->day > date.day) {
            resetAutomatic();
            if (pinned.day <= date.day || phase_ != Phase::Idle || dirty_ || inFlight_ ||
                now_ - continuityAnchor_->monotonicMs < clockConfirmationMs) {
                return;
            }
            // 旧账已经可靠结算，原时区和现时区均进入后续自然日。
            const bool skipMinute = date.schedulesSuspended || !enteredNextMinute;
            finishGroup(IrrigationResult::Failed);
            date = QuotaDate{local_->day, offsetMinutes_, {}, false};
            state_.usage.clear();
            dirty_ = true;
            timeAccepted_ = true;
            observeSchedule(config, !skipMinute, enteredNextMinute && !skipMinute);
            return;
        }
    }
    timeAccepted_ = true;
    if (!continuous && previousLocal && previousLocal->day == local_->day && previousLocal->minute > local_->minute) {
        auto& consumed = state_.date->consumedThroughMinute;
        if (!consumed || previousLocal->minute > *consumed) {
            consumed = previousLocal->minute;
            dirty_ = true;
        }
    }
    observeSchedule(config, continuous, enteredNextMinute);
}

bool Irrigation::scheduledTriggerCurrent(const Trigger& trigger, const LocalTime& local, MonotonicMs atMs) const {
    return !state_.date->schedulesSuspended && trigger.day == local.day && trigger.minute <= local.minute &&
           trigger.observedAtMs <= atMs && atMs - trigger.observedAtMs < scheduledWaitMs;
}

bool Irrigation::hasQueuedSchedule(EntityId zoneId, LocalDay day, std::uint16_t minute, ClockSample sampled) const {
    if (!dateReady() || !previousClock_ || !consistentClockSamples(*previousClock_, sampled)) return false;
    const auto time = localTime(*sampled.utc, offsetMinutes_);
    return time && std::any_of(candidates_.begin(), candidates_.end(), [&](const auto& request) {
        return request.source == IrrigationSource::Scheduled && request.dose.zoneId == zoneId &&
               request.trigger && request.trigger->day == day && request.trigger->minute == minute &&
               scheduledTriggerCurrent(*request.trigger, *time, sampled.monotonicMs);
    });
}

void Irrigation::observeSchedule(const SystemConfig& config, bool continuous, bool enteredNextMinute) {
    const auto minute = local_->minute;
    const auto expired = [this](const auto& request) {
        return request.source == IrrigationSource::Scheduled &&
               !scheduledTriggerCurrent(*request.trigger, *local_, now_);
    };
    if ((phase_ == Phase::Preparing || phase_ == Phase::AwaitingStart) && expired(state_.pending->request)) {
        requestStop(StopReason::Interrupted);
    }
    candidates_.erase(std::remove_if(candidates_.begin(), candidates_.end(), expired), candidates_.end());
    auto& date = *state_.date;
    if (date.schedulesSuspended || (date.consumedThroughMinute && minute <= *date.consumedThroughMinute)) {
        return;
    }
    const bool hasSchedule = std::any_of(config.zones.begin(), config.zones.end(),
                                         [](const auto& zone) { return zone.rule.mode == AutoMode::Scheduled; });
    if (!hasSchedule) {
        return;
    }
    if (!continuous) {
        date.consumedThroughMinute = minute;
        dirty_ = true;
        return;
    }
    if (!enteredNextMinute) {
        return;
    }
    const bool canQueue = !state_.autoPaused && state_.fault == Fault::None && !saveFailed_ &&
                          config.autoIrrigationWindow.allows(minute);
    bool consumed = false;
    for (const auto& zone : config.zones) {
        if (zone.rule.mode != AutoMode::Scheduled) {
            continue;
        }
        const auto entry = std::find_if(zone.rule.schedule.begin(), zone.rule.schedule.end(),
                                        [minute](const auto& item) { return item.minuteOfDay == minute; });
        if (entry != zone.rule.schedule.end() && nextScheduleDay(*entry, local_->day) == local_->day) {
            consumed = true;
            if (canQueue && entry->targetVolumeMl &&
                checkZoneReadiness(config, channels_, zone.id, IrrigationSource::Scheduled) == ZoneReadiness::Ready) {
                addCandidate({0, IrrigationSource::Scheduled, {zone.id, *entry->targetVolumeMl},
                              Trigger{local_->day, minute, now_}});
            }
        }
    }
    if (consumed) {
        date.consumedThroughMinute = minute;
        dirty_ = true;
    }
}

bool Irrigation::cooling(const IrrigationZone& zone, LogicalChannel channel, MonotonicMs atMs) const {
    return coolingRemaining(zone, channel, atMs).has_value();
}

std::optional<MonotonicMs> Irrigation::coolingRemaining(const IrrigationZone& zone, LogicalChannel channel,
                                                        MonotonicMs atMs) const {
    const auto duration = zone.rule.cooldownMs.value_or(0);
    const auto remaining = [atMs, duration](const auto& identities, const auto& ends, auto identity)
        -> std::optional<MonotonicMs> {
        const auto found = std::find(identities.begin(), identities.end(), identity);
        if (found == identities.end()) return {};
        const auto end = ends[static_cast<std::size_t>(found - identities.begin())];
        if (atMs <= end) return duration;
        if (atMs - end < duration) return duration - (atMs - end);
        return {};
    };
    const auto byZone = remaining(state_.recentlyWateredZones, recentZoneEnds_, zone.id);
    const auto byChannel = remaining(state_.recentlyUsedChannels, recentChannelEnds_, channel);
    return std::max(byZone, byChannel);
}

AutomaticView Irrigation::automaticView(const SystemConfig& config, const IrrigationZone& zone,
                                        ClockSample sampled, const SensorReading* reading) const {
    using View = AutomaticState;
    if (zone.rule.mode == AutoMode::Off) return {View::Off, {}};
    const auto plan = displayPlan();
    if (plan && plan->request.source != IrrigationSource::Manual && plan->request.dose.zoneId == zone.id)
        return {View::Executing, {}};
    if (state_.fault != Fault::None) return {View::Fault, {}};
    if (state_.autoPaused) return {View::Paused, {}};
    if (!available() || saveFailed_) return {View::Unavailable, {}};
    if (!dateReady() || !previousClock_ || config.utcOffsetMinutes != offsetMinutes_ ||
        !consistentClockSamples(*previousClock_, sampled)) return {View::TimeUnknown, {}};
    const auto local = localTime(*sampled.utc, offsetMinutes_);
    if (!local || local->day != state_.date->day) return {View::TimeUnknown, {}};
    const auto source = zone.rule.mode == AutoMode::Smart ? IrrigationSource::Smart : IrrigationSource::Scheduled;
    if (checkZoneReadiness(config, channels_, zone.id, source) != ZoneReadiness::Ready)
        return {View::Incomplete, {}};
    const auto& window = config.autoIrrigationWindow;
    if (!window.allows(local->minute)) return {View::OutsideWindow, {}};
    const bool busy = phase_ != Phase::Idle || group_ || !stateReliable();
    const auto candidate = std::find_if(candidates_.begin(), candidates_.end(), [&](const auto& request) {
        return request.source == source && request.dose.zoneId == zone.id &&
               (source != IrrigationSource::Scheduled || scheduledTriggerCurrent(*request.trigger, *local,
                                                                                 sampled.monotonicMs));
    });
    const auto remainingQuota = remaining(zone.id, *zone.rule.dailyLimitMl);
    if (source == IrrigationSource::Scheduled) {
        if (state_.date->schedulesSuspended) return {View::DateProtected, {}};
        if (candidate != candidates_.end())
            return {busy ? View::Busy : View::Queued, {}, true};
        if (busy) return {View::Busy, {}};
        if (remainingQuota == 0) return {View::Quota, {}};
        AutomaticView result{View::Schedule, {}};
        for (const auto& slot : zone.rule.schedule) {
            if (slot.minuteOfDay <= local->minute ||
                (state_.date->consumedThroughMinute && slot.minuteOfDay <= *state_.date->consumedThroughMinute) ||
                !window.allows(slot.minuteOfDay) || !slot.targetVolumeMl ||
                nextScheduleDay(slot, local->day) != local->day ||
                (remainingQuota && *slot.targetVolumeMl > *remainingQuota)) continue;
            if (!result.nextMinuteOfDay || slot.minuteOfDay < *result.nextMinuteOfDay) result.nextMinuteOfDay = slot.minuteOfDay;
        }
        return result;
    }

    const auto channel = *findById(config.pumps, zone.pumpId)->channel;
    const auto cooling = coolingRemaining(zone, channel, sampled.monotonicMs);
    if (cooling) return {View::Cooling, {}, false, cooling};
    if (remainingQuota && *remainingQuota < *zone.rule.smartDoseMl) return {View::Quota, {}};
    const auto evidence = std::find_if(soil_.begin(), soil_.end(), [&](const auto& entry) { return entry.zoneId == zone.id; });
    const auto* soil = reading ? std::get_if<SoilReading>(&reading->data) : nullptr;
    const bool valid = soil && soil->sensorId == *zone.representativeSensorId &&
        soil->status == ReadingStatus::Valid && soil->moisturePercent &&
        std::isfinite(*soil->moisturePercent) && *soil->moisturePercent >= 0 && *soil->moisturePercent <= 100 &&
        evidence != soil_.end() && evidence->lastSample == reading->sampledAtMs &&
        reading->sampledAtMs <= sampled.monotonicMs && reading->sampledAtMs > automaticAfterMs_ &&
        sampled.monotonicMs - reading->sampledAtMs <= config.readingValidityMs() &&
        !this->cooling(zone, channel, reading->sampledAtMs);
    if (!valid) return {busy ? View::Busy : View::WaitingSample, {}};
    if (*soil->moisturePercent >= *zone.rule.lowMoisturePercent) return {busy ? View::Busy : View::Wet, 0};
    if (!evidence->latestLow) return {busy ? View::Busy : View::WaitingSample, {}};
    const bool queued = candidate != candidates_.end() && candidate->trigger->observedAtMs == reading->sampledAtMs;
    if (queued) return {busy ? View::Busy : View::Queued, zone.rule.consecutiveLowReadings, true};
    if (evidence->consecutive == 0) return {busy ? View::Busy : View::WaitingSample, {}};
    return {busy ? View::Busy : View::Counting, evidence->consecutive};
}

void Irrigation::observeSoil(const SystemConfig& config, EntityId zoneId, const SensorReading* reading) {
    const auto* zone = findById(config.zones, zoneId);
    if (!dateReady() || config.utcOffsetMinutes != offsetMinutes_ ||
        !config.autoIrrigationWindow.allows(local_->minute) || state_.autoPaused || saveFailed_ ||
        state_.fault != Fault::None || !zone || zone->rule.mode != AutoMode::Smart ||
        checkZoneReadiness(config, channels_, zoneId, IrrigationSource::Smart) != ZoneReadiness::Ready) {
        const auto found = std::find_if(soil_.begin(), soil_.end(), [zoneId](const auto& entry) {
            return entry.zoneId == zoneId;
        });
        if (found != soil_.end()) {
            found->consecutive = 0;
            found->latestLow = false;
        }
        cancelCandidate(zoneId, IrrigationSource::Smart);
        return;
    }
    auto entry = std::find_if(soil_.begin(), soil_.end(), [zoneId](const auto& progress) {
        return progress.zoneId == zoneId;
    });
    if (entry == soil_.end()) {
        if (soil_.size() >= CriticalState::maxTrackedZones) {
            return;
        }
        soil_.push_back(SoilProgress{zoneId});
        entry = std::prev(soil_.end());
    }
    const auto* soil = reading ? std::get_if<SoilReading>(&reading->data) : nullptr;
    const auto channel = *findById(config.pumps, zone->pumpId)->channel;
    const bool timeValid = reading && reading->sampledAtMs <= now_ && reading->sampledAtMs > automaticAfterMs_;
    const auto stamp = reading ? reading->sampledAtMs : 0;
    const bool valid = timeValid && now_ - stamp <= config.readingValidityMs() &&
        soil && soil->sensorId == *zone->representativeSensorId && soil->status == ReadingStatus::Valid &&
        soil->moisturePercent && std::isfinite(*soil->moisturePercent) && *soil->moisturePercent >= 0.0f &&
        *soil->moisturePercent <= 100.0f && !cooling(*zone, channel, stamp) && !cooling(*zone, channel, now_);
    const bool ordered = !entry->lastSample || stamp >= *entry->lastSample;
    if (!valid || !ordered) {
        if (timeValid && ordered) {
            entry->lastSample = stamp;
        }
        entry->consecutive = 0;
        entry->latestLow = false;
        cancelCandidate(zoneId, IrrigationSource::Smart);
        return;
    }
    if (entry->lastSample == stamp) {
        // 已见过的采样可撤销触发，不能在失效后重新计数。
        if (*soil->moisturePercent >= *zone->rule.lowMoisturePercent) {
            entry->consecutive = 0;
            entry->latestLow = false;
            cancelCandidate(zoneId, IrrigationSource::Smart);
        }
        return;
    }
    cancelCandidate(zoneId, IrrigationSource::Smart);
    const MonotonicMs interval = config.sampleIntervalMs;
    const MonotonicMs jitter = std::min<MonotonicMs>(interval / 10, 30'000);
    if (entry->lastSample && stamp - *entry->lastSample > interval + jitter) {
        entry->consecutive = 0;
    }
    entry->lastSample = stamp;
    entry->latestLow = *soil->moisturePercent < *zone->rule.lowMoisturePercent;
    if (!entry->latestLow) {
        entry->consecutive = 0;
        return;
    }
    if (entry->consecutive >= zone->rule.consecutiveLowReadings - 1) {
        entry->consecutive = 0;
        addCandidate({0, IrrigationSource::Smart, {zoneId, *zone->rule.smartDoseMl},
                      Trigger{local_->day, 0, stamp}});
    } else {
        ++entry->consecutive;
    }
}

void Irrigation::resetAutomatic() {
    clearAutomatic();
    cancelUnstartedAutomatic();
}

void Irrigation::clearAutomatic() {
    automaticAfterMs_ = now_;
    soil_.clear();
    candidates_.clear();
}

void Irrigation::cancelUnstartedAutomatic() {
    if ((phase_ == Phase::Preparing || phase_ == Phase::AwaitingStart) &&
        state_.pending->request.source != IrrigationSource::Manual) {
        requestStop(StopReason::Interrupted);
    }
}

void Irrigation::cancelCandidate(EntityId zoneId, IrrigationSource source) {
    candidates_.erase(std::remove_if(candidates_.begin(), candidates_.end(), [zoneId, source](const auto& request) {
        return request.dose.zoneId == zoneId && request.source == source;
    }), candidates_.end());
}

void Irrigation::addCandidate(IrrigationRequest request) {
    const auto order = [](const auto& item) {
        return std::tuple{item.source != IrrigationSource::Scheduled,
                          item.trigger->minute, item.dose.zoneId};
    };
    const auto position = std::lower_bound(candidates_.begin(), candidates_.end(), request,
                                            [&](const auto& a, const auto& b) { return order(a) < order(b); });
    if (position != candidates_.end() && order(*position) == order(request)) {
        if (request.source == IrrigationSource::Smart) *position = request;
        return;
    }
    if (candidates_.size() < CriticalState::maxTrackedZones || position != candidates_.end()) {
        candidates_.insert(position, request);
        if (candidates_.size() > CriticalState::maxTrackedZones) candidates_.pop_back();
    }
}

Decision Irrigation::acceptAutomatic(const SystemConfig& config) {
    if (candidates_.empty()) {
        return {Rejection::StaleTrigger};
    }
    const auto request = candidates_.front();
    return accept(config, request);
}

}  // namespace planthub::core
