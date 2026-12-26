#include "monitor_service.h"

#include "industrial/acquisition/telemetry_client.h"
#include "mock_data_source.h"
#include "modbus_data_source.h"

#include <QDateTime>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSet>
#include <QTimer>
#include <QUuid>

#include <algorithm>
#include <chrono>
#include <utility>

using industrial::acquisition::TelemetryClient;
using namespace industrial::core;

namespace {
constexpr std::size_t alarmLimit = 500;
struct Metric { QString label, unit; };
Metric metricInfo(const QString& suffix) {
    static const QMap<QString, Metric> metrics{
        {"cpu_util", {"CPU 利用率", "%"}}, {"mem_used_gb", {"已用内存", "GiB"}},
        {"load_1m", {"1 分钟负载", ""}}, {"temp", {"温度", "℃"}},
        {"util", {"GPU 利用率", "%"}}, {"vram_used_gb", {"已用显存", "GiB"}},
        {"vram_total_gb", {"总显存", "GiB"}}, {"power_w", {"功耗", "W"}}};
    return metrics.value(suffix);
}

QVector<Reading> decodeTelemetry(const QMap<QString, double>& fields) {
    // Only retain known, bounded series even if a peer keeps inventing keys.
    static const QRegularExpression valid(
        R"(^(host\.(cpu_util|mem_used_gb|load_1m)|gpu(0|[1-9][0-9]{0,2})\.(temp|util|vram_used_gb|vram_total_gb|power_w))$)");
    QVector<Reading> batch;
    const auto now = QDateTime::currentMSecsSinceEpoch();
    for (auto it = fields.cbegin(); it != fields.cend(); ++it) {
        const auto& key = it.key();
        if (!valid.match(key).hasMatch()) continue;
        const auto metric = metricInfo(key.section('.', 1));
        batch.push_back({key, key.section('.', 0, 0), metric.label, metric.unit, it.value(), now});
    }
    return batch;
}
} // namespace

// A session and all of its transports are constructed on the acquisition thread.
// Each reconnect gets a new transport so late replies cannot cross attempts.
class NodeSession final : public QObject {
public:
    NodeSession(MonitorService& service, int index, QObject* parent)
        : QObject(parent), service_(service), index_(index), device_(service.config_.devices.at(index)),
          id_(QString::fromStdString(device_.device_id)) {
        for (const auto& point : service.config_.points) {
            if (point.device_id == device_.device_id) points_.push_back(point);
        }
        retry_.setSingleShot(true);
        retry_.setTimerType(Qt::PreciseTimer);
        connect(&retry_, &QTimer::timeout, this, &NodeSession::open);
    }

    void setRunning(bool enabled) {
        if (enabled == running_) return;
        running_ = enabled;
        retry_.stop();
        closeTransport();
        delay_ = 1;
        if (enabled) open();
        else service_.changeState(index_, QStringLiteral("已停止"), false, true);
    }

private:
    void open() {
        failures_ = 0;
        service_.changeState(index_, QStringLiteral("连接中"), true, false);
        if (device_.protocol == "node") {
            auto* client = new TelemetryClient(QString::fromStdString(device_.host),
                                               device_.port, device_.poll_ms, this);
            telemetry_ = client;
            connect(client, &TelemetryClient::received, this, [this](const auto& fields) {
                accept(decodeTelemetry(fields));
            });
            connect(client, &TelemetryClient::disconnected, this, &NodeSession::retry);
            connect(client, &TelemetryClient::pollFailed, this, &NodeSession::failed);
            client->start();
            return;
        }
        if (device_.protocol == "mock") motor_ = new MockDataSource(device_, points_, this);
        else motor_ = new ModbusDataSource(device_, points_, this);
        connect(motor_, &MotorDataSource::samplesReceived, this, [this](const QVector<Sample>& samples) {
            QVector<Reading> batch;
            for (const auto& sample : samples) {
                const auto pt = std::find_if(points_.cbegin(), points_.cend(), [&](const auto& p) {
                    return p.point_id == sample.point_id;
                });
                if (pt != points_.cend()) {
                    batch.push_back({QString::fromStdString(pt->point_id), "电机",
                                     QString::fromStdString(pt->name), QString::fromStdString(pt->unit),
                                     sample.value, sample.ts_ms});
                }
            }
            accept(std::move(batch));
        });
        connect(motor_, &MotorDataSource::logMessage, this, [this](const QString& line) {
            service_.enqueueLog(line);
        });
        connect(motor_, &MotorDataSource::connectionLost, this, &NodeSession::retry);
        connect(motor_, &MotorDataSource::pollFailed, this, &NodeSession::failed);
        motor_->start();
    }

