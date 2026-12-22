#include "industrial/core/config_loader.h"

#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QFileInfo>
#include <QModbusTcpServer>
#include <QString>

#include <iostream>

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

} // namespace

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("IndustrialSimulator"));
    QCoreApplication::setApplicationVersion(QStringLiteral("0.1.0"));

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Modbus TCP motor simulator (W1 skeleton)"));
    parser.addHelpOption();
    parser.addVersionOption();

    const QCommandLineOption config_opt(
        QStringLiteral("config"),
        QStringLiteral("Path to JSON config file."),
        QStringLiteral("path"));
    parser.addOption(config_opt);
    parser.process(app);

    const QString config_path = resolveConfigPath(parser.value(config_opt));
    const auto cfg_result = industrial::core::loadConfigFromFile(config_path.toUtf8().toStdString());
    if (!cfg_result.ok) {
        std::cerr << "Config error: " << cfg_result.error << '\n';
        return 1;
    }

    // Verify Qt SerialBus Modbus server runtime availability.
    QModbusTcpServer server;
    if (server.state() != QModbusDevice::UnconnectedState) {
        std::cerr << "Unexpected initial QModbusTcpServer state\n";
        return 1;
    }

    std::cout << "IndustrialSimulator W1 ready (QModbusTcpServer available)\n";
    std::cout << "Config: " << config_path.toUtf8().toStdString() << '\n';
    std::cout << "Devices (" << cfg_result.value.devices.size() << "):\n";
    for (const auto& d : cfg_result.value.devices) {
        std::cout << "  - " << d.device_id << " (" << d.name << ") "
                  << d.host << ':' << d.port
                  << " unit=" << static_cast<int>(d.unit_id)
                  << " poll_ms=" << d.poll_ms << '\n';
    }
    std::cout << "Points (" << cfg_result.value.points.size() << "):\n";
    for (const auto& p : cfg_result.value.points) {
        std::cout << "  - " << p.point_id << " offset=" << p.offset
                  << " type=" << industrial::core::toCString(p.type)
                  << " scale=" << p.scale
                  << " unit=" << p.unit << '\n';
    }
    std::cout << "Note: Live Modbus TCP serving will be enabled in W2.\n";
    return 0;
}
