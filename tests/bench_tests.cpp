#include "workload.h"
#include "runner.h"

#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <array>
#include <limits>
#include <stdexcept>

#ifndef QVERIFY_THROWS_EXCEPTION
#define QVERIFY_THROWS_EXCEPTION(type, expr) QVERIFY_EXCEPTION_THROWN(expr, type)
#endif

using namespace industrial;

namespace {

bench::StoredSample row(const char* run, const char* device, const char* point,
                        std::int64_t timestamp, std::uint64_t sequence) {
    return {
        .run_id = run,
        .device_id = device,
        .sample = {.point_id = point, .ts_ms = timestamp, .seq = sequence},
        .label = point,
        .unit = "bar",
    };
}

} // namespace

class BenchTests final : public QObject {
    Q_OBJECT

private slots:
    void generatesDeterministicRows() {
        QCOMPARE(bench::seed, std::uint32_t{724});
        const auto rows = bench::generate(2048);
        QCOMPARE(rows.size(), std::size_t{2048});
        QVERIFY(bench::sameRows(rows, bench::generate(rows.size())));
        QVERIFY(bench::generate(0).empty());

        const std::array golden{
            bench::StoredSample{
                .run_id = "bench",
                .device_id = "device-0",
                .sample = {.point_id = "point-0", .ts_ms = 1700000000000, .seq = 0, .value = 136.046875},
                .label = "Point 0",
                .unit = "bar",
            },
            bench::StoredSample{
                .run_id = "bench",
                .device_id = "device-0",
                .sample = {.point_id = "point-1", .ts_ms = 1700000000000, .seq = 1, .value = -139.75},
                .label = "Point 1",
                .unit = "bar",
            },
        };
        QVERIFY(bench::sameRows(std::span(rows).first(golden.size()), golden));
        QCOMPARE(rows[15].device_id, std::string("device-1"));
        QCOMPARE(rows[15].sample.ts_ms, rows[0].sample.ts_ms);
        QCOMPARE(rows[16].sample.ts_ms - rows[0].sample.ts_ms, std::int64_t{1000});
        QCOMPARE(rows[1600].sample.point_id, rows[1584].sample.point_id);
        QCOMPARE(rows[1600].sample.ts_ms, rows[1584].sample.ts_ms);
        QVERIFY(rows[1600].sample.seq > rows[1584].sample.seq);
    }

    void generatesSixtySecondQueries() {
        const auto rows = bench::generate(1000); // a partial last frame must not truncate a query
        const auto single = bench::queries(rows.size(), true, 20);
        const auto multi = bench::queries(rows.size(), false, 20);
        const auto repeat = bench::queries(rows.size(), true, 20);
        QCOMPARE(single.size(), std::size_t{20});
        QCOMPARE(multi.size(), single.size());
        QCOMPARE(repeat.size(), single.size());
        bool variedStart = false;
        bool variedPoint = false;
        for (std::size_t i = 0; i < single.size(); ++i) {
            QCOMPARE(single[i].end_ms - single[i].start_ms, std::int64_t{60000});
            QCOMPARE(single[i].start_ms, repeat[i].start_ms);
            QCOMPARE(single[i].point_id, repeat[i].point_id);
            QCOMPARE(multi[i].start_ms, single[i].start_ms);
            QCOMPARE(multi[i].end_ms, single[i].end_ms);
            QVERIFY(multi[i].point_id.empty());
            QVERIFY(!single[i].point_id.empty());
            const auto onePoint = bench::reference(rows, single[i]);
            const auto allPoints = bench::reference(rows, multi[i]);
            QCOMPARE(onePoint.size(), std::size_t{60});
            QCOMPARE(allPoints.size(), std::size_t{960});
            variedStart |= single[i].start_ms != single.front().start_ms;
            variedPoint |= single[i].point_id != single.front().point_id;
        }
        QVERIFY(variedStart);
        QVERIFY(variedPoint);
    }

