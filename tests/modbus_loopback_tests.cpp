#include "industrial/acquisition/modbus_device_client.h"
#include "industrial/core/types.h"

#include <QModbusDataUnit>
#include <QModbusDevice>
#include <QModbusTcpServer>
#include <QSignalSpy>
#include <QtTest/QtTest>
#include <QVariant>

#include <array>
#include <cmath>
#include <vector>

using namespace industrial::core;
using namespace industrial::acquisition;

namespace {

DeviceConfig makeLoopbackDevice(quint16 port) {
    return DeviceConfig{
        .device_id = "M01",
        .name = "Loopback Motor",
        .host = "127.0.0.1",
        .port = port,
        .unit_id = 1,
        .poll_ms = 100,
    };
}

std::vector<PointConfig> makeLoopbackPoints() {
    return {
        PointConfig{"M01.temp", "M01", "temp", "温度", 0, RegisterDataType::Int16, 0.1, "℃"},
        PointConfig{"M01.rpm", "M01", "rpm", "转速", 1, RegisterDataType::UInt16, 1.0, "rpm"},
        PointConfig{"M01.current", "M01", "current", "电流", 2, RegisterDataType::UInt16, 0.01, "A"},
        PointConfig{"M01.vibration", "M01", "vibration", "振动", 3, RegisterDataType::UInt16, 0.01, "mm/s"},
    };
}

bool startServer(QModbusTcpServer& server, quint16 port, const std::array<std::uint16_t, 4>& initial) {
    QModbusDataUnitMap map;
    map.insert(QModbusDataUnit::HoldingRegisters, QModbusDataUnit(QModbusDataUnit::HoldingRegisters, 0, 16));
    server.setMap(map);
    server.setServerAddress(1);
    server.setConnectionParameter(QModbusDevice::NetworkAddressParameter, QStringLiteral("127.0.0.1"));
    server.setConnectionParameter(QModbusDevice::NetworkPortParameter, static_cast<int>(port));
    for (quint16 i = 0; i < 4; ++i) {
        server.setData(QModbusDataUnit::HoldingRegisters, i, initial[i]);
    }
    return server.connectDevice();
}

} // namespace

class ModbusLoopbackTests final : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() {
        qRegisterMetaType<Sample>("industrial::core::Sample");
        qRegisterMetaType<QVector<Sample>>("QVector<industrial::core::Sample>");
        qRegisterMetaType<ConnectionState>("industrial::acquisition::ConnectionState");
    }

    void testReadPositiveAndNegativeRegisters() {
        constexpr quint16 kPort = 15120;
        QModbusTcpServer server;
        QVERIFY(startServer(server, kPort, {356, 1450, 325, 120}));

        ModbusDeviceClient client(makeLoopbackDevice(kPort), makeLoopbackPoints());
        QSignalSpy sample_spy(&client, &ModbusDeviceClient::samplesReceived);
        client.connectDevice();

        QTRY_VERIFY_WITH_TIMEOUT(sample_spy.count() >= 1, 3000);
        const auto first_batch = sample_spy.takeFirst().at(0).value<QVector<Sample>>();
        QCOMPARE(first_batch.size(), qsizetype{4});
        QVERIFY(std::abs(first_batch[0].value - 35.6) < 1e-9);
        QVERIFY(std::abs(first_batch[1].value - 1450.0) < 1e-9);
        QVERIFY(std::abs(first_batch[2].value - 3.25) < 1e-9);
        QVERIFY(std::abs(first_batch[3].value - 1.20) < 1e-9);

        // Update holding register 0 to signed -50 (0xFFCE -> -5.0 C).
        server.setData(QModbusDataUnit::HoldingRegisters, 0, static_cast<quint16>(static_cast<qint16>(-50)));
        bool saw_negative = false;
        QTRY_VERIFY_WITH_TIMEOUT([&]() {
            while (!sample_spy.isEmpty()) {
                const auto batch = sample_spy.takeFirst().at(0).value<QVector<Sample>>();
                if (batch.size() == 4 && std::abs(batch[0].value - (-5.0)) < 1e-9) {
                    saw_negative = true;
                    break;
                }
            }
            return saw_negative;
        }(), 3000);

        client.disconnectDevice();
        server.disconnectDevice();
    }

    void testDisconnectAndManualReconnect() {
        constexpr quint16 kPort = 15121;
        QModbusTcpServer server;
        QVERIFY(startServer(server, kPort, {356, 1450, 325, 120}));

        ModbusDeviceClient client(makeLoopbackDevice(kPort), makeLoopbackPoints());
        QSignalSpy sample_spy(&client, &ModbusDeviceClient::samplesReceived);
        QSignalSpy log_spy(&client, &ModbusDeviceClient::logMessage);

        client.connectDevice();
        QTRY_VERIFY_WITH_TIMEOUT(sample_spy.count() >= 1, 3000);

        // Stop server and confirm client detects disconnection.
        server.disconnectDevice();
        QTRY_VERIFY_WITH_TIMEOUT(!client.isConnected(), 4000);
        QVERIFY(client.stats().sent >= 1);
        QVERIFY(client.stats().succeeded >= 1);
        QVERIFY(log_spy.count() >= 2);

        // Restart server with new values and manually reconnect.
        sample_spy.clear();
        QVERIFY(startServer(server, kPort, {425, 1500, 340, 130}));
        client.connectDevice();

        QTRY_VERIFY_WITH_TIMEOUT(sample_spy.count() >= 1, 3000);
        const auto batch = sample_spy.takeFirst().at(0).value<QVector<Sample>>();
        QCOMPARE(batch.size(), qsizetype{4});
        QVERIFY(std::abs(batch[0].value - 42.5) < 1e-9);
        QVERIFY(std::abs(batch[1].value - 1500.0) < 1e-9);
        QVERIFY(std::abs(batch[2].value - 3.40) < 1e-9);
        QVERIFY(std::abs(batch[3].value - 1.30) < 1e-9);

        client.disconnectDevice();
        server.disconnectDevice();
    }
};

QTEST_MAIN(ModbusLoopbackTests)
#include "modbus_loopback_tests.moc"
