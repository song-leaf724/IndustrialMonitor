#include "industrial/core/config_loader.h"
#include "main_window.h"
#include "monitor_service.h"

#include <QApplication>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>
#include <QString>
#include <QTimer>

#include <iostream>
#include <utility>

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
    QCoreApplication::setApplicationVersion(QStringLiteral(INDUSTRIAL_VERSION));

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("GPU/Linux and Modbus TCP monitor"));
    parser.addHelpOption();
    parser.addVersionOption();

    const QCommandLineOption config_opt(QStringLiteral("config"), QStringLiteral("Path to JSON config file."), QStringLiteral("path"));
    const QCommandLineOption source_opt(QStringLiteral("source"), QStringLiteral("Data source: auto|node|modbus|mock."), QStringLiteral("type"), QStringLiteral("auto"));
    const QCommandLineOption host_opt(QStringLiteral("host"), QStringLiteral("Single server host override."), QStringLiteral("ip"));
    const QCommandLineOption port_opt(QStringLiteral("port"), QStringLiteral("Single server port override."), QStringLiteral("port"));
    const QCommandLineOption log_stdout_opt(QStringLiteral("log-stdout"), QStringLiteral("Print communication logs to stdout."));
    const QCommandLineOption auto_quit_opt(QStringLiteral("auto-quit-ms"), QStringLiteral("Auto exit after N ms."), QStringLiteral("ms"), QStringLiteral("0"));
    const QCommandLineOption dbOpt("db", "SQLite database file (default: application data directory). "
                                       "With chunk storage, samples go to PATH.imc.", "path");
    const QCommandLineOption storageOpt("storage", "Sample storage backend: sqlite|chunk.", "backend", "sqlite");
    const QCommandLineOption noStorage("no-storage", "Disable persistent history for this session.");
    parser.addOptions({config_opt, source_opt, host_opt, port_opt, log_stdout_opt, auto_quit_opt,
                       dbOpt, storageOpt, noStorage});
    parser.process(app);

    using industrial::storage::Backend;
    const auto storageMode = parser.value(storageOpt);
    if (storageMode != QStringLiteral("sqlite") && storageMode != QStringLiteral("chunk")) {
        std::cerr << "Invalid --storage value. Use sqlite or chunk.\n";
        return 1;
    }
    if (parser.isSet(storageOpt) && parser.isSet(noStorage)) {
        std::cerr << "--storage cannot be used with --no-storage.\n";
        return 1;
    }
    const auto backend = storageMode == QStringLiteral("chunk") ? Backend::Chunk : Backend::Sqlite;

    const auto mode = parser.value(source_opt).toLower();
    industrial::core::SystemConfig config;
    if (mode == "node" && !parser.isSet(config_opt)) {
        config.devices.push_back({"local", "Linux", "127.0.0.1", 19090, 1, 1000, "node"});
    } else {
        auto result = industrial::core::loadConfigFromFile(resolveConfigPath(parser.value(config_opt)).toStdString());
        if (!result.ok) {
            std::cerr << "Config error: " << result.error << '\n';
            return 1;
        }
        config = std::move(result.value);
        for (auto& device : config.devices) {
            if (mode == "mock" && device.protocol == "modbus") device.protocol = "mock";
            if (mode != "auto" && mode.toStdString() != device.protocol) {
                std::cerr << "Invalid --source or protocol mismatch. Use auto for mixed configurations.\n";
                return 1;
            }
        }
    }
    if (parser.isSet(host_opt) || parser.isSet(port_opt)) {
        if (config.devices.size() != 1) {
            std::cerr << "Host/port overrides require a single node.\n";
            return 1;
        }
        auto& device = config.devices.front();
        if (parser.isSet(host_opt)) device.host = parser.value(host_opt).toStdString();
        if (parser.isSet(port_opt)) {
            device.port = parser.value(port_opt).toUShort();
            if (device.port == 0) {
                std::cerr << "Invalid --port value\n";
                return 1;
            }
        }
    }

    QString databasePath;
    if (parser.isSet(dbOpt)) {
        if (parser.isSet(noStorage) || parser.value(dbOpt).trimmed().isEmpty()) {
            std::cerr << "--db requires a file path and cannot be used with --no-storage.\n";
            return 1;
        }
        databasePath = QFileInfo(parser.value(dbOpt)).absoluteFilePath();
    } else if (!parser.isSet(noStorage)) {
        const auto dir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
        if (dir.isEmpty() || !QDir().mkpath(dir)) {
            std::cerr << "Cannot create history directory. Use --db PATH or --no-storage.\n";
            return 1;
        }
        databasePath = QDir(dir).filePath(mode == "mock" ? "demo.db" : "monitor.db");
    }

    MonitorService service(std::move(config));
    if (parser.isSet(log_stdout_opt)) {
        QObject::connect(&service, &MonitorService::logMessage, &app, [](const QString& line) {
            std::cout << line.toUtf8().toStdString() << '\n' << std::flush;
        });
    }
    const auto started = service.start(databasePath, backend);
    if (!started.ok) {
        std::cerr << "Cannot start monitor: " << started.error << "\nUse --db PATH or --no-storage.\n";
        return 1;
    }
    MainWindow window(&service);
    window.show();
    bool ok_ms = false;
    const int auto_quit_ms = parser.value(auto_quit_opt).toInt(&ok_ms);
    if (ok_ms && auto_quit_ms > 0) {
        QTimer::singleShot(auto_quit_ms, &app, &QApplication::quit);
    }

    const int result = app.exec();
    service.stop();
    if (!service.alarmError().isEmpty()) {
        std::cerr << "Incomplete alarm history: " << service.alarmError().toStdString() << '\n';
        return 2;
    }
    const auto stats = service.storageStats();
    if (!databasePath.isEmpty() && parser.isSet(log_stdout_opt)) {
        std::cout << "Storage committed=" << stats.committed << " duplicates=" << stats.duplicates
                  << " pending=" << stats.queued + stats.inflight << " rejected=" << stats.rejected
                  << " failed=" << stats.failed << '\n';
    }
    if (!stats.error.empty() || stats.failed || stats.rejected) {
        std::cerr << "Incomplete history: " << stats.error << " rejected=" << stats.rejected
                  << " failed=" << stats.failed << '\n';
        return 2;
    }
    return result;
}
