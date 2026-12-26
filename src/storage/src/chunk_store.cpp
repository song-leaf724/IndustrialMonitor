#include "industrial/storage/chunk_store.h"

#include "chunk_codec.h"
#include "chunk_directory.h"

#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLockFile>
#include <QUuid>

#include <algorithm>
#include <array>
#include <map>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

namespace industrial::storage {

struct ChunkSnapshots::Impl {
    struct Published {
        std::weak_ptr<const chunk::Directory> directory;
        qint64 committedEnd;
    };

    std::mutex mutex;
    std::map<QString, Published> writers;
    std::string recoveredTail;
};

ChunkSnapshots::ChunkSnapshots() : impl_(std::make_unique<Impl>()) {}
ChunkSnapshots::~ChunkSnapshots() = default;

std::string ChunkSnapshots::recoveryPath() const {
    const std::lock_guard lock(impl_->mutex);
    return impl_->recoveredTail;
}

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

} // namespace

class ChunkStore final : public SampleStore {
public:
    ChunkStore(std::size_t blockSize, std::shared_ptr<ChunkSnapshots> snapshots)
        : blockSize_(blockSize), snapshots_(std::move(snapshots)) {}
    ~ChunkStore() override { close(); }

    Result<bool> open(const std::string& path, bool readOnly) override;
    Result<std::size_t> appendBatch(std::span<const StoredSample> samples) override;
    Result<bool> flush() override;
    Result<Rows> queryRange(const RangeQuery& range) override;
    void close() override;

    Result<bool> visitRange(RangeQuery range, const std::function<bool(const StoredSample&)>& visit,
                            std::stop_token stop);

private:
    Result<qint64> scan(qint64 end, Index& verified, chunk::Directory& directory);
    Result<bool> recoverTail(qint64 end);

    bool readExact(std::span<std::uint8_t> bytes);
    bool writeExact(chunk::View bytes);
    std::string fileError(const char* operation) const;

