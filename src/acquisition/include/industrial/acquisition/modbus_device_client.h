#pragma once

#include "industrial/core/types.h"

#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>
#include <QVector>

#include <cstdint>
#include <vector>

class QModbusReply;
class QModbusTcpClient;

namespace industrial::acquisition {

enum class ConnectionState {
    Disconnected,
    Connecting,
    Connected,
    Error,
};

inline const char* toCString(ConnectionState state) {
    switch (state) {
    case ConnectionState::Disconnected:
        return "Disconnected";
    case ConnectionState::Connecting:
        return "Connecting";
    case ConnectionState::Connected:
        return "Connected";
    case ConnectionState::Error:
        return "Error";
    }
    return "Unknown";
}

struct PollStats {
    std::uint64_t scheduled = 0;
    std::uint64_t sent = 0;
    std::uint64_t succeeded = 0;
    std::uint64_t failed = 0;
    std::uint64_t skipped = 0;
};

class ModbusDeviceClient final : public QObject {
    Q_OBJECT
public:
    ModbusDeviceClient(
        industrial::core::DeviceConfig device,
        std::vector<industrial::core::PointConfig> points,
        QObject* parent = nullptr);
    ~ModbusDeviceClient() override;

    void connectDevice();
    void disconnectDevice();

    bool isConnected() const;
    bool isActive() const;
    ConnectionState connectionState() const;
    PollStats stats() const;
    const industrial::core::DeviceConfig& device() const;

signals:
    void samplesReceived(const QVector<industrial::core::Sample>& samples);
    void connectionStateChanged(industrial::acquisition::ConnectionState state, const QString& detail);
    void pollError(const QString& reason);
    void logMessage(const QString& line);

private slots:
    void onModbusStateChanged(int state);
    void onModbusErrorOccurred(int error);
    void onPollTimeout();

private:
    void setState(ConnectionState state, const QString& detail);
    void emitLog(const QString& message);
    void handleReplyFinished(QModbusReply* reply);

    industrial::core::DeviceConfig device_;
    std::vector<industrial::core::PointConfig> points_;
    quint16 register_count_ = 1;

    QModbusTcpClient* modbus_ = nullptr;
    QPointer<QModbusReply> in_flight_reply_;
    QTimer poll_timer_;

    ConnectionState state_ = ConnectionState::Disconnected;
    bool active_ = false;
    bool user_disconnect_ = false;
    std::uint64_t seq_counter_ = 0;
    PollStats stats_{};
    QString last_error_;
};

} // namespace industrial::acquisition
