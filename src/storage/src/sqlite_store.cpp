#include "industrial/storage/storage_config.h"

#include <QByteArray>
#include <QDir>
#include <QFileInfo>
#include <QSaveFile>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QUuid>
#include <QVariant>

#include <algorithm>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace industrial::storage {

namespace {

constexpr const char* schema[] = {
    "CREATE TABLE IF NOT EXISTS runs ("
    "run_id TEXT NOT NULL PRIMARY KEY CHECK (run_id <> ''), start_ms INTEGER NOT NULL)",
    "CREATE TABLE IF NOT EXISTS devices ("
    "device_id TEXT NOT NULL PRIMARY KEY CHECK (device_id <> ''))",
    "CREATE TABLE IF NOT EXISTS points ("
    "point_id TEXT NOT NULL PRIMARY KEY CHECK (point_id <> ''),"
    "device_id TEXT NOT NULL REFERENCES devices(device_id), label TEXT NOT NULL, unit TEXT NOT NULL)",
    "CREATE TABLE IF NOT EXISTS samples ("
    "run_id TEXT NOT NULL REFERENCES runs(run_id) DEFERRABLE INITIALLY DEFERRED,"
    "seq INTEGER NOT NULL,"
    "point_id TEXT NOT NULL REFERENCES points(point_id) DEFERRABLE INITIALLY DEFERRED,"
    "ts_ms INTEGER NOT NULL, value REAL NOT NULL, quality INTEGER NOT NULL CHECK (quality IN (0, 1, 2)),"
    "PRIMARY KEY (run_id, seq))",
    "CREATE INDEX IF NOT EXISTS samples_point_time ON samples(point_id, ts_ms)",
    "CREATE INDEX IF NOT EXISTS samples_time ON samples(ts_ms, run_id, (seq < 0), seq)",
    "CREATE TABLE IF NOT EXISTS alarms ("
    "event_id INTEGER PRIMARY KEY, point_id TEXT NOT NULL REFERENCES points(point_id),"
    "rule_id TEXT NOT NULL, start_ms INTEGER NOT NULL, end_ms INTEGER,"
    "peak REAL NOT NULL, ack_ms INTEGER, reason TEXT NOT NULL)",
    "CREATE INDEX IF NOT EXISTS alarms_time ON alarms(start_ms, event_id)",
    "CREATE TABLE IF NOT EXISTS connection_events ("
    "event_id INTEGER PRIMARY KEY, device_id TEXT NOT NULL REFERENCES devices(device_id),"
    "ts_ms INTEGER NOT NULL, state TEXT NOT NULL, reason TEXT NOT NULL)",
};

std::string sqlError(const char* operation, const QSqlError& error) {
    return std::string(operation) + ": " + error.text().toStdString();
}

class SqliteStore final : public SampleStore {
public:
    ~SqliteStore() override { close(); }

    Result<bool> open(const std::string& path, bool readOnly) override;
    Result<std::size_t> appendBatch(std::span<const StoredSample> samples) override;
    Result<bool> flush() override;
    Result<std::vector<StoredSample>> queryRange(const RangeQuery& query) override;
    void close() override;

    template <typename Visitor>
    Result<bool> visitRange(const RangeQuery& range, Visitor&& visit);

private:
    Result<bool> initializeWriter();
    std::string rollback(std::string error);

    QSqlDatabase db_;
    QString connectionName_;
    bool readOnly_ = false;
};

Result<bool> SqliteStore::open(const std::string& path, bool readOnly) {
    close();
    if (path.empty()) {
        return Result<bool>::failure("SQLite path is empty");
    }

    connectionName_ = QStringLiteral("industrial-storage-") + QUuid::createUuid().toString();
    db_ = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connectionName_);
    db_.setDatabaseName(QString::fromStdString(path));
    db_.setConnectOptions(readOnly
        ? QStringLiteral("QSQLITE_OPEN_READONLY;QSQLITE_BUSY_TIMEOUT=5000")
        : QStringLiteral("QSQLITE_BUSY_TIMEOUT=5000"));

