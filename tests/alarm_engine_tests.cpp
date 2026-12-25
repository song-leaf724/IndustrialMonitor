#include "industrial/alarms/alarm_engine.h"

#include <QtTest/QtTest>

using industrial::alarms::AlarmEngine;
using industrial::alarms::GpuSample;

class AlarmEngineTests final : public QObject {
    Q_OBJECT

private slots:
    void temperatureSpikeAndHysteresis() {
        std::int64_t nextId = 1;
        AlarmEngine engine("WSL.gpu0", [&] { return nextId++; });
        GpuSample sample;
        sample.temp = 92.0;
        QVERIFY(engine.update(sample, 0, 10'000).empty());
        sample.temp = 79.9;
        QVERIFY(engine.update(sample, 2'999, 12'999).empty());
        sample.temp = 80.0;
        QVERIFY(engine.update(sample, 3'000, 13'000).empty());
        QVERIFY(engine.update(sample, 5'999, 15'999).empty());

        auto changes = engine.update(sample, 6'000, 16'000);
        QCOMPARE(changes.size(), 1u);
        const auto started = changes.front();
        QCOMPARE(started.event_id, 1);
        QVERIFY(started.point_id == "WSL.gpu0.temp");
        QVERIFY(started.rule_id == "overheat");
        QCOMPARE(started.start_ms, 16'000);
        QCOMPARE(started.peak, 80.0);
        QVERIFY(!started.end_ms && !started.ack_ms && started.reason.empty());
        QVERIFY(engine.update(sample, 6'001, 16'001).empty());

        sample.temp = 91.0;
        changes = engine.update(sample, 7'000, 17'000);
        QCOMPARE(changes.size(), 1u);
        QCOMPARE(changes.front().event_id, started.event_id);
        QCOMPARE(changes.front().peak, 91.0);

        sample.temp = 75.0;
        QVERIFY(engine.update(sample, 8'000, 18'000).empty());
        sample.temp = 75.1;
        QVERIFY(engine.update(sample, 12'999, 22'999).empty());
        sample.temp = 75.0;
        QVERIFY(engine.update(sample, 13'000, 23'000).empty());
        QVERIFY(engine.update(sample, 17'999, 27'999).empty());

        changes = engine.update(sample, 18'000, 28'000);
        QCOMPARE(changes.size(), 1u);
        QCOMPARE(changes.front().event_id, started.event_id);
        QCOMPARE(changes.front().end_ms.value_or(-1), 28'000);
        QCOMPARE(changes.front().peak, 91.0);
        QVERIFY(changes.front().reason == "已恢复");
        QVERIFY(engine.update(sample, 19'000, 29'000).empty());
    }

    void memoryAndIdleHaveIndependentTimers() {
        std::int64_t nextId = 1;
        AlarmEngine engine("WSL.gpu1", [&] { return nextId++; });
        GpuSample sample{.temp = std::nullopt, .used = 36.8, .total = 40.0, .util = 0.0};
        QVERIFY(engine.update(sample, 0, 0).empty());
        QVERIFY(engine.update(sample, 2'999, 2'999).empty());
        auto changes = engine.update(sample, 3'000, 3'000);
        QCOMPARE(changes.size(), 1u);
        QVERIFY(changes.front().rule_id == "vram");
        QVERIFY(changes.front().point_id == "WSL.gpu1.vram_used_gb");
        QCOMPARE(changes.front().peak, 92.0);

        sample.used = 32.0;
        QVERIFY(engine.update(sample, 9'999, 9'999).empty());
        changes = engine.update(sample, 10'000, 10'000);
        QCOMPARE(changes.size(), 1u);
        const auto idleId = changes.front().event_id;
        QVERIFY(changes.front().rule_id == "idle");
        QVERIFY(changes.front().point_id == "WSL.gpu1.util");
        QCOMPARE(changes.front().peak, 80.0);

        sample.used = 34.0;
        changes = engine.update(sample, 14'999, 14'999);
        QCOMPARE(changes.size(), 2u);
        QVERIFY(changes[0].rule_id == "vram");
        QVERIFY(changes[0].reason == "已恢复");
        QCOMPARE(changes[1].event_id, idleId);
        QCOMPARE(changes[1].peak, 85.0);

        sample.util = 0.1;
        QVERIFY(engine.update(sample, 15'000, 15'000).empty());
        sample.util = 0.0;
        QVERIFY(engine.update(sample, 19'999, 19'999).empty());
        sample.used = 31.96;
        QVERIFY(engine.update(sample, 20'000, 20'000).empty());
        QVERIFY(engine.update(sample, 24'999, 24'999).empty());
        changes = engine.update(sample, 25'000, 25'000);
        QCOMPARE(changes.size(), 1u);
        QCOMPARE(changes.front().event_id, idleId);
        QCOMPARE(changes.front().end_ms.value_or(-1), 25'000);
        QVERIFY(changes.front().reason == "已恢复");
    }

    void disconnectEndsActiveAndClearsPending() {
        std::int64_t nextId = 1;
        AlarmEngine engine("WSL.gpu0", [&] { return nextId++; });
        GpuSample sample{.temp = 80.0, .used = 90.0, .total = 100.0, .util = 0.0};
        QVERIFY(engine.update(sample, 0, 1'000).empty());
        const auto started = engine.update(sample, 3'000, 4'000);
        QCOMPARE(started.size(), 1u);
        sample.temp = 75.0;
        QVERIFY(engine.update(sample, 4'000, 5'000).empty());
        const auto ended = engine.disconnect(5'500);
        QCOMPARE(ended.size(), 1u);
        QCOMPARE(ended.front().event_id, started.front().event_id);
        QCOMPARE(ended.front().end_ms.value_or(-1), 5'500);
        QVERIFY(ended.front().reason == "数据中断");
        QVERIFY(engine.disconnect(6'000).empty());

        sample.temp = 80.0;
        QVERIFY(engine.update(sample, 20'000, 21'000).empty());
        const auto retriggered = engine.update(sample, 23'000, 24'000);
        QCOMPARE(retriggered.size(), 1u);
        QCOMPARE(retriggered.front().event_id, 2);
        QVERIFY(retriggered.front().rule_id == "overheat");
    }

    void missingSignalsResetOnlyDependentRules() {
        std::int64_t nextId = 1;
        AlarmEngine engine("WSL.gpu0", [&] { return nextId++; });
        GpuSample sample{.temp = 80.0, .used = 92.0, .total = 100.0, .util = 0.0};
        QVERIFY(engine.update(sample, 0, 0).empty());
        sample.temp.reset();
        QVERIFY(engine.update(sample, 2'999, 2'999).empty());
        sample.temp = 80.0;
        auto changes = engine.update(sample, 3'000, 3'000);
        QCOMPARE(changes.size(), 1u);
        QVERIFY(changes.front().rule_id == "vram");
        changes = engine.update(sample, 6'000, 6'000);
        QCOMPARE(changes.size(), 1u);
        QVERIFY(changes.front().rule_id == "overheat");
        changes = engine.update(sample, 10'000, 10'000);
        QCOMPARE(changes.size(), 1u);
        QVERIFY(changes.front().rule_id == "idle");

        sample.util.reset();
        changes = engine.update(sample, 11'000, 11'000);
        QCOMPARE(changes.size(), 1u);
        QVERIFY(changes.front().rule_id == "idle");
        QVERIFY(changes.front().reason == "数据中断");
        QCOMPARE(changes.front().end_ms.value_or(-1), 11'000);
        sample.total = 0.0;
        changes = engine.update(sample, 12'000, 12'000);
        QCOMPARE(changes.size(), 1u);
        QVERIFY(changes.front().rule_id == "vram");
        QVERIFY(changes.front().reason == "数据中断");
        sample.temp.reset();
        changes = engine.update(sample, 13'000, 13'000);
        QCOMPARE(changes.size(), 1u);
        QVERIFY(changes.front().rule_id == "overheat");
        QVERIFY(changes.front().reason == "数据中断");
    }

    void wallClockJumpsDoNotAffectDelays() {
        AlarmEngine engine("WSL.gpu0", [] { return 1; });
        GpuSample sample;
        sample.temp = 80.0;
        QVERIFY(engine.update(sample, 0, 50'000).empty());
        QVERIFY(engine.update(sample, 2'999, 900'000).empty());
        auto changes = engine.update(sample, 3'000, 10'000);
        QCOMPARE(changes.size(), 1u);
        QCOMPARE(changes.front().start_ms, 10'000);

        sample.temp = 75.0;
        QVERIFY(engine.update(sample, 4'000, 200'000).empty());
        QVERIFY(engine.update(sample, 8'999, 500'000).empty());
        changes = engine.update(sample, 9'000, 11'000);
        QCOMPARE(changes.size(), 1u);
        QCOMPARE(changes.front().end_ms.value_or(-1), 11'000);
    }
};

QTEST_GUILESS_MAIN(AlarmEngineTests)
#include "alarm_engine_tests.moc"
