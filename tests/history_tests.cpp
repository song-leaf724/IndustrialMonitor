#include "history_dialog.h"
#include "industrial/storage/sample_store.h"

#include <QCheckBox>
#include <QDateTimeEdit>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QSemaphore>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QThreadPool>
#include <QtConcurrent/QtConcurrentRun>
#include <QtTest/QtTest>

#include <cmath>

using industrial::core::SampleQuality;
using industrial::storage::exportSqliteCsv;
using industrial::storage::makeSqliteStore;
using industrial::storage::RangeQuery;
using industrial::storage::StoredSample;

namespace {
constexpr qint64 startTime = 1730000000000;

auto seedHistory(const QString& path) {
    auto store = makeSqliteStore();
    const auto opened = store->open(path.toStdString());
    if (!opened.ok) {
        return industrial::storage::Result<std::size_t>::failure(opened.error);
    }
    std::vector<StoredSample> rows;
    for (std::uint64_t i = 0; i < 260; ++i) {
        rows.push_back({"run", "node-a", {"point-a", startTime + static_cast<qint64>(i), i, 10.5},
                        "Temperature", "C"});
    }
    rows.push_back({"run", "node-a", {"extra-a", startTime + 260, 260, 20.5}, "Pressure", "Pa"});
    rows.push_back({"run", "node-b", {"point-b", startTime + 261, 261, 30.5}, "Memory", "MB"});
    return store->appendBatch(rows);
}
}

class HistoryTests final : public QObject {
    Q_OBJECT

private slots:
    void limitsDisplayAndFiltersByNodePointAndTime() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto path = temp.filePath(QStringLiteral("history.sqlite"));
        const auto seeded = seedHistory(path);
        QVERIFY2(seeded.ok, seeded.error.c_str());

        HistoryDialog dialog(path);
        auto* table = dialog.findChild<QTableWidget*>("historyTable");
        auto* query = dialog.findChild<QPushButton*>("historyQueryButton");
        auto* node = dialog.findChild<QLineEdit*>("historyDeviceInput");
        auto* point = dialog.findChild<QLineEdit*>("historyPointInput");
        auto* time = dialog.findChild<QCheckBox*>("historyTimeFilter");
        auto* start = dialog.findChild<QDateTimeEdit*>("historyStartInput");
        auto* end = dialog.findChild<QDateTimeEdit*>("historyEndInput");
        auto* status = dialog.findChild<QLabel*>("historyStatus");
        QVERIFY(table && query && node && point && time && start && end && status);
        QVERIFY(!time->isChecked());
        QTRY_COMPARE(table->rowCount(), 200);
        QCOMPARE(table->item(0, 6)->text(), QStringLiteral("261"));
        QCOMPARE(table->item(199, 6)->text(), QStringLiteral("62"));

        node->setText(QStringLiteral("node-a"));
        time->setChecked(true);
        start->setDateTime(QDateTime::fromMSecsSinceEpoch(startTime + 258));
        end->setDateTime(QDateTime::fromMSecsSinceEpoch(startTime + 262));
        query->click();
        QTRY_COMPARE(table->rowCount(), 3);
        QCOMPARE(table->item(0, 2)->text(), QStringLiteral("extra-a"));

        point->setText(QStringLiteral("point-a"));
        query->click();
        QTRY_COMPARE(table->rowCount(), 2);
        QCOMPARE(table->item(0, 6)->text(), QStringLiteral("259"));
        QCOMPARE(table->item(1, 6)->text(), QStringLiteral("258"));

        end->setDateTime(QDateTime::fromMSecsSinceEpoch(startTime + 259));
        query->click();
        QTRY_COMPARE(table->rowCount(), 1);
        QCOMPARE(table->item(0, 6)->text(), QStringLiteral("258"));

