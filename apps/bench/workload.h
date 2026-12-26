#pragma once

#include "industrial/storage/sample_store.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace industrial::bench {

using storage::RangeQuery;
using storage::StoredSample;

inline constexpr std::uint32_t seed = 724;

std::vector<StoredSample> generate(std::size_t count);
std::vector<RangeQuery> queries(std::size_t count, bool single, std::size_t repetitions);
std::vector<RangeQuery> edgeCases(std::size_t count);

// Rows must be in ascending timestamp, run ID and unsigned sequence order.
std::vector<StoredSample> reference(std::span<const StoredSample> sortedRows, const RangeQuery& range);
bool sameRows(std::span<const StoredSample> a, std::span<const StoredSample> b);

} // namespace industrial::bench