    if (!db_.open()) {
        auto error = sqlError("Open SQLite database", db_.lastError());
        close();
        return Result<bool>::failure(std::move(error));
    }
    readOnly_ = readOnly;
    if (readOnly_) {
        return Result<bool>::success(true);
    }

    auto result = initializeWriter();
    if (!result.ok) {
        close();
    }
    return result;
}

Result<bool> SqliteStore::initializeWriter() {
    QSqlQuery query(db_);
    if (!query.exec(QStringLiteral("PRAGMA foreign_keys = ON"))) {
        return Result<bool>::failure(sqlError("Enable SQLite foreign keys", query.lastError()));
    }
    if (!query.exec(QStringLiteral("PRAGMA journal_mode = WAL")) || !query.next()) {
        return Result<bool>::failure(sqlError("Enable SQLite WAL", query.lastError()));
    }
    if (query.value(0).toString() != QStringLiteral("wal")) {
        return Result<bool>::failure("SQLite did not enable WAL mode");
    }
    query.finish();
    if (!query.exec(QStringLiteral("PRAGMA synchronous = FULL"))) {
        return Result<bool>::failure(sqlError("Set SQLite synchronous mode", query.lastError()));
    }

    if (!db_.transaction()) {
        return Result<bool>::failure(sqlError("Begin SQLite schema transaction", db_.lastError()));
    }
    for (const auto* statement : schema) {
        if (!query.exec(QString::fromLatin1(statement))) {
            return Result<bool>::failure(rollback(sqlError("Create SQLite schema", query.lastError())));
        }
    }
    if (!db_.commit()) {
        return Result<bool>::failure(rollback(sqlError("Commit SQLite schema", db_.lastError())));
    }
    return Result<bool>::success(true);
}

std::string SqliteStore::rollback(std::string error) {
    if (!db_.rollback()) {
        error += "; " + sqlError("Roll back SQLite transaction", db_.lastError());
    }
    return error;
}

