#include "telemetry.h"

#include <cerrno>
#include <charconv>
#include <cmath>
#include <csignal>
#include <fcntl.h>
#include <fstream>
#include <iomanip>
#include <locale>
#include <spawn.h>
#include <sstream>
#include <string_view>
#include <sys/wait.h>

extern char** environ;

namespace {
constexpr auto gpuTimeout = std::chrono::seconds(2);
constexpr std::size_t maxGpuOutput = 256 * 1024;
constexpr double kibPerGib = 1024.0 * 1024.0;
constexpr std::array<std::string_view, 5> gpuFields{
    "temp", "util", "vram_used_gb", "vram_total_gb", "power_w"
};
constexpr std::size_t temperature = 0;
constexpr std::size_t utilization = 1;
constexpr std::size_t usedVram = 2;
constexpr std::size_t totalVram = 3;

std::string_view trim(std::string_view value)
{
    const auto first = value.find_first_not_of(" \t\r");
    if (first == std::string_view::npos) {
        return {};
    }
    return value.substr(first, value.find_last_not_of(" \t\r") - first + 1);
}

template<typename T>
std::optional<T> parseNumber(std::string_view value)
{
    value = trim(value);
    if (value.empty()) {
        return std::nullopt;
    }
    T number{};
    const auto end = value.data() + value.size();
    const auto result = std::from_chars(value.data(), end, number);
    if (result.ec != std::errc{} || result.ptr != end || !std::isfinite(number)) {
        return std::nullopt;
    }
    return number;
}

Gpus readGpuRows(const std::string& csv)
{
    Gpus gpus;
    std::istringstream input(csv);
    std::string row;
    while (std::getline(input, row)) {
        std::istringstream columns(row);
        std::string column;
        std::getline(columns, column, ',');
        const auto index = parseNumber<unsigned>(column);
        if (!index || *index >= 65536) {
            continue;
        }
        GpuMetrics values;
        for (auto& value : values) {
            if (std::getline(columns, column, ',')) {
                value = parseNumber<double>(column);
            }
        }
        for (const auto field : {usedVram, totalVram}) {
            if (values[field]) {
                *values[field] /= 1024.0;
            }
        }
        gpus[*index] = values;
    }
    return gpus;
}

int spawnNvidiaSmi(pid_t& child, int reader, int writer)
{
    posix_spawn_file_actions_t actions;
    int error = posix_spawn_file_actions_init(&actions);
    if (error != 0) {
        return error;
    }
    posix_spawnattr_t attributes;
    error = posix_spawnattr_init(&attributes);
    if (error != 0) {
        posix_spawn_file_actions_destroy(&actions);
        return error;
    }

    char program[] = "nvidia-smi";
    char query[] = "--query-gpu=index,temperature.gpu,utilization.gpu,memory.used,memory.total,power.draw";
    char format[] = "--format=csv,noheader,nounits";
    char* const args[] = {program, query, format, nullptr};

    error = posix_spawn_file_actions_addclose(&actions, reader);
    if (error == 0) {
        error = posix_spawn_file_actions_adddup2(&actions, writer, STDOUT_FILENO);
    }
    if (error == 0 && writer != STDOUT_FILENO) {
        error = posix_spawn_file_actions_addclose(&actions, writer);
    }
    if (error == 0) {
        error = posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    }
    if (error == 0) {
        error = posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    }
    if (error == 0) {
        error = posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETPGROUP);
    }
    if (error == 0) {
        error = posix_spawnattr_setpgroup(&attributes, 0);
    }
    if (error == 0) {
        error = posix_spawnp(&child, program, &actions, &attributes, args, environ);
        if (error == ENOENT && access("/usr/lib/wsl/lib/nvidia-smi", X_OK) == 0) {
            error = posix_spawn(&child, "/usr/lib/wsl/lib/nvidia-smi", &actions, &attributes, args, environ);
        }
    }

    posix_spawnattr_destroy(&attributes);
    posix_spawn_file_actions_destroy(&actions);
    return error;
}

void addGpu(Metrics& metrics, unsigned index, GpuMetrics values, const std::map<unsigned, GpuFault>& faults)
{
    if (const auto it = faults.find(index); it != faults.end()) {
        switch (it->second) {
        case GpuFault::Overheat:
            values[temperature] = 95.0;
            break;
        case GpuFault::Idle:
            values[utilization] = 0.0;
            if (values[totalVram]) {
                values[usedVram] = 0.85 * *values[totalVram];
            }
            break;
        case GpuFault::HighVram:
            if (values[totalVram]) {
                values[usedVram] = 0.99 * *values[totalVram];
            }
            break;
        }
    }
    const auto prefix = "gpu" + std::to_string(index) + '.';
    for (std::size_t field = 0; field < values.size(); ++field) {
        if (values[field] && std::isfinite(*values[field])) {
            metrics.emplace(prefix + std::string(gpuFields[field]), *values[field]);
        }
    }
}
}

