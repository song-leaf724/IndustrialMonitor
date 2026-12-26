#include "workload.h"

#include <algorithm>
#include <iterator>
#include <random>

namespace industrial::bench {
namespace {

constexpr std::size_t pointsPerFrame = 16;
constexpr std::int64_t epochMs = 1700000000000;
constexpr std::int64_t frameMs = 1000;
constexpr std::int64_t windowMs = 60 * frameMs;

std::string pointId(std::size_t point) {
    return "point-" + std::to_string(point);
}

std::int64_t timestamp(std::size_t frame) {
    if (frame != 0 && frame % 100 == 0) {
        --frame;
    }
    return epochMs + static_cast<std::int64_t>(frame) * frameMs;
}

} // namespace

std::vector<StoredSample> generate(std::size_t count) {
    std::mt19937 random(seed);
    std::vector<StoredSample> rows;
    rows.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        const auto point = i % pointsPerFrame;
        const auto raw = random();
        const auto qualityRoll = raw % 100;
        auto quality = core::SampleQuality::Good;
        if (qualityRoll == 0) {
            quality = core::SampleQuality::Bad;
        } else if (qualityRoll < 4) {
            quality = core::SampleQuality::Stale;
        }
        rows.push_back({
            .run_id = "bench",
            .device_id = point < 8 ? "device-0" : "device-1",
            .sample = {
                .point_id = pointId(point),
                .ts_ms = timestamp(i / pointsPerFrame),
                .seq = static_cast<std::uint64_t>(i),
                .value = (static_cast<int>(raw % 65536) - 32768) / 128.0,
                .quality = quality,
            },
            .label = "Point " + std::to_string(point),
            .unit = "bar",
        });
    }
    return rows;
}

std::vector<RangeQuery> queries(std::size_t count, bool single, std::size_t repetitions) {
    const auto completeFrames = count / pointsPerFrame;
    const auto last = timestamp(completeFrames == 0 ? 0 : completeFrames - 1);
    const auto latestStart = std::max(epochMs, last - windowMs + frameMs);
    const auto startChoices = static_cast<std::uint64_t>((latestStart - epochMs) / frameMs + 1);
    const auto pointChoices = count == 0 ? pointsPerFrame : std::min(count, pointsPerFrame);

    std::mt19937 random(seed);
    std::vector<RangeQuery> ranges;
    ranges.reserve(repetitions);
    for (std::size_t i = 0; i < repetitions; ++i) {
        const auto high = static_cast<std::uint64_t>(random()) << 32;
        const auto offset = static_cast<std::int64_t>((high | random()) % startChoices);
        const auto point = random() % pointChoices;
        const auto start = epochMs + offset * frameMs;
        ranges.push_back({
            .point_id = single ? pointId(point) : std::string{},
            .start_ms = start,
            .end_ms = start + windowMs,
        });
    }
    return ranges;
}

std::vector<RangeQuery> edgeCases(std::size_t count) {
    const auto last = timestamp(count == 0 ? 0 : (count - 1) / pointsPerFrame);
    const auto tied = timestamp(count > 100 * pointsPerFrame ? 100 : 0);
    return {
        {.start_ms = last + 1, .end_ms = last + frameMs},
        {.start_ms = epochMs, .end_ms = epochMs},
        {.start_ms = epochMs, .end_ms = epochMs + frameMs},
        {.start_ms = last, .end_ms = last + 1},
        {.point_id = pointId(0), .start_ms = tied, .end_ms = tied + 1},
        {.start_ms = tied, .end_ms = tied + 1, .limit = 3},
        {.start_ms = epochMs, .end_ms = epochMs + frameMs, .device_id = "device-0"},
    };
}

std::vector<StoredSample> reference(std::span<const StoredSample> sortedRows, const RangeQuery& range) {
    if (range.start_ms >= range.end_ms) {
        return {};
    }

    const auto before = [](const StoredSample& row, std::int64_t boundary) {
        return row.sample.ts_ms < boundary;
    };
    const auto first = std::lower_bound(sortedRows.begin(), sortedRows.end(), range.start_ms, before);
    const auto last = std::lower_bound(first, sortedRows.end(), range.end_ms, before);
    const auto matches = [&range](const StoredSample& row) {
        return (range.point_id.empty() || row.sample.point_id == range.point_id)
            && (range.device_id.empty() || row.device_id == range.device_id);
    };

    if (range.limit == 0 && range.point_id.empty() && range.device_id.empty()) {
        return {first, last};
    }
    std::vector<StoredSample> result;
    if (range.limit == 0) {
        std::copy_if(first, last, std::back_inserter(result), matches);
    } else {
        for (auto row = last; row != first && result.size() < range.limit;) {
            --row;
            if (matches(*row)) {
                result.push_back(*row);
            }
        }
        std::reverse(result.begin(), result.end());
    }
    return result;
}

bool sameRows(std::span<const StoredSample> a, std::span<const StoredSample> b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const auto& left, const auto& right) {
        return left.run_id == right.run_id && left.device_id == right.device_id
            && left.sample.point_id == right.sample.point_id && left.sample.ts_ms == right.sample.ts_ms
            && left.sample.seq == right.sample.seq && left.sample.value == right.sample.value
            && left.sample.quality == right.sample.quality && left.label == right.label && left.unit == right.unit;
    });
}

} // namespace industrial::bench
