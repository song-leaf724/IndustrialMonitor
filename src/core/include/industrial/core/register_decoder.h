#pragma once

#include "industrial/core/types.h"

#include <cstdint>
#include <span>
#include <vector>

namespace industrial::core {

Result<double> decodeRegister(std::uint16_t raw, RegisterDataType type, double scale);

Result<std::vector<Sample>> decodeDeviceRegisters(
    const std::vector<PointConfig>& device_points,
    std::span<const std::uint16_t> raw_registers,
    std::int64_t ts_ms,
    std::uint64_t& seq_counter);

} // namespace industrial::core