Result<std::size_t> SqliteStore::appendBatch(std::span<const StoredSample> samples) {
    if (!db_.isOpen() || readOnly_) {
        return Result<std::size_t>::failure("SQLite store is not open for writing");
    }
    if (samples.empty()) {
        return Result<std::size_t>::success(0);
    }

    QSqlQuery insertRun(db_);
    QSqlQuery insertDevice(db_);
    QSqlQuery insertPoint(db_);
    QSqlQuery pointDevice(db_);
    QSqlQuery insertSample(db_);
    if (!insertRun.prepare(QStringLiteral(
            "INSERT INTO runs(run_id, start_ms) VALUES (?, ?) ON CONFLICT(run_id) DO NOTHING"))) {
        return Result<std::size_t>::failure(sqlError("Prepare run insert", insertRun.lastError()));
    }
    if (!insertDevice.prepare(QStringLiteral(
            "INSERT INTO devices(device_id) VALUES (?) ON CONFLICT(device_id) DO NOTHING"))) {
        return Result<std::size_t>::failure(sqlError("Prepare device insert", insertDevice.lastError()));
    }
    if (!insertPoint.prepare(QStringLiteral(
            "INSERT INTO points(point_id, device_id, label, unit) VALUES (?, ?, ?, ?) "
            "ON CONFLICT(point_id) DO NOTHING"))) {
        return Result<std::size_t>::failure(sqlError("Prepare point insert", insertPoint.lastError()));
    }
    if (!pointDevice.prepare(QStringLiteral("SELECT device_id FROM points WHERE point_id = ?"))) {
        return Result<std::size_t>::failure(sqlError("Prepare point device lookup", pointDevice.lastError()));
    }
    if (!insertSample.prepare(QStringLiteral(
            "INSERT INTO samples(run_id, seq, point_id, ts_ms, value, quality) VALUES (?, ?, ?, ?, ?, ?) "
            "ON CONFLICT(run_id, seq) DO NOTHING"))) {
        return Result<std::size_t>::failure(sqlError("Prepare sample insert", insertSample.lastError()));
    }
    if (!db_.transaction()) {
        return Result<std::size_t>::failure(sqlError("Begin SQLite batch transaction", db_.lastError()));
    }

    std::size_t inserted = 0;
    std::unordered_set<std::string_view> runs;
    std::unordered_set<std::string_view> devices;
    std::unordered_map<std::string_view, std::string_view> points;
    for (const auto& item : samples) {
        const auto& sample = item.sample;
        const auto runId = QString::fromStdString(item.run_id);
        const auto pointId = QString::fromStdString(sample.point_id);
        insertSample.bindValue(0, runId);
        // SQLite INTEGER is signed. Query order places the upper half of uint64_t after the lower half.
        insertSample.bindValue(1, static_cast<qlonglong>(sample.seq));
        insertSample.bindValue(2, pointId);
        insertSample.bindValue(3, static_cast<qlonglong>(sample.ts_ms));
        insertSample.bindValue(4, sample.value);
        insertSample.bindValue(5, static_cast<int>(sample.quality));
        if (!insertSample.exec()) {
            return Result<std::size_t>::failure(rollback(sqlError("Insert sample", insertSample.lastError())));
        }
        if (insertSample.numRowsAffected() == 0) {
            continue;
        }
        ++inserted;

        // Deferred foreign keys allow duplicate identities to skip metadata work entirely.
        if (runs.insert(item.run_id).second) {
            insertRun.bindValue(0, runId);
            insertRun.bindValue(1, static_cast<qlonglong>(sample.ts_ms));
            if (!insertRun.exec()) {
                return Result<std::size_t>::failure(rollback(sqlError("Insert run", insertRun.lastError())));
            }
        }
        if (devices.insert(item.device_id).second) {
            insertDevice.bindValue(0, QString::fromStdString(item.device_id));
            if (!insertDevice.exec()) {
                return Result<std::size_t>::failure(rollback(sqlError("Insert device", insertDevice.lastError())));
            }
        }
        const auto [point, newPoint] = points.try_emplace(sample.point_id, item.device_id);
        if (point->second != item.device_id) {
            return Result<std::size_t>::failure(rollback("Point belongs to a different device: " + sample.point_id));
        }
        if (newPoint) {
            const auto deviceId = QString::fromStdString(item.device_id);
            insertPoint.bindValue(0, pointId);
            insertPoint.bindValue(1, deviceId);
            insertPoint.bindValue(2, QString::fromStdString(item.label));
            insertPoint.bindValue(3, QString::fromStdString(item.unit));
            if (!insertPoint.exec()) {
                return Result<std::size_t>::failure(rollback(sqlError("Insert point", insertPoint.lastError())));
            }
            if (insertPoint.numRowsAffected() == 0) {
                pointDevice.bindValue(0, pointId);
                if (!pointDevice.exec() || !pointDevice.next()) {
                    const auto error = sqlError("Read point device", pointDevice.lastError());
                    pointDevice.finish();
                    return Result<std::size_t>::failure(rollback(error));
                }
                const auto existingDevice = pointDevice.value(0).toString();
                pointDevice.finish();
                if (existingDevice != deviceId) {
                    return Result<std::size_t>::failure(
                        rollback("Point belongs to a different device: " + sample.point_id));
                }
            }
        }
    }

    if (!db_.commit()) {
        return Result<std::size_t>::failure(rollback(sqlError("Commit SQLite batch", db_.lastError())));
    }
    return Result<std::size_t>::success(inserted);
}

Result<bool> SqliteStore::flush() {
    // appendBatch commits synchronously, so there are no pending writes to flush.
    if (!db_.isOpen()) {
        return Result<bool>::failure("SQLite store is closed");
    }
    return Result<bool>::success(true);
}

