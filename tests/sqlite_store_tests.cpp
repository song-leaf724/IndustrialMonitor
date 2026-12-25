#include "industrial/storage/sample_store.h"

#include <QFileInfo>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <array>
#include <future>

using industrial::core::SampleQuality;
using industrial::storage::makeSqliteStore;
using industrial::storage::RangeQuery;
using industrial::storage::StoredSample;

namespace {

constexpr auto startTime = std::int64_t{1700000000000};

StoredSample makeSample(std::uint64_t seq) {
    const auto point = seq % 4;
    return {
        .run_id = "run",
        .device_id = "device-" + std::to_string(point / 2),
        .sample = {
            .point_id = "point-" + std::to_string(point),
            .ts_ms = startTime + static_cast<std::int64_t>(seq / 4),
            .seq = seq,
            .value = static_cast<double>(seq) / 8.0 - 50.0,
            .quality = static_cast<SampleQuality>(seq % 3),
        },
        .label = "测点 " + std::to_string(point),
        .unit = point % 2 == 0 ? "℃" : "",
    };
}

void compareSample(const StoredSample& actual, const StoredSample& expected) {
    QCOMPARE(actual.run_id, expected.run_id);
    QCOMPARE(actual.device_id, expected.device_id);
    QCOMPARE(actual.sample.point_id, expected.sample.point_id);
    QCOMPARE(actual.sample.ts_ms, expected.sample.ts_ms);
    QCOMPARE(actual.sample.seq, expected.sample.seq);
    QCOMPARE(actual.sample.value, expected.sample.value);
    QCOMPARE(actual.sample.quality, expected.sample.quality);
    QCOMPARE(actual.label, expected.label);
    QCOMPARE(actual.unit, expected.unit);
}

} // namespace

class SqliteStoreTests final : public QObject {
    Q_OBJECT

private slots:
    void persistsDeterministicSamplesAcrossReopen() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto path = temp.filePath(QStringLiteral("history.sqlite")).toStdString();
        constexpr auto count = std::size_t{100000};
        {
            auto writer = makeSqliteStore();
            const auto opened = writer->open(path);
            QVERIFY2(opened.ok, opened.error.c_str());
            std::array<StoredSample, 500> batch;
            for (std::size_t i = 0; i < count; i += batch.size()) {
                for (std::size_t j = 0; j < batch.size(); ++j) {
                    batch[j] = makeSample(i + j);
                }
                const auto inserted = writer->appendBatch(batch);
                QVERIFY2(inserted.ok, inserted.error.c_str());
                QCOMPARE(inserted.value, batch.size());
            }
            const auto flushed = writer->flush();
            QVERIFY2(flushed.ok, flushed.error.c_str());
            writer->close();
            // A retry after losing the final acknowledgement must not duplicate the tail.
            QVERIFY(writer->open(path).ok);
            const auto replay = writer->appendBatch(batch);
            QVERIFY2(replay.ok, replay.error.c_str());
            QCOMPARE(replay.value, std::size_t{0});
            writer->close();
        }

