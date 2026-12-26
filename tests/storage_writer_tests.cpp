#include "industrial/storage/storage_writer.h"

#include <QtTest/QtTest>

#include <algorithm>

using industrial::storage::RangeQuery;
using industrial::storage::Result;
using industrial::storage::SampleStore;
using industrial::storage::StorageWriter;
using industrial::storage::StoredSample;
using namespace std::chrono_literals;

namespace {

using Clock = std::chrono::steady_clock;

class TestStore final : public SampleStore {
public:
    struct Batch {
        std::size_t count;
        std::uint64_t first_seq;
        Clock::time_point started;
    };

    bool hold_writes = false;
    bool fail_open = false;
    bool fail_write = false;
    bool fail_flush = false;
    std::size_t duplicates_per_batch = 0;
    std::thread::id open_thread;
    std::thread::id write_thread;
    std::thread::id flush_thread;
    std::thread::id close_thread;
    std::vector<Batch> batches;

    Result<bool> open(const std::string&, bool) override {
        open_thread = std::this_thread::get_id();
        return fail_open ? Result<bool>::failure("open failed") : Result<bool>::success(true);
    }

    Result<std::size_t> appendBatch(std::span<const StoredSample> rows) override {
        std::unique_lock lock(mutex_);
        write_thread = std::this_thread::get_id();
        batches.push_back({rows.size(), rows.front().sample.seq, Clock::now()});
        changed_.notify_all();
        changed_.wait(lock, [this] { return !hold_writes; });
        if (fail_write) {
            return Result<std::size_t>::failure("write failed");
        }
        return Result<std::size_t>::success(rows.size() - std::min(rows.size(), duplicates_per_batch));
    }

    Result<bool> flush() override {
        flush_thread = std::this_thread::get_id();
        return fail_flush ? Result<bool>::failure("flush failed") : Result<bool>::success(true);
    }

    Result<std::vector<StoredSample>> queryRange(const RangeQuery&) override {
        return Result<std::vector<StoredSample>>::failure("unexpected query");
    }

    void close() override {
        close_thread = std::this_thread::get_id();
    }

    bool waitForAppend() {
        std::unique_lock lock(mutex_);
        // This deadline only bounds a stalled test. GCC 11 TSan intercepts
        // pthread_cond_timedwait but misses the unlock in pthread_cond_clockwait.
        return changed_.wait_until(lock, std::chrono::system_clock::now() + 3s,
                                   [this] { return !batches.empty(); });
    }

    void releaseWrites() {
        {
            std::lock_guard lock(mutex_);
            hold_writes = false;
        }
        changed_.notify_all();
    }

private:
    std::mutex mutex_;
    std::condition_variable changed_;
};

struct ReleaseWrites {
    TestStore& store;
    ~ReleaseWrites() { store.releaseWrites(); }
};

std::vector<StoredSample> samples(std::size_t count) {
    std::vector<StoredSample> rows(count);
    for (std::size_t i = 0; i < count; ++i) {
        rows[i].sample.seq = i;
    }
    return rows;
}

} // namespace