template <typename Visitor>
Result<bool> SqliteStore::visitRange(const RangeQuery& range, Visitor&& visit) {
    if (!db_.isOpen()) {
        return Result<bool>::failure("SQLite store is closed");
    }
    if (range.start_ms >= range.end_ms) {
        return Result<bool>::success(true);
    }

    QString sql = QStringLiteral(
        "SELECT s.run_id, p.device_id, s.point_id, s.ts_ms, s.seq, s.value, s.quality, p.label, p.unit "
        "FROM samples AS s JOIN points AS p ON p.point_id = s.point_id "
        "WHERE s.ts_ms >= ? AND s.ts_ms < ?");
    if (!range.point_id.empty()) {
        sql += QStringLiteral(" AND s.point_id = ?");
    }
    if (!range.device_id.empty()) {
        sql += QStringLiteral(" AND p.device_id = ?");
    }
    if (range.limit == 0) {
        sql += QStringLiteral(" ORDER BY s.ts_ms, s.run_id, (s.seq < 0), s.seq");
    } else {
        sql += QStringLiteral(" ORDER BY s.ts_ms DESC, s.run_id DESC, (s.seq < 0) DESC, s.seq DESC LIMIT ?");
    }

    QSqlQuery query(db_);
    query.setForwardOnly(true);
    if (!query.prepare(sql)) {
        return Result<bool>::failure(sqlError("Prepare range query", query.lastError()));
    }
    query.addBindValue(static_cast<qlonglong>(range.start_ms));
    query.addBindValue(static_cast<qlonglong>(range.end_ms));
    if (!range.point_id.empty()) {
        query.addBindValue(QString::fromStdString(range.point_id));
    }
    if (!range.device_id.empty()) {
        query.addBindValue(QString::fromStdString(range.device_id));
    }
    if (range.limit != 0) {
        const auto limit = std::min<std::uint64_t>(range.limit, std::numeric_limits<qlonglong>::max());
        query.addBindValue(static_cast<qlonglong>(limit));
    }
    if (!query.exec()) {
        return Result<bool>::failure(sqlError("Query samples", query.lastError()));
    }

    while (query.next()) {
        if (!visit(StoredSample{
            .run_id = query.value(0).toString().toStdString(),
            .device_id = query.value(1).toString().toStdString(),
            .sample = {
                .point_id = query.value(2).toString().toStdString(),
                .ts_ms = query.value(3).toLongLong(),
                .seq = static_cast<std::uint64_t>(query.value(4).toLongLong()),
                .value = query.value(5).toDouble(),
                .quality = static_cast<core::SampleQuality>(query.value(6).toInt()),
            },
            .label = query.value(7).toString().toStdString(),
            .unit = query.value(8).toString().toStdString(),
        })) {
            return Result<bool>::success(false);
        }
    }
    if (query.lastError().isValid()) {
        return Result<bool>::failure(sqlError("Read samples", query.lastError()));
    }
    return Result<bool>::success(true);
}

Result<std::vector<StoredSample>> SqliteStore::queryRange(const RangeQuery& range) {
    using QueryResult = Result<std::vector<StoredSample>>;
    std::vector<StoredSample> rows;
    const auto result = visitRange(range, [&rows](StoredSample row) {
        rows.push_back(std::move(row));
        return true;
    });
    if (!result.ok) {
        return QueryResult::failure(result.error);
    }
    if (range.limit != 0) {
        std::reverse(rows.begin(), rows.end());
    }
    return QueryResult::success(std::move(rows));
}

void SqliteStore::close() {
    if (connectionName_.isEmpty()) {
        return;
    }
    db_.close();
    db_ = QSqlDatabase();
    QSqlDatabase::removeDatabase(connectionName_);
    connectionName_.clear();
}

QByteArray csvField(const std::string& field) {
    QByteArray bytes = QByteArray::fromStdString(field);
    if (bytes.contains(',') || bytes.contains('"') || bytes.contains('\r') || bytes.contains('\n')) {
        bytes.replace("\"", "\"\"");
        bytes.prepend('"');
        bytes.append('"');
    }
    return bytes;
}

