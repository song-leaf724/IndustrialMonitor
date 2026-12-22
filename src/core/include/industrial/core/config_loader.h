#pragma once

#include "industrial/core/types.h"

#include <string>
#include <string_view>

namespace industrial::core {

Result<SystemConfig> loadConfigFromJson(std::string_view json_utf8);
Result<SystemConfig> loadConfigFromFile(const std::string& file_path);

} // namespace industrial::core
