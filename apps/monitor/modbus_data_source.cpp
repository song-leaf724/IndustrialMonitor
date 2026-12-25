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
            this, &MotorDataSource::pollFailed);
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
        emit statusChanged(QStringLiteral("在线 (Modbus TCP) — %1").arg(detail));
        break;
    case ConnectionState::Disconnected:
        emit statusChanged(QStringLiteral("离线 — %1").arg(detail));
        emit connectionLost(detail);
        break;
    case ConnectionState::Error:
        emit statusChanged(QStringLiteral("通信错误 — %1").arg(detail));
        if (!client_.isActive()) {
            emit connectionLost(detail);
        }
        break;
    }
}