    void accept(QVector<Reading> batch) {
        if (batch.isEmpty()) return failed("没有有效指标");
        failures_ = 0;
        delay_ = 1;
        service_.publish(index_, std::move(batch));
    }

    void failed(const QString& reason) {
        if (++failures_ >= 3) return retry(reason);
        service_.changeState(index_, QString("在线 · 采样失败 %1/3").arg(failures_), true, true);
        service_.enqueueLog(QString("[%1] %2").arg(id_, reason));
    }

    void closeTransport() {
        const auto close = [this](auto*& transport) {
            if (!transport) return;
            transport->disconnect(this);
            transport->stop();
            transport->deleteLater();
            transport = nullptr;
        };
        close(telemetry_);
        close(motor_);
    }

    void retry(const QString& reason) {
        const auto log = QString("[%1] %2").arg(id_, reason);
        closeTransport();
        service_.enqueueLog(log);
        service_.changeState(index_, QString("等待重连 · %1 s").arg(delay_), true, true);
        retry_.start(delay_ * 1000);
        delay_ = std::min(delay_ * 2, 8);
    }

    MonitorService& service_;
    int index_;
    DeviceConfig device_;
    QString id_;
    std::vector<PointConfig> points_;
    QTimer retry_;
    TelemetryClient* telemetry_ = nullptr;
    MotorDataSource* motor_ = nullptr;
    bool running_ = false;
    int failures_ = 0, delay_ = 1;
};

MonitorService::MonitorService(SystemConfig config, QObject* parent)
    : QObject(parent), config_(std::move(config)) {
    for (const auto& device : config_.devices) {
        views_.push_back({QString::fromStdString(device.device_id), "已停止", false, 0, 0, {}});
    }
    history_.resize(views_.size());
}

Result<bool> MonitorService::start(const QString& databasePath, industrial::storage::Backend backend) {
    using namespace industrial::storage;
    if (started_) return Result<bool>::failure("MonitorService already started");
    if (!databasePath.isEmpty()) {
        StorageConfig storage{databasePath.toStdString(), backend, {}};
        if (backend == Backend::Chunk) {
            auto sqlite = makeSqliteStore();
            const auto schema = sqlite->open(storage.database);
            sqlite->close();
            if (!schema.ok) return schema;
            storage.snapshots = std::make_shared<ChunkSnapshots>();
        }
        auto writer = std::make_unique<StorageWriter>(makeStore(storage));
        auto opened = writer->start(storage.samplePath());
        if (!opened.ok) return opened;
        if (storage.snapshots) {
            const auto recovered = storage.snapshots->recoveryPath();
            if (!recovered.empty()) {
                const auto line = QStringLiteral("未完成批次已隔离 · %1")
                    .arg(QString::fromStdString(recovered));
                enqueueLog(line);
            }
        }
        auto prior = loadAlarms(storage.database, alarmLimit);
        if (!prior.ok) return Result<bool>::failure(prior.error);
        auto alarmsOpened = alarmStore_.start(storage.database);
        if (!alarmsOpened.ok) return alarmsOpened;
        // An unclosed event from an earlier process has no live timer here.
        for (auto& event : prior.value) alarms_.push_back({std::move(event), false});
        writer_ = std::move(writer);
        storageConfig_ = std::move(storage);
        runId_ = QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
        enqueueLog(QStringLiteral("%1 · %2")
            .arg(sampleStorageLabel(), QString::fromStdString(storageConfig_.samplePath())));
        if (backend == Backend::Chunk) {
            enqueueLog(QStringLiteral("SQLite 告警 · %1").arg(databasePath));
        }
    }
    started_ = true;
    auto* worker = new QObject;
    worker->moveToThread(&thread_);
    connect(&thread_, &QThread::started, worker, [this, worker] {
        for (int i = 0; i < static_cast<int>(config_.devices.size()); ++i) {
            auto* session = new NodeSession(*this, i, worker);
            sessions_.insert(QString::fromStdString(config_.devices.at(i).device_id), session);
            session->setRunning(true);
        }
    }, Qt::DirectConnection);
    connect(this, &MonitorService::commandsReady, worker, [this] {
        QMap<QString, bool> pending;
        {
            std::lock_guard lock(mutex_);
            pending.swap(commands_);
        }
        for (auto it = pending.cbegin(); it != pending.cend(); ++it) {
            if (auto* session = sessions_.value(it.key())) session->setRunning(it.value());
        }
    }, Qt::QueuedConnection);
    connect(&thread_, &QThread::finished, worker, [this] {
        for (auto* session : std::as_const(sessions_)) session->setRunning(false);
    }, Qt::DirectConnection);
    connect(&thread_, &QThread::finished, worker, &QObject::deleteLater);
    auto* logTimer = new QTimer(this);
    connect(logTimer, &QTimer::timeout, this, [this] {
        QStringList pending;
        {
            std::lock_guard lock(mutex_);
            pending.swap(logs_);
        }
        for (const auto& line : pending) emit logMessage(line);
    });
    logTimer->start(50);
    thread_.start();
    return Result<bool>::success(true);
}