    const std::size_t blockSize_;
    const std::shared_ptr<ChunkSnapshots> snapshots_;
    QFile file_;
    std::unique_ptr<QLockFile> writerLock_;
    std::shared_ptr<chunk::Directory> writableDirectory_;
    std::shared_ptr<const chunk::Directory> readDirectory_;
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

Result<qint64> ChunkStore::scan(qint64 end, Index& verified, chunk::Directory& directory) {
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
        const auto decoded = chunk::decode(batch);
        if (!decoded.ok) {
            return ScanResult::failure(decoded.error);
        }
        for (const auto& row : decoded.value) {
            if (verified.contains(row)) {
                return ScanResult::failure("Duplicate sample identity in chunk file");
            }
            if (!verified.add(row)) {
                return ScanResult::failure("Point belongs to a different device: " + row.sample.point_id);
            }
        }
        const auto indexed = directory.addBatch(batch, offset);
        if (!indexed.ok) {
            return ScanResult::failure(indexed.error);
        }
        offset += static_cast<qint64>(length.value);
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
    if (readOnly && snapshots_) {
        {
            std::lock_guard lock(snapshots_->impl_->mutex);
            const auto& writers = snapshots_->impl_->writers;
            const auto it = writers.find(name);
            if (it != writers.end()) {
                readDirectory_ = it->second.directory.lock();
                committedEnd_ = it->second.committedEnd;
            }
        }
        if (readDirectory_) {
            if (file_.size() >= committedEnd_) return Result<bool>::success(true);
            return fail("Published chunk snapshot is longer than the file");
        }
    }
    auto size = file_.size();
    if (size == 0 && !readOnly) {
        const auto header = chunk::fileHeader();
        if (!writeExact(header) || !file_.flush()) return fail(fileError("Write chunk file header"));
        size = static_cast<qint64>(header.size());
    }

    auto directory = std::make_shared<chunk::Directory>();
    Index verified;
    const auto scanned = scan(size, verified, *directory);
    if (!scanned.ok) return fail(scanned.error);
    committedEnd_ = scanned.value;
    if (readOnly) {
        readDirectory_ = std::move(directory);
        return Result<bool>::success(true);
    }
    if (committedEnd_ != size) {
        const auto recovered = recoverTail(size);
        if (!recovered.ok) return fail(recovered.error);
    }
    index_ = std::move(verified);
    writableDirectory_ = std::move(directory);
    if (snapshots_) {
        std::lock_guard lock(snapshots_->impl_->mutex);
        snapshots_->impl_->writers[name] = {writableDirectory_, committedEnd_};
        if (committedEnd_ == size) snapshots_->impl_->recoveredTail.clear();
    }
    return Result<bool>::success(true);
}

Result<bool> ChunkStore::recoverTail(qint64 end) {
    // scan() reaches here only for a short header or a frame with a valid,
    // bounded length extending beyond EOF. Never truncate a failed checksum.
    const auto n = end - committedEnd_;
    if (n <= 0 || n > static_cast<qint64>(chunk::maxBodyBytes + chunk::batchHeaderSize + 8)
        || !file_.seek(committedEnd_)) return Result<bool>::failure("Invalid chunk tail boundary");
    const auto tail = file_.read(n);
    if (tail.size() != n) return Result<bool>::failure(fileError("Read incomplete chunk tail"));
    const auto path = file_.fileName() + ".tail-" + QUuid::createUuid().toString(QUuid::WithoutBraces);
    QFile backup(path);
    if (!backup.open(QIODevice::ReadWrite | QIODevice::NewOnly) ||
        backup.write(tail) != n || !backup.flush() || !backup.seek(0) || backup.readAll() != tail) {
        return Result<bool>::failure("Cannot preserve incomplete tail at " + path.toStdString());
    }
    backup.close();
    if (file_.size() != end || !file_.resize(committedEnd_) || !file_.flush())
        return Result<bool>::failure("Cannot isolate tail, saved at " + path.toStdString());
    qWarning().noquote() << "Isolated" << n << "incomplete chunk bytes in" << path;
    if (snapshots_) {
        std::lock_guard lock(snapshots_->impl_->mutex);
        snapshots_->impl_->recoveredTail = path.toStdString();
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
    // Serialize only publication and snapshot acquisition, never block readers
    // during file I/O. A reader holding a previous directory keeps it immutable.
    std::unique_lock<std::mutex> guard;
    if (snapshots_) guard = std::unique_lock(snapshots_->impl_->mutex);
    if (writableDirectory_.use_count() > 1)
        writableDirectory_ = std::make_shared<chunk::Directory>(*writableDirectory_);
    const auto added = writableDirectory_->addBatch(encoded.value, committedEnd_);
    if (!added.ok) return AppendResult::failure(added.error);
    committedEnd_ += static_cast<qint64>(encoded.value.size());
    if (snapshots_) snapshots_->impl_->writers[file_.fileName()] = {writableDirectory_, committedEnd_};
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
    const auto& directory = readOnly_ ? *readDirectory_ : *writableDirectory_;
    return directory.query(file_, range);
}

Result<bool> ChunkStore::visitRange(RangeQuery range, const std::function<bool(const StoredSample&)>& visit,
                                    std::stop_token stop) {
    if (range.start_ms >= range.end_ms) return Result<bool>::success(true);
    range.limit = 0;
    auto boundaries = readDirectory_->boundaries(range);
    const auto end = range.end_ms;
    // Never split a timestamp across windows, including overlapping/out-of-order blocks.
    for (std::size_t i = 63; ; i += 64) {
        if (stop.stop_requested()) return Result<bool>::success(false);
        range.end_ms = i < boundaries.size() ? boundaries[i] : end;
        auto window = queryRange(range);
        if (!window.ok) return Result<bool>::failure(window.error);
        for (const auto& row : window.value) {
            if (stop.stop_requested() || !visit(row)) return Result<bool>::success(false);
        }
        if (range.end_ms == end) break;
        range.start_ms = range.end_ms;
    }
    return Result<bool>::success(true);
}

void ChunkStore::close() {
    if (snapshots_) {
        std::lock_guard lock(snapshots_->impl_->mutex);
        if (writableDirectory_) snapshots_->impl_->writers.erase(file_.fileName());
        // Pair the last reader's release with the writer's copy-on-write decision.
        readDirectory_.reset();
    }
    writableDirectory_.reset();
    readDirectory_.reset();
    file_.close();
    writerLock_.reset();
    index_ = {};
    committedEnd_ = 0;
    readOnly_ = false;
    poisoned_ = false;
}

std::unique_ptr<SampleStore> makeChunkStore(std::size_t blockSize) {
    return makeChunkStore(blockSize, {});
}

std::unique_ptr<SampleStore> makeChunkStore(std::size_t blockSize, std::shared_ptr<ChunkSnapshots> snapshots) {
    return std::make_unique<ChunkStore>(blockSize, std::move(snapshots));
}

Result<bool> visitChunkRange(const std::string& path, std::shared_ptr<ChunkSnapshots> snapshots,
                             RangeQuery range, const std::function<bool(const StoredSample&)>& visit,
                             std::stop_token stop) {
    if (stop.stop_requested()) return Result<bool>::success(false);
    ChunkStore reader(256, std::move(snapshots));
    auto opened = reader.open(path, true);
    if (!opened.ok) return opened;
    return reader.visitRange(range, visit, stop);
}

} // namespace industrial::storage
