#include "modbus_data_source.h"

ModbusDataSource::ModbusDataSource(
    industrial::core::DeviceConfig device,
    std::vector<industrial::core::PointConfig> points,
    QObject* parent)
    : MotorDataSource(parent),
      client_(std::move(device), std::move(points), this) {
    connect(&client_, &industrial::acquisition::ModbusDeviceClient::samplesReceived,
            this, &MotorDataSource::samplesReceived);
    connect(&client_, &industrial::acquisition::ModbusDeviceClient::logMessage,
            this, &MotorDataSource::logMessage);
    connect(&client_, &industrial::acquisition::ModbusDeviceClient::connectionStateChanged,
            this, &ModbusDataSource::onClientStateChanged);
    connect(&client_, &industrial::acquisition::ModbusDeviceClient::pollError,
            this, [this](const QString& reason) {
                emit connectionLost(reason);
            });
}

void ModbusDataSource::start() {
    client_.connectDevice();
}

void ModbusDataSource::stop() {
    client_.disconnectDevice();
}

bool ModbusDataSource::isRunning() const {
    return client_.isActive();
}

void ModbusDataSource::onClientStateChanged(
    industrial::acquisition::ConnectionState state,
    const QString& detail) {
    using industrial::acquisition::ConnectionState;
    switch (state) {
    case ConnectionState::Connecting:
        emit statusChanged(QStringLiteral("连接中 — %1").arg(detail));
        break;
    case ConnectionState::Connected:
        was_connected_ = true;
        emit statusChanged(QStringLiteral("在线 (Modbus TCP) — %1").arg(detail));
        break;
    case ConnectionState::Disconnected:
        emit statusChanged(QStringLiteral("离线 — %1").arg(detail));
        if (was_connected_) {
            was_connected_ = false;
            emit connectionLost(detail);
        }
        break;
    case ConnectionState::Error:
        emit statusChanged(QStringLiteral("通信错误 — %1").arg(detail));
        was_connected_ = false;
        emit connectionLost(detail);
        break;
    }
}