    void selectsHalfOpenRangesAndNewestTies() {
        constexpr auto upperHalf = std::uint64_t{1} << 63;
        constexpr auto maxSeq = std::numeric_limits<std::uint64_t>::max();
        const std::array rows{
            row("z", "d1", "p1", 9, maxSeq),
            row("a", "d0", "p0", 10, upperHalf - 1),
            row("a", "d1", "p1", 10, upperHalf),
            row("a", "d0", "p0", 10, maxSeq),
            row("b", "d0", "p0", 10, 0),
            row("b", "d1", "p1", 10, 1),
            row("a", "d0", "p0", 11, 0),
        };
        const auto window = std::span(rows).subspan(1, 5);
        QVERIFY(bench::sameRows(bench::reference(rows, {.start_ms = 10, .end_ms = 11}), window));
        QVERIFY(bench::reference(rows, {.start_ms = 11, .end_ms = 10}).empty());
        QVERIFY(bench::reference(rows, {.start_ms = 12, .end_ms = 13}).empty());

        const auto limited = bench::reference(rows, {.start_ms = 10, .end_ms = 11, .limit = 3});
        QVERIFY(bench::sameRows(limited, window.last(3)));
        const auto device = bench::reference(rows, {
            .start_ms = 10, .end_ms = 11, .limit = 2, .device_id = "d0",
        });
        QVERIFY(bench::sameRows(device, std::span(rows).subspan(3, 2)));
        QVERIFY(bench::reference(rows, {.point_id = "p0", .device_id = "d1"}).empty());
        auto changed = limited;
        changed.back().unit = "psi";
        QVERIFY(!bench::sameRows(limited, changed));
    }

    void nearestRankAndPartialBatch() {
        QCOMPARE(bench::percentile({10, 1, 2, 3}, .5), 2.0);
        QCOMPARE(bench::percentile({10, 1, 2, 3}, .95), 10.0);
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, bench::percentile({}, .5));
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto path = temp.filePath("trial.db").toStdString();
        const auto rows = bench::generate(8193);
        const auto r = bench::run(path, rows, 500, 4);
        QCOMPARE(r.verified, rows.size());
        QCOMPARE(r.commit_ms.size(), std::size_t{17});
        QCOMPARE(r.single_ms.size(), std::size_t{4});
        QCOMPARE(r.multi_ms.size(), std::size_t{4});
        QVERIFY(r.db_bytes > 0 && r.wal_bytes > 0);
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, bench::run(path, rows, 500, 4));
        const auto chunks = bench::run(path, rows, 500, 4, storage::Backend::Chunk);
        QCOMPARE(chunks.verified, rows.size());
        QCOMPARE(chunks.commit_ms.size(), std::size_t{17});
        QVERIFY(chunks.db_bytes > 0 && chunks.wal_bytes == 0);
    }

    void matchesSqliteAfterReopen() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto path = temp.filePath(QStringLiteral("bench.sqlite")).toStdString();
        const auto rows = bench::generate(2048);
        auto store = storage::makeSqliteStore();
        const auto opened = store->open(path);
        QVERIFY2(opened.ok, opened.error.c_str());
        const auto inserted = store->appendBatch(rows);
        QVERIFY2(inserted.ok, inserted.error.c_str());
        QCOMPARE(inserted.value, rows.size());
        store->close();
        const auto reopened = store->open(path, true);
        QVERIFY2(reopened.ok, reopened.error.c_str());

        const std::array rangeSets{
            bench::edgeCases(rows.size()),
            bench::queries(rows.size(), true, 6),
            bench::queries(rows.size(), false, 6),
        };
        for (const auto& ranges : rangeSets) {
            for (const auto& range : ranges) {
                const auto expected = bench::reference(rows, range);
                const auto actual = store->queryRange(range);
                QVERIFY2(actual.ok, actual.error.c_str());
                QVERIFY(bench::sameRows(actual.value, expected));
            }
        }
    }
};

QTEST_GUILESS_MAIN(BenchTests)
#include "bench_tests.moc"
