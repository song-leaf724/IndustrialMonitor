#pragma once

#include "fd.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <sys/types.h>

using Clock = std::chrono::steady_clock;
using Metrics = std::map<std::string, double>;

using GpuMetrics = std::array<std::optional<double>, 5>;
using Gpus = std::map<unsigned, GpuMetrics>;

class HostSampler {
public:
    Metrics sample();

private:
    using CpuTimes = std::array<std::uint64_t, 8>;
    std::optional<CpuTimes> previousCpuTimes_;
};

class GpuQuery {
public:
    ~GpuQuery();

    void start(Clock::time_point now);
    bool running() const { return group_ > 0; }
    int fd() const { return output_.get(); }
    std::optional<Gpus> update(Clock::time_point now);

private:
    Fd output_;
    pid_t group_ = -1;
    bool failed_ = false;
    std::string csv_;
    Clock::time_point deadline_{};
};

enum class GpuFault { Overheat, HighVram, Idle };

std::string encodeSnapshot(Metrics host, const Gpus& real, unsigned simulatedStart,
                           unsigned simulatedCount, std::uint64_t tick,
                           const std::map<unsigned, GpuFault>& faults);
