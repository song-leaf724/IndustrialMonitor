#include "mock_data_source.h"

#include "industrial/core/register_decoder.h"

#include <QDateTime>

#include <array>
#include <cmath>

MockDataSource::MockDataSource(
    industrial::core::DeviceConfig device,
    std::vector<industrial::core::PointConfig> points,
    QObject* parent)
    : MotorDataSource(parent),
      device_(std::move(device)),
      points_(std::move(points)) {
    timer_.setTimerType(Qt::PreciseTimer);
    timer_.setInterval(device_.poll_ms);
    connect(&timer_, &QTimer::timeout, this, &MockDataSource::onTick);
}

void MockDataSource::start() {
    if (running_) {
        return;
    }
    running_ = true;
    emit statusChanged(QStringLiteral("运行中（内存模拟源 · W1）"));
    onTick();
    timer_.start();
}

void MockDataSource::stop() {
    if (!running_) {
        return;
    }
    running_ = false;
    timer_.stop();
    emit statusChanged(QStringLiteral("已停止"));
}

bool MockDataSource::isRunning() const {
    return running_;
}

void MockDataSource::onTick() {
    const double phase = static_cast<double>(tick_count_) * 0.25;
    ++tick_count_;

    // Deterministic synthetic holding registers matching the 4-point motor layout.
    const auto temp_raw = static_cast<std::int16_t>(std::lround(388.0 + 32.0 * std::sin(phase)));       // 35.6 ~ 42.0 C
    const auto rpm_raw = static_cast<std::uint16_t>(std::lround(1450.0 + 10.0 * std::cos(phase * 0.8))); // 1440 ~ 1460 rpm
    const auto cur_raw = static_cast<std::uint16_t>(std::lround(335.0 + 15.0 * std::sin(phase * 1.2)));  // 3.20 ~ 3.50 A
    const auto vib_raw = static_cast<std::uint16_t>(std::lround(125.0 + 10.0 * std::cos(phase * 1.5)));  // 1.15 ~ 1.35 mm/s

    const std::array<std::uint16_t, 4> raw_regs{
        static_cast<std::uint16_t>(temp_raw),
        rpm_raw,
        cur_raw,
        vib_raw,
    };

    const std::int64_t ts_ms = QDateTime::currentMSecsSinceEpoch();
    const auto decoded = industrial::core::decodeDeviceRegisters(points_, raw_regs, ts_ms, seq_counter_);
    if (!decoded.ok) {
        emit statusChanged(QStringLiteral("解码错误: ") + QString::fromStdString(decoded.error));
        return;
    }

    QVector<industrial::core::Sample> out;
    out.reserve(static_cast<qsizetype>(decoded.value.size()));
    for (const auto& s : decoded.value) {
        out.push_back(s);
    }
    emit samplesReceived(out);
}
