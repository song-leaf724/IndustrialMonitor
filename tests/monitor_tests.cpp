#include "industrial/core/config_loader.h"
#include "main_window.h"
#include "alarm_dialog.h"
#include <QLabel>
#include "history_dialog.h"
#include "monitor_service.h"
#include "trend_chart.h"

#include <QComboBox>
#include <QFile>
#include <QLineEdit>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QModbusTcpServer>
#include <QPointer>
#include <QPushButton>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QTextStream>
#include <QtTest/QtTest>
#include <algorithm>
#include <optional>
#include <set>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <psapi.h>
#endif

using namespace industrial::core;

namespace {
double residentMemoryMiB() {
#ifdef Q_OS_WIN
    PROCESS_MEMORY_COUNTERS counters{};
    counters.cb = sizeof(counters);
    if (GetProcessMemoryInfo(GetCurrentProcess(), &counters, counters.cb))
        return static_cast<double>(counters.WorkingSetSize) / (1024 * 1024);
#elif defined(Q_OS_LINUX)
    QFile status("/proc/self/status");
    if (status.open(QIODevice::ReadOnly)) {
        for (auto line = status.readLine(); !line.isEmpty(); line = status.readLine()) {
            if (line.startsWith("VmRSS:")) {
                bool ok = false;
                const auto kib = line.simplified().split(' ').value(1).toULongLong(&ok);
                if (ok) return static_cast<double>(kib) / 1024;
                break;
            }
        }
    }
#endif
    return -1;
}

SystemConfig testConfig(quint16 port) {
    return {{{"agent", "agent", "127.0.0.1", port, 1, 40, "node"},
             {"motor", "motor", "127.0.0.1", 15020, 1, 40, "mock"}},
            {{"motor.temp", "motor", "temp", "温度", 0, RegisterDataType::Int16, 0.1, "℃"}}};
}

class TestAgent : public QTcpServer {
public:
    TestAgent() {
        connect(this, &QTcpServer::newConnection, this, [this] {
            auto* socket = nextPendingConnection();
            peer = socket;
            connect(socket, &QTcpSocket::readyRead, socket, [this, socket] {
                if (socket->readAll() == "GET\n" && !response.isEmpty()) socket->write(response);
            });
        });
    }
    QByteArray response = "{\"host.cpu_util\":15,\"gpu0.temp\":62}\n";
    QPointer<QTcpSocket> peer;
};
}

class MonitorTests final : public QObject {
    Q_OBJECT
private slots:
    void config() {
        const auto result = loadConfigFromFile(MIXED_CONFIG_PATH);
        QVERIFY(result.ok);
        QCOMPARE(result.value.devices.size(), std::size_t{2});
        QCOMPARE(result.value.devices[0].protocol, std::string("node"));
        QCOMPARE(result.value.devices[1].protocol, std::string("modbus"));
        QVERIFY(!loadConfigFromJson(R"({"devices":[{"protocol":"bad"}],"points":[]})").ok);
    }

    void alarmLifecycleAndReplay_data() {
        QTest::addColumn<bool>("chunk");
        QTest::newRow("sqlite") << false;
        QTest::newRow("chunk") << true;
    }

