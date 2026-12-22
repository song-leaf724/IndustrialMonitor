#pragma once

#include <QObject>
#include <QString>
#include <QTimer>

#include <array>
#include <cstdint>
#include <optional>
#include <random>

class QModbusTcpServer;

enum class SimulationMode {
    Wave,
    Fixed,
    Overheat,
};

class ModbusMotorServer final : public QObject {
    Q_OBJECT
public:
    explicit ModbusMotorServer(std::uint32_t seed = 42, QObject* parent = nullptr);
    ~ModbusMotorServer() override;

    bool startListening(const QString& host, quint16 port, int unit_id, quint16 min_register_count = 16);
    void stopListening();
    bool isListening() const;

    std::array<std::uint16_t, 4> currentRegisters() const;

public slots:
    void setMode(SimulationMode mode);
    void setFixedRegisters(const std::array<std::uint16_t, 4>& raw);
    void setManualTemperature(double celsius);
    void clearManualTemperature();
    void dropConnection();
    void resumeConnection();
    void printStatus() const;

private slots:
    void onUpdateTick();

private:
    void applyRegisters(const std::array<std::uint16_t, 4>& raw);
    std::array<std::uint16_t, 4> computeNextRegisters();

    QModbusTcpServer* server_ = nullptr;
    QTimer update_timer_;
    std::mt19937 rng_;

    QString host_;
    quint16 port_ = 15020;
    int unit_id_ = 1;
    quint16 register_capacity_ = 16;

    SimulationMode mode_ = SimulationMode::Wave;
    std::array<std::uint16_t, 4> fixed_raw_{356, 1450, 325, 120};
    std::array<std::uint16_t, 4> current_raw_{356, 1450, 325, 120};
    std::optional<double> manual_temp_c_;
    std::uint64_t tick_count_ = 0;
};
