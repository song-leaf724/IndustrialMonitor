#include "chunk_codec.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace industrial::storage::chunk {
namespace {

constexpr std::size_t blockHeaderSize = 36;
constexpr std::size_t checksumSize = 4;
constexpr std::size_t trailerSize = 8;
constexpr std::size_t recordSize = 29;
static_assert(std::numeric_limits<double>::is_iec559 && sizeof(double) == 8);

using Metadata = std::array<std::string_view, 4>;

Metadata metadata(const StoredSample& row) {
    return {row.sample.point_id, row.device_id, row.label, row.unit};
}

std::size_t metadataBytes(const Metadata& fields) {
    return fields[0].size() + fields[1].size() + fields[2].size() + fields[3].size();
}

bool validString(std::string_view value) {
    return value.size() <= maxStringBytes;
}

template <class UInt>
void put(Bytes& out, UInt value) {
    for (std::size_t i = 0; i < sizeof(UInt); ++i) {
        out.push_back(static_cast<std::uint8_t>(value >> (i * 8)));
    }
}

void putText(Bytes& out, std::string_view value) {
    for (char byte : value) {
        out.push_back(static_cast<std::uint8_t>(byte));
    }
}

class Reader {
public:
    explicit Reader(View bytes) : bytes_(bytes) {}

    // The caller checks that the complete structure fits before reading its fields.
    template <class UInt>
    UInt number() {
        std::uint64_t value = 0;
        for (std::size_t i = 0; i < sizeof(UInt); ++i) {
            value |= std::uint64_t{bytes_[offset_++]} << (i * 8);
        }
        return static_cast<UInt>(value);
    }

    std::string_view text(std::size_t size) {
        const auto* start = reinterpret_cast<const char*>(bytes_.data() + offset_);
        offset_ += size;
        return {start, size};
    }

    View remaining() const { return bytes_.subspan(offset_); }
    void skip(std::size_t size) { offset_ += size; }

private:
    View bytes_;
    std::size_t offset_ = 0;
};

struct PointRows {
    Metadata fields;
    std::vector<const StoredSample*> rows;
};

struct BatchView {
    std::uint32_t rowCount;
    std::uint32_t blockCount;
    std::vector<std::string_view> runs;
    View blocks;
};

Result<BatchView> readBatch(View batch) {
    const auto size = batchBytes(batch);
    if (!size.ok) {
        return Result<BatchView>::failure(size.error);
    }
    if (batch.size() != size.value) {
        return Result<BatchView>::failure("Incorrect chunk batch length");
    }

    Reader header(batch.first(batchHeaderSize));
    header.skip(8);
    const auto rowCount = header.number<std::uint32_t>();
    const auto blockCount = header.number<std::uint32_t>();
    const auto runCount = header.number<std::uint32_t>();
    Reader body(batch.subspan(batchHeaderSize, batch.size() - batchHeaderSize - trailerSize));
    std::vector<std::string_view> runs;
    runs.reserve(runCount);
    for (std::uint32_t i = 0; i < runCount; ++i) {
        if (body.remaining().size() < sizeof(std::uint16_t)) {
            return Result<BatchView>::failure("Incomplete chunk run dictionary");
        }
        const auto length = body.number<std::uint16_t>();
        if (length == 0 || length > maxStringBytes || length > body.remaining().size()) {
            return Result<BatchView>::failure("Invalid chunk run identifier length");
        }
        runs.push_back(body.text(length));
    }
    return Result<BatchView>::success({rowCount, blockCount, std::move(runs), body.remaining()});
}

struct BlockView {
    BlockInfo info;
    Metadata fields;
    std::uint32_t count;
    std::size_t stringBytes;
    View records;
};

Result<BlockView> readBlock(View bytes) {
    if (bytes.size() < blockHeaderSize + checksumSize) {
        return Result<BlockView>::failure("Incomplete chunk block");
    }
    Reader block(bytes);
    const auto magic = block.text(4);
    const auto count = block.number<std::uint32_t>();
    const auto payloadSize = block.number<std::uint32_t>();
    const auto minTs = std::bit_cast<std::int64_t>(block.number<std::uint64_t>());
    const auto maxTs = std::bit_cast<std::int64_t>(block.number<std::uint64_t>());
    std::array<std::uint16_t, 4> lengths{};
    std::size_t stringBytes = 0;
    for (auto& length : lengths) {
        length = block.number<std::uint16_t>();
        if (length > maxStringBytes) {
            return Result<BlockView>::failure("Invalid chunk point metadata length");
        }
        stringBytes += length;
    }
    if (magic != "BLK1" || count == 0 || count > maxRows || minTs > maxTs
        || lengths[0] == 0 || lengths[1] == 0
        || payloadSize != stringBytes + count * recordSize
        || payloadSize > block.remaining().size() - checksumSize) {
        return Result<BlockView>::failure("Invalid chunk block header");
    }

    const auto checkedBytes = blockHeaderSize + payloadSize;
    Reader checksum(bytes.subspan(checkedBytes, checksumSize));
    const BlockInfo info{minTs, maxTs, checkedBytes + checksumSize, checksum.number<std::uint32_t>()};
    Metadata fields;
    for (std::size_t i = 0; i < fields.size(); ++i) {
        fields[i] = block.text(lengths[i]);
    }
    return Result<BlockView>::success({info, fields, count, stringBytes,
                                       block.remaining().first(count * recordSize)});
}

bool validBlockChecksum(View bytes, const BlockInfo& info) {
    return crc32(bytes.first(info.length - checksumSize)) == info.checksum;
}

template <class Run>
Result<bool> decodeRows(const BlockView& block, const std::vector<Run>& runs,
                        std::vector<bool>& usedRuns, std::size_t& expandedBytes,
                        std::vector<StoredSample>& rows) {
    Reader records(block.records);
    auto actualMinTs = std::numeric_limits<std::int64_t>::max();
    auto actualMaxTs = std::numeric_limits<std::int64_t>::min();
    for (std::uint32_t i = 0; i < block.count; ++i) {
        const auto runIndex = records.number<std::uint32_t>();
        const auto seq = records.number<std::uint64_t>();
        const auto ts = std::bit_cast<std::int64_t>(records.number<std::uint64_t>());
        const auto value = std::bit_cast<double>(records.number<std::uint64_t>());
        const auto quality = records.number<std::uint8_t>();
        if (runIndex >= runs.size() || !std::isfinite(value) || quality > 2) {
            return Result<bool>::failure("Invalid chunk block sample");
        }
        const std::string_view run = runs[runIndex];
        expandedBytes += block.stringBytes + run.size();
        if (expandedBytes > maxBodyBytes) {
            return Result<bool>::failure("Chunk batch metadata exceeds size limit");
        }
        if (!usedRuns.empty()) {
            usedRuns[runIndex] = true;
        }
        actualMinTs = std::min(actualMinTs, ts);
        actualMaxTs = std::max(actualMaxTs, ts);
        rows.push_back({std::string(run), std::string(block.fields[1]),
                        {std::string(block.fields[0]), ts, seq, value,
                         static_cast<core::SampleQuality>(quality)},
                        std::string(block.fields[2]), std::string(block.fields[3])});
    }
    if (actualMinTs != block.info.minTs || actualMaxTs != block.info.maxTs) {
        return Result<bool>::failure("Incorrect chunk block timestamp bounds");
    }
    return Result<bool>::success(true);
}

} // namespace

