#include "industrial/core/config_loader.h"
#include "industrial/core/register_decoder.h"

#include <QModbusTcpClient>
#include <QModbusTcpServer>
#include <QSqlDatabase>
#include <QtTest/QtTest>

#include <array>
#include <cmath>
#include <string>
#include <vector>

using namespace industrial::core;

namespace {

std::vector<PointConfig> makeDefaultMotorPoints() {
    return {
        PointConfig{"M01.temp", "M01", "temp", "绕组温度", 0, RegisterDataType::Int16, 0.1, "℃"},
        PointConfig{"M01.rpm", "M01", "rpm", "电机转速", 1, RegisterDataType::UInt16, 1.0, "rpm"},
        PointConfig{"M01.current", "M01", "current", "工作电流", 2, RegisterDataType::UInt16, 0.01, "A"},
        PointConfig{"M01.vibration", "M01", "vibration", "振动速度", 3, RegisterDataType::UInt16, 0.01, "mm/s"},
    };
}

} // namespace

class CoreTests final : public QObject {
    Q_OBJECT
private slots:
    void testDecodePositiveRegisters() {
        const auto points = makeDefaultMotorPoints();
        const std::array<std::uint16_t, 4> raw{356, 1450, 325, 120};
        std::uint64_t seq = 0;

        const auto res = decodeDeviceRegisters(points, raw, 1700000000000LL, seq);
        QVERIFY2(res.ok, res.error.c_str());
        QCOMPARE(res.value.size(), std::size_t{4});
        QCOMPARE(seq, std::uint64_t{4});

        QVERIFY(std::abs(res.value[0].value - 35.6) < 1e-9);
        QVERIFY(std::abs(res.value[1].value - 1450.0) < 1e-9);
        QVERIFY(std::abs(res.value[2].value - 3.25) < 1e-9);
        QVERIFY(std::abs(res.value[3].value - 1.20) < 1e-9);

        for (std::size_t i = 0; i < 4; ++i) {
            QCOMPARE(res.value[i].ts_ms, 1700000000000LL);
            QCOMPARE(res.value[i].seq, static_cast<std::uint64_t>(i + 1));
            QCOMPARE(res.value[i].quality, SampleQuality::Good);
        }
    }

    void testDecodeNegativeTemperature() {
        const auto neg5 = decodeRegister(static_cast<std::uint16_t>(0xFFCE), RegisterDataType::Int16, 0.1);
        QVERIFY2(neg5.ok, neg5.error.c_str());
        QVERIFY(std::abs(neg5.value - (-5.0)) < 1e-9);

        const auto min_i16 = decodeRegister(static_cast<std::uint16_t>(0x8000), RegisterDataType::Int16, 0.1);
        QVERIFY2(min_i16.ok, min_i16.error.c_str());
        QVERIFY(std::abs(min_i16.value - (-3276.8)) < 1e-9);

        const auto bad_scale = decodeRegister(100, RegisterDataType::UInt16, 0.0);
        QVERIFY(!bad_scale.ok);
    }

    void testDecodeShortResponseRejected() {
        const auto points = makeDefaultMotorPoints();
        const std::array<std::uint16_t, 2> short_raw{356, 1450};
        std::uint64_t seq = 10;

        const auto res = decodeDeviceRegisters(points, short_raw, 1700000000100LL, seq);
        QVERIFY(!res.ok);
        QCOMPARE(seq, std::uint64_t{10});
    }

    void testLoadDemoConfigFile() {
        const auto res = loadConfigFromFile(INDUSTRIAL_DEMO_CONFIG_PATH);
        QVERIFY2(res.ok, res.error.c_str());
        QCOMPARE(res.value.devices.size(), std::size_t{1});
        QCOMPARE(res.value.points.size(), std::size_t{4});

        const auto& dev = res.value.devices[0];
        QCOMPARE(QString::fromStdString(dev.device_id), QStringLiteral("M01"));
        QCOMPARE(dev.port, std::uint16_t{15020});
        QCOMPARE(dev.unit_id, std::uint8_t{1});
        QCOMPARE(dev.poll_ms, 200);
        QCOMPARE(res.value.points[0].type, RegisterDataType::Int16);
    }

