#include "industrial/storage/chunk_store.h"

#include "chunk_codec.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLockFile>

#include <algorithm>
#include <array>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace industrial::storage {

namespace {

using Rows = std::vector<StoredSample>;

QString absoluteStorePath(const std::string& path) {
    const QFileInfo info(QString::fromStdString(path));
    const auto canonical = info.canonicalFilePath();
    if (!canonical.isEmpty()) {
        return canonical;
    }
    const auto parent = info.absoluteDir().canonicalPath();
    return parent.isEmpty() ? info.absoluteFilePath() : QDir(parent).filePath(info.fileName());
}

bool sampleLess(const StoredSample& left, const StoredSample& right) {
    return std::tie(left.sample.ts_ms, left.run_id, left.sample.seq)
        < std::tie(right.sample.ts_ms, right.run_id, right.sample.seq);
}

struct Index {
    std::unordered_map<std::string, std::unordered_set<std::uint64_t>> sequences;
    std::unordered_map<std::string, std::string> devices;

    bool contains(const StoredSample& row) const {
        const auto run = sequences.find(row.run_id);
        return run != sequences.end() && run->second.contains(row.sample.seq);
    }

    bool add(const StoredSample& row) {
        const auto point = devices.try_emplace(row.sample.point_id, row.device_id).first;
        sequences[row.run_id].insert(row.sample.seq);
        return point->second == row.device_id;
    }

    void merge(Index& pending) {
        for (auto& [run, ids] : pending.sequences) {
            sequences[run].merge(ids);
        }
        devices.merge(pending.devices);
    }
};

class ChunkStore final : public SampleStore {
public:
    explicit ChunkStore(std::size_t blockSize) : blockSize_(blockSize) {}
    ~ChunkStore() override { close(); }

    Result<bool> open(const std::string& path, bool readOnly) override;
    Result<std::size_t> appendBatch(std::span<const StoredSample> samples) override;
    Result<bool> flush() override;
    Result<Rows> queryRange(const RangeQuery& range) override;
    void close() override;

private:
    template <typename Visitor>
    Result<qint64> scan(qint64 end, bool allowIncomplete, Visitor&& visit);

    bool readExact(std::span<std::uint8_t> bytes);
    bool writeExact(chunk::View bytes);
    std::string fileError(const char* operation) const;

