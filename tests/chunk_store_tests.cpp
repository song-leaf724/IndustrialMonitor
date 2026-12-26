#include "industrial/storage/chunk_store.h"
#include "workload.h"

#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <algorithm>
#include <array>
#include <limits>

using industrial::bench::generate;
using industrial::bench::reference;
using industrial::bench::sameRows;
using industrial::core::SampleQuality;
using industrial::storage::makeChunkStore;
using industrial::storage::RangeQuery;
using industrial::storage::SampleStore;
using industrial::storage::StoredSample;

namespace {

constexpr qint64 headerSize = 16;

void verifyRows(SampleStore& store, std::span<const StoredSample> expected, const RangeQuery& range = {}) {
    const auto actual = store.queryRange(range);
    QVERIFY2(actual.ok, actual.error.c_str());
    QCOMPARE(actual.value.size(), expected.size());
    QVERIFY(sameRows(actual.value, expected));
}

QByteArray readFile(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}

enum class TailCut { Header, Data, Commit };

} // namespace

Q_DECLARE_METATYPE(TailCut)

class ChunkStoreTests final : public QObject {
    Q_OBJECT

private slots:
    void opensEmptyAndRoundTripsOneRow() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto filePath = temp.filePath(QStringLiteral("samples.chunk"));
        const auto path = filePath.toStdString();
        auto store = makeChunkStore();
        QVERIFY(!store->open(path, true).ok);
        QVERIFY(!QFileInfo::exists(filePath));
        QVERIFY(!makeChunkStore(0)->open(path).ok);
        QVERIFY(!makeChunkStore(1'000'001)->open(path).ok);
        QFile emptyFile(filePath);
        QVERIFY(emptyFile.open(QIODevice::WriteOnly | QIODevice::NewOnly));
        emptyFile.close();
        QVERIFY(store->open(path, true).ok);
        verifyRows(*store, {});
        store->close();
        QCOMPARE(QFileInfo(filePath).size(), qint64{0});
        QVERIFY(store->open(path).ok);
        const auto empty = store->appendBatch({});
        QVERIFY2(empty.ok, empty.error.c_str());
        QCOMPARE(empty.value, std::size_t{0});
        QVERIFY(store->flush().ok);
        QCOMPARE(QFileInfo(filePath).size(), headerSize);
        store->close();

