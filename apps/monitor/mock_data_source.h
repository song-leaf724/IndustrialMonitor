#pragma once

#include "data_source.h"
#include "industrial/core/types.h"

#include <QTimer>

#include <cstdint>
#include <vector>

class MockDataSource final : public MotorDataSource {
    Q_OBJECT
public:
    MockDataSource(
        industrial::core::DeviceConfig device,
        std::vector<industrial::core::PointConfig> points,
        QObject* parent = nullptr);

    void start() override;
    void stop() override;
    bool isRunning() const override;

private slots:
    void onTick();

private:
    industrial::core::DeviceConfig device_;
    std::vector<industrial::core::PointConfig> points_;
    QTimer timer_;
    std::uint64_t tick_count_ = 0;
    std::uint64_t seq_counter_ = 0;
    bool running_ = false;
};