MonitorService::~MonitorService() {
    stop();
}

void MonitorService::stop() {
    if (!started_) return;
    thread_.quit();
    thread_.wait();
    // No more producers. Drain queued samples before closing the writer.
    if (writer_) writer_->stop();
    alarmStore_.stop();
}

QString MonitorService::sampleStorageLabel() const {
    return storageConfig_.backend == industrial::storage::Backend::Chunk
        ? QStringLiteral("IMC1 分块存储") : QStringLiteral("SQLite WAL");
}

industrial::storage::WriterStats MonitorService::storageStats() const {
    return writer_ ? writer_->stats() : industrial::storage::WriterStats{};
}

void MonitorService::setRunning(const QString& nodeId, bool running) {
    if (!thread_.isRunning()) return;
    std::unique_lock lock(mutex_);
    const bool wake = commands_.isEmpty();
    commands_.insert(nodeId, running);
    lock.unlock();
    if (wake) emit commandsReady();
}

void MonitorService::enqueueLog(const QString& line) {
    std::lock_guard lock(mutex_);
    if (logs_.size() == 200) logs_.removeFirst();
    logs_.append(line);
}

QVector<NodeView> MonitorService::snapshot() const {
    std::lock_guard lock(mutex_);
    // Detach mutable node metadata under the lock. Published batches are immutable.
    return {views_.cbegin(), views_.cend()};
}

qint64 MonitorService::timelineMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

QVector<TrendPoint> MonitorService::history(const QString& nodeId, const QString& key) const {
    std::lock_guard lock(mutex_);
    const auto cutoff = timelineMs() - 60000;
    for (qsizetype i = 0; i < views_.size(); ++i) {
        if (views_[i].id != nodeId) continue;
        const auto series = history_[i].value(key);
        const auto begin = std::lower_bound(series.cbegin(), series.cend(), cutoff,
                                            [](const auto& p, qint64 ms) { return p.ms < ms; });
        return {begin, series.cend()};
    }
    return {};
}

void MonitorService::append(int index, const QString& key, TrendPoint point) {
    auto& series = history_[index][key];
    while (!series.isEmpty() && (series.first().ms < point.ms - 60000 || series.size() >= 3200))
        series.removeFirst();
    series.push_back(point);
}

void MonitorService::changeState(int index, QString status, bool running, bool invalidate) {
    if (invalidate && engines_.contains(index)) {
        const auto now = QDateTime::currentMSecsSinceEpoch();
        for (auto& [gpu, engine] : engines_.at(index)) applyChanges(engine.disconnect(now));
    }
    std::unique_lock lock(mutex_);
    auto& view = views_[index];
    view.running = running;
    view.status.swap(status);
    if (invalidate) {
        QVector<Reading> stale(view.readings.cbegin(), view.readings.cend());
        for (auto& reading : stale) {
            if (!reading.stale) append(index, reading.key, {timelineMs(), 0, true});
            reading.stale = true;
        }
        view.readings = std::move(stale);
    }
    const auto line = QString("[%1] %2").arg(view.id, view.status);
    lock.unlock();
    enqueueLog(line);
}

