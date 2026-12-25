#include "industrial/acquisition/telemetry_client.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QPointer>

#include <algorithm>
#include <cmath>
#include <utility>

namespace industrial::acquisition {
namespace {
constexpr qsizetype maxLine = 64 * 1024;
constexpr int connectTimeoutMs = 5000;
}

TelemetryClient::TelemetryClient(QString host, quint16 port, int pollMs, QObject* parent)
    : QObject(parent), host_(std::move(host)), port_(port), pollMs_(std::max(1, pollMs)) {
    socket_.setParent(this);
    pollTimer_.setParent(this);
    deadline_.setParent(this);
    pollTimer_.setInterval(pollMs_);
    deadline_.setSingleShot(true);
    socket_.setReadBufferSize(maxLine + 1);
    connect(&pollTimer_, &QTimer::timeout, this, &TelemetryClient::poll);
    connect(&deadline_, &QTimer::timeout, this, [this] {
        if (!active_) return;
        if (pending_) {
            buffer_.clear();
            failPoll(QStringLiteral("Response timeout"));
        } else {
            finishConnection(QStringLiteral("Connection timeout"));
        }
    });
    connect(&socket_, &QTcpSocket::connected, this, [this] {
        if (!active_) return;
        deadline_.stop();
        pollTimer_.start();
        QPointer<TelemetryClient> guard(this);
        emit connected();
        if (guard && active_) poll();
    });
    connect(&socket_, &QTcpSocket::readyRead, this, &TelemetryClient::readResponse);
    connect(&socket_, &QTcpSocket::errorOccurred, this, [this](QAbstractSocket::SocketError) {
        if (active_) finishConnection(socket_.errorString());
    });
    connect(&socket_, &QTcpSocket::disconnected, this, [this] {
        if (active_) finishConnection(QStringLiteral("Peer disconnected"));
    });
}

void TelemetryClient::start() {
    if (active_) return;
    active_ = true;
    pending_ = false;
    buffer_.clear();
    deadline_.start(connectTimeoutMs);
    socket_.connectToHost(host_, port_);
}

void TelemetryClient::stop() {
    active_ = false;
    pending_ = false;
    pollTimer_.stop();
    deadline_.stop();
    buffer_.clear();
    socket_.abort();
}

void TelemetryClient::finishConnection(const QString& reason) {
    if (!active_) return;
    const QString message = reason;
    stop();
    emit disconnected(message);
}

void TelemetryClient::poll() {
    if (!active_ || pending_ || socket_.state() != QAbstractSocket::ConnectedState) return;
    pending_ = true;
    deadline_.start(std::max(1000, pollMs_));
    if (socket_.write("GET\n") != 4) finishConnection(socket_.errorString());
}

void TelemetryClient::failPoll(const QString& reason) {
    deadline_.stop();
    pending_ = false;
    emit pollFailed(reason);
}

void TelemetryClient::readResponse() {
    const QByteArray data = socket_.readAll();
    if (!active_ || !pending_) return;
    buffer_.append(data);
    const qsizetype newline = buffer_.indexOf('\n');
    if (newline < 0) {
        if (buffer_.size() > maxLine) {
            buffer_.clear();
            failPoll(QStringLiteral("Response exceeds size limit"));
        }
        return;
    }
    const QByteArray line = buffer_.left(newline);
    buffer_.clear();
    if (newline > maxLine) {
        failPoll(QStringLiteral("Response exceeds size limit"));
        return;
    }
    QJsonParseError error;
    const auto document = QJsonDocument::fromJson(line, &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) {
        failPoll(QStringLiteral("Invalid JSON response"));
        return;
    }
    QMap<QString, double> fields;
    const auto object = document.object();
    for (auto it = object.begin(); it != object.end(); ++it) {
        if (it.key().isEmpty() || !it.value().isDouble() || !std::isfinite(it.value().toDouble())) {
            failPoll(QStringLiteral("Expected flat numeric fields"));
            return;
        }
        fields.insert(it.key(), it.value().toDouble());
    }
    if (fields.isEmpty()) {
        failPoll(QStringLiteral("Empty response object"));
        return;
    }
    deadline_.stop();
    pending_ = false;
    emit received(fields);
}

} // namespace industrial::acquisition
