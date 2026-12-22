#include "industrial/core/config_loader.h"
#include "main_window.h"
#include "mock_data_source.h"

#include <QApplication>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QFileInfo>
#include <QMetaType>
#include <QString>
#include <QTimer>
#include <QVector>

#include <iostream>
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
    QCoreApplication::setApplicationVersion(QStringLiteral("0.1.0"));

    qRegisterMetaType<industrial::core::Sample>("industrial::core::Sample");
    qRegisterMetaType<QVector<industrial::core::Sample>>("QVector<industrial::core::Sample>");

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Industrial motor monitoring client (W1 mock UI)"));
    parser.addHelpOption();
    parser.addVersionOption();

    const QCommandLineOption config_opt(
        QStringLiteral("config"),
        QStringLiteral("Path to JSON config file."),
        QStringLiteral("path"));
    const QCommandLineOption auto_quit_opt(
        QStringLiteral("auto-quit-ms"),
        QStringLiteral("Automatically exit after N milliseconds (smoke test)."),
        QStringLiteral("ms"),
        QStringLiteral("0"));
    parser.addOption(config_opt);
    parser.addOption(auto_quit_opt);
    parser.process(app);

    const QString config_path = resolveConfigPath(parser.value(config_opt));
    const auto cfg_result = industrial::core::loadConfigFromFile(config_path.toUtf8().toStdString());
    if (!cfg_result.ok) {
        std::cerr << "Config error: " << cfg_result.error << '\n';
        return 1;
    }

    const auto& device = cfg_result.value.devices.front();
    std::vector<industrial::core::PointConfig> device_points;
    for (const auto& pt : cfg_result.value.points) {
        if (pt.device_id == device.device_id) {
            device_points.push_back(pt);
        }
    }

    MockDataSource data_source(device, device_points);
    MainWindow window(device, device_points, &data_source);
    window.show();
    data_source.start();

    bool ok_ms = false;
    const int auto_quit_ms = parser.value(auto_quit_opt).toInt(&ok_ms);
    if (ok_ms && auto_quit_ms > 0) {
        QTimer::singleShot(auto_quit_ms, &app, &QApplication::quit);
    }

    return app.exec();
}
