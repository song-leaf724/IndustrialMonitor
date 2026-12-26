#include "runner.h"
#include "workload.h"

#include <QFileInfo>
#include <QString>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <stdexcept>
#include <string_view>

namespace industrial::bench {
namespace {

using Clock = std::chrono::steady_clock;

double elapsedMs(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

template <typename T>
void check(const storage::Result<T>& result, std::string_view operation) {
    if (!result.ok) {
        throw std::runtime_error(std::string(operation) + ": " + result.error);
    }
}

std::uint64_t fileBytes(const QString& path, bool required = false) {
    const QFileInfo info(path);
    if (!required && !info.exists()) {
        return 0;
    }
    if (!info.isFile()) {
        throw std::runtime_error("Cannot measure storage file: " + path.toStdString());
    }
    return static_cast<std::uint64_t>(info.size());
}

void checkRows(const storage::Result<std::vector<storage::StoredSample>>& actual,
               std::span<const storage::StoredSample> expected, const storage::RangeQuery& range,
               std::string_view operation) {
    check(actual, operation);
    if (!sameRows(actual.value, expected)) {
        throw std::runtime_error(std::string(operation) + " mismatch in ["
            + std::to_string(range.start_ms) + ", " + std::to_string(range.end_ms)
            + ") for point '" + range.point_id + "', device '" + range.device_id
            + "', limit " + std::to_string(range.limit) + " (expected "
            + std::to_string(expected.size()) + " rows, got "
            + std::to_string(actual.value.size()) + ")");
    }
}

double verifiedQuery(storage::SampleStore& store, std::span<const storage::StoredSample> rows,
                     const storage::RangeQuery& range, std::string_view operation) {
    const auto start = Clock::now();
    const auto actual = store.queryRange(range);
    const auto duration = elapsedMs(start);
    checkRows(actual, reference(rows, range), range, operation);
    return duration;
}

std::size_t verifyAll(storage::SampleStore& store, std::span<const storage::StoredSample> rows) {
    constexpr std::size_t chunkRows = 4096;
    storage::RangeQuery range;
    std::size_t offset = 0;
    while (offset < rows.size()) {
        auto end = offset + std::min(chunkRows, rows.size() - offset);
        while (end < rows.size() && rows[end].sample.ts_ms == rows[end - 1].sample.ts_ms) {
            ++end;
        }
        if (end < rows.size()) {
            range.end_ms = rows[end].sample.ts_ms;
        } else {
            range.end_ms = storage::RangeQuery{}.end_ms;
        }
        const auto expected = rows.subspan(offset, end - offset);
        // Fetch at most one extra row, which is enough to detect unexpected data.
        range.limit = expected.size() + 1;
        checkRows(store.queryRange(range), expected, range, "Reopened row verification");
        range.start_ms = range.end_ms;
        offset = end;
    }
    return offset;
}

} // namespace

RunResult run(const std::string& path, std::span<const storage::StoredSample> rows,
              std::size_t batchSize, std::size_t repetitions, storage::Backend backend) {
    if (rows.empty() || batchSize == 0 || repetitions == 0) {
        throw std::runtime_error("Benchmark requires rows, a positive batch size and repetitions");
    }
    if (rows.back().sample.ts_ms == storage::RangeQuery{}.end_ms) {
        throw std::runtime_error("Benchmark timestamp exceeds the queryable range");
    }
    const storage::StorageConfig config{path, backend};
    const auto dbPath = QString::fromStdString(config.samplePath());
    if (QFileInfo::exists(dbPath)) {
        throw std::runtime_error("Benchmark requires a new database path: " + path);
    }

    RunResult result;
    result.commit_ms.reserve(1 + (rows.size() - 1) / batchSize);
    result.single_ms.reserve(repetitions);
    result.multi_ms.reserve(repetitions);
    auto writer = storage::makeStore(config);
    check(writer->open(config.samplePath()), "Open sample writer");
    const auto writeStart = Clock::now();
    for (std::size_t offset = 0; offset < rows.size();) {
        const auto batch = rows.subspan(offset, std::min(batchSize, rows.size() - offset));
        const auto start = Clock::now();
        const auto committed = writer->appendBatch(batch);
        result.commit_ms.push_back(elapsedMs(start));
        check(committed, "Append sample batch");
        if (committed.value != batch.size()) {
            throw std::runtime_error("Incorrect committed count for batch at row "
                + std::to_string(offset) + " (expected " + std::to_string(batch.size())
                + ", got " + std::to_string(committed.value) + ")");
        }
        offset += batch.size();
    }
    const auto flushed = writer->flush();
    result.write_ms = elapsedMs(writeStart);
    check(flushed, "Flush sample writer");
    if (!flushed.value) {
        throw std::runtime_error("Sample writer did not flush");
    }
    result.db_bytes = fileBytes(dbPath, true);
    if (backend == storage::Backend::Sqlite) {
        result.wal_bytes = fileBytes(dbPath + QStringLiteral("-wal"));
        result.aux_bytes = fileBytes(dbPath + QStringLiteral("-shm"))
            + fileBytes(dbPath + QStringLiteral("-journal"));
    } else {
        result.aux_bytes = fileBytes(dbPath + QStringLiteral(".lock"));
    }
    writer->close();
    writer.reset();

    const auto& first = rows.front().sample;
    const storage::RangeQuery firstRead{
        .point_id = first.point_id,
        .start_ms = first.ts_ms,
        .end_ms = first.ts_ms + 1,
        .limit = 1,
    };
    auto reader = storage::makeStore(config);
    const auto reopenStart = Clock::now();
    check(reader->open(config.samplePath(), true), "Reopen sample reader");
    const auto reopened = reader->queryRange(firstRead);
    result.reopen_ms = elapsedMs(reopenStart);
    checkRows(reopened, reference(rows, firstRead), firstRead, "First read after reopen");

    const auto single = queries(rows.size(), true, repetitions);
    const auto multi = queries(rows.size(), false, repetitions);
    for (const auto& range : edgeCases(rows.size())) {
        verifiedQuery(*reader, rows, range, "Edge case query");
    }
    for (std::size_t i = 0; i < std::min<std::size_t>(3, repetitions); ++i) {
        verifiedQuery(*reader, rows, single[i], "Single-point warmup");
        verifiedQuery(*reader, rows, multi[i], "Multi-point warmup");
    }
    // Both queries cover the same time window. Alternate which reads its pages first.
    for (std::size_t i = 0; i < repetitions; ++i) {
        for (bool one : {i % 2 == 0, i % 2 != 0}) {
            auto& timings = one ? result.single_ms : result.multi_ms;
            timings.push_back(verifiedQuery(*reader, rows, one ? single[i] : multi[i],
                                            one ? "Single-point query" : "Multi-point query"));
        }
    }
    result.verified = verifyAll(*reader, rows);
    reader->close();
    return result;
}

double percentile(std::vector<double> values, double p) {
    if (values.empty() || !(p > 0 && p <= 1)) {
        throw std::runtime_error("Nearest rank requires values and a percentile in (0, 1]");
    }
    std::sort(values.begin(), values.end());
    const auto rank = static_cast<std::size_t>(std::ceil(p * static_cast<double>(values.size())));
    return values[rank - 1];
}

} // namespace industrial::bench