std::uint32_t crc32(View bytes) {
    static constexpr auto table = [] {
        std::array<std::uint32_t, 256> values{};
        for (std::uint32_t i = 0; i < values.size(); ++i) {
            auto value = i;
            for (int bit = 0; bit < 8; ++bit) {
                value = (value >> 1) ^ ((value & 1) ? 0xedb88320u : 0u);
            }
            values[i] = value;
        }
        return values;
    }();

    std::uint32_t value = 0xffffffffu;
    for (auto byte : bytes) {
        value = (value >> 8) ^ table[(value ^ byte) & 0xffu];
    }
    return value ^ 0xffffffffu;
}

Bytes fileHeader() {
    Bytes out;
    out.reserve(16);
    putText(out, "IMC1");
    put(out, std::uint16_t{1});
    put(out, std::uint16_t{0x0102});
    put(out, std::uint32_t{0});
    put(out, crc32(out));
    return out;
}

Result<std::size_t> batchBytes(View header) {
    if (header.size() < batchHeaderSize) {
        return Result<std::size_t>::failure("Incomplete chunk batch header");
    }

    Reader fields(header);
    const auto magic = fields.text(4);
    const auto bodySize = fields.number<std::uint32_t>();
    const auto rowCount = fields.number<std::uint32_t>();
    const auto blockCount = fields.number<std::uint32_t>();
    const auto runCount = fields.number<std::uint32_t>();
    const auto checksum = fields.number<std::uint32_t>();
    if (magic != "BAT1" || checksum != crc32(header.first(batchHeaderSize - checksumSize))) {
        return Result<std::size_t>::failure("Invalid chunk batch header");
    }
    if (rowCount == 0 || rowCount > maxRows || blockCount == 0 || blockCount > rowCount
        || runCount == 0 || runCount > rowCount || bodySize > maxBodyBytes) {
        return Result<std::size_t>::failure("Invalid chunk batch size or counts");
    }
    const auto minimumBody = runCount * 3
        + blockCount * (blockHeaderSize + 2 + checksumSize) + rowCount * recordSize;
    if (bodySize < minimumBody) {
        return Result<std::size_t>::failure("Chunk batch body is too small for its counts");
    }
    return Result<std::size_t>::success(batchHeaderSize + bodySize + trailerSize);
}

