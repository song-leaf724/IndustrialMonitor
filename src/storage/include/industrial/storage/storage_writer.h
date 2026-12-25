#pragma once

#include "industrial/storage/sample_store.h"

#include <chrono>
#include <condition_variable>
#include <deque>
#include <future>
#include <mutex>
#include <thread>

namespace industrial::storage {

struct WriterStats {
    std::size_t queued = 0;
    std::size_t inflight = 0;
    // Outcome counters accumulate for the writer's lifetime.
    std::size_t committed = 0;
    std::size_t duplicates = 0;
    std::size_t rejected = 0;
    std::size_t failed = 0;
    // Capacity and warning apply to queued points.
    std::size_t capacity = 50'000;
    bool warning = false;
    bool running = false;
    std::string error;
};

class StorageWriter {
public:
    explicit StorageWriter(std::unique_ptr<SampleStore> store = makeSqliteStore());
    ~StorageWriter();

    Result<bool> start(const std::string& path);
    // Accept or reject the entire submission without waiting for storage.
    bool enqueue(std::vector<StoredSample> rows);
    WriterStats stats() const;
    void stop();

private:
    using Clock = std::chrono::steady_clock;

    struct Submission {
        std::vector<StoredSample> rows;
        Clock::time_point enqueued_at;
        std::size_t next = 0;
    };

    void run(std::string path, std::promise<Result<bool>> started);
    bool writeQueued();
    void fail(std::string error);

    std::unique_ptr<SampleStore> store_;
    std::mutex lifecycle_mutex_;
    std::thread worker_;
    mutable std::mutex mutex_;
    std::condition_variable ready_;
    std::deque<Submission> queue_;
    WriterStats stats_;
    bool stopping_ = false;
};

} // namespace industrial::storage
