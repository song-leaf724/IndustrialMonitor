#include "industrial/storage/alarm_store.h"

#include <QFileInfo>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QUuid>
#include <QVariant>

#include <algorithm>
#include <cmath>
#include <exception>
#include <limits>

namespace industrial::storage {
namespace {

using core::Result;
using alarms::AlarmEvent;

constexpr std::size_t capacity = 4096;
constexpr std::size_t batchSize = 128;

std::string sqlError(const char* operation, const QSqlError& error) {
    return std::string(operation) + ": " + error.text().toStdString();
}

struct Connection {
    QString name = QStringLiteral("industrial-alarms-") + QUuid::createUuid().toString();
    QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), name);

    ~Connection() {
        db.close();
        db = QSqlDatabase();
        QSqlDatabase::removeDatabase(name);
    }

    Result<bool> open(const std::string& path, bool readOnly) {
        const auto file = QString::fromStdString(path);
        if (file.isEmpty() || !QFileInfo::exists(file)) {
            return Result<bool>::failure("Alarm database does not exist: " + path);
        }
        db.setDatabaseName(file);
        db.setConnectOptions(readOnly
            ? QStringLiteral("QSQLITE_OPEN_READONLY;QSQLITE_BUSY_TIMEOUT=5000")
            : QStringLiteral("QSQLITE_BUSY_TIMEOUT=5000"));
        if (!db.open()) {
            return Result<bool>::failure(sqlError("Open alarm database", db.lastError()));
        }
        return Result<bool>::success(true);
    }
};

QString sqlText(const std::string& value) {
    return value.empty() ? QStringLiteral("") : QString::fromStdString(value);
}

QVariant sqlTime(const std::optional<std::int64_t>& value) {
    return value ? QVariant(static_cast<qlonglong>(*value)) : QVariant();
}

std::optional<std::int64_t> optionalTime(const QVariant& value) {
    if (value.isNull()) {
        return std::nullopt;
    }
    return value.toLongLong();
}

enum class Outcome { Written, Rejected, SqlError };

struct WriteResult {
    Outcome outcome;
    std::string error;
};

struct Statements {
    explicit Statements(const QSqlDatabase& db)
        : transaction(db), lookup(db), insertDevice(db), insertPoint(db), upsert(db) {}

    QSqlQuery transaction;
    QSqlQuery lookup;
    QSqlQuery insertDevice;
    QSqlQuery insertPoint;
    QSqlQuery upsert;

    std::string prepare() {
        if (!transaction.exec(QStringLiteral("PRAGMA foreign_keys = ON")) ||
            !transaction.exec(QStringLiteral("PRAGMA synchronous = FULL"))) {
            return sqlError("Configure alarm database", transaction.lastError());
        }
        if (!lookup.prepare(QStringLiteral(
                "SELECT p.device_id, a.point_id, a.rule_id, a.start_ms FROM (SELECT 1) "
                "LEFT JOIN points AS p ON p.point_id = ? LEFT JOIN alarms AS a ON a.event_id = ?"))) {
            return sqlError("Prepare alarm lookup", lookup.lastError());
        }
        if (!insertDevice.prepare(QStringLiteral("INSERT INTO devices(device_id) VALUES (?) "
                                                  "ON CONFLICT(device_id) DO NOTHING"))) {
            return sqlError("Prepare alarm device insert", insertDevice.lastError());
        }
        if (!insertPoint.prepare(QStringLiteral("INSERT INTO points(point_id, device_id, label, unit) "
                                                 "VALUES (?, ?, ?, ?)"))) {
            return sqlError("Prepare alarm point insert", insertPoint.lastError());
        }
        if (!upsert.prepare(QStringLiteral(
                "INSERT INTO alarms (event_id, point_id, rule_id, start_ms, end_ms, peak, ack_ms, reason) "
                "VALUES (?, ?, ?, ?, ?, ?, ?, ?) ON CONFLICT(event_id) DO UPDATE SET "
                "end_ms = COALESCE(alarms.end_ms, excluded.end_ms), "
                "peak = MAX(alarms.peak, excluded.peak), "
                "reason = CASE WHEN alarms.end_ms IS NULL AND excluded.end_ms IS NOT NULL "
                "THEN excluded.reason ELSE alarms.reason END, "
                "ack_ms = COALESCE(alarms.ack_ms, excluded.ack_ms)"))) {
            return sqlError("Prepare alarm write", upsert.lastError());
        }
        return {};
    }

