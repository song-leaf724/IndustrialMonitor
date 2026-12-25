#include "industrial/acquisition/telemetry_client.h"

#include <QTcpServer>
#include <QTcpSocket>
#include <QSignalSpy>
#include <QtTest/QtTest>

using industrial::acquisition::TelemetryClient;

class TelemetryTests final : public QObject {
    Q_OBJECT
private slots:
    void splitResponseAndDisconnect() {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost, 0));
        TelemetryClient client(QStringLiteral("127.0.0.1"), server.serverPort(), 100);
        QSignalSpy received(&client, &TelemetryClient::received);
        QSignalSpy disconnected(&client, &TelemetryClient::disconnected);
        client.start();
        QTRY_VERIFY(server.hasPendingConnections());
        auto* peer = server.nextPendingConnection();
        QTRY_VERIFY(peer->bytesAvailable() >= 4);
        QCOMPARE(peer->readAll(), QByteArray("GET\n"));
        peer->write("{\"host.cpu_util\":22.");
        peer->flush();
        QTest::qWait(20);
        QCOMPARE(received.count(), 0);
        peer->write("4,\"gpu0.temp\":60}\n");
        peer->flush();
        QTRY_COMPARE(received.count(), 1);
        const auto fields = received.takeFirst().at(0).value<QMap<QString, double>>();
        QCOMPARE(fields.value(QStringLiteral("host.cpu_util")), 22.4);
        QCOMPARE(fields.value(QStringLiteral("gpu0.temp")), 60.0);
        peer->abort();
        QTRY_COMPARE(disconnected.count(), 1);
        client.stop();
        QCOMPARE(disconnected.count(), 1);
    }

    void invalidAndRetry() {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost, 0));
        TelemetryClient client(QStringLiteral("127.0.0.1"), server.serverPort(), 100);
        QSignalSpy failed(&client, &TelemetryClient::pollFailed);
        QSignalSpy received(&client, &TelemetryClient::received);
        QSignalSpy disconnected(&client, &TelemetryClient::disconnected);
        client.start();
        QTRY_VERIFY(server.hasPendingConnections());
        auto* peer = server.nextPendingConnection();
        QTRY_VERIFY(peer->bytesAvailable() >= 4);
        peer->readAll();
        peer->write("{\"bad\":\"text\"}\n");
        peer->flush();
        QTRY_COMPARE(failed.count(), 1);
        QTRY_VERIFY(peer->bytesAvailable() >= 4);
        peer->readAll();
        peer->write("{\"ok\":1}\n");
        peer->flush();
        QTRY_COMPARE(received.count(), 1);
        client.stop();
        QTest::qWait(30);
        QCOMPARE(disconnected.count(), 0);
    }

    void timeoutRetries() {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost, 0));
        TelemetryClient client(QStringLiteral("127.0.0.1"), server.serverPort(), 100);
        QSignalSpy failed(&client, &TelemetryClient::pollFailed);
        client.start();
        QTRY_VERIFY(server.hasPendingConnections());
        auto* peer = server.nextPendingConnection();
        QTRY_VERIFY(peer->bytesAvailable() >= 4);
        QCOMPARE(peer->readAll(), QByteArray("GET\n"));
        QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 2500);
        QTRY_VERIFY(peer->bytesAvailable() >= 4);
        QCOMPARE(peer->readAll(), QByteArray("GET\n"));
        client.stop();
    }

    void oversizedResponse() {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost, 0));
        TelemetryClient client(QStringLiteral("127.0.0.1"), server.serverPort(), 100);
        QSignalSpy failed(&client, &TelemetryClient::pollFailed);
        client.start();
        QTRY_VERIFY(server.hasPendingConnections());
        auto* peer = server.nextPendingConnection();
        QTRY_VERIFY(peer->bytesAvailable() >= 4);
        peer->readAll();
        peer->write(QByteArray(65537, 'x'));
        peer->flush();
        QTRY_VERIFY(failed.count() >= 1);
        client.stop();
    }
};

QTEST_GUILESS_MAIN(TelemetryTests)
#include "telemetry_tests.moc"