Result<Bytes> encode(std::span<const StoredSample> rows, std::size_t blockSize) {
    if (rows.empty() || rows.size() > maxRows || blockSize == 0) {
        return Result<Bytes>::failure("Invalid chunk batch row count or block size");
    }

    std::vector<std::string_view> runs;
    std::unordered_map<std::string_view, std::uint32_t> runIndices;
    std::vector<PointRows> points;
    std::unordered_map<std::string_view, std::size_t> pointIndices;
    std::size_t expandedBytes = 0;
    std::size_t bodySize = rows.size() * recordSize;
    for (const auto& row : rows) {
        const auto fields = metadata(row);
        const auto quality = static_cast<unsigned>(row.sample.quality);
        if (row.run_id.empty() || !validString(row.run_id) || fields[0].empty()
            || fields[1].empty() || !std::all_of(fields.begin(), fields.end(), validString)
            || !std::isfinite(row.sample.value) || quality > 2) {
            return Result<Bytes>::failure("Invalid chunk sample");
        }
        expandedBytes += row.run_id.size() + metadataBytes(fields);
        if (expandedBytes > maxBodyBytes) {
            return Result<Bytes>::failure("Chunk batch metadata exceeds size limit");
        }

        if (runIndices.try_emplace(row.run_id, static_cast<std::uint32_t>(runs.size())).second) {
            runs.push_back(row.run_id);
            bodySize += sizeof(std::uint16_t) + row.run_id.size();
        }

        const auto [point, inserted] = pointIndices.try_emplace(fields[0], points.size());
        if (inserted) {
            points.push_back({fields, {}});
        }
        auto& group = points[point->second];
        if (group.fields != fields) {
            return Result<Bytes>::failure("Conflicting metadata for point in chunk batch");
        }
        group.rows.push_back(&row);
    }

    std::size_t blockCount = 0;
    for (const auto& point : points) {
        const auto blocks = (point.rows.size() - 1) / blockSize + 1;
        blockCount += blocks;
        bodySize += blocks * (blockHeaderSize + metadataBytes(point.fields) + checksumSize);
    }
    if (bodySize > maxBodyBytes) {
        return Result<Bytes>::failure("Chunk batch body exceeds size limit");
    }

    Bytes out;
    out.reserve(batchHeaderSize + bodySize + trailerSize);
    putText(out, "BAT1");
    put(out, static_cast<std::uint32_t>(bodySize));
    put(out, static_cast<std::uint32_t>(rows.size()));
    put(out, static_cast<std::uint32_t>(blockCount));
    put(out, static_cast<std::uint32_t>(runs.size()));
    put(out, crc32(out));
    for (auto run : runs) {
        put(out, static_cast<std::uint16_t>(run.size()));
        putText(out, run);
    }

    for (const auto& point : points) {
        for (std::size_t first = 0; first < point.rows.size();) {
            const auto count = std::min(blockSize, point.rows.size() - first);
            const auto block = std::span(point.rows).subspan(first, count);
            auto minTs = block.front()->sample.ts_ms;
            auto maxTs = minTs;
            for (const auto* row : block) {
                minTs = std::min(minTs, row->sample.ts_ms);
                maxTs = std::max(maxTs, row->sample.ts_ms);
            }

            const auto start = out.size();
            putText(out, "BLK1");
            put(out, static_cast<std::uint32_t>(count));
            put(out, static_cast<std::uint32_t>(metadataBytes(point.fields) + count * recordSize));
            put(out, std::bit_cast<std::uint64_t>(minTs));
            put(out, std::bit_cast<std::uint64_t>(maxTs));
            for (auto field : point.fields) {
                put(out, static_cast<std::uint16_t>(field.size()));
            }
            for (auto field : point.fields) {
                putText(out, field);
            }
            for (const auto* row : block) {
                put(out, runIndices.at(row->run_id));
                put(out, row->sample.seq);
                put(out, std::bit_cast<std::uint64_t>(row->sample.ts_ms));
                put(out, std::bit_cast<std::uint64_t>(row->sample.value));
                put(out, static_cast<std::uint8_t>(row->sample.quality));
            }
            put(out, crc32(View(out).subspan(start)));
            first += count;
        }
    }
    const auto checksum = crc32(out);
    putText(out, "END1");
    put(out, checksum);
    return Result<Bytes>::success(std::move(out));
}