    void testRejectInvalidConfigs() {
        // Bad JSON
        QVERIFY(!loadConfigFromJson("{bad json").ok);

        // Duplicate device_id
        QVERIFY(!loadConfigFromJson(R"({
            "devices": [
                {"device_id": "M01", "host": "127.0.0.1", "port": 15020, "unit_id": 1, "poll_ms": 200},
                {"device_id": "M01", "host": "127.0.0.1", "port": 15021, "unit_id": 1, "poll_ms": 200}
            ],
            "points": [
                {"point_id": "M01.temp", "device_id": "M01", "code": "temp", "offset": 0, "type": "int16", "scale": 0.1}
            ]
        })").ok);

        // Duplicate point_id
        QVERIFY(!loadConfigFromJson(R"({
            "devices": [
                {"device_id": "M01", "host": "127.0.0.1", "port": 15020, "unit_id": 1, "poll_ms": 200}
            ],
            "points": [
                {"point_id": "M01.temp", "device_id": "M01", "code": "temp", "offset": 0, "type": "int16", "scale": 0.1},
                {"point_id": "M01.temp", "device_id": "M01", "code": "temp2", "offset": 1, "type": "int16", "scale": 0.1}
            ]
        })").ok);

        // Duplicate (device_id, offset)
        QVERIFY(!loadConfigFromJson(R"({
            "devices": [
                {"device_id": "M01", "host": "127.0.0.1", "port": 15020, "unit_id": 1, "poll_ms": 200}
            ],
            "points": [
                {"point_id": "M01.temp", "device_id": "M01", "code": "temp", "offset": 0, "type": "int16", "scale": 0.1},
                {"point_id": "M01.rpm", "device_id": "M01", "code": "rpm", "offset": 0, "type": "uint16", "scale": 1.0}
            ]
        })").ok);

        // Unknown device_id on point
        QVERIFY(!loadConfigFromJson(R"({
            "devices": [
                {"device_id": "M01", "host": "127.0.0.1", "port": 15020, "unit_id": 1, "poll_ms": 200}
            ],
            "points": [
                {"point_id": "M99.temp", "device_id": "M99", "code": "temp", "offset": 0, "type": "int16", "scale": 0.1}
            ]
        })").ok);

        // Invalid port
        QVERIFY(!loadConfigFromJson(R"({
            "devices": [
                {"device_id": "M01", "host": "127.0.0.1", "port": 70000, "unit_id": 1, "poll_ms": 200}
            ],
            "points": [
                {"point_id": "M01.temp", "device_id": "M01", "code": "temp", "offset": 0, "type": "int16", "scale": 0.1}
            ]
        })").ok);

        // Invalid poll_ms
        QVERIFY(!loadConfigFromJson(R"({
            "devices": [
                {"device_id": "M01", "host": "127.0.0.1", "port": 15020, "unit_id": 1, "poll_ms": 5}
            ],
            "points": [
                {"point_id": "M01.temp", "device_id": "M01", "code": "temp", "offset": 0, "type": "int16", "scale": 0.1}
            ]
        })").ok);

        // Unknown type
        QVERIFY(!loadConfigFromJson(R"({
            "devices": [
                {"device_id": "M01", "host": "127.0.0.1", "port": 15020, "unit_id": 1, "poll_ms": 200}
            ],
            "points": [
                {"point_id": "M01.temp", "device_id": "M01", "code": "temp", "offset": 0, "type": "float32", "scale": 0.1}
            ]
        })").ok);

        // Non-positive scale
        QVERIFY(!loadConfigFromJson(R"({
            "devices": [
                {"device_id": "M01", "host": "127.0.0.1", "port": 15020, "unit_id": 1, "poll_ms": 200}
            ],
            "points": [
                {"point_id": "M01.temp", "device_id": "M01", "code": "temp", "offset": 0, "type": "int16", "scale": -1.0}
            ]
        })").ok);
    }

    void testQtRuntimeModulesAvailable() {
        QVERIFY2(QSqlDatabase::isDriverAvailable(QStringLiteral("QSQLITE")),
                 "QSQLITE driver is not available");
        QModbusTcpServer server;
        QModbusTcpClient client;
        QCOMPARE(server.state(), QModbusDevice::UnconnectedState);
        QCOMPARE(client.state(), QModbusDevice::UnconnectedState);
    }
};

QTEST_MAIN(CoreTests)
#include "core_tests.moc"
