#pragma once

#include "industrial/core/types.h"

#include <limits>
#include <memory>
#include <span>

namespace industrial::storage {

using core::Result;

struct StoredSample {
    std::string run_id;
    std::string device_id;
    core::Sample sample;
    std::string label;
    std::string unit;
};

struct RangeQuery {
    std::string point_id; // empty selects all points
    std::int64_t start_ms = std::numeric_limits<std::int64_t>::min();
    std::int64_t end_ms = std::numeric_limits<std::int64_t>::max();
    std::size_t limit = 0; // keep newest N if set, return in ascending order
};

class SampleStore {
public:
    virtual ~SampleStore() = default;
    virtual Result<bool> open(const std::string& path, bool readOnly = false) = 0;
    // Atomic transaction. Return the number of newly committed samples.
    virtual Result<std::size_t> appendBatch(std::span<const StoredSample> samples) = 0;
    virtual Result<bool> flush() = 0;
    virtual Result<std::vector<StoredSample>> queryRange(const RangeQuery& query) = 0;
    virtual void close() = 0;
};

std::unique_ptr<SampleStore> makeSqliteStore();

} // namespace industrial::storage