Result<std::vector<StoredSample>> decode(View batch) {
    using Decoded = Result<std::vector<StoredSample>>;
    const auto parsed = readBatch(batch);
    if (!parsed.ok) {
        return Decoded::failure(parsed.error);
    }
    const auto data = batch.first(batch.size() - trailerSize);
    Reader trailer(batch.last(trailerSize));
    if (trailer.text(4) != "END1" || trailer.number<std::uint32_t>() != crc32(data)) {
        return Decoded::failure("Invalid chunk batch trailer or checksum");
    }

    const auto& [rowCount, blockCount, runs, blocks] = parsed.value;
    std::unordered_set<std::string_view> uniqueRuns;
    for (const auto run : runs) {
        if (!uniqueRuns.insert(run).second) {
            return Decoded::failure("Duplicate chunk run identifier");
        }
    }

    std::vector<StoredSample> rows;
    rows.reserve(rowCount);
    std::unordered_map<std::string_view, Metadata> points;
    std::vector<bool> usedRuns(runs.size());
    std::size_t expandedBytes = 0;
    auto remaining = blocks;
    for (std::uint32_t i = 0; i < blockCount; ++i) {
        const auto block = readBlock(remaining);
        if (!block.ok) {
            return Decoded::failure(block.error);
        }
        if (block.value.count > rowCount - rows.size()) {
            return Decoded::failure("Incorrect chunk batch row count");
        }
        if (!validBlockChecksum(remaining, block.value.info)) {
            return Decoded::failure("Invalid chunk block checksum");
        }

        const auto& fields = block.value.fields;
        const auto [point, inserted] = points.try_emplace(fields[0], fields);
        if (!inserted && point->second != fields) {
            return Decoded::failure("Conflicting metadata for point in chunk batch");
        }
        const auto decoded = decodeRows(block.value, runs, usedRuns, expandedBytes, rows);
        if (!decoded.ok) {
            return Decoded::failure(decoded.error);
        }
        remaining = remaining.subspan(block.value.info.length);
    }
    if (rows.size() != rowCount || !remaining.empty()
        || std::find(usedRuns.begin(), usedRuns.end(), false) != usedRuns.end()) {
        return Decoded::failure("Incorrect chunk batch row or run counts");
    }
    return Decoded::success(std::move(rows));
}

Result<BatchDirectory> describeBatch(View batch) {
    const auto parsed = readBatch(batch);
    if (!parsed.ok) {
        return Result<BatchDirectory>::failure(parsed.error);
    }

    const auto& [rowCount, blockCount, runs, blocks] = parsed.value;
    BatchDirectory directory;
    directory.runs.assign(runs.begin(), runs.end());
    directory.blocks.reserve(blockCount);
    auto remaining = blocks;
    auto offset = batch.size() - trailerSize - remaining.size();
    std::size_t rows = 0;
    for (std::uint32_t i = 0; i < blockCount; ++i) {
        const auto block = readBlock(remaining);
        if (!block.ok) {
            return Result<BatchDirectory>::failure(block.error);
        }
        const auto& entry = block.value;
        if (entry.count > rowCount - rows) {
            return Result<BatchDirectory>::failure("Incorrect chunk batch row count");
        }
        directory.blocks.push_back({entry.info, offset, entry.fields[0], entry.fields[1]});
        rows += entry.count;
        offset += entry.info.length;
        remaining = remaining.subspan(entry.info.length);
    }
    if (rows != rowCount || !remaining.empty()) {
        return Result<BatchDirectory>::failure("Incorrect chunk batch block or row counts");
    }
    return Result<BatchDirectory>::success(std::move(directory));
}

Result<std::vector<StoredSample>> decodeBlock(View bytes, const RunDictionary& runs,
                                              const BlockInfo& expected) {
    using Decoded = Result<std::vector<StoredSample>>;
    const auto block = readBlock(bytes);
    if (!block.ok) {
        return Decoded::failure(block.error);
    }
    if (block.value.info.length != bytes.size()) {
        return Decoded::failure("Incorrect chunk block length");
    }
    if (!validBlockChecksum(bytes, block.value.info)) {
        return Decoded::failure("Invalid chunk block checksum");
    }
    if (block.value.info != expected) {
        return Decoded::failure("Chunk block no longer matches directory");
    }

    std::vector<StoredSample> rows;
    rows.reserve(block.value.count);
    std::vector<bool> usedRuns;
    std::size_t expandedBytes = 0;
    const auto decoded = decodeRows(block.value, runs, usedRuns, expandedBytes, rows);
    if (!decoded.ok) {
        return Decoded::failure(decoded.error);
    }
    return Decoded::success(std::move(rows));
}

} // namespace industrial::storage::chunk
