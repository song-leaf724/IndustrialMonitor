#include "industrial/acquisition/modbus_device_client.h"

#include "industrial/core/register_decoder.h"

#include <QDateTime>
#include <QModbusDataUnit>
#include <QModbusDevice>
#include <QModbusReply>
#include <QModbusTcpClient>
#include <QVariant>

#include <algorithm>

namespace industrial::acquisition {

ModbusDeviceClient::ModbusDeviceClient(
    industrial::core::DeviceConfig device,
    std::vector<industrial::core::PointConfig> points,
    QObject* parent)
    : QObject(parent),
      device_(std::move(device)),
      points_(std::move(points)),
      modbus_(new QModbusTcpClient(this)) {
    quint16 max_offset = 0;
    for (const auto& pt : points_) {
        max_offset = std::max(max_offset, pt.offset);
    }
    register_count_ = static_cast<quint16>(max_offset + 1U);

    poll_timer_.setTimerType(Qt::PreciseTimer);
    poll_timer_.setInterval(device_.poll_ms);
    connect(&poll_timer_, &QTimer::timeout, this, &ModbusDeviceClient::onPollTimeout);

    const int timeout_ms = std::clamp(device_.poll_ms * 2, 500, 3000);
    modbus_->setTimeout(timeout_ms);
    modbus_->setNumberOfRetries(0);

    connect(modbus_, &QModbusDevice::stateChanged, this, [this](QModbusDevice::State s) {
        onModbusStateChanged(static_cast<int>(s));
    });
    connect(modbus_, &QModbusDevice::errorOccurred, this, [this](QModbusDevice::Error e) {
        onModbusErrorOccurred(static_cast<int>(e));
    });
}

ModbusDeviceClient::~ModbusDeviceClient() {
    disconnectDevice();
}

void ModbusDeviceClient::connectDevice() {
    if (modbus_->state() == QModbusDevice::ConnectedState ||
        modbus_->state() == QModbusDevice::ConnectingState) {
        return;
    }

    user_disconnect_ = false;
    last_error_.clear();
    active_ = true;

    modbus_->setConnectionParameter(
        QModbusDevice::NetworkAddressParameter,
        QString::fromStdString(device_.host));
    modbus_->setConnectionParameter(
        QModbusDevice::NetworkPortParameter,
        static_cast<int>(device_.port));

    emitLog(QStringLiteral("Connecting to %1:%2 (unit=%3, regs=0..%4, poll=%5 ms)")
                .arg(QString::fromStdString(device_.host))
                .arg(device_.port)
                .arg(device_.unit_id)
                .arg(register_count_ - 1)
                .arg(device_.poll_ms));

    setState(ConnectionState::Connecting,
             QStringLiteral("正在连接 %1:%2").arg(QString::fromStdString(device_.host)).arg(device_.port));

    if (!modbus_->connectDevice()) {
        const QString err = modbus_->errorString();
        last_error_ = err;
        active_ = false;
        emitLog(QStringLiteral("connectDevice() failed: %1").arg(err));
        setState(ConnectionState::Error, err);
        emit pollError(err);
    }
}

void ModbusDeviceClient::disconnectDevice() {
    poll_timer_.stop();
    user_disconnect_ = true;
    active_ = false;

    // Detach any pending reply; it remains owned by QModbusTcpClient and self-deletes on finish.
    if (in_flight_reply_) {
        in_flight_reply_.clear();
    }

    if (modbus_->state() != QModbusDevice::UnconnectedState) {
        emitLog(QStringLiteral("Disconnecting from %1:%2")
                    .arg(QString::fromStdString(device_.host))
                    .arg(device_.port));
        modbus_->disconnectDevice();
    } else if (state_ != ConnectionState::Disconnected) {
        setState(ConnectionState::Disconnected, QStringLiteral("已手动断开"));
    }
}

bool ModbusDeviceClient::isConnected() const {
    return modbus_->state() == QModbusDevice::ConnectedState;
}

bool ModbusDeviceClient::isActive() const {
    return active_;
}

ConnectionState ModbusDeviceClient::connectionState() const {
    return state_;
}

PollStats ModbusDeviceClient::stats() const {
    return stats_;
}

const industrial::core::DeviceConfig& ModbusDeviceClient::device() const {
    return device_;
}

void ModbusDeviceClient::onModbusStateChanged(int raw_state) {
    const auto s = static_cast<QModbusDevice::State>(raw_state);
    switch (s) {
    case QModbusDevice::ConnectingState:
        active_ = true;
        setState(ConnectionState::Connecting,
                 QStringLiteral("正在连接 %1:%2").arg(QString::fromStdString(device_.host)).arg(device_.port));
        break;
    case QModbusDevice::ConnectedState:
        active_ = true;
        last_error_.clear();
        emitLog(QStringLiteral("Connected to %1:%2")
                    .arg(QString::fromStdString(device_.host))
                    .arg(device_.port));
        setState(ConnectionState::Connected,
                 QStringLiteral("已连接 %1:%2").arg(QString::fromStdString(device_.host)).arg(device_.port));
        poll_timer_.start();
        onPollTimeout();
        break;
    case QModbusDevice::ClosingState:
        poll_timer_.stop();
        break;
    case QModbusDevice::UnconnectedState: {
        poll_timer_.stop();
        in_flight_reply_.clear();
        active_ = false;
        const QString reason = user_disconnect_
                                   ? QStringLiteral("已手动断开")
                                   : (last_error_.isEmpty() ? QStringLiteral("对端断开连接") : last_error_);
        emitLog(QStringLiteral("Disconnected: %1").arg(reason));
        setState(ConnectionState::Disconnected, reason);
        break;
    }
    }
}

void ModbusDeviceClient::onModbusErrorOccurred(int raw_error) {
    const auto err = static_cast<QModbusDevice::Error>(raw_error);
    if (err == QModbusDevice::NoError) {
        return;
    }
    const QString msg = modbus_->errorString();
    last_error_ = msg;
    emitLog(QStringLiteral("Modbus device error (%1): %2").arg(static_cast<int>(err)).arg(msg));
    if (err == QModbusDevice::ConnectionError) {
        poll_timer_.stop();
        active_ = false;
    }
    setState(ConnectionState::Error, msg);
    emit pollError(msg);
}

void ModbusDeviceClient::onPollTimeout() {
    ++stats_.scheduled;

    if (modbus_->state() != QModbusDevice::ConnectedState) {
        return;
    }
    if (!in_flight_reply_.isNull()) {
        ++stats_.skipped;
        emitLog(QStringLiteral("Skipped poll: previous request still in flight (skipped=%1)").arg(stats_.skipped));
        return;
    }

    const QModbusDataUnit request(QModbusDataUnit::HoldingRegisters, 0, register_count_);
    QModbusReply* reply = modbus_->sendReadRequest(request, static_cast<int>(device_.unit_id));
    if (reply == nullptr) {
        ++stats_.failed;
        const QString err = QStringLiteral("sendReadRequest failed: %1").arg(modbus_->errorString());
        emitLog(err);
        emit pollError(err);
        return;
    }

    in_flight_reply_ = reply;
    ++stats_.sent;

    if (!reply->isFinished()) {
        connect(reply, &QModbusReply::finished, this, [this, reply]() {
            handleReplyFinished(reply);
        });
    } else {
        handleReplyFinished(reply);
    }
}

void ModbusDeviceClient::handleReplyFinished(QModbusReply* reply) {
    if (in_flight_reply_ == reply) {
        in_flight_reply_.clear();
    }

    const auto error = reply->error();
    const QString error_str = reply->errorString();
    const QModbusDataUnit unit = reply->result();
    reply->deleteLater();

    if (error != QModbusDevice::NoError) {
        ++stats_.failed;
        const QString msg = (error == QModbusDevice::ProtocolError)
                                ? QStringLiteral("Protocol exception: %1 (code=%2)")
                                      .arg(error_str)
                                      .arg(static_cast<int>(reply->rawResult().exceptionCode()))
                                : QStringLiteral("Poll error: %1").arg(error_str);
        emitLog(msg);
        emit pollError(msg);
        return;
    }

    const qsizetype count = unit.valueCount();
    std::vector<std::uint16_t> raw_regs;
    raw_regs.reserve(static_cast<std::size_t>(count));
    for (qsizetype i = 0; i < count; ++i) {
        raw_regs.push_back(unit.value(i));
    }

    const std::int64_t ts_ms = QDateTime::currentMSecsSinceEpoch();
    const auto decoded = industrial::core::decodeDeviceRegisters(points_, raw_regs, ts_ms, seq_counter_);
    if (!decoded.ok) {
        ++stats_.failed;
        const QString msg = QStringLiteral("Decode error: %1").arg(QString::fromStdString(decoded.error));
        emitLog(msg);
        emit pollError(msg);
        return;
    }

    ++stats_.succeeded;

    QVector<industrial::core::Sample> out;
    out.reserve(static_cast<qsizetype>(decoded.value.size()));
    for (const auto& s : decoded.value) {
        out.push_back(s);
    }

    if (stats_.succeeded == 1 || (stats_.succeeded % 25) == 0) {
        QString summary;
        for (const auto& s : decoded.value) {
            if (!summary.isEmpty()) {
                summary += QStringLiteral(", ");
            }
            summary += QStringLiteral("%1=%2")
                           .arg(QString::fromStdString(s.point_id))
                           .arg(s.value, 0, 'f', 2);
        }
        emitLog(QStringLiteral("Poll #%1 OK: %2").arg(stats_.succeeded).arg(summary));
    }

    emit samplesReceived(out);
}

void ModbusDeviceClient::setState(ConnectionState state, const QString& detail) {
    state_ = state;
    emit connectionStateChanged(state, detail);
}

void ModbusDeviceClient::emitLog(const QString& message) {
    const QString ts = QDateTime::currentDateTimeUtc().toString(QStringLiteral("HH:mm:ss.zzz"));
    emit logMessage(QStringLiteral("[%1Z][%2] %3")
                        .arg(ts)
                        .arg(QString::fromStdString(device_.device_id))
                        .arg(message));
}

} // namespace industrial::acquisition
