#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace industrial::alarms {

struct AlarmEvent {
    std::int64_t event_id = 0;
    std::string point_id, rule_id;
    std::int64_t start_ms = 0;
    std::optional<std::int64_t> end_ms;
    double peak = 0.0;
    std::optional<std::int64_t> ack_ms;
    std::string reason;
};

} // namespace industrial::alarms
