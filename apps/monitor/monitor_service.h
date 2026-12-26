#pragma once

#include "industrial/core/types.h"
#include "industrial/alarms/alarm_engine.h"
#include "industrial/storage/alarm_store.h"
#include "industrial/storage/storage_config.h"
#include "industrial/storage/storage_writer.h"

#include <QMap>
#include <QObject>
#include <QStringList>
#include <QThread>
#include <QVector>
#include <map>
#include <mutex>

struct Reading {
    QString key, group, label, unit;
    double value = 0;
    qint64 tsMs = 0;
    bool stale = false;
    quint64 seq = 0;
};

struct NodeView {
    QString id, status;
    bool running = false;
    quint64 batches = 0, samples = 0;
    QVector<Reading> readings;
};

struct TrendPoint {
    qint64 ms;
    double value;
    bool gap;
};

class NodeSession;

struct AlarmView {
    industrial::alarms::AlarmEvent event;
    bool live = false;
};

// Only snapshots cross the thread boundary. The UI never touches a socket or timer.
class MonitorService final : public QObject {
    Q_OBJECT
public:
    explicit MonitorService(industrial::core::SystemConfig config, QObject* parent = nullptr);
    ~MonitorService() override;
    industrial::core::Result<bool> start(const QString& databasePath = {},
        industrial::storage::Backend backend = industrial::storage::Backend::Sqlite);
    void stop();
    QString databasePath() const { return QString::fromStdString(storageConfig_.database); }
    industrial::storage::StorageConfig storageConfig() const { return storageConfig_; }
    QString sampleStorageLabel() const;
    industrial::storage::WriterStats storageStats() const;
    std::vector<AlarmView> alarmSnapshot() const;
    bool acknowledgeAlarm(std::int64_t eventId);
    QString alarmError() const;
    void setRunning(const QString& nodeId, bool running);
    QVector<NodeView> snapshot() const;
    // Rolling chart positions are monotonic. Reading::tsMs remains UTC for display/storage.
    static qint64 timelineMs();
    QVector<TrendPoint> history(const QString& nodeId, const QString& key) const;

signals:
    void alarmsChanged();
    void logMessage(const QString& line);
    void commandsReady();

private:
    friend class NodeSession;
    void enqueueLog(const QString& line);
    void changeState(int index, QString status, bool running, bool invalidate);
    void publish(int index, QVector<Reading> batch);
    void append(int index, const QString& key, TrendPoint point);
    void evaluateAlarms(int index, const QVector<Reading>& batch);
    void applyChanges(std::vector<industrial::alarms::AlarmEvent> events);
    void persistAlarm(const industrial::alarms::AlarmEvent& event);

    industrial::core::SystemConfig config_;
    QThread thread_;
    bool started_ = false;
    QMap<QString, NodeSession*> sessions_; // acquisition thread only
    mutable std::mutex mutex_;
    QMap<QString, bool> commands_;
    QStringList logs_;
    QVector<NodeView> views_;
    QVector<QMap<QString, QVector<TrendPoint>>> history_;
    quint64 nextSeq_ = 0;
    industrial::storage::StorageConfig storageConfig_;
    std::string runId_;
    std::unique_ptr<industrial::storage::StorageWriter> writer_;
    std::map<int, std::map<QString, industrial::alarms::AlarmEngine>> engines_; // acquisition only
    mutable std::mutex alarmMutex_;
    std::vector<AlarmView> alarms_;
    industrial::storage::AlarmStore alarmStore_;
    bool alarmRejected_ = false;
};