void MonitorService::publish(int index, QVector<Reading> batch) {
    std::vector<industrial::storage::StoredSample> rows;
    const auto& device = config_.devices.at(index);
    if (device.protocol == "node") evaluateAlarms(index, batch);
    if (writer_) rows.reserve(batch.size());
    std::unique_lock lock(mutex_);
    auto& view = views_[index];
    const bool recovered = view.status != QStringLiteral("在线");
    if (recovered) view.status = QStringLiteral("在线");
    ++view.batches;
    view.samples += batch.size();
    QSet<QString> present;
    const auto now = timelineMs();
    for (auto& reading : batch) {
        reading.seq = ++nextSeq_;
        if (writer_) {
            // Modbus point IDs are already global. Node metrics are local to each agent.
            auto point = reading.key.toStdString();
            if (device.protocol == "node") point = device.device_id + "." + point;
            rows.push_back({runId_, device.device_id,
                            {std::move(point), reading.tsMs, reading.seq, reading.value, SampleQuality::Good},
                            reading.label.toStdString(), reading.unit.toStdString()});
        }
        append(index, reading.key, {now, reading.value, false});
        present.insert(reading.key);
    }
    // Missing GPU fields must not keep looking fresh when host readings continue.
    for (const auto& previous : std::as_const(view.readings)) {
        if (present.contains(previous.key)) continue;
        if (!previous.stale) append(index, previous.key, {now, 0, true});
        batch.push_back(previous);
        batch.last().stale = true;
    }
    view.readings = std::move(batch);
    const auto id = view.id;
    lock.unlock();
    if (writer_) writer_->enqueue(std::move(rows));
    if (recovered) enqueueLog(QString("[%1] 在线").arg(id));
}

void MonitorService::evaluateAlarms(int index, const QVector<Reading>& batch) {
    // Use only this response. Missing fields must never inherit the last GPU value.
    const auto& id = config_.devices.at(index).device_id;
    auto& engines = engines_[index];
    std::map<QString, industrial::alarms::GpuSample> samples;
    for (const auto& reading : batch) {
        if (!reading.group.startsWith("gpu")) continue;
        auto& sample = samples[reading.group];
        const auto key = reading.key.section('.', 1);
        if (key == "temp") sample.temp = reading.value;
        else if (key == "util") sample.util = reading.value;
        else if (key == "vram_used_gb") sample.used = reading.value;
        else if (key == "vram_total_gb") sample.total = reading.value;
    }
    for (const auto& [gpu, sample] : samples) {
        engines.try_emplace(gpu, id + "." + gpu.toStdString(), [] {
            return static_cast<std::int64_t>(QRandomGenerator::global()->generate64() >> 1) | 1;
        });
    }
    const auto steady = timelineMs();
    const auto utc = batch.front().tsMs;
    for (auto& [gpu, engine] : engines) {
        const auto it = samples.find(gpu);
        applyChanges(it == samples.end() ? engine.disconnect(utc) : engine.update(it->second, steady, utc));
    }
}

// Caller holds alarmMutex_ so acknowledgements and acquisition updates reach storage in order.
void MonitorService::persistAlarm(const industrial::alarms::AlarmEvent& event) {
    if (!writer_) return;
    const auto metric = metricInfo(QString::fromStdString(event.point_id).section('.', -1));
    const auto device = event.point_id.substr(0, event.point_id.rfind(".gpu"));
    if (!alarmStore_.enqueue(event, device, metric.label.toStdString(), metric.unit.toStdString()))
        alarmRejected_ = true;
}

void MonitorService::applyChanges(std::vector<industrial::alarms::AlarmEvent> events) {
    if (events.empty()) return;
    std::unique_lock lock(alarmMutex_);
    for (auto& event : events) {
        const auto it = std::find_if(alarms_.begin(), alarms_.end(), [&](const auto& view) {
            return view.event.event_id == event.event_id;
        });
        if (it != alarms_.end()) event.ack_ms = it->event.ack_ms;
        persistAlarm(event);
        const bool live = !event.end_ms;
        if (it == alarms_.end()) alarms_.insert(alarms_.begin(), {std::move(event), live});
        else *it = {std::move(event), live};
    }
    // Keep all live events even when the history window is full.
    if (alarms_.size() > alarmLimit) {
        auto tail = alarms_.begin() + alarmLimit;
        alarms_.erase(std::remove_if(tail, alarms_.end(), [](const auto& v) { return !v.live; }), alarms_.end());
    }
    lock.unlock();
    emit alarmsChanged();
}

std::vector<AlarmView> MonitorService::alarmSnapshot() const {
    std::lock_guard lock(alarmMutex_);
    return alarms_;
}

bool MonitorService::acknowledgeAlarm(std::int64_t eventId) {
    std::unique_lock lock(alarmMutex_);
    for (auto& view : alarms_) {
        if (view.event.event_id != eventId || view.event.ack_ms) continue;
        view.event.ack_ms = QDateTime::currentMSecsSinceEpoch();
        persistAlarm(view.event);
        lock.unlock();
        emit alarmsChanged();
        return true;
    }
    return false;
}

QString MonitorService::alarmError() const {
    std::lock_guard lock(alarmMutex_);
    const auto error = alarmStore_.error();
    if (!error.empty()) return QString::fromStdString(error);
    return alarmRejected_ ? QStringLiteral("告警写入队列拒收") : QString{};
}
