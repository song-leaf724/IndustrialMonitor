#pragma once

#include "industrial/storage/sample_store.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace industrial::bench {

struct RunResult {
    std::vector<double> commit_ms;
    std::vector<double> single_ms;
    std::vector<double> multi_ms;
    double write_ms = 0;
    double reopen_ms = 0;
    std::uint64_t db_bytes = 0;
    std::uint64_t wal_bytes = 0;
    std::uint64_t aux_bytes = 0;
    std::size_t verified = 0;
};

RunResult run(const std::string& path, std::span<const storage::StoredSample> rows,
              std::size_t batchSize, std::size_t repetitions);
double percentile(std::vector<double> values, double p);

} // namespace industrial::bench