QByteArray csvRow(const StoredSample& row) {
    const auto& sample = row.sample;
    return QByteArray::number(static_cast<qlonglong>(sample.ts_ms)) + ','
        + csvField(row.device_id) + ',' + csvField(sample.point_id) + ',' + csvField(row.label) + ','
        + QByteArray::number(sample.value, 'g', std::numeric_limits<double>::max_digits10) + ','
        + csvField(row.unit) + ',' + QByteArray::number(static_cast<int>(sample.quality)) + ','
        + csvField(row.run_id) + ',' + QByteArray::number(static_cast<qulonglong>(sample.seq)) + "\r\n";
}

} // namespace

std::unique_ptr<SampleStore> makeSqliteStore() {
    return std::make_unique<SqliteStore>();
}

Result<std::size_t> exportSqliteCsv(const std::string& dbPath, RangeQuery range,
                                    const std::string& csvPath, std::stop_token stop) {
    return exportHistoryCsv({dbPath}, std::move(range), csvPath, stop);
}

Result<std::size_t> exportHistoryCsv(const StorageConfig& config, RangeQuery range,
                                     const std::string& csvPath, std::stop_token stop) {
    using ExportResult = Result<std::size_t>;
    constexpr auto canceled = "CSV export canceled";
    if (stop.stop_requested()) {
        return ExportResult::failure(canceled);
    }

    const QFileInfo destination(QString::fromStdString(csvPath));
    // QFileInfo equality may treat two absent files as equal. Resolve the parent
    // even when the export target or a SQLite sidecar does not yet exist.
    const auto resolve = [](const QFileInfo& file) {
        const auto canonical = file.canonicalFilePath();
        return canonical.isEmpty()
            ? QDir(file.absoluteDir().canonicalPath()).absoluteFilePath(file.fileName()) : canonical;
    };
    const auto target = resolve(destination);
#ifdef Q_OS_WIN
    constexpr auto sensitivity = Qt::CaseInsensitive;
#else
    constexpr auto sensitivity = Qt::CaseSensitive;
#endif
    const auto database = QString::fromStdString(config.database);
    const auto canonicalDb = resolve(QFileInfo(database));
    for (const auto* suffix : {"", "-wal", "-shm", "-journal", ".imc", ".imc.lock"}) {
        const auto name = database + QString::fromLatin1(suffix);
        if (target.compare(resolve(QFileInfo(name)), sensitivity) == 0 ||
            target.compare(canonicalDb + QString::fromLatin1(suffix), sensitivity) == 0) {
            return ExportResult::failure("CSV destination is a storage file");
        }
    }
    const auto chunkPath = resolve(QFileInfo(database + ".imc"));
    if (target.compare(chunkPath + ".lock", sensitivity) == 0) {
        return ExportResult::failure("CSV destination is a chunk writer lock");
    }

    QSaveFile file(destination.absoluteFilePath());
    if (!file.open(QIODevice::WriteOnly)) {
        return ExportResult::failure(file.errorString().toStdString());
    }
    const QByteArray header = "ts_ms,device_id,point_id,label,value,unit,quality,run_id,seq\r\n";
    if (file.write(header) != header.size()) {
        return ExportResult::failure(file.errorString().toStdString());
    }

    range.limit = 0;
    std::size_t count = 0;
    const auto visit = [&file, &count, stop](const StoredSample& row) {
        if (stop.stop_requested()) {
            return false;
        }
        const auto line = csvRow(row);
        if (file.write(line) != line.size()) {
            return false;
        }
        ++count;
        return true;
    };
    Result<bool> read;
    if (config.backend == Backend::Chunk) {
        read = visitChunkRange(config.samplePath(), config.snapshots, range, visit, stop);
    } else {
        SqliteStore store;
        const auto opened = store.open(config.database, true);
        if (!opened.ok) return ExportResult::failure(opened.error);
        read = store.visitRange(range, visit);
    }
    if (stop.stop_requested()) {
        return ExportResult::failure(canceled);
    }
    if (!read.ok) {
        return ExportResult::failure(read.error);
    }
    if (!read.value || !file.commit()) {
        return ExportResult::failure(file.errorString().toStdString());
    }
    return ExportResult::success(count);
}

} // namespace industrial::storage
