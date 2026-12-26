#include "industrial/storage/storage_config.h"
#include "workload.h"

#include <QFile>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <algorithm>
#include <future>

using namespace industrial::storage;
using industrial::bench::sameRows;

namespace {
QByteArray contents(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}
}

class StorageTests final : public QObject {
    Q_OBJECT
private slots:
    void compareFixedQueriesAndExports() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto path = dir.filePath("dual.db").toStdString();
        const StorageConfig sqlite{path};
        const StorageConfig chunk{path, Backend::Chunk, std::make_shared<ChunkSnapshots>()};
        const auto rows = industrial::bench::generate(32768);
        auto first = makeStore(sqlite);
        auto second = makeStore(chunk);
        // Leave gaps, then fill them out of order to exercise the overlap fallback.
        for (auto* store : {first.get(), second.get()}) {
            const auto file = store == first.get() ? path : chunk.samplePath();
            QVERIFY(store->open(file).ok);
            for (std::size_t j = 0; j < 128; ++j) {
                const auto batch = std::span(rows).subspan((j * 37 % 128) * 256, 256);
                const auto r = store->appendBatch(batch);
                QVERIFY2(r.ok, r.error.c_str());
                QCOMPARE(r.value, batch.size());
            }
            store->close();
            QVERIFY(store->open(file, true).ok);
        }
        const auto one = industrial::bench::queries(rows.size(), true, 100);
        const auto many = industrial::bench::queries(rows.size(), false, 100);
        for (std::size_t i = 0; i < 100; ++i) {
            for (auto range : {one[i], many[i]}) {
                if (i % 3 == 1) range.limit = 11;
                if (i % 5 == 2) range.device_id = "device-1";
                const auto a = first->queryRange(range);
                const auto b = second->queryRange(range);
                QVERIFY2(a.ok, a.error.c_str());
                QVERIFY2(b.ok, b.error.c_str());
                QVERIFY(sameRows(a.value, b.value));
                QVERIFY(sameRows(b.value, industrial::bench::reference(rows, range)));
            }
        }

        const auto left = dir.filePath("left.csv");
        const auto right = dir.filePath("right.csv");
        RangeQuery all;
        all.limit = 200;
        const auto a = exportHistoryCsv(sqlite, all, left.toStdString());
        const auto b = exportHistoryCsv(chunk, all, right.toStdString());
        QVERIFY2(a.ok, a.error.c_str());
        QVERIFY2(b.ok, b.error.c_str());
        QCOMPARE(a.value, rows.size());
        QCOMPARE(b.value, rows.size());
        QVERIFY(!contents(left).isEmpty() && contents(left) == contents(right));
        for (const auto* suffix : {"", "-wal", "-shm", ".imc", ".imc.lock"})
            QVERIFY(!exportHistoryCsv(chunk, {}, path + suffix).ok);
        std::stop_source cancel;
        int visited = 0;
        const auto stopped = visitChunkRange(chunk.samplePath(), chunk.snapshots, {},
            [&](const StoredSample&) {
                if (++visited == 10) cancel.request_stop();
                return true;
            }, cancel.get_token());
        QVERIFY(stopped.ok && !stopped.value);
        QCOMPARE(visited, 10);
    }

    void sharedSnapshotsAndConcurrentPublish() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const StorageConfig config{dir.filePath("live.db").toStdString(), Backend::Chunk,
                                   std::make_shared<ChunkSnapshots>()};
        const auto rows = industrial::bench::generate(4096);
        const auto append = [&](SampleStore& writer, std::size_t start) {
            const auto r = writer.appendBatch(std::span(rows).subspan(start, 128));
            return r.ok && r.value == 128;
        };
        auto writer = makeStore(config);
        QVERIFY(writer->open(config.samplePath()).ok);
        QVERIFY(append(*writer, 0));
        auto old = makeStore(config);
        QVERIFY(old->open(config.samplePath(), true).ok);
        auto reader = std::async(std::launch::async, [&] {
            std::size_t previous = 128;
            for (int i = 0; i < 20; ++i) {
                auto current = makeStore(config);
                if (!current->open(config.samplePath(), true).ok) return false;
                auto result = current->queryRange({});
                const auto n = result.value.size();
                if (!result.ok || n < previous || n > rows.size() || n % 128 ||
                    !sameRows(result.value, std::span(rows).first(n))) return false;
                previous = n;
            }
            return true;
        });
        for (std::size_t i = 128; i < rows.size(); i += 128) QVERIFY(append(*writer, i));
        QVERIFY(reader.get());
        writer->close();
        const auto snapshot = old->queryRange({});
        QVERIFY(snapshot.ok && sameRows(snapshot.value, std::span(rows).first(128)));
        auto reopened = makeStore(config);
        QVERIFY(reopened->open(config.samplePath(), true).ok);
        const auto all = reopened->queryRange({});
        QVERIFY(all.ok && sameRows(all.value, rows));
    }

    void prunesUnrelatedBlocksButChecksSelectedBlock() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto file = dir.filePath("prune.imc");
        auto snapshots = std::make_shared<ChunkSnapshots>();
        auto writer = makeChunkStore(1, snapshots);
        QVERIFY(writer->open(file.toStdString()).ok);
        auto rows = industrial::bench::generate(4096);
        for (auto& row : rows) row.sample.ts_ms = static_cast<std::int64_t>(row.sample.seq);
        QVERIFY(writer->appendBatch(rows).ok);
        // Damage the last block after publication. A full rescan would now fail.
        QFile bytes(file);
        QVERIFY(bytes.open(QIODevice::ReadWrite));
        const auto pos = bytes.size() - 13;
        QVERIFY(bytes.seek(pos));
        char value;
        QVERIFY(bytes.getChar(&value));
        QVERIFY(bytes.seek(pos) && bytes.putChar(static_cast<char>(value ^ 1)));
        bytes.close();
        auto reader = makeChunkStore(256, snapshots);
        QVERIFY(reader->open(file.toStdString(), true).ok);
        const auto& last = rows.back().sample;
        RangeQuery range{last.point_id, rows.front().sample.ts_ms, last.ts_ms};
        const auto early = reader->queryRange(range);
        QVERIFY2(early.ok, early.error.c_str());
        QVERIFY(sameRows(early.value, industrial::bench::reference(rows, range)));
        ++range.end_ms;
        QVERIFY(!reader->queryRange(range).ok);
        reader->close();
        writer->close();
        QVERIFY(!reader->open(file.toStdString(), true).ok);
    }
};

QTEST_GUILESS_MAIN(StorageTests)
#include "storage_tests.moc"
