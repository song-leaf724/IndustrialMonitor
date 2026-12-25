#include "industrial/storage/alarm_store.h"
#include "industrial/storage/sample_store.h"

#include <QFileInfo>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <array>

using industrial::alarms::AlarmEvent;
using industrial::storage::AlarmStore;
using industrial::storage::loadAlarms;
using industrial::storage::makeSqliteStore;
using industrial::storage::StoredSample;

namespace {

constexpr auto pointId = "node-a.gpu0.temp";
constexpr auto deviceId = "node-a";
constexpr auto label = "温度";
constexpr auto unit = "℃";

AlarmEvent makeEvent(std::int64_t id, std::int64_t start) {
    return {.event_id = id, .point_id = pointId, .rule_id = "gpu_overheat", .start_ms = start,
            .end_ms = {}, .peak = 90.5, .ack_ms = {}, .reason = {}};
}

} // namespace

class AlarmStoreTests final : public QObject {
    Q_OBJECT

private slots:
    void restoresUpdatesAndKeepsFirstAcknowledgement() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto path = temp.filePath(QStringLiteral("alarms.sqlite")).toStdString();
        auto samples = makeSqliteStore();
        const auto initialized = samples->open(path);
        QVERIFY2(initialized.ok, initialized.error.c_str());

        auto event = makeEvent(1, 1000);
        {
            AlarmStore alarms;
            const auto opened = alarms.start(path);
            QVERIFY2(opened.ok, opened.error.c_str());
            QVERIFY(alarms.enqueue(event, deviceId, label, unit));
            event.ack_ms = 1200;
            QVERIFY(alarms.enqueue(event, deviceId, label, unit));
        }

        const auto active = loadAlarms(path, 1);
        QVERIFY2(active.ok, active.error.c_str());
        QCOMPARE(active.value.size(), std::size_t{1});
        QVERIFY(!active.value.front().end_ms);
        QVERIFY(active.value.front().ack_ms);
        QCOMPARE(*active.value.front().ack_ms, std::int64_t{1200});

        AlarmStore restarted;
        const auto reopened = restarted.start(path);
        QVERIFY2(reopened.ok, reopened.error.c_str());
        auto closed = event;
        closed.end_ms = 1500;
        closed.peak = 97.25;
        closed.reason = "已恢复";
        closed.ack_ms.reset();
        QVERIFY(restarted.enqueue(closed, deviceId, label, unit));
        event.ack_ms = 1400;
        QVERIFY(restarted.enqueue(event, deviceId, label, unit));
        QVERIFY(restarted.enqueue(makeEvent(2, 1000), deviceId, label, unit));
        QVERIFY(restarted.enqueue(makeEvent(3, 2000), deviceId, label, unit));
        restarted.stop();
        QVERIFY2(restarted.error().empty(), restarted.error().c_str());

        const auto loaded = loadAlarms(path, 0);
        QVERIFY2(loaded.ok, loaded.error.c_str());
        QCOMPARE(loaded.value.size(), std::size_t{3});
        QCOMPARE(loaded.value[0].event_id, std::int64_t{3});
        QCOMPARE(loaded.value[1].event_id, std::int64_t{2});
        const auto& restored = loaded.value[2];
        QCOMPARE(restored.event_id, std::int64_t{1});
        QCOMPARE(restored.point_id, closed.point_id);
        QCOMPARE(restored.rule_id, closed.rule_id);
        QCOMPARE(restored.start_ms, closed.start_ms);
        QCOMPARE(restored.peak, closed.peak);
        QCOMPARE(restored.reason, closed.reason);
        QVERIFY(restored.end_ms);
        QCOMPARE(*restored.end_ms, std::int64_t{1500});
        QVERIFY(restored.ack_ms);
        QCOMPARE(*restored.ack_ms, std::int64_t{1200});

        const auto limited = loadAlarms(path, 2);
        QVERIFY2(limited.ok, limited.error.c_str());
        QCOMPARE(limited.value.size(), std::size_t{2});
        QCOMPARE(limited.value.back().event_id, std::int64_t{2});
    }

    void registersPointBeforeFirstSampleWithoutOverwritingMetadata() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto path = temp.filePath(QStringLiteral("alarms.sqlite")).toStdString();
        auto samples = makeSqliteStore();
        QVERIFY(samples->open(path).ok);

        AlarmStore alarms;
        QVERIFY(alarms.start(path).ok);
        QVERIFY(alarms.enqueue(makeEvent(1, 1000), deviceId, label, unit));
        alarms.stop();
        QVERIFY2(alarms.error().empty(), alarms.error().c_str());
        const auto loaded = loadAlarms(path, 0);
        QVERIFY2(loaded.ok, loaded.error.c_str());
        QCOMPARE(loaded.value.size(), std::size_t{1});

        const std::array batch{StoredSample{
            .run_id = "run",
            .device_id = deviceId,
            .sample = {.point_id = pointId, .ts_ms = 1000, .seq = 1, .value = 90.5},
            .label = label,
            .unit = unit,
        }};
        const auto written = samples->appendBatch(batch);
        QVERIFY2(written.ok, written.error.c_str());
        QVERIFY(alarms.start(path).ok);
        QVERIFY(alarms.enqueue(makeEvent(2, 2000), deviceId, "替代名称", "K"));
        alarms.stop();
        QVERIFY2(alarms.error().empty(), alarms.error().c_str());
        const auto rows = samples->queryRange({});
        QVERIFY2(rows.ok, rows.error.c_str());
        QCOMPARE(rows.value.size(), std::size_t{1});
        QCOMPARE(rows.value.front().label, std::string(label));
        QCOMPARE(rows.value.front().unit, std::string(unit));
    }

    void reportsMissingDatabaseAndRejectsWrongDevice() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto qtPath = temp.filePath(QStringLiteral("alarms.sqlite"));
        const auto path = qtPath.toStdString();
        AlarmStore alarms;
        QVERIFY(!loadAlarms(path, 0).ok);
        QVERIFY(!alarms.start(path).ok);
        QVERIFY(!alarms.error().empty());
        QVERIFY(!QFileInfo::exists(qtPath));

        auto samples = makeSqliteStore();
        QVERIFY(samples->open(path).ok);
        QVERIFY(alarms.start(path).ok);
        QVERIFY(alarms.enqueue(makeEvent(1, 1000), deviceId, label, unit));
        alarms.stop();
        QVERIFY2(alarms.error().empty(), alarms.error().c_str());

        QVERIFY(alarms.start(path).ok);
        QVERIFY(alarms.enqueue(makeEvent(2, 1500), "other-device", label, unit));
        QVERIFY(alarms.enqueue(makeEvent(3, 2000), deviceId, label, unit));
        alarms.stop();
        QVERIFY2(alarms.error().find(pointId) != std::string::npos, alarms.error().c_str());
        const auto rows = loadAlarms(path, 0);
        QVERIFY2(rows.ok, rows.error.c_str());
        QCOMPARE(rows.value.size(), std::size_t{2});
        QCOMPARE(rows.value.front().event_id, std::int64_t{3});
        QCOMPARE(rows.value.back().event_id, std::int64_t{1});
    }
};

QTEST_GUILESS_MAIN(AlarmStoreTests)
#include "alarm_store_tests.moc"
