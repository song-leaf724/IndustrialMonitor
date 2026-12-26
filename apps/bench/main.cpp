#include "runner.h"
#include "workload.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QStorageInfo>
#include <QSysInfo>
#include <QTemporaryDir>
#include <QTextStream>
#include <QVariant>

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <thread>

#ifdef _WIN32
#include <qt_windows.h>
#include <psapi.h>
#elif defined(__linux__)
#include <sys/resource.h>
#endif

namespace {
using namespace industrial::bench;

double peakMiB() {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS counters{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof counters))
        return static_cast<double>(counters.PeakWorkingSetSize) / (1024 * 1024);
#elif defined(__linux__)
    rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) == 0) return usage.ru_maxrss / 1024.0;
#endif
    return -1;
}

QString sqliteVersion() {
    auto db = QSqlDatabase::addDatabase("QSQLITE", "bench-environment");
    db.setDatabaseName(":memory:");
    if (!db.open()) throw std::runtime_error("Cannot load QSQLITE");
    QSqlQuery q(db);
    if (!q.exec("SELECT sqlite_version()") || !q.next()) throw std::runtime_error("SQLite version unavailable");
    return q.value(0).toString();
}

void save(const QDir& dir, const QString& name, const QString& contents) {
    QFile file(dir.filePath(name));
    const auto bytes = contents.toUtf8();
    if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly) ||
        file.write(bytes) != bytes.size() || !file.flush())
        throw std::runtime_error("Cannot write " + name.toStdString() + ": " + file.errorString().toStdString());
}

int number(const QCommandLineParser& parser, const QString& key, int low, int high) {
    bool ok = false;
    const int n = parser.value(key).toInt(&ok);
    if (!ok || n < low || n > high)
        throw std::runtime_error(QString("--%1 must be in [%2, %3]").arg(key).arg(low).arg(high).toStdString());
    return n;
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QCommandLineParser parser;
    parser.setApplicationDescription("Sample storage benchmark with deterministic range-query verification");
    parser.addHelpOption();
    parser.addOptions({
        {"output", "New results directory on the volume under test (required).", "dir"},
        {"storage", "Sample storage backend: sqlite|chunk.", "backend", "sqlite"},
        {"samples", "Samples per measured round.", "count", "1000000"},
        {"batch", "Samples per transaction.", "count", "500"},
        {"rounds", "Measured rounds after warmup.", "count", "3"},
        {"queries", "Queries per type and round.", "count", "100"}
    });
    parser.process(app);
    try {
        const int n = number(parser, "samples", 1000, 10000000);
        const int batch = number(parser, "batch", 1, n);
        const int rounds = number(parser, "rounds", 1, 100);
        const int reps = number(parser, "queries", 1, 10000);
        const auto path = parser.value("output");
        using industrial::storage::Backend;
        const auto mode = parser.value("storage");
        if (mode != "sqlite" && mode != "chunk") throw std::runtime_error("Use --storage sqlite or chunk");
        const auto backend = mode == "chunk" ? Backend::Chunk : Backend::Sqlite;
        if (path.isEmpty() || !parser.positionalArguments().isEmpty())
            throw std::runtime_error("Specify --output DIR (see --help)");
        const QDir dir(path);
        if (!QDir().mkdir(dir.absolutePath()))
            throw std::runtime_error("Cannot create output directory. Use a new name under an existing parent.");

        const int warmup = std::min(n, 50000);
        QString info;
        QTextStream env(&info);
        env << "utc=" << QDateTime::currentDateTimeUtc().toString(Qt::ISODate)
            << "\nos=" << QSysInfo::prettyProductName() << "\nkernel=" << QSysInfo::kernelVersion()
            << "\narch=" << QSysInfo::currentCpuArchitecture() << "\nlogical_cpus=" << std::thread::hardware_concurrency()
            << "\nfilesystem=" << QStorageInfo(dir).fileSystemType() << "\nbuild=" << BENCH_CONFIG
            << "\ncompiler=" << BENCH_COMPILER << "\nqt=" << qVersion() << "\nstorage=" << mode;
        if (backend == Backend::Sqlite)
            env << "\nsqlite=" << sqliteVersion() << "\njournal=WAL\nsynchronous=FULL";
        else
            env << "\nformat=IMC1\nblock_size=256\nsynchronous=QFile::flush";
        env << "\nseed=" << seed << "\nsamples=" << n
            << "\nbatch=" << batch << "\nwarmup_samples=" << warmup << "\nrounds=" << rounds
            << "\nqueries_per_kind=" << reps << '\n';
        save(dir, "environment.txt", info);

        const auto rows = generate(n);
        const auto execute = [&](int count, int repeats) {
            QTemporaryDir tmp(dir.filePath("trial-XXXXXX"));
            if (!tmp.isValid()) throw std::runtime_error("Cannot create trial directory");
            return run(tmp.filePath("samples.db").toStdString(),
                       std::span(rows).first(count), batch, repeats, backend);
        };
        std::cout << "Warmup: " << warmup << " samples" << std::endl;
        execute(warmup, std::min(reps, 5));

        QString summary;
        QFile raw(dir.filePath("timings.csv"));
        if (!raw.open(QIODevice::WriteOnly | QIODevice::NewOnly))
            throw std::runtime_error("Cannot create timings.csv");
        QTextStream totals(&summary), timings(&raw);
        totals.setRealNumberPrecision(12);
        totals << "round,samples,batch,queries_per_kind,write_ms,points_per_s,commit_p95_ms,"
                  "single_p50_ms,single_p95_ms,multi_p50_ms,multi_p95_ms,reopen_ms,"
                  "db_bytes,wal_bytes,aux_bytes,bytes_per_point,peak_rss_mib,verified\n";
        timings << "round,operation,index,elapsed_ms\n";
        timings.setRealNumberNotation(QTextStream::FixedNotation);
        timings.setRealNumberPrecision(6);
        for (int i = 1; i <= rounds; ++i) {
            const auto r = execute(n, reps);
            const auto space = r.db_bytes + r.wal_bytes + r.aux_bytes;
            if (r.verified != rows.size() || r.write_ms <= 0) throw std::runtime_error("Incomplete trial");
            const auto rate = n * 1000.0 / r.write_ms;
            totals << i << ',' << n << ',' << batch << ',' << reps << ',' << r.write_ms << ',' << rate << ','
                   << percentile(r.commit_ms, .95) << ',' << percentile(r.single_ms, .50) << ','
                   << percentile(r.single_ms, .95) << ',' << percentile(r.multi_ms, .50) << ','
                   << percentile(r.multi_ms, .95) << ',' << r.reopen_ms << ',' << r.db_bytes << ','
                   << r.wal_bytes << ',' << r.aux_bytes << ',' << static_cast<double>(space) / n << ','
                   << peakMiB() << ',' << r.verified << '\n';
            const auto record = [&](const char* kind, const std::vector<double>& values) {
                int index = 0;
                for (double ms : values) timings << i << ',' << kind << ',' << ++index << ',' << ms << '\n';
            };
            record("commit", r.commit_ms);
            record("single", r.single_ms);
            record("multi", r.multi_ms);
            timings.flush();
            if (timings.status() != QTextStream::Ok || !raw.flush())
                throw std::runtime_error("Cannot write timings.csv");
            std::cout << "Round " << i << ": " << r.verified << " verified, " << rate << " points/s" << std::endl;
        }
        save(dir, "summary.csv", summary);
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "bench: " << e.what() << '\n';
        return 1;
    }
}
