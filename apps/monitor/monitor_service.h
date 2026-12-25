#pragma once

#include "industrial/core/types.h"
#include "industrial/storage/storage_writer.h"

#include <QMap>
#include <QObject>
#include <QStringList>
#include <QThread>
#include <QVector>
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

// Only snapshots cross the thread boundary. The UI never touches a socket or timer.
class MonitorService final : public QObject {
    Q_OBJECT
public:
    explicit MonitorService(industrial::core::SystemConfig config, QObject* parent = nullptr);
    ~MonitorService() override;
    industrial::core::Result<bool> start(const QString& databasePath = {});
    void stop();
    QString databasePath() const { return databasePath_; }
    industrial::storage::WriterStats storageStats() const;
    void setRunning(const QString& nodeId, bool running);
    QVector<NodeView> snapshot() const;
    // Rolling chart positions are monotonic. Reading::tsMs remains UTC for display/storage.
    static qint64 timelineMs();
    QVector<TrendPoint> history(const QString& nodeId, const QString& key) const;

signals:
    void logMessage(const QString& line);
    void commandsReady();

private:
    friend class NodeSession;
    void enqueueLog(const QString& line);
    void changeState(int index, QString status, bool running, bool invalidate);
    void publish(int index, QVector<Reading> batch);
    void append(int index, const QString& key, TrendPoint point);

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
    QString databasePath_;
    std::string runId_;
    std::unique_ptr<industrial::storage::StorageWriter> writer_;
};