        auto reader = makeSqliteStore();
        const auto opened = reader->open(path, true);
        QVERIFY2(opened.ok, opened.error.c_str());
        const auto rows = reader->queryRange({});
        QVERIFY2(rows.ok, rows.error.c_str());
        QCOMPARE(rows.value.size(), count);
        RangeQuery tail;
        tail.start_ms = startTime + 24998;
        tail.end_ms = startTime + 24999;
        const auto boundary = reader->queryRange(tail);
        QVERIFY2(boundary.ok, boundary.error.c_str());
        QCOMPARE(boundary.value.size(), std::size_t{4});
        QCOMPARE(boundary.value.front().sample.seq, std::uint64_t{99992});
        QCOMPARE(boundary.value.back().sample.seq, std::uint64_t{99995});
        for (std::size_t i = 0; i < count; ++i) {
            compareSample(rows.value[i], makeSample(i));
            if (QTest::currentTestFailed()) {
                return;
            }
        }
    }

    void ordersTiesAndDeduplicatesByRunAndSequence() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        auto store = makeSqliteStore();
        const auto opened = store->open(temp.filePath(QStringLiteral("history.sqlite")).toStdString());
        QVERIFY2(opened.ok, opened.error.c_str());

        auto a2 = makeSample(2);
        a2.run_id = "a";
        auto a1 = makeSample(1);
        a1.run_id = "a";
        auto b1 = makeSample(1);
        b1.run_id = "b";
        auto aMax = a2;
        aMax.sample.seq = std::numeric_limits<std::uint64_t>::max();
        auto aSignedBoundary = a2;
        aSignedBoundary.sample.seq = std::uint64_t{1} << 63;
        const std::array batch{b1, aMax, a2, a1, aSignedBoundary, a1};
        const auto inserted = store->appendBatch(batch);
        QVERIFY2(inserted.ok, inserted.error.c_str());
        QCOMPARE(inserted.value, std::size_t{5});
        const auto replayed = store->appendBatch(batch);
        QVERIFY2(replayed.ok, replayed.error.c_str());
        QCOMPARE(replayed.value, std::size_t{0});

        const std::array expected{a1, a2, aSignedBoundary, aMax, b1};
        const auto rows = store->queryRange({});
        QVERIFY2(rows.ok, rows.error.c_str());
        QCOMPARE(rows.value.size(), expected.size());
        for (std::size_t i = 0; i < expected.size(); ++i) {
            compareSample(rows.value[i], expected[i]);
        }

        RangeQuery range;
        range.limit = 2;
        const auto newest = store->queryRange(range);
        QVERIFY2(newest.ok, newest.error.c_str());
        QCOMPARE(newest.value.size(), std::size_t{2});
        compareSample(newest.value[0], aMax);
        compareSample(newest.value[1], b1);
    }

    void selectsHalfOpenRangeAndNewestMatchingRows() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        auto store = makeSqliteStore();
        const auto opened = store->open(temp.filePath(QStringLiteral("history.sqlite")).toStdString());
        QVERIFY2(opened.ok, opened.error.c_str());

        const auto emptyWrite = store->appendBatch({});
        QVERIFY2(emptyWrite.ok, emptyWrite.error.c_str());
        QCOMPARE(emptyWrite.value, std::size_t{0});
        const std::array batch{makeSample(12), makeSample(8), makeSample(5), makeSample(4), makeSample(0)};
        const auto inserted = store->appendBatch(batch);
        QVERIFY2(inserted.ok, inserted.error.c_str());
        QCOMPARE(inserted.value, batch.size());

        RangeQuery range{.point_id = "point-0", .start_ms = startTime + 1, .end_ms = startTime + 3};
        const auto matched = store->queryRange(range);
        QVERIFY2(matched.ok, matched.error.c_str());
        QCOMPARE(matched.value.size(), std::size_t{2});
        compareSample(matched.value[0], makeSample(4));
        compareSample(matched.value[1], makeSample(8));

        range.limit = 1;
        const auto latest = store->queryRange(range);
        QVERIFY2(latest.ok, latest.error.c_str());
        QCOMPARE(latest.value.size(), std::size_t{1});
        compareSample(latest.value[0], makeSample(8));

        range.point_id = "missing";
        const auto missing = store->queryRange(range);
        QVERIFY2(missing.ok, missing.error.c_str());
        QVERIFY(missing.value.empty());

        range.point_id.clear();
        range.limit = 0;
        range.end_ms = range.start_ms;
        const auto equal = store->queryRange(range);
        QVERIFY2(equal.ok, equal.error.c_str());
        QVERIFY(equal.value.empty());
        --range.end_ms;
        const auto reversed = store->queryRange(range);
        QVERIFY2(reversed.ok, reversed.error.c_str());
        QVERIFY(reversed.value.empty());
    }

    void rollsBackSamplesAndMetadataAfterInvalidRow() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        auto store = makeSqliteStore();
        const auto opened = store->open(temp.filePath(QStringLiteral("history.sqlite")).toStdString());
        QVERIFY2(opened.ok, opened.error.c_str());
        const std::array committed{makeSample(0)};
        const auto first = store->appendBatch(committed);
        QVERIFY2(first.ok, first.error.c_str());

        auto invalid = makeSample(2);
        invalid.device_id.clear();
        const std::array badBatch{committed[0], makeSample(1), invalid};
        const auto failed = store->appendBatch(badBatch);
        QVERIFY(!failed.ok);
        QVERIFY(!failed.error.empty());
        const auto afterFailure = store->queryRange({});
        QVERIFY2(afterFailure.ok, afterFailure.error.c_str());
        QCOMPARE(afterFailure.value.size(), std::size_t{1});
        compareSample(afterFailure.value[0], committed[0]);

        auto recovered = makeSample(1);
        recovered.label = "recovered";
        const auto retried = store->appendBatch(std::array{recovered});
        QVERIFY2(retried.ok, retried.error.c_str());
        QCOMPARE(retried.value, std::size_t{1});
        const auto afterRetry = store->queryRange({});
        QVERIFY2(afterRetry.ok, afterRetry.error.c_str());
        QCOMPARE(afterRetry.value.size(), std::size_t{2});
        compareSample(afterRetry.value[1], recovered);
    }

    void rejectsPointAssignedToDifferentDevice() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        auto store = makeSqliteStore();
        const auto opened = store->open(temp.filePath(QStringLiteral("history.sqlite")).toStdString());
        QVERIFY2(opened.ok, opened.error.c_str());

        auto wrongDevice = makeSample(4);
        wrongDevice.device_id = "another-device";
        const auto withinBatch = store->appendBatch(std::array{makeSample(0), wrongDevice});
        QVERIFY(!withinBatch.ok);
        QVERIFY2(withinBatch.error.find("point-0") != std::string::npos, withinBatch.error.c_str());
        const auto afterFailure = store->queryRange({});
        QVERIFY2(afterFailure.ok, afterFailure.error.c_str());
        QVERIFY(afterFailure.value.empty());

        const auto inserted = store->appendBatch(std::array{makeSample(0)});
        QVERIFY2(inserted.ok, inserted.error.c_str());
        const auto acrossBatches = store->appendBatch(std::array{makeSample(1), wrongDevice});
        QVERIFY(!acrossBatches.ok);
        QVERIFY2(acrossBatches.error.find("point-0") != std::string::npos, acrossBatches.error.c_str());
        const auto remaining = store->queryRange({});
        QVERIFY2(remaining.ok, remaining.error.c_str());
        QCOMPARE(remaining.value.size(), std::size_t{1});
        compareSample(remaining.value[0], makeSample(0));
    }

    void readOnlyConnectionCanReadWhileWriterIsOpen() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto qtPath = temp.filePath(QStringLiteral("history.sqlite"));
        const auto path = qtPath.toStdString();
        {
            auto absentReader = makeSqliteStore();
            QVERIFY(!absentReader->open(path, true).ok);
            QVERIFY(!QFileInfo::exists(qtPath));
        }

        auto writer = makeSqliteStore();
        const auto opened = writer->open(path);
        QVERIFY2(opened.ok, opened.error.c_str());
        const std::array batch{makeSample(0), makeSample(1)};
        const auto inserted = writer->appendBatch(batch);
        QVERIFY2(inserted.ok, inserted.error.c_str());

        auto readerTask = std::async(std::launch::async, [path] {
            auto reader = makeSqliteStore();
            const auto opened = reader->open(path, true);
            using Rows = industrial::storage::Result<std::vector<StoredSample>>;
            if (!opened.ok) {
                return Rows::failure(opened.error);
            }
            if (reader->appendBatch(std::array{makeSample(2)}).ok) {
                return Rows::failure("Read-only connection accepted a write");
            }
            return reader->queryRange({});
        });
        const auto rows = readerTask.get();
        QVERIFY2(rows.ok, rows.error.c_str());
        QCOMPARE(rows.value.size(), batch.size());
        compareSample(rows.value[0], batch[0]);
        compareSample(rows.value[1], batch[1]);
        QVERIFY(writer->appendBatch(std::array{makeSample(2)}).ok);
    }
};

QTEST_GUILESS_MAIN(SqliteStoreTests)
#include "sqlite_store_tests.moc"