    void alarmLifecycleAndReplay() {
        QFETCH(bool, chunk);
        using industrial::storage::Backend;
        const auto backend = chunk ? Backend::Chunk : Backend::Sqlite;
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto path = temp.filePath("alarms.db");
        TestAgent agent;
        QVERIFY(agent.listen(QHostAddress::LocalHost));
        agent.response = "{\"gpu0.temp\":80}\n";
        MonitorService service(testConfig(agent.serverPort()));
        QVERIFY(service.start(path, backend).ok);
        MainWindow window(&service);
        QTRY_COMPARE_WITH_TIMEOUT(service.alarmSnapshot().size(), std::size_t{1}, 6500);
        auto* button = window.findChild<QPushButton*>("alarmButton");
        QVERIFY(button);
        button->click();
        auto* dialog = window.findChild<AlarmDialog*>();
        QVERIFY(dialog);
        auto* ack = dialog->findChild<QPushButton*>("alarmAckButton");
        auto* status = dialog->findChild<QLabel*>("alarmStatus");
        QVERIFY(ack && ack->isEnabled() && status);
        QTRY_VERIFY2(status->text().contains("agent.gpu0.temp") && !status->text().contains("已提交 0 点"),
                     qPrintable(status->text() + " / " + QString::fromStdString(service.storageStats().error)));
        ack->click();
        const auto acknowledged = service.alarmSnapshot().front();
        QVERIFY(acknowledged.live && acknowledged.event.ack_ms && !acknowledged.event.end_ms);
        QVERIFY(!service.acknowledgeAlarm(acknowledged.event.event_id));
        agent.response = "{\"gpu0.temp\":89}\n";
        QTRY_COMPARE(service.alarmSnapshot().front().event.peak, 89.0);
        QVERIFY(agent.peer);
        agent.peer->abort();
        QTRY_VERIFY(!service.alarmSnapshot().front().live);
        dialog->close();
        service.stop();
        QVERIFY2(service.alarmError().isEmpty(), qPrintable(service.alarmError()));
        agent.response = "{\"gpu0.temp\":64}\n";
        MonitorService next(testConfig(agent.serverPort()));
        QVERIFY(next.start(path, backend).ok);
        const auto restored = next.alarmSnapshot();
        QCOMPARE(restored.size(), std::size_t{1});
        const auto& event = restored.front().event;
        QVERIFY(!restored.front().live && event.end_ms);
        QVERIFY(event.ack_ms == acknowledged.event.ack_ms);
        QCOMPARE(event.event_id, acknowledged.event.event_id);
        QCOMPARE(event.reason, std::string("数据中断"));
        QCOMPARE(event.peak, 89.0);
    }

    void persistenceAcrossRuns_data() { alarmLifecycleAndReplay_data(); }

    void persistenceAcrossRuns() {
        QFETCH(bool, chunk);
        using industrial::storage::Backend;
        const auto backend = chunk ? Backend::Chunk : Backend::Sqlite;
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto path = temp.filePath("history.db");
        TestAgent agent;
        QVERIFY(agent.listen(QHostAddress::LocalHost));
        std::size_t total = 0;
        for (int run = 0; run < 2; ++run) {
            MonitorService service(testConfig(agent.serverPort()));
            const auto opened = service.start(path, backend);
            QVERIFY2(opened.ok, opened.error.c_str());
            QTRY_VERIFY(service.snapshot()[0].samples >= 2 && service.snapshot()[1].samples > 0);
            if (run == 0) {
                agent.response = "{\"host.cpu_util\":18}\n";
                QTRY_VERIFY(service.snapshot()[0].readings.last().stale);
                QTRY_VERIFY(service.storageStats().committed > 0);
            } else {
                MainWindow window(&service);
                auto* button = window.findChild<QPushButton*>("historyButton");
                QVERIFY(button && button->isEnabled());
                button->click();
                auto* dialog = window.findChild<HistoryDialog*>();
                QVERIFY(dialog);
                auto* rows = dialog->findChild<QTableWidget*>("historyTable");
                auto* input = dialog->findChild<QLineEdit*>("historyPointInput");
                auto* query = dialog->findChild<QPushButton*>("historyQueryButton");
                QVERIFY(rows && input && query);
                QTRY_VERIFY(query->isEnabled() && rows->rowCount() > 0);
                input->setText("agent.gpu0.temp");
                query->click();
                QTRY_VERIFY(query->isEnabled());
                QVERIFY(rows->rowCount() > 0);
                for (int i = 0; i < rows->rowCount(); ++i)
                    QCOMPARE(rows->item(i, 2)->text(), QString("agent.gpu0.temp"));
                dialog->close();
            }
            service.stop();
            const auto views = service.snapshot();
            const auto stats = service.storageStats();
            QVERIFY2(stats.error.empty(), stats.error.c_str());
            QCOMPARE(stats.committed, views[0].samples + views[1].samples);
            QCOMPARE(stats.queued + stats.inflight + stats.failed + stats.rejected + stats.duplicates, 0u);
            total += stats.committed;
        }
        const industrial::storage::StorageConfig config{path.toStdString(), backend};
        if (chunk) {
            auto sqlite = industrial::storage::makeSqliteStore();
            QVERIFY(sqlite->open(config.database, true).ok);
            const auto samples = sqlite->queryRange({});
            QVERIFY(samples.ok && samples.value.empty());
        }
        auto reader = industrial::storage::makeStore(config);
        QVERIFY(reader->open(config.samplePath(), true).ok);
        auto history = reader->queryRange({});
        QVERIFY(history.ok);
        QCOMPARE(history.value.size(), total);
        std::set<std::string> runs;
        for (const auto& row : history.value) {
            runs.insert(row.run_id);
            QVERIFY(row.sample.quality == SampleQuality::Good);
        }
        QCOMPARE(runs.size(), std::size_t{2});
        reader->close();
    }

