#include "industrial/core/config_loader.h"
#include "modbus_motor_server.h"

#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QFileInfo>
#include <QMetaObject>
#include <QString>
#include <QStringList>
#include <QTimer>

#include <array>
#include <cstdint>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>

namespace {

QString resolveConfigPath(const QString& explicit_path) {
    if (!explicit_path.isEmpty()) {
        return explicit_path;
    }
    const QString local_path = QStringLiteral("configs/demo_single_motor.json");
    if (QFileInfo::exists(local_path)) {
        return local_path;
    }
    return QStringLiteral(INDUSTRIAL_DEFAULT_CONFIG_PATH);
}

bool parseRawRegisters(const QString& text, std::array<std::uint16_t, 4>& out) {
    const QStringList parts = text.split(QLatin1Char(','));
    if (parts.size() != 4) {
        return false;
    }
    for (int i = 0; i < 4; ++i) {
        bool ok = false;
        const int val = parts[i].trimmed().toInt(&ok);
        if (!ok) {
            return false;
        }
        if (i == 0) {
            if (val < -32768 || val > 65535) {
                return false;
            }
            out[0] = static_cast<std::uint16_t>(static_cast<std::int16_t>(val));
        } else {
            if (val < 0 || val > 65535) {
                return false;
            }
            out[static_cast<std::size_t>(i)] = static_cast<std::uint16_t>(val);
        }
    }
    return true;
}

} // namespace

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("IndustrialSimulator"));
    QCoreApplication::setApplicationVersion(QStringLiteral("0.2.0"));

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Modbus TCP motor simulator (W2 live server)"));
    parser.addHelpOption();
    parser.addVersionOption();

    const QCommandLineOption config_opt(QStringLiteral("config"), QStringLiteral("Path to JSON config file."), QStringLiteral("path"));
    const QCommandLineOption host_opt(QStringLiteral("host"), QStringLiteral("Bind host override (e.g. 0.0.0.0)."), QStringLiteral("ip"));
    const QCommandLineOption port_opt(QStringLiteral("port"), QStringLiteral("Bind port override."), QStringLiteral("port"));
    const QCommandLineOption mode_opt(QStringLiteral("mode"), QStringLiteral("Simulation mode: wave|fixed|overheat."), QStringLiteral("mode"), QStringLiteral("wave"));
    const QCommandLineOption raw_opt(QStringLiteral("raw"), QStringLiteral("Fixed raw registers r0,r1,r2,r3 (r0 allows negative int16)."), QStringLiteral("values"));
    const QCommandLineOption temp_opt(QStringLiteral("temp"), QStringLiteral("Override temperature in Celsius."), QStringLiteral("celsius"));
    const QCommandLineOption seed_opt(QStringLiteral("seed"), QStringLiteral("PRNG seed."), QStringLiteral("uint"), QStringLiteral("42"));
    const QCommandLineOption auto_quit_opt(QStringLiteral("auto-quit-ms"), QStringLiteral("Auto exit after N ms."), QStringLiteral("ms"), QStringLiteral("0"));
    parser.addOptions({config_opt, host_opt, port_opt, mode_opt, raw_opt, temp_opt, seed_opt, auto_quit_opt});
    parser.process(app);

    const QString config_path = resolveConfigPath(parser.value(config_opt));
    const auto cfg_result = industrial::core::loadConfigFromFile(config_path.toUtf8().toStdString());
    if (!cfg_result.ok) {
        std::cerr << "Config error: " << cfg_result.error << '\n';
        return 1;
    }

    const auto& dev = cfg_result.value.devices.front();
    const QString bind_host = parser.isSet(host_opt) ? parser.value(host_opt) : QString::fromStdString(dev.host);
    quint16 bind_port = dev.port;
    if (parser.isSet(port_opt)) {
        bool ok = false;
        const uint p = parser.value(port_opt).toUInt(&ok);
        if (!ok || p == 0 || p > 65535) {
            std::cerr << "Invalid --port value\n";
            return 1;
        }
        bind_port = static_cast<quint16>(p);
    }

    bool ok_seed = false;
    const std::uint32_t seed = parser.value(seed_opt).toUInt(&ok_seed);
    ModbusMotorServer server(ok_seed ? seed : 42U);

    const QString mode_str = parser.value(mode_opt).toLower();
    if (mode_str == QStringLiteral("fixed")) {
        server.setMode(SimulationMode::Fixed);
    } else if (mode_str == QStringLiteral("overheat")) {
        server.setMode(SimulationMode::Overheat);
    } else if (mode_str == QStringLiteral("wave")) {
        server.setMode(SimulationMode::Wave);
    } else {
        std::cerr << "Invalid --mode (expected wave|fixed|overheat)\n";
        return 1;
    }

    if (parser.isSet(raw_opt)) {
        std::array<std::uint16_t, 4> raw{};
        if (!parseRawRegisters(parser.value(raw_opt), raw)) {
            std::cerr << "Invalid --raw format (expected r0,r1,r2,r3)\n";
            return 1;
        }
        server.setFixedRegisters(raw);
    }

    if (parser.isSet(temp_opt)) {
        bool ok = false;
        const double t = parser.value(temp_opt).toDouble(&ok);
        if (!ok) {
            std::cerr << "Invalid --temp value\n";
            return 1;
        }
        server.setManualTemperature(t);
    }

    if (!server.startListening(bind_host, bind_port, static_cast<int>(dev.unit_id))) {
        return 1;
    }

    bool ok_ms = false;
    const int auto_quit_ms = parser.value(auto_quit_opt).toInt(&ok_ms);

    if (ok_ms && auto_quit_ms > 0) {
        QTimer::singleShot(auto_quit_ms, &app, &QCoreApplication::quit);
    } else {
        std::cout << "[SIM] Commands: heat <C> | normal | fixed <r0> <r1> <r2> <r3> | drop | resume | status | quit\n"
                  << std::flush;

        std::thread input_thread([&app, &server]() {
            std::string line;
            while (std::getline(std::cin, line)) {
                std::istringstream iss(line);
                std::string cmd;
                if (!(iss >> cmd)) {
                    continue;
                }
                if (cmd == "quit" || cmd == "exit") {
                    QMetaObject::invokeMethod(&app, &QCoreApplication::quit, Qt::QueuedConnection);
                    break;
                }
                if (cmd == "drop") {
                    QMetaObject::invokeMethod(&server, &ModbusMotorServer::dropConnection, Qt::QueuedConnection);
                } else if (cmd == "resume") {
                    QMetaObject::invokeMethod(&server, &ModbusMotorServer::resumeConnection, Qt::QueuedConnection);
                } else if (cmd == "status") {
                    QMetaObject::invokeMethod(&server, &ModbusMotorServer::printStatus, Qt::QueuedConnection);
                } else if (cmd == "normal") {
                    QMetaObject::invokeMethod(&server, [&server]() {
                        server.clearManualTemperature();
                        server.setMode(SimulationMode::Wave);
                    }, Qt::QueuedConnection);
                } else if (cmd == "heat") {
                    double c = 85.0;
                    if (iss >> c) {
                        QMetaObject::invokeMethod(&server, [&server, c]() {
                            server.setManualTemperature(c);
                        }, Qt::QueuedConnection);
                    } else {
                        std::cout << "[SIM] Usage: heat <celsius>\n" << std::flush;
                    }
                } else if (cmd == "fixed") {
                    int r0 = 0, r1 = 0, r2 = 0, r3 = 0;
                    if (iss >> r0 >> r1 >> r2 >> r3) {
                        const std::array<std::uint16_t, 4> regs{
                            static_cast<std::uint16_t>(static_cast<std::int16_t>(r0)),
                            static_cast<std::uint16_t>(r1),
                            static_cast<std::uint16_t>(r2),
                            static_cast<std::uint16_t>(r3),
                        };
                        QMetaObject::invokeMethod(&server, [&server, regs]() {
                            server.setFixedRegisters(regs);
                        }, Qt::QueuedConnection);
                    } else {
                        std::cout << "[SIM] Usage: fixed <r0> <r1> <r2> <r3>\n" << std::flush;
                    }
                } else {
                    std::cout << "[SIM] Unknown command: " << cmd << '\n' << std::flush;
                }
            }
        });
        input_thread.detach();
    }

    const int rc = app.exec();
    server.stopListening();
    return rc;
}
