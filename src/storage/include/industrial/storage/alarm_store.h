#pragma once

#include "industrial/alarms/alarm_event.h"
#include "industrial/core/types.h"

#include <condition_variable>
#include <cstddef>
#include <future>
#include <map>
#include <mutex>
#include <thread>

namespace industrial::storage {

class AlarmStore {
public:
    ~AlarmStore();

    // SampleStore must have initialized the schema before start().
    core::Result<bool> start(const std::string& path);
    // Use sample-compatible metadata so the alarm can introduce a point before the first sample.
    bool enqueue(alarms::AlarmEvent event, std::string deviceId, std::string label, std::string unit);
    void stop();
    std::string error() const;

private:
    struct Pending {
        alarms::AlarmEvent event;
        std::string device_id;
        std::string label;
        std::string unit;
    };

    void run(const std::string& path, std::promise<core::Result<bool>> started);
    void fail(std::string error);
    static bool merge(Pending& older, Pending&& newer);

    std::mutex lifecycle_mutex_;
    mutable std::mutex mutex_;
    std::condition_variable ready_;
    std::map<std::int64_t, Pending> queue_;
    std::thread worker_;
    std::size_t inflight_ = 0;
    bool running_ = false;
    bool stopping_ = false;
    std::string error_;
};

// Newest start time first, with descending event ID for ties. Zero means all rows.
core::Result<std::vector<alarms::AlarmEvent>> loadAlarms(const std::string& path, std::size_t limit);

} // namespace industrial::storage
