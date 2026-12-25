#pragma once

#include "industrial/alarms/alarm_event.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace industrial::alarms {

struct GpuSample {
    std::optional<double> temp;
    std::optional<double> used;
    std::optional<double> total;
    std::optional<double> util;
};

class AlarmEngine {
public:
    AlarmEngine(std::string prefix, std::function<std::int64_t()> nextId);

    std::vector<AlarmEvent> update(const GpuSample& sample, std::int64_t steadyMs,
                                   std::int64_t utcMs);
    std::vector<AlarmEvent> disconnect(std::int64_t utcMs);

private:
    enum class State { Normal, WaitingToTrigger, Active, WaitingToRecover };

    struct Rule {
        const char* id;
        const char* pointSuffix;
        std::int64_t triggerDelayMs;
        State state = State::Normal;
        std::int64_t stateSinceMs = 0;
        std::optional<AlarmEvent> event = std::nullopt;
    };

    void updateRule(Rule& rule, std::optional<double> value, bool shouldTrigger, bool shouldRecover,
                    std::int64_t steadyMs, std::int64_t utcMs, std::vector<AlarmEvent>& changed);
    static void finishRule(Rule& rule, std::int64_t utcMs, const char* reason,
                           std::vector<AlarmEvent>& changed);

    std::string prefix_;
    std::function<std::int64_t()> nextId_;
    Rule overheat_{"overheat", ".temp", 3'000};
    Rule vram_{"vram", ".vram_used_gb", 3'000};
    Rule idle_{"idle", ".util", 10'000};
};

}  // namespace industrial::alarms
