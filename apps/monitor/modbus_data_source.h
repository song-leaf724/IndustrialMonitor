#pragma once

#include "data_source.h"
#include "industrial/acquisition/modbus_device_client.h"
#include "industrial/core/types.h"

#include <vector>

class ModbusDataSource final : public MotorDataSource {
    Q_OBJECT
public:
    ModbusDataSource(
        industrial::core::DeviceConfig device,
        std::vector<industrial::core::PointConfig> points,
        QObject* parent = nullptr);

    void start() override;
    void stop() override;
    bool isRunning() const override;

private slots:
    void onClientStateChanged(industrial::acquisition::ConnectionState state, const QString& detail);

private:
    industrial::acquisition::ModbusDeviceClient client_;
    bool was_connected_ = false;
};