    WriteResult write(const AlarmEvent& event, const std::string& device,
                      const std::string& label, const std::string& unit) {
        const auto pointId = sqlText(event.point_id);
        const auto deviceId = sqlText(device);
        const auto ruleId = sqlText(event.rule_id);
        lookup.bindValue(0, pointId);
        lookup.bindValue(1, static_cast<qlonglong>(event.event_id));
        if (!lookup.exec() || !lookup.next()) {
            return {Outcome::SqlError, sqlError("Read alarm identity", lookup.lastError())};
        }
        const auto existingDevice = lookup.value(0);
        const auto existingPoint = lookup.value(1);
        const auto existingRule = lookup.value(2);
        const auto existingStart = lookup.value(3);
        lookup.finish();
        if (!existingPoint.isNull() && (existingPoint.toString() != pointId ||
            existingRule.toString() != ruleId || existingStart.toLongLong() != event.start_ms)) {
            return {Outcome::Rejected, "Conflicting alarm identity: " + std::to_string(event.event_id)};
        }
        if (!existingDevice.isNull() && existingDevice.toString() != deviceId) {
            return {Outcome::Rejected, "Point belongs to a different device: " + event.point_id};
        }
        if (existingDevice.isNull()) {
            insertDevice.bindValue(0, deviceId);
            if (!insertDevice.exec()) {
                return {Outcome::SqlError, sqlError("Insert alarm device", insertDevice.lastError())};
            }
            insertPoint.bindValue(0, pointId);
            insertPoint.bindValue(1, deviceId);
            insertPoint.bindValue(2, sqlText(label));
            insertPoint.bindValue(3, sqlText(unit));
            if (!insertPoint.exec()) {
                return {Outcome::SqlError, sqlError("Insert alarm point", insertPoint.lastError())};
            }
        }
        upsert.bindValue(0, static_cast<qlonglong>(event.event_id));
        upsert.bindValue(1, pointId);
        upsert.bindValue(2, ruleId);
        upsert.bindValue(3, static_cast<qlonglong>(event.start_ms));
        upsert.bindValue(4, sqlTime(event.end_ms));
        upsert.bindValue(5, event.peak);
        upsert.bindValue(6, sqlTime(event.ack_ms));
        upsert.bindValue(7, sqlText(event.reason));
        if (!upsert.exec()) {
            return {Outcome::SqlError, sqlError("Write alarm", upsert.lastError())};
        }
        return {Outcome::Written, {}};
    }
};

} // namespace

AlarmStore::~AlarmStore() {
    stop();
}

Result<bool> AlarmStore::start(const std::string& path) {
    std::lock_guard lifecycleLock(lifecycle_mutex_);
    {
        std::lock_guard lock(mutex_);
        if (running_) {
            return Result<bool>::failure("Alarm store is already running");
        }
        stopping_ = false;
        error_.clear();
    }
    if (worker_.joinable()) {
        worker_.join();
    }

    std::promise<Result<bool>> started;
    auto result = started.get_future();
    try {
        worker_ = std::thread(&AlarmStore::run, this, path, std::move(started));
    } catch (const std::exception& error) {
        fail(error.what());
        return Result<bool>::failure(error.what());
    }
    auto opened = result.get();
    if (!opened.ok) {
        worker_.join();
    }
    return opened;
}

bool AlarmStore::merge(Pending& older, Pending&& newer) {
    auto& event = older.event;
    if (older.device_id != newer.device_id || event.point_id != newer.event.point_id ||
        event.rule_id != newer.event.rule_id || event.start_ms != newer.event.start_ms) {
        return false;
    }
    event.peak = std::max(event.peak, newer.event.peak);
    if (!event.end_ms && newer.event.end_ms) {
        event.end_ms = newer.event.end_ms;
        event.reason = std::move(newer.event.reason);
    }
    if (!event.ack_ms) {
        event.ack_ms = newer.event.ack_ms;
    }
    return true;
}

bool AlarmStore::enqueue(AlarmEvent event, std::string deviceId, std::string label, std::string unit) {
    std::lock_guard lock(mutex_);
    if (!running_ || stopping_) {
        if (error_.empty()) {
            error_ = "Alarm store is stopped";
        }
        return false;
    }
    if (deviceId.empty() || event.point_id.empty() || event.rule_id.empty() || !std::isfinite(event.peak)) {
        error_ = "Invalid alarm: " + std::to_string(event.event_id);
        return false;
    }
    const auto id = event.event_id;
    Pending pending{std::move(event), std::move(deviceId), std::move(label), std::move(unit)};
    const auto existing = queue_.find(id);
    if (existing != queue_.end()) {
        if (!merge(existing->second, std::move(pending))) {
            error_ = "Conflicting alarm identity: " + std::to_string(id);
            return false;
        }
    } else {
        if (queue_.size() + inflight_ >= capacity) {
            error_ = "Alarm queue is full";
            return false;
        }
        queue_.emplace(id, std::move(pending));
    }
    ready_.notify_one();
    return true;
}