class StorageWriterTests final : public QObject {
    Q_OBJECT

private slots:
    void capacityAndWarning() {
        auto store = std::make_unique<TestStore>();
        auto& fake = *store;
        fake.hold_writes = true;
        StorageWriter writer(std::move(store));
        const ReleaseWrites release{fake};
        QVERIFY(writer.start("unused").ok);
        QVERIFY(writer.enqueue(samples(500)));
        QVERIFY(fake.waitForAppend());
        QCOMPARE(writer.stats().inflight, std::size_t{500});

        QVERIFY(writer.enqueue(samples(39'999)));
        QVERIFY(!writer.stats().warning);
        QVERIFY(writer.enqueue(samples(1)));
        QVERIFY(writer.stats().warning);
        QVERIFY(!writer.enqueue(samples(10'001)));
        QCOMPARE(writer.stats().queued, std::size_t{40'000});
        QVERIFY(writer.enqueue(samples(10'000)));
        QVERIFY(!writer.enqueue(samples(2)));
        const auto full = writer.stats();
        QCOMPARE(full.capacity, std::size_t{50'000});
        QCOMPARE(full.queued, full.capacity);
        QCOMPARE(full.rejected, std::size_t{10'003});

        fake.releaseWrites();
        writer.stop();
        const auto drained = writer.stats();
        QCOMPARE(drained.committed, std::size_t{50'500});
        QCOMPARE(drained.queued, std::size_t{0});
        QCOMPARE(drained.inflight, std::size_t{0});
        QVERIFY(!drained.warning);
    }

    void batchSizeTriggersWrite() {
        auto store = std::make_unique<TestStore>();
        auto& fake = *store;
        StorageWriter writer(std::move(store));
        QVERIFY(writer.start("unused").ok);
        const auto submitted = Clock::now();
        QVERIFY(writer.enqueue(samples(500)));
        QVERIFY(fake.waitForAppend());
        writer.stop();
        QCOMPARE(fake.batches.size(), std::size_t{1});
        QCOMPARE(fake.batches.front().count, std::size_t{500});
        QVERIFY(fake.batches.front().started - submitted < 200ms);
    }

    void partialBatchCommitsOnTimeout() {
        auto store = std::make_unique<TestStore>();
        auto& fake = *store;
        StorageWriter writer(std::move(store));
        QVERIFY(writer.start("unused").ok);
        const auto submitted = Clock::now();
        QVERIFY(writer.enqueue(samples(3)));
        // Observe the timeout via the store before checking the commit counter.
        // No polling of writer state while the worker is in its timed wait.
        QVERIFY(fake.waitForAppend());
        QTRY_COMPARE_WITH_TIMEOUT(writer.stats().committed, std::size_t{3}, 3000);
        writer.stop();
        QCOMPARE(fake.batches.size(), std::size_t{1});
        QCOMPARE(fake.batches.front().count, std::size_t{3});
        QVERIFY(fake.batches.front().started - submitted >= 200ms);
    }

    void shutdownDrainsInOrderAndCountsDuplicates() {
        auto store = std::make_unique<TestStore>();
        auto& fake = *store;
        fake.duplicates_per_batch = 1;
        StorageWriter writer(std::move(store));
        QVERIFY(writer.start("unused").ok);
        QVERIFY(writer.enqueue(samples(1001)));
        writer.stop();
        writer.stop();

        const auto stopped = writer.stats();
        QCOMPARE(stopped.committed, std::size_t{998});
        QCOMPARE(stopped.duplicates, std::size_t{3});
        QCOMPARE(stopped.failed, std::size_t{0});
        QVERIFY(!stopped.running);
        QCOMPARE(fake.batches.size(), std::size_t{3});
        QCOMPARE(fake.batches[0].count, std::size_t{500});
        QCOMPARE(fake.batches[1].count, std::size_t{500});
        QCOMPARE(fake.batches[2].count, std::size_t{1});
        QCOMPARE(fake.batches[0].first_seq, std::uint64_t{0});
        QCOMPARE(fake.batches[1].first_seq, std::uint64_t{500});
        QCOMPARE(fake.batches[2].first_seq, std::uint64_t{1000});
        QVERIFY(fake.open_thread != std::this_thread::get_id());
        QVERIFY(fake.write_thread == fake.open_thread);
        QVERIFY(fake.flush_thread == fake.open_thread);
        QVERIFY(fake.close_thread == fake.open_thread);
        QVERIFY(!writer.enqueue(samples(1)));
        QCOMPARE(writer.stats().rejected, std::size_t{1});
    }

    void writeFailureCountsAllAcceptedRows() {
        auto store = std::make_unique<TestStore>();
        auto& fake = *store;
        fake.hold_writes = true;
        fake.fail_write = true;
        StorageWriter writer(std::move(store));
        const ReleaseWrites release{fake};
        QVERIFY(writer.start("unused").ok);
        QVERIFY(writer.enqueue(samples(500)));
        QVERIFY(fake.waitForAppend());
        QVERIFY(writer.enqueue(samples(10)));
        fake.releaseWrites();
        QTRY_VERIFY(!writer.stats().running);

        const auto failed = writer.stats();
        QCOMPARE(failed.failed, std::size_t{510});
        QCOMPARE(failed.committed, std::size_t{0});
        QCOMPARE(failed.queued, std::size_t{0});
        QCOMPARE(failed.inflight, std::size_t{0});
        QCOMPARE(QString::fromStdString(failed.error), QStringLiteral("write failed"));
        QVERIFY(!writer.enqueue(samples(4)));
        QCOMPARE(writer.stats().rejected, std::size_t{4});
        writer.stop();
        QCOMPARE(fake.batches.size(), std::size_t{1});
        QVERIFY(fake.close_thread == fake.open_thread);
    }

    void openFailureReportedSynchronously() {
        auto store = std::make_unique<TestStore>();
        auto& fake = *store;
        fake.fail_open = true;
        StorageWriter writer(std::move(store));
        const auto result = writer.start("unused");
        QVERIFY(!result.ok);
        QCOMPARE(QString::fromStdString(result.error), QStringLiteral("open failed"));
        QCOMPARE(QString::fromStdString(writer.stats().error), QStringLiteral("open failed"));
        QVERIFY(!writer.stats().running);
        QVERIFY(fake.close_thread == fake.open_thread);
        QVERIFY(fake.open_thread != std::this_thread::get_id());
    }

    void flushFailurePreservesCommittedCount() {
        auto store = std::make_unique<TestStore>();
        store->fail_flush = true;
        StorageWriter writer(std::move(store));
        QVERIFY(writer.start("unused").ok);
        QVERIFY(writer.enqueue(samples(3)));
        writer.stop();
        const auto stopped = writer.stats();
        QCOMPARE(stopped.committed, std::size_t{3});
        QCOMPARE(stopped.failed, std::size_t{0});
        QCOMPARE(QString::fromStdString(stopped.error), QStringLiteral("flush failed"));
    }
};

QTEST_GUILESS_MAIN(StorageWriterTests)
#include "storage_writer_tests.moc"
