#include "industrial/core/config_loader.h"
#include "main_window.h"
#include "mock_data_source.h"
#include "modbus_data_source.h"

#include <QApplication>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QFileInfo>
#include <QMetaType>
#include <QString>
#include <QTimer>
#include <QVector>

#include <iostream>
#include <memory>
#include <vector>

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
    QApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("IndustrialMonitor"));
    QCoreApplication::setApplicationVersion(QStringLiteral("0.2.0"));

    qRegisterMetaType<industrial::core::Sample>("industrial::core::Sample");
    qRegisterMetaType<QVector<industrial::core::Sample>>("QVector<industrial::core::Sample>");
    qRegisterMetaType<industrial::acquisition::ConnectionState>("industrial::acquisition::ConnectionState");

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Industrial motor monitoring client (W2 Modbus TCP)"));
    parser.addHelpOption();
    parser.addVersionOption();

    const QCommandLineOption config_opt(QStringLiteral("config"), QStringLiteral("Path to JSON config file."), QStringLiteral("path"));
    const QCommandLineOption source_opt(QStringLiteral("source"), QStringLiteral("Data source: modbus|mock."), QStringLiteral("type"), QStringLiteral("modbus"));
    const QCommandLineOption host_opt(QStringLiteral("host"), QStringLiteral("Modbus server host override."), QStringLiteral("ip"));
    const QCommandLineOption port_opt(QStringLiteral("port"), QStringLiteral("Modbus server port override."), QStringLiteral("port"));
    const QCommandLineOption log_stdout_opt(QStringLiteral("log-stdout"), QStringLiteral("Print communication logs to stdout."));
    const QCommandLineOption auto_quit_opt(QStringLiteral("auto-quit-ms"), QStringLiteral("Auto exit after N ms."), QStringLiteral("ms"), QStringLiteral("0"));
    parser.addOptions({config_opt, source_opt, host_opt, port_opt, log_stdout_opt, auto_quit_opt});
    parser.process(app);

    const QString config_path = resolveConfigPath(parser.value(config_opt));
    const auto cfg_result = industrial::core::loadConfigFromFile(config_path.toUtf8().toStdString());
    if (!cfg_result.ok) {
        std::cerr << "Config error: " << cfg_result.error << '\n';
        return 1;
    }

    auto device = cfg_result.value.devices.front();
    if (parser.isSet(host_opt)) {
        device.host = parser.value(host_opt).toUtf8().toStdString();
    }
    if (parser.isSet(port_opt)) {
        bool ok = false;
        const uint p = parser.value(port_opt).toUInt(&ok);
        if (!ok || p == 0 || p > 65535) {
            std::cerr << "Invalid --port value\n";
            return 1;
        }
        device.port = static_cast<std::uint16_t>(p);
    }

    std::vector<industrial::core::PointConfig> device_points;
    for (const auto& pt : cfg_result.value.points) {
        if (pt.device_id == device.device_id) {
            device_points.push_back(pt);
        }
    }

    std::unique_ptr<MotorDataSource> data_source;
    const QString source_mode = parser.value(source_opt).toLower();
    if (source_mode == QStringLiteral("mock")) {
        data_source = std::make_unique<MockDataSource>(device, device_points);
    } else if (source_mode == QStringLiteral("modbus")) {
        data_source = std::make_unique<ModbusDataSource>(device, device_points);
    } else {
        std::cerr << "Invalid --source (expected modbus|mock)\n";
        return 1;
    }

    if (parser.isSet(log_stdout_opt)) {
        QObject::connect(data_source.get(), &MotorDataSource::logMessage, [](const QString& line) {
            std::cout << line.toUtf8().toStdString() << '\n' << std::flush;
        });
        QObject::connect(data_source.get(), &MotorDataSource::statusChanged, [](const QString& status) {
            std::cout << "[STATUS] " << status.toUtf8().toStdString() << '\n' << std::flush;
        });
    }

    MainWindow window(device, device_points, data_source.get());
    window.show();
    data_source->start();

    bool ok_ms = false;
    const int auto_quit_ms = parser.value(auto_quit_opt).toInt(&ok_ms);
    if (ok_ms && auto_quit_ms > 0) {
        QTimer::singleShot(auto_quit_ms, &app, &QApplication::quit);
    }

    return app.exec();
}