    const std::size_t blockSize_;
    QFile file_;
    std::unique_ptr<QLockFile> writerLock_;
    Index index_;
    qint64 committedEnd_ = 0;
    bool readOnly_ = false;
    bool poisoned_ = false;
};

bool ChunkStore::readExact(std::span<std::uint8_t> bytes) {
    while (!bytes.empty()) {
        const auto count = file_.read(reinterpret_cast<char*>(bytes.data()), static_cast<qint64>(bytes.size()));
        if (count <= 0) {
            return false;
        }
        bytes = bytes.subspan(static_cast<std::size_t>(count));
    }
    return true;
}

bool ChunkStore::writeExact(chunk::View bytes) {
    const auto size = static_cast<qint64>(bytes.size());
    return file_.write(reinterpret_cast<const char*>(bytes.data()), size) == size;
}

std::string ChunkStore::fileError(const char* operation) const {
    return std::string(operation) + ": " + file_.errorString().toStdString();
}

template <typename Visitor>
Result<qint64> ChunkStore::scan(qint64 end, bool allowIncomplete, Visitor&& visit) {
    using ScanResult = Result<qint64>;
    if (end == 0) {
        return ScanResult::success(0);
    }

    const auto expected = chunk::fileHeader();
    auto offset = static_cast<qint64>(expected.size());
    if (end < offset) {
        return ScanResult::failure("Incomplete chunk file header");
    }
    if (!file_.seek(0)) {
        return ScanResult::failure(fileError("Seek chunk file"));
    }
    chunk::Bytes header(expected.size());
    if (!readExact(header)) {
        return ScanResult::failure(fileError("Read chunk file header"));
    }
    if (header != expected) {
        return ScanResult::failure("Invalid chunk file header");
    }

    std::array<std::uint8_t, chunk::batchHeaderSize> batchHeader{};
    while (offset < end) {
        const auto remaining = end - offset;
        if (remaining < static_cast<qint64>(batchHeader.size())) {
            break;
        }
        if (!readExact(batchHeader)) {
            return ScanResult::failure(fileError("Read chunk batch header"));
        }
        const auto length = chunk::batchBytes(batchHeader);
        if (!length.ok) {
            return ScanResult::failure(length.error);
        }
        if (static_cast<qint64>(length.value) > remaining) {
            break;
        }

        chunk::Bytes batch(length.value);
        std::copy(batchHeader.begin(), batchHeader.end(), batch.begin());
        if (!readExact(std::span(batch).subspan(batchHeader.size()))) {
            return ScanResult::failure(fileError("Read chunk batch"));
        }
        auto decoded = chunk::decode(batch);
        if (!decoded.ok) {
            return ScanResult::failure(std::move(decoded.error));
        }
        auto visited = visit(decoded.value);
        if (!visited.ok) {
            return ScanResult::failure(std::move(visited.error));
        }
        offset += static_cast<qint64>(length.value);
    }
    if (!allowIncomplete && offset != end) {
        return ScanResult::failure("Incomplete final chunk batch");
    }
    return ScanResult::success(offset);
}

Result<bool> ChunkStore::open(const std::string& path, bool readOnly) {
    close();
    if (path.empty()) {
        return Result<bool>::failure("Chunk store path is empty");
    }
    if (path.find('\0') != std::string::npos) {
        return Result<bool>::failure("Chunk store path contains a null character");
    }
    if (blockSize_ == 0 || blockSize_ > chunk::maxRows) {
        return Result<bool>::failure("Chunk block size must be between 1 and 1000000");
    }

    const auto name = absoluteStorePath(path);
    if (!readOnly) {
        auto lock = std::make_unique<QLockFile>(name + QStringLiteral(".lock"));
        lock->setStaleLockTime(0);
        if (!lock->tryLock()) {
            return Result<bool>::failure("Could not acquire chunk store writer lock");
        }
        writerLock_ = std::move(lock);
    }
    const auto fail = [this](std::string error) {
        close();
        return Result<bool>::failure(std::move(error));
    };

    readOnly_ = readOnly;
    file_.setFileName(name);
    const auto mode = readOnly ? QIODevice::ReadOnly : QIODevice::ReadWrite;
    if (!file_.open(mode | QIODevice::Unbuffered)) {
        return fail(fileError("Open chunk file"));
    }
    const auto size = file_.size();
    if (size == 0 && !readOnly) {
        const auto header = chunk::fileHeader();
        if (!writeExact(header) || !file_.flush()) {
            return fail(fileError("Write chunk file header"));
        }
        committedEnd_ = static_cast<qint64>(header.size());
        return Result<bool>::success(true);
    }

    Index verified;
    const auto scanned = scan(size, readOnly, [&verified](const Rows& rows) {
        for (const auto& row : rows) {
            if (verified.contains(row)) {
                return Result<bool>::failure("Duplicate sample identity in chunk file");
            }
            if (!verified.add(row)) {
                return Result<bool>::failure("Point belongs to a different device: " + row.sample.point_id);
            }
        }
        return Result<bool>::success(true);
    });
    if (!scanned.ok) {
        return fail(scanned.error);
    }
    committedEnd_ = scanned.value;
    if (!readOnly) {
        index_ = std::move(verified);
    }
    return Result<bool>::success(true);
}

Result<std::size_t> ChunkStore::appendBatch(std::span<const StoredSample> samples) {
    using AppendResult = Result<std::size_t>;
    if (!file_.isOpen() || readOnly_) {
        return AppendResult::failure("Chunk store is not open for writing");
    }
    if (poisoned_) {
        return AppendResult::failure("Chunk store writer failed and must be reopened");
    }

    Index pending;
    Rows rows;
    for (const auto& row : samples) {
        if (index_.contains(row) || pending.contains(row)) {
            continue;
        }
        const auto point = index_.devices.find(row.sample.point_id);
        if ((point != index_.devices.end() && point->second != row.device_id) || !pending.add(row)) {
            return AppendResult::failure("Point belongs to a different device: " + row.sample.point_id);
        }
        if (rows.size() == chunk::maxRows) {
            return AppendResult::failure("Too many rows in chunk batch");
        }
        rows.push_back(row);
    }
    if (rows.empty()) {
        return AppendResult::success(0);
    }
    const auto encoded = chunk::encode(rows, blockSize_);
    if (!encoded.ok) {
        return AppendResult::failure(encoded.error);
    }

    poisoned_ = true;
    if (file_.size() != committedEnd_) {
        return AppendResult::failure("Chunk file size changed while open for writing");
    }
    if (!file_.seek(committedEnd_)) {
        return AppendResult::failure(fileError("Seek chunk file for writing"));
    }
    // Update the index before writing. A failed write leaves it inaccessible to future appends.
    index_.merge(pending);
    if (!writeExact(encoded.value) || !file_.flush()) {
        return AppendResult::failure(fileError("Commit chunk batch"));
    }
    committedEnd_ += static_cast<qint64>(encoded.value.size());
    poisoned_ = false;
    return AppendResult::success(rows.size());
}

Result<bool> ChunkStore::flush() {
    if (!file_.isOpen()) {
        return Result<bool>::failure("Chunk store is closed");
    }
    if (poisoned_) {
        return Result<bool>::failure("Chunk store writer failed and must be reopened");
    }
    if (!readOnly_ && !file_.flush()) {
        poisoned_ = true;
        return Result<bool>::failure(fileError("Flush chunk file"));
    }
    return Result<bool>::success(true);
}

Result<Rows> ChunkStore::queryRange(const RangeQuery& range) {
    if (!file_.isOpen()) {
        return Result<Rows>::failure("Chunk store is closed");
    }
    if (range.start_ms >= range.end_ms) {
        return Result<Rows>::success({});
    }

    Rows result;
    const auto leastFirst = [](const StoredSample& left, const StoredSample& right) {
        return sampleLess(right, left);
    };
    const auto scanned = scan(committedEnd_, false, [&](Rows& rows) {
        for (auto& row : rows) {
            if (row.sample.ts_ms < range.start_ms || row.sample.ts_ms >= range.end_ms
                || (!range.point_id.empty() && range.point_id != row.sample.point_id)
                || (!range.device_id.empty() && range.device_id != row.device_id)) {
                continue;
            }
            if (range.limit == 0) {
                result.push_back(std::move(row));
            } else if (result.size() < range.limit) {
                result.push_back(std::move(row));
                std::push_heap(result.begin(), result.end(), leastFirst);
            } else if (sampleLess(result.front(), row)) {
                std::pop_heap(result.begin(), result.end(), leastFirst);
                result.back() = std::move(row);
                std::push_heap(result.begin(), result.end(), leastFirst);
            }
        }
        return Result<bool>::success(true);
    });
    if (!scanned.ok) {
        return Result<Rows>::failure(scanned.error);
    }
    std::sort(result.begin(), result.end(), sampleLess);
    return Result<Rows>::success(std::move(result));
}

void ChunkStore::close() {
    file_.close();
    writerLock_.reset();
    index_ = {};
    committedEnd_ = 0;
    readOnly_ = false;
    poisoned_ = false;
}

} // namespace

std::unique_ptr<SampleStore> makeChunkStore(std::size_t blockSize) {
    return std::make_unique<ChunkStore>(blockSize);
}

} // namespace industrial::storage
