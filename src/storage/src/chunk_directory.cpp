#include "chunk_directory.h"

#include <QFile>

#include <algorithm>
#include <tuple>

namespace industrial::storage::chunk {

Result<bool> Directory::addBatch(View batch, std::int64_t fileOffset) {
    auto parsed = describeBatch(batch);
    if (!parsed.ok) return Result<bool>::failure(parsed.error);
    const auto runs = std::make_shared<const RunDictionary>(std::move(parsed.value.runs));
    for (const auto& b : parsed.value.blocks) {
        auto& point = points_[std::string(b.pointId)];
        if (point.blocks.empty()) point.deviceId = b.deviceId;
        else if (point.blocks.back().info.maxTs > b.info.minTs) point.ordered = false;
        point.blocks.push_back({b.info, fileOffset + static_cast<std::int64_t>(b.offset), runs});
    }
    return Result<bool>::success(true);
}

template <class Visitor>
Result<bool> Directory::visit(const RangeQuery& range, Visitor&& visitor) const {
    const auto visitPoint = [&](const Point& point) {
        if (!range.device_id.empty() && point.deviceId != range.device_id)
            return Result<bool>::success(true);
        auto it = point.blocks.begin();
        const auto end = point.blocks.end();
        // Strict lower_bound keeps every block ending at start_ms, even across ties.
        // The half-open range excludes end_ms, so a block starting there ends the scan.
        if (point.ordered) {
            it = std::lower_bound(it, end, range.start_ms, [](const Block& b, auto start) {
                return b.info.maxTs < start;
            });
        }
        for (; it != end; ++it) {
            if (point.ordered && it->info.minTs >= range.end_ms) break;
            if (it->info.maxTs < range.start_ms || it->info.minTs >= range.end_ms) continue;
            auto result = visitor(*it);
            if (!result.ok) return result;
        }
        return Result<bool>::success(true);
    };
    if (!range.point_id.empty()) {
        const auto point = points_.find(range.point_id);
        if (point != points_.end()) return visitPoint(point->second);
    } else {
        for (const auto& [id, point] : points_) {
            const auto result = visitPoint(point);
            if (!result.ok) return result;
        }
    }
    return Result<bool>::success(true);
}

std::vector<std::int64_t> Directory::boundaries(const RangeQuery& range) const {
    std::vector<std::int64_t> times;
    visit(range, [&](const Block& block) {
        if (block.info.minTs > range.start_ms) times.push_back(block.info.minTs);
        return Result<bool>::success(true);
    });
    std::sort(times.begin(), times.end());
    times.erase(std::unique(times.begin(), times.end()), times.end());
    return times;
}

Result<std::vector<StoredSample>> Directory::query(QFile& file, const RangeQuery& range) const {
    using Rows = Result<std::vector<StoredSample>>;
    if (range.start_ms >= range.end_ms) return Rows::success({});
    const auto less = [](const StoredSample& a, const StoredSample& b) {
        return std::tie(a.sample.ts_ms, a.run_id, a.sample.seq)
             < std::tie(b.sample.ts_ms, b.run_id, b.sample.seq);
    };
    const auto newer = [&](const auto& a, const auto& b) { return less(b, a); };
    std::vector<StoredSample> rows;
    Bytes buffer;
    const auto result = visit(range, [&](const Block& b) {
        buffer.resize(b.info.length);
        if (!file.seek(b.offset) ||
            file.read(reinterpret_cast<char*>(buffer.data()), b.info.length) != static_cast<qint64>(b.info.length))
            return Result<bool>::failure("Cannot read chunk block at " + std::to_string(b.offset));
        auto decoded = decodeBlock(buffer, *b.runs, b.info);
        if (!decoded.ok) return Result<bool>::failure(decoded.error);
        for (auto& row : decoded.value) {
            if (row.sample.ts_ms < range.start_ms || row.sample.ts_ms >= range.end_ms) continue;
            if (range.limit && rows.size() == range.limit) {
                if (!less(rows.front(), row)) continue;
                std::pop_heap(rows.begin(), rows.end(), newer);
                rows.pop_back();
            }
            rows.push_back(std::move(row));
            if (range.limit) std::push_heap(rows.begin(), rows.end(), newer);
        }
        return Result<bool>::success(true);
    });
    if (!result.ok) return Rows::failure(result.error);
    std::sort(rows.begin(), rows.end(), less);
    return Rows::success(std::move(rows));
}

} // namespace industrial::storage::chunk