    void extremesAndGaps() {
        const auto reduced = TrendChart::downsample(
            {{0, 1, false}, {1, 7, false}, {2, -8, false}, {3, 0, true},
             {4, 2, false}, {5, 12, false}, {6, 6, false}, {101, 1000, false}}, 0, 100, 1);
        QCOMPARE(reduced.size(), 5);
        QCOMPARE(reduced[0].value, 7.);
        QCOMPARE(reduced[1].value, -8.);
        QVERIFY(reduced[2].gap);
        QCOMPARE(reduced[3].value, 2.);
        QCOMPARE(reduced[4].value, 12.);
    }

    void isolationAndRecovery() {
        TestAgent agent;
        QVERIFY(agent.listen(QHostAddress::LocalHost));
        const auto port = agent.serverPort();
        MonitorService service(testConfig(port));
        service.start();
        QTRY_VERIFY(service.snapshot()[0].samples >= 2 && service.snapshot()[1].samples >= 1);
        const auto views = service.snapshot();
        QVERIFY(views[0].readings[0].seq != views[1].readings[0].seq);

        agent.response = "{\"host.cpu_util\":16}\n";
        QTRY_VERIFY(service.snapshot()[0].readings.last().stale);
        QCOMPARE(service.snapshot()[0].readings.last().value, 62.);
        QVERIFY(!service.snapshot()[0].readings.first().stale);
        agent.close();
        agent.peer->abort();
        QTRY_VERIFY(service.snapshot()[0].status.startsWith("等待重连"));
        QVERIFY(service.snapshot()[0].readings.first().stale);
        const auto n = service.snapshot()[1].batches;
        QTRY_VERIFY(service.snapshot()[1].batches > n + 2);
        agent.response = "{\"host.cpu_util\":12,\"gpu0.temp\":71}\n";
        QVERIFY(agent.listen(QHostAddress::LocalHost, port));
        QTRY_COMPARE_WITH_TIMEOUT(service.snapshot()[0].status, QString("在线"), 10000);
        const auto history = service.history("agent", "gpu0.temp");
        QVERIFY(history.size() >= 3);
        QCOMPARE(history.last().value, 71.);
        QVERIFY(std::any_of(history.cbegin(), history.cend(), [](auto p) { return p.gap; }));
        service.setRunning("agent", false);
        QTRY_VERIFY(!service.snapshot()[0].running);
        QVERIFY(service.snapshot()[0].readings.first().stale);
        service.setRunning("agent", true);
        QTRY_COMPARE(service.snapshot()[0].status, QString("在线"));
    }

    void threeTimeouts() {
        TestAgent agent;
        agent.response.clear();
        QVERIFY(agent.listen(QHostAddress::LocalHost));
        MonitorService service(testConfig(agent.serverPort()));
        service.start();
        QTRY_VERIFY(service.snapshot()[0].status.endsWith("1/3"));
        QTRY_VERIFY(service.snapshot()[0].status.endsWith("2/3"));
        QTRY_VERIFY(service.snapshot()[0].status.contains("等待重连"));
        QVERIFY(service.snapshot()[1].batches > 10);
        agent.response = "{\"gpu0.temp\":40}\n";
        QTRY_VERIFY(service.snapshot()[0].batches > 0);
    }