Metrics HostSampler::sample()
{
    Metrics metrics;
    std::ifstream stat("/proc/stat");
    std::string label;
    CpuTimes current{};
    if (stat >> label && label == "cpu") {
        for (auto& ticks : current) {
            stat >> ticks;
        }
        if (stat) {
            if (previousCpuTimes_) {
                long double total = 0;
                long double idle = 0;
                for (std::size_t field = 0; field < current.size(); ++field) {
                    if (current[field] < (*previousCpuTimes_)[field]) {
                        total = 0;
                        break;
                    }
                    const auto elapsed = current[field] - (*previousCpuTimes_)[field];
                    total += elapsed;
                    if (field == 3 || field == 4) { // idle and iowait
                        idle += elapsed;
                    }
                }
                if (total > 0) {
                    metrics.emplace("host.cpu_util", 100.0L * (total - idle) / total);
                }
            }
            previousCpuTimes_ = current;
        }
    }

    std::ifstream meminfo("/proc/meminfo");
    std::optional<std::uint64_t> totalMemory;
    std::optional<std::uint64_t> availableMemory;
    std::string line;
    while ((!totalMemory || !availableMemory) && std::getline(meminfo, line)) {
        if (line.starts_with("MemTotal:") || line.starts_with("MemAvailable:")) {
            std::istringstream field(line);
            std::uint64_t kib = 0;
            if (field >> label >> kib) {
                (label == "MemTotal:" ? totalMemory : availableMemory) = kib;
            }
        }
    }
    if (totalMemory && availableMemory && *availableMemory <= *totalMemory) {
        metrics.emplace("host.mem_used_gb", (*totalMemory - *availableMemory) / kibPerGib);
    }

    std::ifstream loadavg("/proc/loadavg");
    loadavg.imbue(std::locale::classic());
    double load = 0;
    if (loadavg >> load && std::isfinite(load)) {
        metrics.emplace("host.load_1m", load);
    }
    return metrics;
}

GpuQuery::~GpuQuery()
{
    if (running()) {
        kill(-group_, SIGKILL);
        while (waitpid(group_, nullptr, 0) < 0 && errno == EINTR) {
        }
    }
}

void GpuQuery::start(Clock::time_point now)
{
    int pipes[2];
    if (pipe2(pipes, O_CLOEXEC) != 0) {
        return;
    }
    Fd reader(pipes[0]);
    Fd writer(pipes[1]);
    if (fcntl(reader.get(), F_SETFL, O_NONBLOCK) != 0) {
        return;
    }
    pid_t child = -1;
    if (spawnNvidiaSmi(child, reader.get(), writer.get()) != 0) {
        return;
    }
    output_ = std::move(reader);
    group_ = child;
    failed_ = false;
    deadline_ = now + gpuTimeout;
    csv_.clear();
}

std::optional<Gpus> GpuQuery::update(Clock::time_point now)
{
    if (!running()) {
        return std::nullopt;
    }
    if (output_) {
        char buffer[8192];
        const auto count = read(output_.get(), buffer, sizeof(buffer));
        if (count > 0) {
            if (csv_.size() + count <= maxGpuOutput) {
                csv_.append(buffer, count);
            } else {
                failed_ = true;
            }
        } else if (count == 0) {
            output_.reset();
        } else if (errno != EINTR && errno != EAGAIN) {
            failed_ = true;
        }
    }

    if (failed_ || now >= deadline_) {
        failed_ = true;
        kill(-group_, SIGKILL);
        output_.reset();
    }
    // Keep the child PID reserved while descendants may still have the pipe open.
    if (output_) {
        return std::nullopt;
    }
    int status = 0;
    const auto child = waitpid(group_, &status, WNOHANG);
    if (child == 0 || (child < 0 && errno == EINTR)) {
        return std::nullopt;
    }
    group_ = -1;
    if (failed_ || child < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        return Gpus{};
    }
    return readGpuRows(csv_);
}

std::string encodeSnapshot(Metrics host, const Gpus& real, unsigned simulatedStart,
                           unsigned simulatedCount, std::uint64_t tick,
                           const std::map<unsigned, GpuFault>& faults)
{
    for (const auto& [index, values] : real) {
        addGpu(host, index, values, faults);
    }
    for (unsigned offset = 0; offset < simulatedCount; ++offset) {
        const auto phase = static_cast<double>((tick + offset * 3) % 18);
        const GpuMetrics values{55.0 + phase, 50.0 + phase * 2, 22.0 + phase / 2, 40.0, 115.0 + phase * 4};
        addGpu(host, simulatedStart + offset, values, faults);
    }

    std::ostringstream json;
    json.imbue(std::locale::classic());
    json << std::setprecision(10) << '{';
    bool first = true;
    for (const auto& [key, value] : host) {
        if (!first) {
            json << ',';
        }
        first = false;
        json << '"' << key << "\":" << value;
    }
    json << "}\n";
    return json.str();
}
