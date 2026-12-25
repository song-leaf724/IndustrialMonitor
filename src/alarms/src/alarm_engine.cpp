#include "industrial/alarms/alarm_engine.h"

#include <cmath>
#include <utility>

namespace industrial::alarms {
namespace {

constexpr std::int64_t recoveryDelayMs = 5'000;
// A decimal GiB reading at an exact threshold can round by one ULP in the percentage calculation.
const double vramTriggerPercent = std::nextafter(92.0, 0.0);
const double vramRecoveryPercent = std::nextafter(85.0, 100.0);
const double idleTriggerPercent = std::nextafter(80.0, 0.0);

std::optional<double> finiteValue(std::optional<double> value) {
    return value && std::isfinite(*value) ? value : std::nullopt;
}

std::optional<double> memoryPercent(const GpuSample& sample) {
    if (!finiteValue(sample.used) || !finiteValue(sample.total) || *sample.total <= 0.0) {
        return std::nullopt;
    }
    return finiteValue((*sample.used / *sample.total) * 100.0);
}

bool delayElapsed(std::int64_t now, std::int64_t since, std::int64_t delay) {
    return now >= since && static_cast<std::uint64_t>(now) - static_cast<std::uint64_t>(since)
        >= static_cast<std::uint64_t>(delay);
}

}  // namespace

AlarmEngine::AlarmEngine(std::string prefix, std::function<std::int64_t()> nextId)
    : prefix_(std::move(prefix)), nextId_(std::move(nextId)) {}

std::vector<AlarmEvent> AlarmEngine::update(const GpuSample& sample, std::int64_t steadyMs,
                                            std::int64_t utcMs) {
    std::vector<AlarmEvent> changed;
    const auto temp = finiteValue(sample.temp);
    const auto memory = memoryPercent(sample);
    const auto util = finiteValue(sample.util);
    const auto idleMemory = util ? memory : std::nullopt;
    const bool isIdle = idleMemory && *idleMemory >= idleTriggerPercent && *util == 0.0;

    updateRule(overheat_, temp, temp && *temp >= 80.0, temp && *temp <= 75.0,
               steadyMs, utcMs, changed);
    updateRule(vram_, memory, memory && *memory >= vramTriggerPercent, memory && *memory <= vramRecoveryPercent,
               steadyMs, utcMs, changed);
    updateRule(idle_, idleMemory, isIdle, !isIdle, steadyMs, utcMs, changed);
    return changed;
}

std::vector<AlarmEvent> AlarmEngine::disconnect(std::int64_t utcMs) {
    std::vector<AlarmEvent> changed;
    for (auto* rule : {&overheat_, &vram_, &idle_}) {
        finishRule(*rule, utcMs, "数据中断", changed);
    }
    return changed;
}

void AlarmEngine::updateRule(Rule& rule, std::optional<double> value, bool shouldTrigger,
                             bool shouldRecover, std::int64_t steadyMs, std::int64_t utcMs,
                             std::vector<AlarmEvent>& changed) {
    if (!value) {
        finishRule(rule, utcMs, "数据中断", changed);
        return;
    }

    switch (rule.state) {
    case State::Normal:
        if (shouldTrigger) {
            rule.state = State::WaitingToTrigger;
            rule.stateSinceMs = steadyMs;
        }
        return;
    case State::WaitingToTrigger:
        if (!shouldTrigger) {
            rule.state = State::Normal;
        } else if (delayElapsed(steadyMs, rule.stateSinceMs, rule.triggerDelayMs)) {
            rule.event = AlarmEvent{nextId_(), prefix_ + rule.pointSuffix, rule.id, utcMs,
                                    std::nullopt, *value, std::nullopt, {}};
            rule.state = State::Active;
            changed.push_back(*rule.event);
        }
        return;
    case State::Active:
    case State::WaitingToRecover:
        break;
    }

    if (!shouldRecover) {
        rule.state = State::Active;
    } else if (rule.state == State::Active) {
        rule.state = State::WaitingToRecover;
        rule.stateSinceMs = steadyMs;
    }

    const bool peakChanged = *value > rule.event->peak;
    if (peakChanged) {
        rule.event->peak = *value;
    }
    if (rule.state == State::WaitingToRecover && delayElapsed(steadyMs, rule.stateSinceMs, recoveryDelayMs)) {
        finishRule(rule, utcMs, "已恢复", changed);
    } else if (peakChanged) {
        changed.push_back(*rule.event);
    }
}

void AlarmEngine::finishRule(Rule& rule, std::int64_t utcMs, const char* reason,
                             std::vector<AlarmEvent>& changed) {
    if (rule.event) {
        rule.event->end_ms = utcMs;
        rule.event->reason = reason;
        changed.push_back(std::move(*rule.event));
        rule.event.reset();
    }
    rule.state = State::Normal;
    rule.stateSinceMs = 0;
}

}  // namespace industrial::alarms
