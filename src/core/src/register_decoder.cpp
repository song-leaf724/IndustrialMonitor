#include "industrial/core/register_decoder.h"

#include <cmath>

namespace industrial::core {

Result<double> decodeRegister(std::uint16_t raw, RegisterDataType type, double scale) {
    if (!std::isfinite(scale) || scale <= 0.0) {
        return Result<double>::failure("Invalid scale: must be finite and > 0");
    }

    double engineering_value = 0.0;
    switch (type) {
    case RegisterDataType::Int16: {
        const auto signed_val = static_cast<std::int16_t>(raw);
        engineering_value = static_cast<double>(signed_val) * scale;
        break;
    }
    case RegisterDataType::UInt16:
        engineering_value = static_cast<double>(raw) * scale;
        break;
    }

    if (!std::isfinite(engineering_value)) {
        return Result<double>::failure("Decoded register value is not finite");
    }
    return Result<double>::success(engineering_value);
}

Result<std::vector<Sample>> decodeDeviceRegisters(
    const std::vector<PointConfig>& device_points,
    std::span<const std::uint16_t> raw_registers,
    std::int64_t ts_ms,
    std::uint64_t& seq_counter) {
    // Validate all points before mutating seq_counter.
    for (const auto& pt : device_points) {
        if (pt.offset >= raw_registers.size()) {
            return Result<std::vector<Sample>>::failure(
                "Short register response for point '" + pt.point_id +
                "': need offset " + std::to_string(pt.offset) +
                ", got " + std::to_string(raw_registers.size()) + " registers");
        }
        if (!std::isfinite(pt.scale) || pt.scale <= 0.0) {
            return Result<std::vector<Sample>>::failure(
                "Invalid scale for point '" + pt.point_id + "'");
        }
    }

    std::vector<Sample> samples;
    samples.reserve(device_points.size());

    for (const auto& pt : device_points) {
        const auto decoded = decodeRegister(raw_registers[pt.offset], pt.type, pt.scale);
        if (!decoded.ok) {
            return Result<std::vector<Sample>>::failure(
                "Failed to decode point '" + pt.point_id + "': " + decoded.error);
        }
        samples.push_back(Sample{
            .point_id = pt.point_id,
            .ts_ms = ts_ms,
            .seq = ++seq_counter,
            .value = decoded.value,
            .quality = SampleQuality::Good,
        });
    }

    return Result<std::vector<Sample>>::success(std::move(samples));
}

} // namespace industrial::core