    void dashboard() {
        TestAgent agent;
        QVERIFY(agent.listen(QHostAddress::LocalHost));
        MonitorService service(testConfig(agent.serverPort()));
        MainWindow window(&service);
        window.show();
        service.start();
        auto* nodes = window.findChild<QComboBox*>("nodeSelector");
        auto* groups = window.findChild<QComboBox*>("groupSelector");
        auto* pause = window.findChild<QPushButton*>("pauseButton");
        auto* chart = window.findChild<TrendChart*>();
        auto* timer = window.findChild<QTimer*>("refreshTimer");
        QVERIFY(nodes && groups && pause && chart && timer);
        QCOMPARE(timer->interval(), 50);
        QTRY_COMPARE(groups->count(), 2);
        groups->setCurrentIndex(groups->findData("gpu0"));
        QTRY_VERIFY(chart->renderedFrames() >= 3);
        pause->click();
        QTest::qWait(100);
        const auto frames = chart->renderedFrames();
        const auto batches = service.snapshot()[0].batches;
        QTRY_VERIFY(service.snapshot()[0].batches >= batches + 4);
        QCOMPARE(chart->renderedFrames(), frames);
        pause->click();
        QTRY_VERIFY(chart->renderedFrames() > frames);
        nodes->setCurrentIndex(1);
        window.resize(960, 650);
        QTRY_COMPARE(groups->count(), 1);
        QCOMPARE(groups->currentData().toString(), QString("电机"));
    }

    void liveScale_data() {
        QTest::addColumn<int>("nodeCount");
        QTest::newRow("16-gpus") << 4;
        QTest::newRow("64-gpus") << 16;
    }

    void liveScale() {
        QFETCH(int, nodeCount);
        if (!qEnvironmentVariableIsSet("MONITOR_SCALE_PORT"))
            QSKIP("Set MONITOR_SCALE_PORT to a live WSL node_agent with four GPUs");
        bool validPort = false;
        const auto agentPort = qEnvironmentVariable("MONITOR_SCALE_PORT").toUShort(&validPort);
        QVERIFY(validPort && agentPort != 0);

        // Route one session through a local TCP relay so a real disconnect affects only that node.
        QTcpServer relay;
        QVERIFY(relay.listen(QHostAddress::LocalHost));
        const auto relayPort = relay.serverPort();
        QPointer<QTcpSocket> relayedClient;
        connect(&relay, &QTcpServer::newConnection, &relay, [&] {
            auto* client = relay.nextPendingConnection();
            relayedClient = client;
            auto* upstream = new QTcpSocket(client);
            const auto forwardRequest = [client, upstream] {
                if (upstream->state() == QAbstractSocket::ConnectedState)
                    upstream->write(client->readAll());
            };
            connect(client, &QTcpSocket::readyRead, upstream, forwardRequest);
            connect(upstream, &QTcpSocket::connected, upstream, forwardRequest);
            connect(upstream, &QTcpSocket::readyRead, client, [client, upstream] {
                client->write(upstream->readAll());
            });
            connect(upstream, &QTcpSocket::errorOccurred, client, [client] { client->abort(); });
            connect(upstream, &QTcpSocket::disconnected, client, [client] { client->abort(); });
            connect(client, &QTcpSocket::disconnected, client, &QObject::deleteLater);
            upstream->connectToHost(QHostAddress::LocalHost, agentPort);
        });

        SystemConfig config;
        for (int i = 0; i < nodeCount; ++i) {
            const auto id = "scale-" + std::to_string(i);
            config.devices.push_back({id, id, "127.0.0.1", i == 0 ? relayPort : agentPort, 1, 100, "node"});
        }
        MonitorService service(std::move(config));
        MainWindow window(&service);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        QElapsedTimer elapsed;
        elapsed.start();
        QVERIFY(service.start().ok);
        auto* nodes = window.findChild<QComboBox*>("nodeSelector");
        auto* groups = window.findChild<QComboBox*>("groupSelector");
        auto* chart = window.findChild<TrendChart*>();
        QVERIFY(nodes && groups && chart);
        QTRY_COMPARE_WITH_TIMEOUT(nodes->count(), nodeCount, 1000);
        const auto hasFourFreshGpus = [](const NodeView& node) {
            std::set<QString> gpuGroups;
            for (const auto& reading : node.readings)
                if (!reading.stale && reading.group.startsWith("gpu")) gpuGroups.insert(reading.group);
            return gpuGroups.size() == 4;
        };
        const auto allOnline = [&](const QVector<NodeView>& views) {
            return std::all_of(views.cbegin(), views.cend(), [&](const NodeView& view) {
                return view.status == QStringLiteral("在线") && view.batches >= 5 && hasFourFreshGpus(view);
            });
        };
        QTRY_VERIFY_WITH_TIMEOUT(allOnline(service.snapshot()), 8000);
        nodes->setCurrentIndex(1);
        QTRY_COMPARE_WITH_TIMEOUT(groups->count(), 5, 1500);
        for (int i = 0; i < groups->count(); ++i) {
            if (groups->itemData(i).toString().startsWith("gpu")) {
                groups->setCurrentIndex(i);
                break;
            }
        }
        QVERIFY(groups->currentData().toString().startsWith("gpu"));

        relay.close();
        QVERIFY(relayedClient);
        relayedClient->abort();
        QTRY_VERIFY_WITH_TIMEOUT(service.snapshot().front().status.startsWith("等待重连"), 3000);
        const auto disconnected = service.snapshot();
        QVERIFY(std::all_of(disconnected.front().readings.cbegin(), disconnected.front().readings.cend(),
                            [](const Reading& reading) { return reading.stale; }));
        const auto initialFrames = chart->renderedFrames();
        const auto healthyNodesAdvance = [&] {
            const auto current = service.snapshot();
            for (int i = 1; i < nodeCount; ++i)
                if (current[i].batches < disconnected[i].batches + 5 || !hasFourFreshGpus(current[i]))
                    return false;
            return chart->renderedFrames() >= initialFrames + 5;
        };
        QTRY_VERIFY_WITH_TIMEOUT(healthyNodesAdvance(), 4000);
        const auto outage = service.snapshot();
        QCOMPARE(outage.front().batches, disconnected.front().batches);
        const auto outageFrames = chart->renderedFrames() - initialFrames;

        QVERIFY(relay.listen(QHostAddress::LocalHost, relayPort));
        const auto recovered = [&] {
            const auto current = service.snapshot();
            return allOnline(current) && current.front().batches >= outage.front().batches + 5;
        };
        QTRY_VERIFY_WITH_TIMEOUT(recovered(), 8000);
        QVector<quint64> outageBatches;
        QVector<quint64> totalBatches;
        quint64 totalSamples = 0;
        const auto finished = service.snapshot();
        for (int i = 0; i < nodeCount; ++i) {
            outageBatches.push_back(outage[i].batches - disconnected[i].batches);
            totalBatches.push_back(finished[i].batches);
            totalSamples += finished[i].samples;
        }
        qInfo() << "nodes" << nodeCount << "GPUs" << nodeCount * 4 << "elapsed ms" << elapsed.elapsed()
                << "outage batches by node" << outageBatches << "outage frames" << outageFrames
                << "total batches by node" << totalBatches << "total samples" << totalSamples;
    }

