#include "industrial/storage/storage_writer.h"

#include <algorithm>
#include <exception>

namespace industrial::storage {
namespace {

constexpr std::size_t batchSize = 500;
constexpr auto maxWait = std::chrono::milliseconds(200);

} // namespace

StorageWriter::StorageWriter(std::unique_ptr<SampleStore> store)
    : store_(std::move(store)) {}

StorageWriter::~StorageWriter() {
    stop();
}

Result<bool> StorageWriter::start(const std::string& path) {
    std::lock_guard lifecycleLock(lifecycle_mutex_);
    {
        std::lock_guard lock(mutex_);
        if (stats_.running) {
            return Result<bool>::failure("Storage writer is already running");
        }
    }
    if (worker_.joinable()) {
        worker_.join();
    }
    {
        std::lock_guard lock(mutex_);
        stats_.error.clear();
        stopping_ = false;
    }

    std::promise<Result<bool>> started;
    auto result = started.get_future();
    try {
        worker_ = std::thread(&StorageWriter::run, this, path, std::move(started));
    } catch (const std::exception& e) {
        fail(e.what());
        return Result<bool>::failure(e.what());
    }
    auto opened = result.get();
    if (!opened.ok) {
        worker_.join();
    }
    return opened;
}

bool StorageWriter::enqueue(std::vector<StoredSample> rows) {
    {
        std::lock_guard lock(mutex_);
        const auto count = rows.size();
        if (!stats_.running || stopping_ || count > stats_.capacity - stats_.queued) {
            stats_.rejected += count;
            return false;
        }
        if (count == 0) {
            return true;
        }
        queue_.push_back(Submission{std::move(rows), Clock::now()});
        stats_.queued += count;
    }
    ready_.notify_one();
    return true;
}

WriterStats StorageWriter::stats() const {
    std::lock_guard lock(mutex_);
    auto snapshot = stats_;
    snapshot.warning = snapshot.queued >= snapshot.capacity * 4 / 5;
    return snapshot;
}

void StorageWriter::stop() {
    std::lock_guard lifecycleLock(lifecycle_mutex_);
    if (!worker_.joinable()) {
        return;
    }
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    ready_.notify_one();
    worker_.join();
}

void StorageWriter::run(std::string path, std::promise<Result<bool>> started) {
    Result<bool> opened;
    try {
        opened = store_ ? store_->open(path) : Result<bool>::failure("No sample store");
    } catch (const std::exception& e) {
        opened = Result<bool>::failure(e.what());
    } catch (...) {
        opened = Result<bool>::failure("Opening sample store failed");
    }
    const bool initialized = opened.ok && opened.value;
    if (initialized) {
        std::lock_guard lock(mutex_);
        stats_.running = true;
    } else {
        opened = Result<bool>::failure(opened.error.empty()
                                           ? "Opening sample store failed"
                                           : std::move(opened.error));
        fail(opened.error);
    }
    started.set_value(std::move(opened));

    if (initialized) {
        try {
            if (writeQueued()) {
                auto flushed = store_->flush();
                if (!flushed.ok || !flushed.value) {
                    fail(flushed.error.empty() ? "Flushing sample store failed"
                                               : std::move(flushed.error));
                }
            }
        } catch (const std::exception& e) {
            fail(e.what());
        } catch (...) {
            fail("Writing sample store failed");
        }
    }
    try {
        if (store_) {
            store_->close();
        }
    } catch (const std::exception& e) {
        fail(e.what());
    } catch (...) {
        fail("Closing sample store failed");
    }
    std::lock_guard lock(mutex_);
    stats_.running = false;
}

bool StorageWriter::writeQueued() {
    std::vector<StoredSample> batch;
    batch.reserve(batchSize);
    for (;;) {
        std::unique_lock lock(mutex_);
        ready_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
        if (queue_.empty()) {
            return true;
        }
        ready_.wait_until(lock, queue_.front().enqueued_at + maxWait, [this] {
            return stopping_ || stats_.queued >= batchSize;
        });

        const auto count = std::min(stats_.queued, batchSize);
        while (batch.size() < count) {
            auto& submission = queue_.front();
            batch.push_back(std::move(submission.rows[submission.next]));
            ++submission.next;
            if (submission.next == submission.rows.size()) {
                queue_.pop_front();
            }
        }
        stats_.queued -= count;
        stats_.inflight = count;
        lock.unlock();

        auto written = store_->appendBatch(batch);
        batch.clear();
        if (!written.ok || written.value > count) {
            fail(written.error.empty() ? "Appending sample batch failed"
                                       : std::move(written.error));
            return false;
        }

        lock.lock();
        stats_.committed += written.value;
        stats_.duplicates += count - written.value;
        stats_.inflight = 0;
    }
}

void StorageWriter::fail(std::string error) {
    std::lock_guard lock(mutex_);
    if (stats_.error.empty()) {
        stats_.error = std::move(error);
    }
    stopping_ = true;
    stats_.failed += stats_.queued + stats_.inflight;
    stats_.queued = 0;
    stats_.inflight = 0;
    queue_.clear();
}

} // namespace industrial::storage
