#include "application/services/IrrigationScheduler.h"

#include <utility>

namespace planthub::application {

core::AutomaticView IrrigationScheduler::automaticView(const core::IrrigationZone& zone, core::ClockSample now) const {
    using State = core::AutomaticState;
    if (zone.rule.mode == core::AutoMode::Off) return {State::Off, {}};
    const auto* engine = irrigation_.coreStatus();
    const auto* config = configuration_.current();
    if (!engine || !config) return {State::Unavailable, {}};
    const auto* reading = zone.representativeSensorId ? monitoring_.freshSoil(*zone.representativeSensorId) : nullptr;
    const auto view = engine->automaticView(config->config, zone, now, reading);
    if (!irrigation_.outputAvailable() && view.state != State::Executing &&
        view.state != State::Paused && view.state != State::Fault) return {State::Unavailable, {}};
    return view;
}

std::optional<core::MonotonicMs> IrrigationScheduler::nextSampleIn(core::MonotonicMs now) const {
    const auto* snapshot = configuration_.current();
    const auto last = monitoring_.lastCollection_;
    if (!snapshot || !last || now < *last) return {};
    const auto elapsed = now - *last;
    const auto interval = snapshot->config.sampleIntervalMs;
    return elapsed < interval ? std::optional<core::MonotonicMs>{interval - elapsed} : std::nullopt;
}

IrrigationScheduler::IrrigationScheduler(core::ChannelCapabilities channels, const Clock& clock, SensorSource& sensors,
                                         PumpController& pump, ConfigStore& configStore, RuntimeStateStore& runtimeStore,
                                         HistorySink& history)
    : channels_(std::move(channels)), clock_(clock), configuration_(configStore, channels_),
      monitoring_(sensors, clock, history), irrigation_(channels_, configuration_, clock, pump, runtimeStore, history) {}

void IrrigationScheduler::tick() {
    static const core::SystemConfig monitoringDefaults;
    auto now = clock_.now();
    irrigation_.refresh(now);
    if (irrigation_.firmwareMaintenance()) {
        irrigation_.drive(now);
        return;
    }
    const auto* snapshot = configuration_.current();
    if (snapshot && !configurationAvailable_) {
        configurationAvailable_ = true;
        monitoring_.reset(std::nullopt);
    }
    const auto& config = snapshot ? snapshot->config : monitoringDefaults;
    const bool sampled = monitoring_.collect(config, now.monotonicMs);
    if (sampled) {
        now = clock_.now();
        irrigation_.refresh(now);
        if (irrigation_.bootStatus() == BootStatus::Ready) {
            for (const auto& zone : config.zones) {
                if (zone.rule.mode == core::AutoMode::Smart && zone.representativeSensorId) {
                    irrigation_.engine_->observeSoil(config, zone.id,
                                                     monitoring_.freshSoil(*zone.representativeSensorId));
                }
            }
        }
    }
    irrigation_.drive(clock_.now());
    // 普通历史写入安排在本轮执行保护、设备反馈及关键保存之后。
    monitoring_.writeHistory(config, now.monotonicMs);
}

ConfigResult IrrigationScheduler::replaceConfiguration(core::SystemConfig next) {
    irrigation_.refresh(clock_.now());
    if (irrigation_.bootStatus() != BootStatus::Ready) {
        return {ConfigChange::Unavailable};
    }
    if (!irrigation_.canConfigure()) {
        return {ConfigChange::Busy};
    }
    const auto result = configuration_.replace(std::move(next), irrigation_.engine_->state());
    if (result.status == ConfigChange::Applied) {
        irrigation_.engine_->resetAutomatic();
        monitoring_.reset(clock_.now().monotonicMs);
    }
    return result;
}

ConfigResult IrrigationScheduler::restoreConfiguration(core::SystemConfig next, bool requiresPause) {
    irrigation_.refresh(clock_.now());
    if (irrigation_.runtimeSaveFailed()) return {ConfigChange::SaveFailed};
    if (irrigation_.bootStatus() != BootStatus::Ready) return {ConfigChange::Unavailable};
    if (!irrigation_.canConfigure()) return {ConfigChange::Busy};
    const auto validation = core::validateConfig(next, channels_);
    if (validation.error != core::ConfigError::None) return {ConfigChange::Invalid, validation};
    if (requiresPause && !irrigation_.engine_->state().autoPaused) {
        // 两步都由同一服务循环执行。下次恢复配置前仍须重新确认空闲及可靠保存。
        irrigation_.restorePauseAt_ = clock_.now().monotonicMs;
        irrigation_.stopAll();
        return {ConfigChange::AwaitingPause};
    }
    const auto result = replaceConfiguration(std::move(next));
    if (requiresPause && result.status == ConfigChange::Applied) irrigation_.restorePauseAt_.reset();
    return result;
}

}  // namespace planthub::application