    // Opt-in integration run against a live WSL agent. The motor is taken
    // offline for 30 s while the other node and the dashboard keep running.
    void liveDashboard() {
        const int seconds = qEnvironmentVariableIntValue("MONITOR_SOAK_SECONDS");
        if (seconds < 60) QSKIP("Set MONITOR_SOAK_SECONDS >= 60 and run node_agent --simulate-gpus 3");
        const bool recordSoak = qEnvironmentVariableIsSet("MONITOR_SOAK_CSV");
        std::optional<QTemporaryDir> storageDir;
        QFile csv(qEnvironmentVariable("MONITOR_SOAK_CSV"));
        QTextStream stream(&csv);
        if (recordSoak) {
            storageDir.emplace();
            QVERIFY(storageDir->isValid());
            QVERIFY2(csv.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::NewOnly),
                     qPrintable(csv.errorString()));
            stream << "phase,elapsed_ms,agent_batches,motor_batches,agent_samples,motor_samples,"
                      "rendered_frames,rss_mib,queued,inflight,committed,rejected,failed\n";
            stream.flush();
            QVERIFY(csv.flush());
        }
        auto result = loadConfigFromFile(MIXED_CONFIG_PATH);
        QVERIFY(result.ok);
        auto config = std::move(result.value);
        if (qEnvironmentVariableIsSet("MONITOR_AGENT_PORT")) {
            config.devices[0].port = qEnvironmentVariable("MONITOR_AGENT_PORT").toUShort();
            QVERIFY(config.devices[0].port != 0);
        }
        QTcpServer probe;
        QVERIFY(probe.listen(QHostAddress::LocalHost, 0));
        config.devices[1].port = probe.serverPort();
        probe.close();
        QModbusTcpServer motor;
        motor.setServerAddress(1);
        QModbusDataUnitMap map;
        map.insert(QModbusDataUnit::HoldingRegisters, QModbusDataUnit(QModbusDataUnit::HoldingRegisters, 0, 4));
        QVERIFY(motor.setMap(map));
        motor.setConnectionParameter(QModbusDevice::NetworkAddressParameter, "127.0.0.1");
        motor.setConnectionParameter(QModbusDevice::NetworkPortParameter, config.devices[1].port);
        QVERIFY(motor.connectDevice());
        MonitorService service(std::move(config));
        MainWindow window(&service);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        const auto started = service.start(storageDir ? storageDir->filePath("history.db") : QString{});
        QVERIFY2(started.ok, started.error.c_str());
        auto* nodes = window.findChild<QComboBox*>("nodeSelector");
        auto* groups = window.findChild<QComboBox*>("groupSelector");
        auto* pause = window.findChild<QPushButton*>("pauseButton");
        auto* chart = window.findChild<TrendChart*>();
        QVERIFY(nodes && groups && pause && chart);
        QTRY_VERIFY_WITH_TIMEOUT(groups->count() >= 5, 12000);
        QTRY_VERIFY(service.snapshot()[1].samples > 0);
        groups->setCurrentIndex(groups->findData("gpu1"));
        QElapsedTimer elapsed;
        elapsed.start();
        const auto record = [&](const char* phase, const auto& state, const auto& stats) {
            const auto elapsedMs = elapsed.elapsed();
            const auto rss = residentMemoryMiB();
            stream << phase << ',' << elapsedMs << ',' << state[0].batches << ',' << state[1].batches
                   << ',' << state[0].samples << ',' << state[1].samples << ',' << chart->renderedFrames()
                   << ',' << QString::number(rss, 'f', 3) << ',' << quint64(stats.queued)
                   << ',' << quint64(stats.inflight) << ',' << quint64(stats.committed)
                   << ',' << quint64(stats.rejected) << ',' << quint64(stats.failed) << '\n';
            stream.flush();
            return csv.flush() && stream.status() == QTextStream::Ok && rss >= 0;
        };
        quint64 last = 0;
        for (int t = 1; t <= seconds; ++t) {
            const auto wait = t * 1000 - elapsed.elapsed();
            if (wait > 0) QTest::qWait(static_cast<int>(wait));
            const auto state = service.snapshot();
            if (t == 4) motor.disconnectDevice();
            if (t == 6) QVERIFY(state[1].readings.first().stale);
            if (t == 34) {
                QVERIFY(state[1].readings.first().stale);
                QVERIFY(motor.connectDevice());
            }
            if (t == 44) QVERIFY(!state[1].readings.first().stale);
            if (t == 10 || t == 15) pause->click();
            if (t == 59 && qEnvironmentVariableIsSet("MONITOR_SCREENSHOT"))
                QVERIFY(window.grab().save(qEnvironmentVariable("MONITOR_SCREENSHOT")));
            if (t % 10 == 0) {
                QVERIFY(state[0].batches > last);
                last = state[0].batches;
                nodes->setCurrentIndex((t / 10) % 3 == 0 ? 1 : 0);
                window.resize(t % 20 == 0 ? 1080 : 1250, 720);
            }
            if (t % 10 == 2 && groups->count() >= 5) groups->setCurrentIndex((t / 10) % 5);
            if (recordSoak && (t % 60 == 0 || t == seconds))
                QVERIFY(record("running", state, service.storageStats()));
            if (t % 60 == 0 || t == 44 || t == seconds) {
                qInfo() << t << "s, agent batches" << last << "motor batches" << state[1].batches
                        << "rendered frames" << chart->renderedFrames();
            }
        }
        const auto recent = service.history("WSL", "gpu0.temp");
        QVERIFY(!recent.isEmpty() && recent.size() <= 62);
        QVERIFY(chart->renderedFrames() > static_cast<quint64>(seconds * 10));
        if (recordSoak) {
            service.stop();
            const auto state = service.snapshot();
            const auto stats = service.storageStats();
            QVERIFY(record("drained", state, stats));
            QVERIFY2(stats.error.empty(), stats.error.c_str());
            QCOMPARE(stats.queued + stats.inflight + stats.failed + stats.rejected + stats.duplicates, 0u);
            QCOMPARE(stats.committed, state[0].samples + state[1].samples);
        }
    }
};

QTEST_MAIN(MonitorTests)
#include "monitor_tests.moc"