std::string AlarmStore::error() const {
    std::lock_guard lock(mutex_);
    return error_;
}

void AlarmStore::stop() {
    std::lock_guard lifecycleLock(lifecycle_mutex_);
    if (!worker_.joinable()) {
        return;
    }
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    ready_.notify_one();
    worker_.join();
}

void AlarmStore::fail(std::string error) {
    std::lock_guard lock(mutex_);
    error_ = std::move(error);
    queue_.clear();
    inflight_ = 0;
    running_ = false;
}

void AlarmStore::run(const std::string& path, std::promise<Result<bool>> started) {
    bool initialized = false;
    try {
        Connection connection;
        auto opened = connection.open(path, false);
        Statements sql(connection.db);
        const auto setupError = opened.ok ? sql.prepare() : opened.error;
        if (!setupError.empty()) {
            fail(setupError);
            started.set_value(Result<bool>::failure(setupError));
            return;
        }
        {
            std::lock_guard lock(mutex_);
            running_ = true;
        }
        started.set_value(Result<bool>::success(true));
        initialized = true;

        std::vector<Pending> batch;
        batch.reserve(batchSize);
        for (;;) {
            {
                std::unique_lock lock(mutex_);
                ready_.wait(lock, [&] { return stopping_ || !queue_.empty(); });
                if (queue_.empty()) {
                    running_ = false;
                    return;
                }
                for (auto it = queue_.begin(); it != queue_.end() && batch.size() < batchSize;) {
                    batch.push_back(std::move(it->second));
                    it = queue_.erase(it);
                }
                inflight_ = batch.size();
            }

            // Take SQLite's write lock before checking ownership to avoid upgrading a stale WAL snapshot.
            if (!sql.transaction.exec(QStringLiteral("BEGIN IMMEDIATE"))) {
                fail(sqlError("Begin alarm batch", sql.transaction.lastError()));
                return;
            }
            std::string rejected;
            for (const auto& row : batch) {
                const auto result = sql.write(row.event, row.device_id, row.label, row.unit);
                if (result.outcome == Outcome::SqlError) {
                    sql.transaction.exec(QStringLiteral("ROLLBACK"));
                    fail(result.error);
                    return;
                }
                if (result.outcome == Outcome::Rejected) {
                    rejected = result.error;
                }
            }
            if (!sql.transaction.exec(QStringLiteral("COMMIT"))) {
                auto message = sqlError("Commit alarm batch", sql.transaction.lastError());
                sql.transaction.exec(QStringLiteral("ROLLBACK"));
                fail(std::move(message));
                return;
            }

            {
                std::lock_guard lock(mutex_);
                inflight_ = 0;
                if (!rejected.empty()) {
                    error_ = std::move(rejected);
                }
            }
            batch.clear();
        }
    } catch (const std::exception& error) {
        fail(error.what());
        if (!initialized) {
            started.set_value(Result<bool>::failure(error.what()));
        }
    }
}

Result<std::vector<AlarmEvent>> loadAlarms(const std::string& path, std::size_t limit) {
    using Rows = Result<std::vector<AlarmEvent>>;
    Connection connection;
    const auto opened = connection.open(path, true);
    if (!opened.ok) {
        return Rows::failure(opened.error);
    }
    auto statement = QStringLiteral("SELECT event_id, point_id, rule_id, start_ms, end_ms, peak, ack_ms, reason "
                                    "FROM alarms ORDER BY start_ms DESC, event_id DESC");
    if (limit != 0) {
        statement += QStringLiteral(" LIMIT ?");
    }
    QSqlQuery query(connection.db);
    query.setForwardOnly(true);
    if (!query.prepare(statement)) {
        return Rows::failure(sqlError("Prepare alarm history", query.lastError()));
    }
    if (limit != 0) {
        query.addBindValue(static_cast<qlonglong>(std::min<std::uint64_t>(limit, std::numeric_limits<qlonglong>::max())));
    }
    if (!query.exec()) {
        return Rows::failure(sqlError("Query alarm history", query.lastError()));
    }

    std::vector<AlarmEvent> rows;
    while (query.next()) {
        rows.push_back({
            .event_id = query.value(0).toLongLong(),
            .point_id = query.value(1).toString().toStdString(),
            .rule_id = query.value(2).toString().toStdString(),
            .start_ms = query.value(3).toLongLong(),
            .end_ms = optionalTime(query.value(4)),
            .peak = query.value(5).toDouble(),
            .ack_ms = optionalTime(query.value(6)),
            .reason = query.value(7).toString().toStdString(),
        });
    }
    if (query.lastError().isValid()) {
        return Rows::failure(sqlError("Read alarm history", query.lastError()));
    }
    return Rows::success(std::move(rows));
}

} // namespace industrial::storage