        end->setDateTime(start->dateTime());
        query->click();
        QCOMPARE(table->rowCount(), 0);
        QVERIFY(status->text().contains(QStringLiteral("开始时间必须早于结束时间")));
    }

    void editingFiltersDiscardsOutstandingQuery() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto path = temp.filePath(QStringLiteral("history.sqlite"));
        const auto seeded = seedHistory(path);
        QVERIFY2(seeded.ok, seeded.error.c_str());

        auto* pool = QThreadPool::globalInstance();
        const auto previousThreadCount = pool->maxThreadCount();
        pool->setMaxThreadCount(1);
        QSemaphore releaseWorker;
        const auto restore = qScopeGuard([&] {
            releaseWorker.release();
            pool->waitForDone();
            pool->setMaxThreadCount(previousThreadCount);
        });
        auto blocker = QtConcurrent::run([&] { releaseWorker.acquire(); });

        HistoryDialog dialog(path);
        auto* table = dialog.findChild<QTableWidget*>("historyTable");
        auto* point = dialog.findChild<QLineEdit*>("historyPointInput");
        auto* query = dialog.findChild<QPushButton*>("historyQueryButton");
        auto* status = dialog.findChild<QLabel*>("historyStatus");
        QVERIFY(table && point && query && status);
        QVERIFY(!query->isEnabled());
        point->setText(QStringLiteral("point-b"));
        QVERIFY(query->isEnabled());
        const auto editedStatus = status->text();

        releaseWorker.release();
        blocker.waitForFinished();
        QVERIFY(pool->waitForDone(5000));
        QCoreApplication::processEvents();
        QCOMPARE(table->rowCount(), 0);
        QCOMPARE(status->text(), editedStatus);

        query->click();
        QTRY_COMPARE(table->rowCount(), 1);
        QCOMPARE(table->item(0, 2)->text(), QStringLiteral("point-b"));
    }

    void csvExportsRawRowsBeyondDisplayLimit() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto dbPath = temp.filePath(QStringLiteral("history.sqlite"));
        const auto csvPath = temp.filePath(QStringLiteral("history.csv"));
        const auto seeded = seedHistory(dbPath);
        QVERIFY2(seeded.ok, seeded.error.c_str());
        auto writer = makeSqliteStore();
        const auto opened = writer->open(dbPath.toStdString());
        QVERIFY2(opened.ok, opened.error.c_str());
        const auto precise = std::nextafter(1.0, 2.0);
        const StoredSample special{"run,\"raw\"", "node-a",
            {"special,point", startTime + 262, std::numeric_limits<std::uint64_t>::max(),
             precise, SampleQuality::Stale}, "温度,\"传感器\"\r\n二行", "unit\nline"};
        const auto inserted = writer->appendBatch(std::span(&special, 1));
        QVERIFY2(inserted.ok, inserted.error.c_str());

        RangeQuery range;
        range.start_ms = startTime;
        range.end_ms = startTime + 263;
        range.device_id = "node-a";
        range.limit = 200;
        const auto result = exportSqliteCsv(dbPath.toStdString(), range, csvPath.toStdString());
        QVERIFY2(result.ok, result.error.c_str());
        QCOMPARE(result.value, std::size_t{262});

        QFile csv(csvPath);
        QVERIFY(csv.open(QIODevice::ReadOnly));
        QByteArray expected = "ts_ms,device_id,point_id,label,value,unit,quality,run_id,seq\r\n";
        for (qint64 i = 0; i < 260; ++i) {
            expected += QByteArray::number(startTime + i) + ",node-a,point-a,Temperature,10.5,C,0,run,"
                + QByteArray::number(i) + "\r\n";
        }
        expected += QByteArray::number(startTime + 260) + ",node-a,extra-a,Pressure,20.5,Pa,0,run,260\r\n";
        expected += QByteArray::number(startTime + 262)
            + ",node-a,\"special,point\",\"温度,\"\"传感器\"\"\r\n二行\""
              ",1.0000000000000002,\"unit\nline\",2,\"run,\"\"raw\"\"\",18446744073709551615\r\n";
        QCOMPARE(csv.readAll(), expected);
        csv.close();

        range.point_id = "point-a";
        range.start_ms = startTime + 10;
        range.end_ms = startTime + 11;
        const auto filtered = exportSqliteCsv(dbPath.toStdString(), range, csvPath.toStdString());
        QVERIFY2(filtered.ok, filtered.error.c_str());
        QCOMPARE(filtered.value, std::size_t{1});
        QVERIFY(csv.open(QIODevice::ReadOnly));
        QVERIFY(csv.readAll().endsWith(",node-a,point-a,Temperature,10.5,C,0,run,10\r\n"));
    }

    void canceledOrFailedExportPreservesDestination() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto dbPath = temp.filePath(QStringLiteral("history.sqlite"));
        const auto csvPath = temp.filePath(QStringLiteral("history.csv"));
        const auto otherPath = temp.filePath(QStringLiteral("new.csv"));
        const auto badDbPath = temp.filePath(QStringLiteral("invalid.sqlite"));
        const auto seeded = seedHistory(dbPath);
        QVERIFY2(seeded.ok, seeded.error.c_str());
        QFile existing(csvPath);
        QVERIFY(existing.open(QIODevice::WriteOnly));
        QCOMPARE(existing.write("existing"), qint64{8});
        existing.close();
        QFile badDb(badDbPath);
        QVERIFY(badDb.open(QIODevice::WriteOnly));
        QCOMPARE(badDb.write("invalid"), qint64{7});
        badDb.close();

        std::stop_source stop;
        stop.request_stop();
        QVERIFY(!exportSqliteCsv(dbPath.toStdString(), {}, csvPath.toStdString(), stop.get_token()).ok);
        QVERIFY(!exportSqliteCsv(badDbPath.toStdString(), {}, csvPath.toStdString()).ok);
        QVERIFY(!exportSqliteCsv(badDbPath.toStdString(), {}, otherPath.toStdString()).ok);
        QVERIFY(!QFileInfo::exists(otherPath));
        QVERIFY(existing.open(QIODevice::ReadOnly));
        QCOMPARE(existing.readAll(), QByteArray("existing"));
        for (const auto* suffix : {"", "-wal", "-shm", "-journal"}) {
            const auto target = dbPath.toStdString() + suffix;
            QVERIFY(!exportSqliteCsv(dbPath.toStdString(), {}, target).ok);
        }
    }
};

QTEST_MAIN(HistoryTests)
#include "history_tests.moc"
