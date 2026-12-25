#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace industrial::core {

enum class RegisterDataType {
    Int16,
    UInt16,
};

enum class SampleQuality {
    Good,
    Bad,
    Stale,
};

inline const char* toCString(RegisterDataType type) {
    switch (type) {
    case RegisterDataType::Int16:
        return "int16";
    case RegisterDataType::UInt16:
        return "uint16";
    }
    return "unknown";
}

inline const char* toCString(SampleQuality quality) {
    switch (quality) {
    case SampleQuality::Good:
        return "Good";
    case SampleQuality::Bad:
        return "Bad";
    case SampleQuality::Stale:
        return "Stale";
    }
    return "Unknown";
}

struct DeviceConfig {
    std::string device_id;
    std::string name;
    std::string host;
    std::uint16_t port = 0;
    std::uint8_t unit_id = 1;
    std::int32_t poll_ms = 200;
    std::string protocol = "modbus";
};

struct PointConfig {
    std::string point_id;
    std::string device_id;
    std::string code;
    std::string name;
    std::uint16_t offset = 0;
    RegisterDataType type = RegisterDataType::UInt16;
    double scale = 1.0;
    std::string unit;
};

struct SystemConfig {
    std::vector<DeviceConfig> devices;
    std::vector<PointConfig> points;
};

struct Sample {
    std::string point_id;
    std::int64_t ts_ms = 0;
    std::uint64_t seq = 0;
    double value = 0.0;
    SampleQuality quality = SampleQuality::Good;
};

template <typename T>
struct Result {
    bool ok = false;
    T value{};
    std::string error;

    static Result success(T v) {
        return Result{.ok = true, .value = std::move(v), .error = {}};
    }

    static Result failure(std::string msg) {
        return Result{.ok = false, .value = T{}, .error = std::move(msg)};
    }
};

} // namespace industrial::core