        QVERIFY(store->open(path, true).ok);
        verifyRows(*store, {});
        store->close();
        QVERIFY(store->open(path).ok);
        const auto row = generate(1);
        const auto inserted = store->appendBatch(row);
        QVERIFY2(inserted.ok, inserted.error.c_str());
        QCOMPARE(inserted.value, std::size_t{1});
        QVERIFY(store->flush().ok);
        store->close();
        QVERIFY(store->open(path, true).ok);
        verifyRows(*store, row);
    }

    void roundTripsAcrossBlocksAndBatches_data() {
        QTest::addColumn<int>("blockSize");
        QTest::newRow("256") << 256;
        QTest::newRow("1024") << 1024;
    }

    void roundTripsAcrossBlocksAndBatches() {
        QFETCH(int, blockSize);
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto path = temp.filePath(QStringLiteral("samples.chunk")).toStdString();
        const auto blockLength = static_cast<std::size_t>(blockSize);
        // The fixture interleaves 16 points. Each must span two full blocks and a tail.
        const auto longBatchLength = 16 * 2 * blockLength + 17;
        const auto expected = generate(longBatchLength + 20);
        auto reversed = expected;
        std::reverse(reversed.begin(), reversed.end());
        const std::span<const StoredSample> rows{reversed};
        const std::array batches{rows.first(3), rows.last(longBatchLength), rows.subspan(3, 17)};

        auto writer = makeChunkStore(blockLength);
        QVERIFY(writer->open(path).ok);
        for (const auto batch : batches) {
            const auto inserted = writer->appendBatch(batch);
            QVERIFY2(inserted.ok, inserted.error.c_str());
            QCOMPARE(inserted.value, batch.size());
        }
        verifyRows(*writer, expected);
        QVERIFY(writer->flush().ok);
        writer->close();

        auto reader = makeChunkStore();
        const auto opened = reader->open(path, true);
        QVERIFY2(opened.ok, opened.error.c_str());
        verifyRows(*reader, expected);
        auto ranges = industrial::bench::edgeCases(expected.size());
        ranges.push_back({.point_id = {}, .start_ms = expected[16 * blockLength - 32].sample.ts_ms,
                          .end_ms = expected[16 * blockLength + 32].sample.ts_ms});
        ranges.push_back({.point_id = "point-8", .limit = 23, .device_id = "device-1"});
        ranges.push_back({.point_id = "point-8", .limit = 1, .device_id = "device-0"});
        ranges.push_back({.point_id = {}, .limit = 23, .device_id = "device-0"});
        ranges.push_back({.point_id = {}, .start_ms = 1, .end_ms = 0});
        for (const auto& range : ranges) {
            verifyRows(*reader, reference(expected, range), range);
        }
    }

    void ordersSignedTimesAndUnsignedSequencesAndDeduplicates() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto path = temp.filePath(QStringLiteral("samples.chunk")).toStdString();
        auto store = makeChunkStore();
        QVERIFY(store->open(path).ok);

        auto aLow = generate(1).front();
        aLow.run_id = "a";
        aLow.sample.ts_ms = -10;
        aLow.sample.seq = 1;
        auto aHigh = aLow;
        aHigh.sample.seq = std::numeric_limits<std::uint64_t>::max();
        auto aBoundary = aLow;
        aBoundary.sample.seq = std::uint64_t{1} << 63;
        auto bLow = aLow;
        bLow.run_id = "b";
        auto earlier = aLow;
        earlier.sample.seq = 2;
        earlier.sample.ts_ms = -100;
        auto later = aLow;
        later.sample.seq = 3;
        later.sample.ts_ms = 10;
        auto duplicate = aLow;
        duplicate.sample.ts_ms = 30;
        duplicate.sample.value += 1;

        const std::array firstBatch{later, bLow, aHigh, aLow, duplicate};
        const auto first = store->appendBatch(firstBatch);
        QVERIFY2(first.ok, first.error.c_str());
        QCOMPARE(first.value, std::size_t{4});
        const std::array secondBatch{aBoundary, duplicate, earlier};
        const auto second = store->appendBatch(secondBatch);
        QVERIFY2(second.ok, second.error.c_str());
        QCOMPARE(second.value, std::size_t{2});
        const std::array expected{earlier, aLow, aBoundary, aHigh, bLow, later};
        verifyRows(*store, expected);
        store->close();

        QVERIFY(store->open(path).ok);
        const auto replay = store->appendBatch(firstBatch);
        QVERIFY2(replay.ok, replay.error.c_str());
        QCOMPARE(replay.value, std::size_t{0});
        verifyRows(*store, expected);
        const RangeQuery ties{.point_id = {}, .start_ms = -10, .end_ms = 10, .limit = 2};
        verifyRows(*store, std::array{aHigh, bLow}, ties);
    }

    void queriesEqualBlockBoundariesAndOutOfOrderBlocks() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto path = temp.filePath(QStringLiteral("samples.chunk")).toStdString();
        auto store = makeChunkStore(2);
        QVERIFY(store->open(path).ok);

        const auto base = generate(1).front();
        const auto row = [&](std::int64_t time, std::uint64_t sequence) {
            auto sample = base;
            sample.sample.ts_ms = time;
            sample.sample.seq = sequence;
            return sample;
        };
        const auto before = row(0, 1);
        const auto tie1 = row(5, 2);
        const auto tie2 = row(5, 3);
        const auto tie3 = row(5, 4);
        const auto tie4 = row(5, 5);
        const auto after = row(10, 6);
        for (const auto& block : {std::array{before, tie4}, std::array{tie3, tie1}, std::array{after, tie2}}) {
            const auto result = store->appendBatch(block);
            QVERIFY2(result.ok, result.error.c_str());
            QCOMPARE(result.value, block.size());
        }

        const auto point = base.sample.point_id;
        const RangeQuery ties{.point_id = point, .start_ms = 5, .end_ms = 10};
        verifyRows(*store, std::array{tie1, tie2, tie3, tie4}, ties);
        verifyRows(*store, std::array{before}, {.point_id = point, .start_ms = 0, .end_ms = 5});
        verifyRows(*store, std::array{after}, {.point_id = point, .start_ms = 10, .end_ms = 11});
        auto limited = ties;
        limited.limit = 2;
        verifyRows(*store, std::array{tie3, tie4}, limited);

        const auto lateBefore = row(-2, 7);
        const auto lateTie = row(5, 8);
        const auto result = store->appendBatch(std::array{lateTie, lateBefore});
        QVERIFY2(result.ok, result.error.c_str());
        QCOMPARE(result.value, std::size_t{2});
        QVERIFY(store->flush().ok);
        store->close();
        QVERIFY(store->open(path, true).ok);
        verifyRows(*store, std::array{lateBefore}, {.point_id = point, .start_ms = -2, .end_ms = 0});
        verifyRows(*store, std::array{tie1, tie2, tie3, tie4, lateTie}, ties);
        verifyRows(*store, std::array{tie4, lateTie}, limited);
    }

    void rejectsInvalidRowsAndPointDeviceConflictsAtomically() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto filePath = temp.filePath(QStringLiteral("samples.chunk"));
        const auto path = filePath.toStdString();
        auto store = makeChunkStore();
        QVERIFY(store->open(path).ok);
        auto rows = generate(17);
        const std::span<const StoredSample> committed{rows.data(), 1};
        QVERIFY(store->appendBatch(committed).ok);
        QVERIFY(store->flush().ok);
        const auto before = readFile(filePath);
        QVERIFY(before.size() > headerSize);

        std::array<StoredSample, 8> invalid;
        invalid.fill(rows[2]);
        invalid[0].run_id.clear();
        invalid[1].device_id.clear();
        invalid[2].sample.point_id.clear();
        invalid[3].sample.value = std::numeric_limits<double>::quiet_NaN();
        invalid[4].sample.value = std::numeric_limits<double>::infinity();
        invalid[5].sample.quality = static_cast<SampleQuality>(255);
        invalid[6] = rows[16];
        invalid[6].device_id = "device-1";
        invalid[7].sample.point_id = rows[1].sample.point_id;
        invalid[7].device_id = "device-1";
        for (const auto& badRow : invalid) {
            const auto rejected = store->appendBatch(std::array{rows[1], badRow});
            QVERIFY(!rejected.ok);
            QVERIFY(!rejected.error.empty());
            verifyRows(*store, committed);
            QVERIFY(store->flush().ok);
            QCOMPARE(readFile(filePath), before);
        }

        rows[1].device_id = "device-1";
        const auto recovered = store->appendBatch(std::array{rows[1]});
        QVERIFY2(recovered.ok, recovered.error.c_str());
        QCOMPARE(recovered.value, std::size_t{1});
        verifyRows(*store, std::span{rows}.first(2));
    }

    void permitsOneWriterAndReadOnlySnapshots() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto path = temp.filePath(QStringLiteral("samples.chunk")).toStdString();
        const auto rows = generate(2);
        const std::span<const StoredSample> samples{rows};
        auto writer = makeChunkStore();
        auto secondWriter = makeChunkStore();
        auto firstReader = makeChunkStore();
        auto secondReader = makeChunkStore();
        QVERIFY(writer->open(path).ok);
        QVERIFY(!secondWriter->open(path).ok);
        QVERIFY(writer->appendBatch(samples.first(1)).ok);
        QVERIFY(writer->flush().ok);
        QVERIFY(firstReader->open(path, true).ok);
        QVERIFY(!firstReader->appendBatch(samples.last(1)).ok);
        verifyRows(*firstReader, samples.first(1));

        QVERIFY(writer->appendBatch(samples.last(1)).ok);
        QVERIFY(writer->flush().ok);
        QVERIFY(secondReader->open(path, true).ok);
        verifyRows(*secondReader, samples);
        verifyRows(*firstReader, samples.first(1));
        writer->close();
        QVERIFY(secondWriter->open(path).ok);
        verifyRows(*secondWriter, samples);
    }

    void hidesUnfinishedTail_data() {
        QTest::addColumn<TailCut>("cut");
        QTest::newRow("batch-header") << TailCut::Header;
        QTest::newRow("batch-data") << TailCut::Data;
        QTest::newRow("batch-commit") << TailCut::Commit;
    }

    void hidesUnfinishedTail() {
        QFETCH(TailCut, cut);
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto filePath = temp.filePath(QStringLiteral("samples.chunk"));
        const auto path = filePath.toStdString();
        const auto rows = generate(800);
        const std::span<const StoredSample> samples{rows};
        const auto committed = samples.first(8);
        auto store = makeChunkStore();
        QVERIFY(store->open(path).ok);
        QVERIFY(store->appendBatch(committed).ok);
        QVERIFY(store->flush().ok);
        const auto firstEnd = QFileInfo(filePath).size();
        QVERIFY(firstEnd > headerSize);
        QVERIFY(store->appendBatch(samples.subspan(committed.size())).ok);
        QVERIFY(store->flush().ok);
        store->close();

        const auto complete = readFile(filePath);
        const auto batchSize = complete.size() - firstEnd;
        QVERIFY(batchSize > 3);
        qint64 tailEnd = firstEnd + 1;
        if (cut == TailCut::Data) {
            tailEnd = firstEnd + batchSize / 2;
        } else if (cut == TailCut::Commit) {
            tailEnd = complete.size() - 1;
        }
        QFile file(filePath);
        QVERIFY(file.open(QIODevice::ReadWrite));
        QVERIFY(file.resize(tailEnd));
        file.close();
        const auto truncated = complete.left(static_cast<qsizetype>(tailEnd));
        const auto readOnly = store->open(path, true);
        QVERIFY2(readOnly.ok, readOnly.error.c_str());
        verifyRows(*store, committed);
        store->close();
        QCOMPARE(readFile(filePath), truncated);
        const auto snapshots = std::make_shared<industrial::storage::ChunkSnapshots>();
        store = makeChunkStore(256, snapshots);
        const auto writable = store->open(path);
        QVERIFY2(writable.ok, writable.error.c_str());
        const auto tail = QString::fromStdString(snapshots->recoveryPath());
        QVERIFY(tail.startsWith(filePath + ".tail-"));
        QCOMPARE(readFile(tail), truncated.mid(firstEnd));
        QCOMPARE(readFile(filePath), complete.left(firstEnd));
        verifyRows(*store, committed);
        const auto retry = store->appendBatch(samples);
        QVERIFY2(retry.ok, retry.error.c_str());
        QCOMPARE(retry.value, samples.size() - committed.size());
        store->close();
        QVERIFY(store->open(path, true).ok);
        verifyRows(*store, rows);
        QCOMPARE(readFile(tail), truncated.mid(firstEnd));
    }

    void rejectsCorruptHeaderAndCompleteBatch_data() {
        QTest::addColumn<bool>("header");
        QTest::newRow("file-header") << true;
        QTest::newRow("complete-batch") << false;
    }

    void rejectsCorruptHeaderAndCompleteBatch() {
        QFETCH(bool, header);
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto filePath = temp.filePath(QStringLiteral("samples.chunk"));
        const auto path = filePath.toStdString();
        auto store = makeChunkStore();
        QVERIFY(store->open(path).ok);
        QVERIFY(store->appendBatch(generate(800)).ok);
        QVERIFY(store->flush().ok);
        store->close();
        auto bytes = readFile(filePath);
        QVERIFY(bytes.size() > headerSize);
        const auto offset = static_cast<qsizetype>(header ? 0 : headerSize + (bytes.size() - headerSize) / 2);
        bytes[offset] = static_cast<char>(bytes.at(offset) ^ 1);
        QFile file(filePath);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(bytes), static_cast<qint64>(bytes.size()));
        file.close();
        for (const bool readOnly : {true, false}) {
            const auto rejected = store->open(path, readOnly);
            QVERIFY(!rejected.ok);
            QVERIFY(!rejected.error.empty());
            QCOMPARE(readFile(filePath), bytes);
        }
    }
};

QTEST_GUILESS_MAIN(ChunkStoreTests)
#include "chunk_store_tests.moc"
