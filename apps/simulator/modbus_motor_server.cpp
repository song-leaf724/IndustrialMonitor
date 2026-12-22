#include "modbus_motor_server.h"

#include <QDateTime>
#include <QModbusDataUnit>
#include <QModbusDevice>
#include <QModbusTcpServer>
#include <QVariant>

#include <algorithm>
#include <cmath>
#include <iostream>

ModbusMotorServer::ModbusMotorServer(std::uint32_t seed, QObject* parent)
    : QObject(parent),
      server_(new QModbusTcpServer(this)),
      rng_(seed) {
    update_timer_.setTimerType(Qt::PreciseTimer);
    update_timer_.setInterval(200);
    connect(&update_timer_, &QTimer::timeout, this, &ModbusMotorServer::onUpdateTick);

    connect(server_, &QModbusDevice::errorOccurred, this, [this](QModbusDevice::Error err) {
        if (err != QModbusDevice::NoError) {
            std::cerr << "[SIM] Modbus server error: " << server_->errorString().toUtf8().toStdString() << '\n';
        }
    });
}

ModbusMotorServer::~ModbusMotorServer() {
    stopListening();
}

bool ModbusMotorServer::startListening(const QString& host, quint16 port, int unit_id, quint16 min_register_count) {
    host_ = host;
    port_ = port;
    unit_id_ = unit_id;
    register_capacity_ = std::max<quint16>(16, min_register_count);

    QModbusDataUnitMap reg_map;
    reg_map.insert(QModbusDataUnit::HoldingRegisters,
                   QModbusDataUnit(QModbusDataUnit::HoldingRegisters, 0, register_capacity_));
    server_->setMap(reg_map);
    server_->setServerAddress(unit_id_);
    server_->setConnectionParameter(QModbusDevice::NetworkAddressParameter, host_);
    server_->setConnectionParameter(QModbusDevice::NetworkPortParameter, static_cast<int>(port_));

    current_raw_ = computeNextRegisters();
    applyRegisters(current_raw_);

    if (!server_->connectDevice()) {
        std::cerr << "[SIM] Failed to listen on " << host_.toUtf8().toStdString()
                  << ':' << port_ << " - " << server_->errorString().toUtf8().toStdString() << '\n';
        return false;
    }

    update_timer_.start();
    std::cout << "[SIM] Listening Modbus TCP on " << host_.toUtf8().toStdString()
              << ':' << port_ << " (unit=" << unit_id_ << ")\n" << std::flush;
    printStatus();
    return true;
}

void ModbusMotorServer::stopListening() {
    update_timer_.stop();
    if (server_->state() != QModbusDevice::UnconnectedState) {
        server_->disconnectDevice();
        std::cout << "[SIM] Stopped listening on " << host_.toUtf8().toStdString()
                  << ':' << port_ << '\n' << std::flush;
    }
}

bool ModbusMotorServer::isListening() const {
    return server_->state() == QModbusDevice::ConnectedState;
}

std::array<std::uint16_t, 4> ModbusMotorServer::currentRegisters() const {
    return current_raw_;
}

void ModbusMotorServer::setMode(SimulationMode mode) {
    mode_ = mode;
    current_raw_ = computeNextRegisters();
    applyRegisters(current_raw_);
    printStatus();
}

void ModbusMotorServer::setFixedRegisters(const std::array<std::uint16_t, 4>& raw) {
    mode_ = SimulationMode::Fixed;
    manual_temp_c_.reset();
    fixed_raw_ = raw;
    current_raw_ = raw;
    applyRegisters(current_raw_);
    printStatus();
}

void ModbusMotorServer::setManualTemperature(double celsius) {
    manual_temp_c_ = celsius;
    current_raw_ = computeNextRegisters();
    applyRegisters(current_raw_);
    printStatus();
}

void ModbusMotorServer::clearManualTemperature() {
    manual_temp_c_.reset();
    current_raw_ = computeNextRegisters();
    applyRegisters(current_raw_);
    printStatus();
}

void ModbusMotorServer::dropConnection() {
    stopListening();
}

void ModbusMotorServer::resumeConnection() {
    if (isListening()) {
        std::cout << "[SIM] Already listening.\n" << std::flush;
        return;
    }
    startListening(host_, port_, unit_id_, register_capacity_);
}

void ModbusMotorServer::printStatus() const {
    const char* mode_name = "wave";
    if (mode_ == SimulationMode::Fixed) {
        mode_name = "fixed";
    } else if (mode_ == SimulationMode::Overheat) {
        mode_name = "overheat";
    }
    const auto temp_i16 = static_cast<std::int16_t>(current_raw_[0]);
    std::cout << "[SIM] state=" << (isListening() ? "LISTENING" : "STOPPED")
              << " mode=" << mode_name
              << " raw=[" << temp_i16 << ", " << current_raw_[1] << ", "
              << current_raw_[2] << ", " << current_raw_[3] << "]"
              << " (" << (static_cast<double>(temp_i16) * 0.1) << " C, "
              << current_raw_[1] << " rpm, "
              << (static_cast<double>(current_raw_[2]) * 0.01) << " A, "
              << (static_cast<double>(current_raw_[3]) * 0.01) << " mm/s)\n"
              << std::flush;
}

void ModbusMotorServer::onUpdateTick() {
    ++tick_count_;
    current_raw_ = computeNextRegisters();
    applyRegisters(current_raw_);
}

void ModbusMotorServer::applyRegisters(const std::array<std::uint16_t, 4>& raw) {
    for (quint16 i = 0; i < 4; ++i) {
        server_->setData(QModbusDataUnit::HoldingRegisters, i, raw[i]);
    }
}

std::array<std::uint16_t, 4> ModbusMotorServer::computeNextRegisters() {
    std::array<std::uint16_t, 4> regs = fixed_raw_;

    if (mode_ == SimulationMode::Wave || mode_ == SimulationMode::Overheat) {
        std::uniform_int_distribution<int> noise_small(-2, 2);
        const double phase = static_cast<double>(tick_count_) * 0.25;

        double temp_c = 38.0 + 3.0 * std::sin(phase) + static_cast<double>(noise_small(rng_)) * 0.1;
        if (mode_ == SimulationMode::Overheat) {
            const double ramp = std::min(50.0, static_cast<double>(tick_count_) * 0.5);
            temp_c = 38.0 + ramp + static_cast<double>(noise_small(rng_)) * 0.1;
        }
        const auto temp_scaled = std::clamp<long>(std::lround(temp_c * 10.0), -32768, 32767);
        const auto rpm = std::clamp<long>(std::lround(1450.0 + 12.0 * std::cos(phase * 0.8)) + noise_small(rng_), 0, 65535);
        const auto cur = std::clamp<long>(std::lround(335.0 + 15.0 * std::sin(phase * 1.2)) + noise_small(rng_), 0, 65535);
        const auto vib = std::clamp<long>(std::lround(125.0 + 10.0 * std::cos(phase * 1.5)) + noise_small(rng_), 0, 65535);

        regs = {
            static_cast<std::uint16_t>(static_cast<std::int16_t>(temp_scaled)),
            static_cast<std::uint16_t>(rpm),
            static_cast<std::uint16_t>(cur),
            static_cast<std::uint16_t>(vib),
        };
    }

    if (manual_temp_c_.has_value()) {
        const auto temp_scaled = std::clamp<long>(std::lround(*manual_temp_c_ * 10.0), -32768, 32767);
        regs[0] = static_cast<std::uint16_t>(static_cast<std::int16_t>(temp_scaled));
    }

    return regs;
}
